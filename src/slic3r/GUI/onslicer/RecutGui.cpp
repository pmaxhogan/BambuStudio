#include "RecutGui.hpp"
#include "LinkedParts.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"

#include "../GUI.hpp"
#include "../GUI_App.hpp"
#include "../GUI_ObjectList.hpp"
#include "../I18N.hpp"
#include "../ImGuiWrapper.hpp"
#include "../MsgDialog.hpp"
#include "../NotificationManager.hpp"
#include "../Plater.hpp"
#include "../Selection.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <wx/choicdlg.h>
#include <wx/filedlg.h>
#include <wx/utils.h>

#include <algorithm>
#include <optional>
#include <set>

namespace Slic3r { namespace GUI { namespace Onslicer {

namespace {

// Every choice about limits, moved parts, connectors and what needs a confirmation is made here.
Recut::Options refresh_options() { return {}; }

struct Note
{
    ObjectID       object;
    Recut::CutCall call;
    Groove         groove;
};
std::optional<Note> s_note;

// ---- Where the files are. Full paths stay on this computer. They are only used when the folder of the project does
// not hold the file, see find_source_file().
const char *const PathSection = "onslicer_sources";

Recut::PathMemory path_memory()
{
    return { [](const std::string &key) { return wxGetApp().app_config->get(PathSection, key); }, [](const std::string &key, const std::string &path) { wxGetApp().app_config->set(PathSection, key, path); } };
}
void ensure_id(Recut::Journal &journal)
{
    if (journal.id.empty())
        journal.id = boost::uuids::to_string(boost::uuids::random_generator()());
}

// Empty for a project that was never saved.
std::string project_file(const Plater &plater) { return into_u8(plater.get_project_filename(".3mf")); }

Recut::MeshSettings mesh_settings()
{
    // As Plater::priv::reload_from_disk() reads them.
    const AppConfig &   config = *wxGetApp().app_config;
    Recut::MeshSettings out;
    if (const double v = string_to_double_decimal_point(config.get("linear_defletion")); v > 0.)
        out.linear_deflection = v;
    if (const double v = string_to_double_decimal_point(config.get("angle_defletion")); v > 0.)
        out.angle_deflection = v;
    out.split_compound = config.get_bool("is_split_compound");
    return out;
}

std::vector<const ModelVolume *> selected_volumes(const Model &model, const Selection &selection)
{
    std::set<std::pair<int, int>> ids;
    for (unsigned int i : selection.get_volume_idxs())
        if (const GLVolume *v = selection.get_volume(i))
            ids.insert({ v->object_idx(), v->volume_idx() });
    std::vector<const ModelVolume *> out;
    for (const auto &[o, v] : ids)
        if (o >= 0 && o < int(model.objects.size()) && v >= 0 && v < int(model.objects[o]->volumes.size()))
            out.push_back(model.objects[o]->volumes[v]);
    return out;
}

// Parsed once per change: menus ask often.
const Recut::Journal *journal_of(const Model &model)
{
    static std::string                   text;
    static std::optional<Recut::Journal> journal;
    if (!model.model_info)
        return nullptr;
    const auto it = model.model_info->metadata_items.find(Recut::MetadataKey);
    if (it == model.model_info->metadata_items.end() || it->second.empty())
        return nullptr;
    if (it->second != text) {
        text    = it->second;
        journal = Recut::from_json(text);
    }
    return journal ? &*journal : nullptr;
}

void notify(Plater &plater, const std::string &text, bool warning = false)
{
    plater.get_notification_manager()->push_notification(NotificationType::CustomNotification,
        warning ? NotificationManager::NotificationLevel::WarningNotificationLevel : NotificationManager::NotificationLevel::RegularNotificationLevel, text);
}

// Who shares one half of a part should know what else is in the file.
wxString shape_is_kept() { return _L("The project file keeps the original shape of the whole part, so that the cut can be made again."); }

bool ask(Plater &plater, const wxString &intro, const std::string &text, const wxString &question)
{
    MessageDialog dialog(&plater, intro + "\n\n" + from_u8(text) + "\n" + shape_is_kept() + "\n\n" + question, _L("Reload cut parts"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
    return dialog.ShowModal() == wxID_YES;
}

// Where the part is after the reload: true to stay where the cut was in CAD, false to follow the part, nothing when
// the user gives up.
std::optional<bool> ask_moved(Plater &plater, const Recut::Choice &choice)
{
    const wxString text = from_u8(choice.moved) + "\n" + _L("Should the cut stay where it was in CAD, or move along with the part?") + "\n\n" +
                          _L("Stay:") + "\n" + from_u8(choice.keep) + "\n" + _L("Move along:") + "\n" + from_u8(choice.follow) + "\n" + shape_is_kept();
    MessageDialog  dialog(&plater, text, _L("Reload cut parts"), wxYES_NO | wxCANCEL | wxICON_QUESTION);
    dialog.SetButtonLabel(wxID_YES, _L("Stay"));
    dialog.SetButtonLabel(wxID_NO, _L("Move along"));
    const int answer = dialog.ShowModal();
    return answer == wxID_YES ? std::optional<bool>(true) : answer == wxID_NO ? std::optional<bool>(false) : std::nullopt;
}

// How an old cut was made, as nobody recorded it: an index in RefreshPlan::readings. Nothing when the user gives up.
std::optional<size_t> ask_reading(Plater &plater, const Recut::ReadingChoice &choice)
{
    wxArrayString names;
    for (const auto &[index, text] : choice.readings)
        names.push_back(from_u8(text));
    if (choice.likely)
        names[0] += " " + _L("(most likely)");
    wxSingleChoiceDialog dialog(&plater, from_u8(choice.about) + "\n\n" + _L("Where was the part cut? This is asked only once, the project keeps the answer."), _L("Reload cut parts"), names);
    dialog.SetSelection(0);
    return dialog.ShowModal() == wxID_OK && dialog.GetSelection() >= 0 ? std::optional<size_t>(choice.readings[dialog.GetSelection()].first) : std::nullopt;
}

// The file behind some solids. Its path is empty when the user gives up.
Recut::SourcePath find_source(Plater &plater, const Recut::Journal &journal, const std::string &name, const std::vector<int> &solids)
{
    const std::string project = project_file(plater);
    if (Recut::SourcePath found = Recut::find_source_file(path_memory(), project, journal, name, solids); !found.path.empty())
        return found;
    const std::string file = Recut::file_name_of(name);
    wxFileDialog dialog(&plater, _L("Please select a file") + " (" + from_u8(file) + "):", from_u8(wxGetApp().app_config->get_last_dir()), from_u8(file), file_wildcards(FT_MODEL), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return {};
    const std::string path = into_u8(dialog.GetPath());
    return { path, Recut::is_beside(project, path) };
}

// Around a change of meshes: what the assembly view, the bed and the object list need to know.
class SceneUpdate
{
public:
    explicit SceneUpdate(Plater &plater) : m_plater(plater)
    {
        for (const ModelObject *object : plater.model().objects)
            if (object->bounding_box().min.z() < SINKING_Z_THRESHOLD)
                m_sinking.insert(object->id());
    }
    // Before the change. As ObjectList::del_subobject_from_object() does it: the assembly view has copies of the parts.
    void drop_connectors(const Recut::RefreshPlan &plan)
    {
        for (const Recut::DroppedConnector &d : plan.dropped) {
            m_smaller.insert(d.object_id);
            for (const ModelObject *object : m_plater.model().objects)
                if (object->id() == d.object_id)
                    for (const ModelVolume *volume : object->volumes)
                        if (volume->id() == d.volume_id)
                            m_plater.propagate_volume_delete_to_assemble(*volume);
        }
    }
    void finish(const std::set<ObjectID> &changed)
    {
        Model &             model = m_plater.model();
        ObjectList &        list  = *wxGetApp().obj_list();
        std::vector<size_t> objects;
        for (size_t i = 0; i < model.objects.size(); ++i) {
            const ObjectID id = model.objects[i]->id();
            if (changed.count(id) != 0 && m_sinking.count(id) == 0)
                model.objects[i]->ensure_on_bed(); // parts that were pushed into the bed stay there
            if (m_smaller.count(id) != 0) {
                list.add_volumes_to_object_in_list(i); // removes the old rows first
                // The settings of a single part belong to its object now.
                if (const ModelConfigObject &config = model.objects[i]->config; config.has("extruder"))
                    list.GetModel()->SetExtruder(wxString::Format("%d", config.extruder()), list.GetModel()->GetItemById(int(i)));
            }
            if (changed.count(id) != 0 || m_smaller.count(id) != 0)
                objects.push_back(i);
        }
        m_plater.changed_objects(objects);
        for (size_t i : objects) {
            list.update_item_error_icon(int(i), -1);
            list.update_info_items(i);
        }
        if (!m_smaller.empty())
            list.update_selections();
    }

private:
    Plater &           m_plater;
    std::set<ObjectID> m_sinking, m_smaller; // the second: objects that lose a connector
};

void save(Plater &plater, const Recut::Recipe &recipe)
{
    if (!Recut::save_recipe(plater.model(), recipe).ok)
        notify(plater, _u8L("The cuts were applied, but could not be stored in the project. They cannot be reloaded again."), true);
}

// Puts the plan into the project as one undo step and brings the scene up to date.
bool apply(Plater &plater, Recut::Recipe &recipe, const Recut::RefreshPlan &plan, const Recut::Options &options)
{
    Model &              model = plater.model();
    SceneUpdate          scene(plater);
    Plater::TakeSnapshot snapshot(&plater, "Reload from disk");
    scene.drop_connectors(plan);
    const Recut::ApplyResult result = Recut::apply_refresh(model, recipe, plan, options);
    if (!result.ok) {
        BOOST_LOG_TRIVIAL(error) << "recut: refresh failed: " << (result.error ? Recut::to_string(*result.error) : "unknown");
        return false;
    }
    save(plater, recipe);
    std::set<ObjectID> changed;
    for (const auto &[object, volume] : result.changed)
        changed.insert(model.objects[object]->id());
    scene.finish(changed);
    return true;
}

} // namespace

void note_cut(const ModelObject &object, int instance, const Transform3d &cut_matrix, const Groove *groove, const Transform3d &groove_rotation, bool by_contour)
{
    s_note.emplace();
    s_note->object          = object.id();
    s_note->call.instance   = instance;
    s_note->call.C          = cut_matrix;
    s_note->call.by_contour = by_contour;
    s_note->call.connectors = Recut::connector_defs(object);
    if (groove) {
        s_note->groove          = *groove;
        s_note->call.rotation_m = groove_rotation;
        s_note->call.groove     = &s_note->groove;
    }
}

void explain_cut(ImGuiWrapper &imgui)
{
    if (ImGui::IsItemHovered())
        imgui.tooltip(shape_is_kept(), ImGui::GetFontSize() * 20.f);
}

void record_cut(Plater &plater, size_t object, const ModelObjectPtrs &pieces)
{
    try {
        Model &model = plater.model();
        if (!s_note || object >= model.objects.size() || model.objects[object]->id() != s_note->object)
            return;
        wxBusyCursor       wait;
        const ModelObject &before = *model.objects[object];
        Recut::Recipe      recipe;
        if (Recut::load_recipe(model, recipe) == Recut::LoadStatus::Unreadable) {
            BOOST_LOG_TRIVIAL(warning) << "recut: the project holds cuts of another version, this one is not recorded";
            return;
        }
        ensure_id(recipe.journal);
        const std::string                        project = project_file(plater);
        const std::map<std::string, std::string> known   = Recut::known_paths(path_memory(), project, recipe.journal);
        auto find_file = [&](const std::string &path) { return Recut::file_of_part(path, project, known); };

        const Recut::CutSources   sources = Recut::sources_at_cut(before, find_file, known, mesh_settings());
        const Recut::RecordResult result  = Recut::record_cut(recipe, before, s_note->call, pieces, sources.files, refresh_options());
        s_note.reset();
        for (Recut::Reason reason : result.reasons)
            BOOST_LOG_TRIVIAL(info) << "recut: recording the cut: " << Recut::to_string(reason);
        if (result.op < 0)
            return;
        for (const Recut::Input &input : recipe.journal.ops[result.op].inputs)
            if (input.solid >= 0)
                if (const auto it = sources.paths.find(recipe.journal.solids[input.solid].file); it != sources.paths.end())
                    Recut::remember_path(path_memory(), recipe.journal, { input.solid }, it->second);
        const bool saved = Recut::save_recipe(model, recipe).ok;
        BOOST_LOG_TRIVIAL(info) << "recut: cut " << result.op << " recorded, can be reloaded: " << result.can_refresh << ", saved: " << saved;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "recut: the cut was not recorded: " << e.what();
    }
}

bool can_reload(const Model &model, const Selection &selection)
{
    const Recut::Journal *journal = journal_of(model);
    if (!journal)
        return false;
    for (const ModelVolume *volume : selected_volumes(model, selection))
        if (Recut::may_be_piece(*journal, *volume))
            return true;
    return false;
}

// True when nothing is left to do for the normal reload. `pieces` gets those that it must not see.
static bool reload_pieces(Plater &plater, const Selection &selection, std::vector<const ModelVolume *> &pieces)
{
    Model &model = plater.model();
    if (!can_reload(model, selection))
        return false;
    try {
        Recut::Recipe recipe;
        if (const Recut::LoadStatus status = Recut::load_recipe(model, recipe); status == Recut::LoadStatus::NoRecipe || status == Recut::LoadStatus::Unreadable)
            return false;
        const Recut::PiecesFound found = Recut::find_pieces(recipe.journal, selected_volumes(model, selection));
        if (found.volumes.empty())
            return false;

        pieces = found.volumes;
        Recut::SourceFiles files;
        Recut::UsedFiles   paths;
        for (const auto &[name, solids] : found.solids) {
            if (name.empty())
                continue;
            const Recut::SourcePath found_file = find_source(plater, recipe.journal, name, solids);
            const std::string &     path       = found_file.path;
            if (path.empty())
                return true;
            wxBusyCursor                        wait;
            std::optional<indexed_triangle_set> mesh = Recut::read_source(path, mesh_settings());
            if (!mesh) {
                show_error(&plater, _L("Reload from:") + " " + from_u8(path) + "\n\n" + _L("The file cannot be read."));
                return true;
            }
            files[name] = std::move(*mesh);
            paths[name] = found_file;
        }
        if (files.empty()) {
            notify(plater, _u8L("The selected cut parts do not come from a file, so they cannot be reloaded."), true);
            return false;
        }

        // The user may have picked the files just now, and is asked only once. Not when the reload is given up: it may have
        // been the wrong file.
        auto remember = [&] {
            for (const auto &[name, solids] : found.solids)
                if (const auto it = paths.find(name); it != paths.end())
                    Recut::remember_path(path_memory(), recipe.journal, solids, it->second.path);
        };
        Recut::Options options = refresh_options();
        auto           plan_with = [&](const Recut::Options &with) { wxBusyCursor wait; return Recut::plan_refresh(model, recipe, files, with); };
        const wxString cannot    = _L("The cut parts cannot be reloaded:");
        Recut::RefreshPlan plan;
        // An answer leads to another plan, and that can bring up the next question.
        for (bool asked = false, ready = false; !ready;) {
            plan                           = plan_with(options);
            const Recut::Question question = Recut::question(plan, recipe, paths);
            switch (question.ask) {
            case Recut::Ask::Nothing: return false;
            case Recut::Ask::Unchanged: {
                if (recipe.journal.id.empty()) { // recorded by a very old build
                    ensure_id(recipe.journal);
                    save(plater, recipe);
                }
                remember();
                std::string text = _u8L("The cut parts are up to date, the file did not change.");
                for (const auto &[name, file] : paths)
                    text += "\n" + file.path;
                notify(plater, text);
                return false;
            }
            case Recut::Ask::Refuse: show_error(&plater, cannot + "\n\n" + from_u8(question.text)); return false;
            case Recut::Ask::Reading: {
                const auto reading = ask_reading(plater, Recut::reading_choice(plan, recipe));
                if (!reading)
                    return true;
                if (!Recut::use_reading(recipe, plan, *reading)) {
                    show_error(&plater, _L("The cut parts could not be reloaded. Nothing was changed."));
                    return true;
                }
                break;
            }
            case Recut::Ask::Override:
                if (!ask(plater, _L("The cut parts should not be reloaded:"), question.text, _L("Reload them anyway?")))
                    return true;
                options = Recut::overridden(options, plan);
                asked   = true;
                break;
            case Recut::Ask::Choose: {
                Recut::Options keep = options, follow = options;
                keep.moved_part            = Recut::MovedPart::KeepPlane;
                follow.moved_part          = Recut::MovedPart::FollowPart;
                const Recut::Choice choice = Recut::choice(plan_with(keep), plan_with(follow), recipe, paths);
                const auto          stay   = ask_moved(plater, choice);
                if (!stay)
                    return true;
                options = *stay ? keep : follow;
                // The text of the choice has said what else is in doubt.
                options = Recut::overridden(options, plan_with(options), Recut::Level::Ask);
                asked   = true;
                break;
            }
            case Recut::Ask::Confirm:
                if (!asked && !ask(plater, _L("Please check the cut parts after this reload:"), question.text, _L("Reload the cut parts?")))
                    return true;
                ready = true;
                break;
            case Recut::Ask::Apply: ready = true; break;
            }
        }

        const std::string done = Recut::report(plan, recipe);
        wxBusyCursor      wait;
        ensure_id(recipe.journal);
        if (!apply(plater, recipe, plan, options)) {
            show_error(&plater, _L("The cut parts could not be reloaded. Nothing was changed."));
            return true;
        }
        remember();
        notify(plater, done);
        return false;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "recut: reload failed: " << e.what();
        show_error(&plater, _L("The cut parts could not be reloaded.") + "\n\n" + from_u8(e.what()));
        return true;
    }
}

Reload::Reload(Plater &plater, const Selection &selection) : m_model(plater.model())
{
    std::vector<const ModelVolume *> pieces;
    m_done = reload_pieces(plater, selection, pieces);
    if (m_done || pieces.empty())
        return;
    // The normal reload picks volumes by their input file. A piece has none after the cut, but gets the name of the
    // project when that is loaded. The normal reload would put a whole file, or an old piece, in its place.
    for (const ModelObject *object : m_model.objects)
        if (std::any_of(object->volumes.begin(), object->volumes.end(), [&pieces](const ModelVolume *v) { return std::count(pieces.begin(), pieces.end(), v) != 0; }))
            for (ModelVolume *volume : object->volumes)
                if (!volume->source.input_file.empty() && (std::count(pieces.begin(), pieces.end(), volume) != 0 || Recut::source_name(volume->source.input_file).empty())) {
                    m_hidden.emplace_back(volume, volume->source.input_file);
                    volume->source.input_file.clear();
                }
}

Reload::~Reload()
{
    // The normal reload replaces only volumes that it can see, so these are the same ones. Links find a part by this name.
    for (const auto &[hidden, input_file] : m_hidden)
        for (const ModelObject *object : m_model.objects)
            for (ModelVolume *volume : object->volumes)
                if (volume == hidden && volume->source.input_file.empty())
                    volume->source.input_file = input_file;
}

// ---- Linked parts --------------------------------------------------------------------------

std::vector<LinkResult> update_links(Plater &plater, const std::vector<LinkUpdate> &updates, const UpdateAnswers &answers)
{
    std::vector<LinkResult> results;
    auto                    all_failed = [&](const std::string &message) {
        results.clear();
        for (const LinkUpdate &update : updates) {
            LinkResult r;
            r.link    = update.link;
            r.message = message;
            results.push_back(r);
        }
        return results;
    };
    try {
        std::optional<wxBusyCursor> wait(std::in_place);
        Model &                     model = plater.model();
        Recut::Recipe               recipe;
        if (Recut::load_recipe(model, recipe) == Recut::LoadStatus::Unreadable)
            return all_failed("The cuts in this project were recorded by another version of the app.");
        const std::string            before = Recut::read_link_file(model).value_or("");
        std::string                  links  = before;
        auto                         plan   = [&] {
            return Recut::plan_links(model, recipe, links, updates, answers, [](const std::string &path) { return Recut::read_source(path, mesh_settings()); }, model.get_auxiliary_file_temp_path(), refresh_options());
        };
        std::vector<Recut::LinkPlan> plans  = plan();
        // The user wants the update, but nobody can say yet how an old cut was made. The answer stays in the project.
        // Who gives none leaves that part as it is, and the others are updated.
        bool                  chosen = false;
        std::set<std::string> left;
        while (answers.unsure == WhenUnsure::Apply) {
            const auto open = std::find_if(plans.begin(), plans.end(), [&left](const Recut::LinkPlan &p) { return p.result.code == Recut::CutReadingUndecided && left.count(p.update.link) == 0; });
            if (open == plans.end())
                break;
            const Recut::ReadingChoice choice = Recut::reading_choice(open->refresh, recipe);
            wait.reset();
            const std::optional<size_t> reading = choice.readings.empty() ? std::nullopt : ask_reading(plater, choice);
            wait.emplace();
            if (reading && Recut::use_reading(recipe, open->refresh, *reading)) {
                chosen = true;
                plans  = plan();
            } else
                left.insert(open->update.link);
        }

        // Without a new mesh there is nothing to undo, at most a newer revision to note down.
        std::optional<Plater::TakeSnapshot> snapshot;
        std::optional<SceneUpdate>          scene;
        const bool                          cuts = std::any_of(plans.begin(), plans.end(), [](const Recut::LinkPlan &p) { return p.has_refresh; });
        std::vector<std::pair<std::string, std::string>> paths; // source and file, of updated cuts
        if (Recut::changes_model(plans)) {
            scene.emplace(plater);
            snapshot.emplace(&plater, "Update linked parts");
            for (const Recut::LinkPlan &plan : plans)
                if (plan.has_refresh) {
                    scene->drop_connectors(plan.refresh);
                    for (const auto &[source, mesh] : plan.files)
                        paths.emplace_back(source, plan.update.file);
                }
        }
        std::set<ObjectID> changed;
        results = Recut::apply_links(model, recipe, links, std::move(plans), changed, model.get_auxiliary_file_temp_path());
        if (cuts || chosen) {
            ensure_id(recipe.journal);
            save(plater, recipe);
            for (const auto &[source, path] : paths)
                for (int i = 0; i < int(recipe.journal.solids.size()); ++i)
                    if (recipe.journal.solids[i].file == source)
                        Recut::remember_path(path_memory(), recipe.journal, { i }, path);
        }
        if (links != before) {
            if (!Recut::write_link_file(model, links))
                notify(plater, _u8L("The links of the parts could not be stored in the project."), true);
            plater.set_plater_dirty(true);
        }
        if (scene)
            scene->finish(changed);
        for (const LinkResult &r : results)
            BOOST_LOG_TRIVIAL(info) << "onslicer: update of link " << r.link << ": status " << int(r.status) << ", " << r.parts << " parts, " << r.pieces << " pieces. " << r.message;
        return results;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: updating linked parts failed: " << e.what();
        return all_failed(std::string("The parts could not be updated: ") + e.what());
    }
}

std::vector<LinkedVolume> find_link(Plater &plater, const std::string &link)
{
    Model &               model   = plater.model();
    const Recut::Journal *journal = journal_of(model);
    return Recut::find_link(model, journal ? *journal : Recut::Journal(), Recut::read_link_file(model).value_or(""), link);
}

bool set_link(Plater &plater, const std::string &entry, const std::vector<size_t> &objects, std::string &error)
{
    try {
        Model &model = plater.model();
        if (!model.model_info)
            model.model_info = std::make_shared<ModelInfo>();
        // The name of the field is that of onslicer-cli.
        std::string id;
        if (const auto it = model.model_info->metadata_items.find("OnslicerProjectId"); it != model.model_info->metadata_items.end())
            id = it->second;
        if (id.empty()) {
            id = "p_";
            for (char c : boost::uuids::to_string(boost::uuids::random_generator()()))
                if (c != '-' && id.size() < 18)
                    id += c;
        }
        const std::string     before  = Recut::read_link_file(model).value_or("");
        std::string           links   = before;
        const Recut::Journal *journal = journal_of(model);
        if (!Recut::set_link(model, journal ? *journal : Recut::Journal(), links, entry, objects, id, error, model.get_auxiliary_file_temp_path()))
            return false;
        if (!Recut::write_link_file(model, links)) {
            error = "The links could not be stored in the project.";
            return false;
        }
        if (before.empty())
            model.model_info->metadata_items["OnslicerProjectId"] = id;
        plater.set_plater_dirty(true);
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}

// ---- Undo ----------------------------------------------------------------------------------

std::shared_ptr<const void> record_for_undo(Model &model)
{
    try {
        return Recut::project_state(model);
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: no copy of the record for undo: " << e.what();
        return {};
    }
}

void restore_record(Model &model, const std::shared_ptr<const void> &state)
{
    try {
        if (!Recut::restore_project_state(model, static_cast<const Recut::ProjectState *>(state.get())))
            BOOST_LOG_TRIVIAL(error) << "onslicer: undo could not put back all files";
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: undo could not put back the record: " << e.what();
    }
}

void before_save(Model &model)
{
    try {
        Recut::remove_unneeded_files(model);
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(warning) << "onslicer: files that are not needed stay in the project: " << e.what();
    }
}

}}} // namespace Slic3r::GUI::Onslicer
