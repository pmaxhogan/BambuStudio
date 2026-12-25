#include "RecutGui.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"

#include "../GUI.hpp"
#include "../GUI_App.hpp"
#include "../GUI_ObjectList.hpp"
#include "../I18N.hpp"
#include "../MsgDialog.hpp"
#include "../NotificationManager.hpp"
#include "../Plater.hpp"
#include "../Selection.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <wx/filedlg.h>
#include <wx/utils.h>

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

// By project and part: two projects can start from the same file and go separate ways.
std::string path_key(const Recut::Journal &journal, const Recut::Solid &solid)
{
    return journal.id.empty() || solid.versions.empty() ? std::string() : journal.id + "-" + solid.versions.front().id;
}
std::string remembered_path(const Recut::Journal &journal, const Recut::Solid &solid)
{
    const std::string key = path_key(journal, solid);
    return key.empty() ? key : wxGetApp().app_config->get(PathSection, key);
}
void remember_path(const Recut::Journal &journal, const Recut::Solid &solid, const std::string &path)
{
    if (const std::string key = path_key(journal, solid); !key.empty() && Recut::is_full_path_of_file(path))
        wxGetApp().app_config->set(PathSection, key, path);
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

bool ask(Plater &plater, const wxString &intro, const std::string &text, const wxString &question)
{
    MessageDialog dialog(&plater, intro + "\n\n" + from_u8(text) + "\n" + question, _L("Reload cut parts"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
    return dialog.ShowModal() == wxID_YES;
}

// Where the part is after the reload: true to stay where the cut was in CAD, false to follow the part, nothing when
// the user gives up.
std::optional<bool> ask_moved(Plater &plater, const Recut::Choice &choice)
{
    const wxString text = from_u8(choice.moved) + "\n" + _L("Should the cut stay where it was in CAD, or move along with the part?") + "\n\n" +
                          _L("Stay:") + "\n" + from_u8(choice.keep) + "\n" + _L("Move along:") + "\n" + from_u8(choice.follow);
    MessageDialog  dialog(&plater, text, _L("Reload cut parts"), wxYES_NO | wxCANCEL | wxICON_QUESTION);
    dialog.SetButtonLabel(wxID_YES, _L("Stay"));
    dialog.SetButtonLabel(wxID_NO, _L("Move along"));
    const int answer = dialog.ShowModal();
    return answer == wxID_YES ? std::optional<bool>(true) : answer == wxID_NO ? std::optional<bool>(false) : std::nullopt;
}

// The file behind some solids. Its path is empty when the user gives up.
Recut::SourcePath find_source(Plater &plater, const Recut::Journal &journal, const std::string &name, const std::vector<int> &solids)
{
    const std::string project = project_file(plater);
    std::string       remembered;
    for (int i : solids)
        if (const std::string path = remembered_path(journal, journal.solids[i]); Recut::is_full_path_of_file(path))
            remembered = path;
    if (Recut::SourcePath found = Recut::find_source_file(project, name, remembered, journal); !found.path.empty())
        return found;
    const std::string file = Recut::file_name_of(name);
    wxFileDialog dialog(&plater, _L("Please select a file") + " (" + from_u8(file) + "):", from_u8(wxGetApp().app_config->get_last_dir()), from_u8(file), file_wildcards(FT_MODEL), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return {};
    const std::string path = into_u8(dialog.GetPath());
    return { path, Recut::is_beside(project, path) };
}

// Puts the plan into the project as one undo step and brings the scene up to date.
bool apply(Plater &plater, Recut::Recipe &recipe, const Recut::RefreshPlan &plan, const Recut::Options &options)
{
    Model &               model = plater.model();
    std::set<ObjectID>    sinking; // parts that were pushed into the bed stay there, all others stand on it
    for (const ModelObject *object : model.objects)
        if (object->bounding_box().min.z() < SINKING_Z_THRESHOLD)
            sinking.insert(object->id());

    Plater::TakeSnapshot     snapshot(&plater, "Reload from disk");
    // As ObjectList::del_subobject_from_object() does it: the assembly view has copies of the parts.
    std::set<ObjectID> smaller; // objects that lose a connector
    for (const Recut::DroppedConnector &d : plan.dropped) {
        smaller.insert(d.object_id);
        for (const ModelObject *object : model.objects)
            if (object->id() == d.object_id)
                for (const ModelVolume *volume : object->volumes)
                    if (volume->id() == d.volume_id)
                        plater.propagate_volume_delete_to_assemble(*volume);
    }
    const Recut::ApplyResult result = Recut::apply_refresh(model, recipe, plan, options);
    if (!result.ok) {
        BOOST_LOG_TRIVIAL(error) << "recut: refresh failed: " << (result.error ? Recut::to_string(*result.error) : "unknown");
        return false;
    }
    if (!Recut::save_recipe(model, recipe).ok)
        notify(plater, _u8L("The cuts were applied, but could not be stored in the project. They cannot be reloaded again."), true);

    std::set<size_t> objects;
    for (const auto &[object, volume] : result.changed)
        objects.insert(object);
    for (size_t i : objects)
        if (sinking.count(model.objects[i]->id()) == 0)
            model.objects[i]->ensure_on_bed();
    ObjectList &list = *wxGetApp().obj_list();
    for (size_t i = 0; i < model.objects.size(); ++i)
        if (smaller.count(model.objects[i]->id()) != 0) {
            objects.insert(i);
            list.add_volumes_to_object_in_list(i); // removes the old rows first
            // The settings of a single part belong to its object now.
            if (const ModelConfigObject &config = model.objects[i]->config; config.has("extruder"))
                list.GetModel()->SetExtruder(wxString::Format("%d", config.extruder()), list.GetModel()->GetItemById(int(i)));
        }
    plater.changed_objects({ objects.begin(), objects.end() });
    for (size_t i : objects) {
        list.update_item_error_icon(int(i), -1);
        list.update_info_items(i);
    }
    if (!smaller.empty())
        list.update_selections();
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
        const std::string                  project = project_file(plater);
        std::map<std::string, std::string> known;
        for (const Recut::Solid &solid : recipe.journal.solids)
            if (const Recut::SourcePath found = Recut::find_source_file(project, solid.file, remembered_path(recipe.journal, solid), recipe.journal); !found.path.empty())
                known[solid.file] = found.path;
        // Here the full path comes first: the part was read from there, and its mesh is compared with the file.
        auto find_file = [&](const std::string &path) { return Recut::is_full_path_of_file(path) ? path : Recut::find_source_file(project, Recut::source_name(path)).path; };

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
                    remember_path(recipe.journal, recipe.journal.solids[input.solid], it->second);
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

bool reload(Plater &plater, const Selection &selection)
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

        // The normal reload picks volumes by their input file. A piece has none after the cut, but gets the name of
        // the project when that is loaded. The normal reload would put a whole file, or an old piece, in its place.
        for (const ModelVolume *piece : found.volumes)
            for (ModelVolume *volume : piece->get_object()->volumes)
                if (volume == piece || Recut::source_name(volume->source.input_file).empty())
                    volume->source.input_file.clear();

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
                std::string text = _u8L("The cut parts are up to date, the file did not change.");
                for (const auto &[name, file] : paths)
                    text += "\n" + file.path;
                notify(plater, text);
                return false;
            }
            case Recut::Ask::Refuse: show_error(&plater, cannot + "\n\n" + from_u8(question.text)); return false;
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
        for (const auto &[name, solids] : found.solids)
            if (const auto it = paths.find(name); it != paths.end())
                for (int i : solids)
                    remember_path(recipe.journal, recipe.journal.solids[i], it->second.path);
        notify(plater, done);
        return false;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "recut: reload failed: " << e.what();
        show_error(&plater, _L("The cut parts could not be reloaded.") + "\n\n" + from_u8(e.what()));
        return true;
    }
}

std::shared_ptr<const std::string> record_for_undo(const Model &model)
{
    static std::shared_ptr<const std::string> last; // most snapshots have the same one
    if (!model.model_info)
        return {};
    const auto it = model.model_info->metadata_items.find(Recut::MetadataKey);
    if (it == model.model_info->metadata_items.end())
        return {};
    if (!last || *last != it->second)
        last = std::make_shared<const std::string>(it->second);
    return last;
}

void restore_record(Model &model, const std::shared_ptr<const std::string> &record)
{
    if (!model.model_info) {
        if (!record)
            return;
        model.model_info = std::make_shared<ModelInfo>();
    }
    if (record)
        model.model_info->metadata_items[Recut::MetadataKey] = *record;
    else
        model.model_info->metadata_items.erase(Recut::MetadataKey);
}

}}} // namespace Slic3r::GUI::Onslicer
