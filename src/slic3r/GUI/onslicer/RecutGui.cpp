#include "RecutGui.hpp"
#include "LinkedParts.hpp"
#include "PickerIsOpen.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"

#include "../GLCanvas3D.hpp"
#include "../GUI.hpp"
#include "../GUI_App.hpp"
#include "../GUI_ObjectList.hpp"
#include "../I18N.hpp"
#include "../ImGuiWrapper.hpp"
#include "../MsgDialog.hpp"
#include "../NotificationManager.hpp"
#include "../Plater.hpp"
#include "../Selection.hpp"
#include "../format.hpp"

#include "onslicer/process/Guard.hpp"
#include "onslicer/shell/Trouble.hpp"

#include <boost/algorithm/string/join.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <wx/choicdlg.h>
#include <wx/filedlg.h>
#include <wx/utils.h>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace Slic3r { namespace GUI { namespace Onslicer {

static void look_at_plates(Plater &plater);

namespace {

using Slic3r::Onslicer::guarded;
using Slic3r::Onslicer::window_loop;

// Takes something back at its end, also after an exception, unless keep() was called.
class TakeBack
{
public:
    TakeBack(const char *what, std::function<void()> take_back) : m_what(what), m_take_back(std::move(take_back)) {}
    ~TakeBack()
    {
        if (!m_keep)
            guarded(m_what, m_take_back);
    }
    TakeBack(const TakeBack &) = delete;
    void keep() { m_keep = true; }

private:
    const char *          m_what;
    std::function<void()> m_take_back;
    bool                  m_keep { false };
};

// Every choice about limits, moved parts, connectors and what needs a confirmation is made here.
Recut::Options refresh_options() { return {}; }

struct Note
{
    ObjectID       object;
    Recut::CutCall call;
    Groove         groove;
};
std::optional<Note> s_note;
ObjectID            s_not_noted; // the object of a note that failed
ObjectID            s_told;      // the object with the last split part whose record failed: the user knows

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

// Changes nothing: the folder of the project is only asked for.
const Recut::Journal *journal_of(const Model &model) { return Recut::journal_of(const_cast<Model &>(model)); }

void notify(Plater &plater, const std::string &text, bool warning = false)
{
    plater.get_notification_manager()->push_notification(NotificationType::CustomNotification,
        warning ? NotificationManager::NotificationLevel::WarningNotificationLevel : NotificationManager::NotificationLevel::RegularNotificationLevel, text);
}

// Who shares one half of a part should know what else is in the file.
wxString shape_is_kept() { return _L("The project file keeps the original shape of the whole part, so that it can be cut or split again."); }

// wxNO_DEFAULT alone takes the focus from "Yes" and gives it to no button. Return takes the one that has it.
// Nothing when the dialog was closed without an answer.
std::optional<bool> yes_or_no(MessageDialog &dialog)
{
    dialog.SetButtonLabel(wxID_NO, _L("No"), true);
    const int button = window_loop([&] { return dialog.ShowModal(); });
    return button == wxID_YES || button == wxID_NO ? std::optional<bool>(button == wxID_YES) : std::nullopt;
}
bool is_yes(MessageDialog &dialog) { return yes_or_no(dialog).value_or(false); }

std::optional<bool> answer_of(Plater &plater, const wxString &intro, const std::string &text, const wxString &question)
{
    MessageDialog dialog(&plater, intro + "\n\n" + from_u8(text) + "\n" + shape_is_kept() + "\n\n" + question, _L("Reload parts"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
    return yes_or_no(dialog);
}
bool ask(Plater &plater, const wxString &intro, const std::string &text, const wxString &question) { return answer_of(plater, intro, text, question).value_or(false); }

// Where the part is after the reload: true to stay where the cut was in CAD, false to follow the part, nothing when
// the user gives up.
std::optional<bool> ask_moved(Plater &plater, const Recut::Choice &choice)
{
    const wxString text = from_u8(choice.moved) + "\n" + _L("Should the cut stay where it was in CAD, or move along with the part?") + "\n\n" +
                          _L("Stay:") + "\n" + from_u8(choice.keep) + "\n" + _L("Move along:") + "\n" + from_u8(choice.follow) + "\n" + shape_is_kept();
    MessageDialog  dialog(&plater, text, _L("Reload parts"), wxYES_NO | wxCANCEL | wxICON_QUESTION);
    dialog.SetButtonLabel(wxID_YES, _L("Stay"));
    dialog.SetButtonLabel(wxID_NO, _L("Move along"));
    const int answer = window_loop([&] { return dialog.ShowModal(); });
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
    wxSingleChoiceDialog dialog(&plater, from_u8(choice.about) + "\n\n" + _L("Where was the part cut? This is asked only once, the project keeps the answer."), _L("Reload parts"), names);
    dialog.SetSelection(0);
    return window_loop([&] { return dialog.ShowModal(); }) == wxID_OK && dialog.GetSelection() >= 0 ? std::optional<size_t>(choice.readings[dialog.GetSelection()].first) : std::nullopt;
}

// The name that the list of objects shows for a part.
std::string shown_name(const ModelVolume &part) { return part.get_object()->volumes.size() == 1 ? part.get_object()->name : part.name; }

// For a question about many of them.
wxString first_names(const std::set<std::string> &names)
{
    constexpr size_t               Most = 10;
    const std::vector<std::string> first(names.begin(), std::next(names.begin(), std::min(Most, names.size())));
    const wxString                 text = from_u8(boost::algorithm::join(first, ", "));
    return names.size() > Most ? format_wxstr(_L("%1% and %2% more"), text, names.size() - Most) : text;
}

// A file beside the project can be the mesh of a linked part, while the parts that shall get its shape are others whose file
// had the same name. Then the user is asked, and once for all of them when the links cannot be read. Returns the parts that
// shall not get the shape of their file.
std::vector<const ModelVolume *> not_from_file(Plater &plater, const Recut::Journal &journal, const std::vector<Recut::FileOfParts> &files)
{
    const auto may_take = [&plater](const wxString &text, const wxString &question) {
        MessageDialog dialog(&plater, text + "\n\n" + question, _L("Reload parts"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
        return is_yes(dialog);
    };
    const auto shown = [](const std::vector<const ModelVolume *> &parts) {
        std::set<std::string> names;
        for (const ModelVolume *part : parts)
            names.insert(shown_name(*part));
        return first_names(names);
    };
    const std::vector<Recut::WhoseFile> whose = Recut::whose_files(plater.model(), journal, project_file(plater), files);
    std::vector<const ModelVolume *>    out, open;
    std::set<std::string>               open_files;
    for (size_t i = 0; i < files.size(); ++i) {
        const std::vector<const ModelVolume *> &parts = files[i].parts;
        const std::string                       file  = boost::filesystem::path(files[i].path).filename().string();
        if (!whose[i].known) {
            open.insert(open.end(), parts.begin(), parts.end());
            open_files.insert(file);
        } else if (whose[i].linked) {
            const wxString names = shown(parts);
            if (!may_take(format_wxstr(_L("The file %1% beside the project is the shape of the linked part \"%2%\". It has the same name as the file of \"%3%\", which is not linked to it."), file, *whose[i].linked, names),
                          format_wxstr(_L("Give \"%1%\" the shape of this file?"), names)))
                out.insert(out.end(), parts.begin(), parts.end());
        }
    }
    if (open.empty())
        return out;
    const wxString names = shown(open);
    const bool     yes   = open_files.size() == 1 ?
                               may_take(format_wxstr(_L("The link data of this project cannot be read. The file %1% beside the project may be the shape of a linked part, and not of \"%2%\"."), *open_files.begin(), names),
                                        format_wxstr(_L("Give \"%1%\" the shape of this file?"), names)) :
                               may_take(format_wxstr(_L("The link data of this project cannot be read. The files beside the project may be the shapes of linked parts, and not of these parts: %1%."), names),
                                        _L("Give these parts the shapes of these files?"));
    if (!yes)
        out.insert(out.end(), open.begin(), open.end());
    return out;
}

// The file behind some solids. Its path is empty when the user gives up.
Recut::SourcePath find_source(Plater &plater, const Recut::Journal &journal, const std::string &name, const std::vector<int> &solids, const std::vector<const ModelVolume *> &parts)
{
    const std::string project = project_file(plater);
    if (Recut::SourcePath found = Recut::find_source_file(path_memory(), project, journal, name, solids); !found.path.empty() && not_from_file(plater, journal, { { found.path, parts } }).empty())
        return found;
    const std::string file = Recut::file_name_of(journal, name);
    const PickerIsOpen guard; // no link update or other project meanwhile
    wxFileDialog dialog(&plater, _L("Please select a file") + " (" + from_u8(file) + "):", from_u8(wxGetApp().app_config->get_last_dir()), from_u8(file), file_wildcards(FT_MODEL), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (window_loop([&] { return dialog.ShowModal(); }) != wxID_OK)
        return {};
    const std::string path = into_u8(dialog.GetPath());
    return { path, Recut::is_beside(project, path), Recut::is_accepted(path_memory(), journal, solids, path) };
}

// The paint tools keep triangle numbers of the old mesh, and Brim Ears has undo steps of its own.
void close_tools(Plater &plater)
{
    for (GLCanvas3D *canvas : { plater.canvas3D(), plater.get_view3D_canvas3D() })
        if (canvas)
            canvas->get_gizmos_manager().reset_all_states();
}

// Around a change of meshes: what the assembly view, the bed and the object list need to know. Without finish() the change
// stopped half way: then the parts that have changed by the end of this are shown as they are.
class SceneUpdate
{
public:
    explicit SceneUpdate(Plater &plater) : m_plater(plater)
    {
        for (const ModelObject *object : plater.model().objects) {
            m_parts[object->id()]  = object->volumes.size();
            m_meshes[object->id()] = meshes_of(*object);
            if (object->bounding_box().min.z() < SINKING_Z_THRESHOLD)
                m_sinking.insert(object->id());
        }
    }
    ~SceneUpdate()
    {
        if (m_finished)
            return;
        bool changed = true; // also when nobody can say
        guarded("the view after a stop", [&] {
            std::set<ObjectID> objects;
            for (const ModelObject *object : m_plater.model().objects)
                if (const auto was = m_meshes.find(object->id()); was == m_meshes.end() || was->second != meshes_of(*object))
                    objects.insert(object->id());
            changed = !objects.empty();
            if (changed)
                finish(objects);
        });
        if (changed)
            look_at_plates(m_plater);
    }
    SceneUpdate(const SceneUpdate &) = delete;
    // Before the change. As ObjectList::del_subobject_from_object() does it: the assembly view has copies of the parts.
    void drop_connectors(const Recut::RefreshPlan &plan)
    {
        for (const Recut::DroppedConnector &d : plan.dropped)
            for (const ModelObject *object : m_plater.model().objects)
                if (object->id() == d.object_id)
                    for (const ModelVolume *volume : object->volumes)
                        if (volume->id() == d.volume_id)
                            m_plater.propagate_volume_delete_to_assemble(*volume);
    }
    void finish(const std::set<ObjectID> &changed)
    {
        Model &             model = m_plater.model();
        ObjectList &        list  = *wxGetApp().obj_list();
        std::vector<size_t> objects;
        bool                new_rows = false;
        for (size_t i = 0; i < model.objects.size(); ++i) {
            const ObjectID id   = model.objects[i]->id();
            const auto     was  = m_parts.find(id);
            const bool     rows = was != m_parts.end() && was->second != model.objects[i]->volumes.size(); // lost a connector, or got a new body
            new_rows |= rows;
            if (changed.count(id) != 0 && m_sinking.count(id) == 0)
                model.objects[i]->ensure_on_bed(); // parts that were pushed into the bed stay there
            if (rows) {
                list.add_volumes_to_object_in_list(i); // removes the old rows first
                // The settings of a single part belong to its object now.
                if (const ModelConfigObject &config = model.objects[i]->config; config.has("extruder"))
                    list.GetModel()->SetExtruder(wxString::Format("%d", config.extruder()), list.GetModel()->GetItemById(int(i)));
            }
            if (changed.count(id) != 0 || rows)
                objects.push_back(i);
        }
        m_plater.changed_objects(objects);
        for (size_t i : objects) {
            // As ObjectList::split() does it. Only the current plate notices by itself that its G-code is old.
            list.notify_instance_updated(int(i));
            // Restore after a crash takes the meshes from there.
            Slic3r::save_object_mesh(*model.objects[i]);
            list.update_item_error_icon(int(i), -1);
            list.update_info_items(i);
        }
        if (new_rows)
            list.update_selections();
        m_finished = true;
    }

private:
    using Meshes = std::vector<std::shared_ptr<const TriangleMesh>>; // they keep the old ones, so no new one has the same address
    static Meshes meshes_of(const ModelObject &object)
    {
        Meshes out;
        for (const ModelVolume *volume : object.volumes)
            out.push_back(volume->get_mesh_shared_ptr());
        return out;
    }

    Plater &           m_plater;
    std::set<ObjectID> m_sinking;
    std::map<ObjectID, size_t> m_parts; // number of volumes before the change
    std::map<ObjectID, Meshes> m_meshes;
    bool               m_finished { false };
};

std::string not_stored() { return _u8L("The record of cuts and splits could not be stored in the project."); }
std::string record_is_full() { return Recut::describe(Recut::Finding { Recut::Reason::RecordFull }, {}); }

// `failed`: the notice when it could not be stored.
void save(Plater &plater, const Recut::Recipe &recipe, const std::string &failed)
{
    if (!Recut::save_recipe(plater.model(), recipe).ok)
        notify(plater, failed, true);
}

// All changes of one reload are one undo step. It ends with `step`.
void begin(Plater &plater, std::shared_ptr<void> &step)
{
    if (!step)
        step = std::make_shared<Plater::TakeSnapshot>(&plater, "Reload from disk");
}

// Puts the plan and its record into the project and brings the scene up to date. Returns why it was not done, or nothing.
std::optional<Recut::Reason> apply(Plater &plater, Recut::Recipe &recipe, const Recut::RefreshPlan &plan, const Recut::Options &options, std::shared_ptr<void> &step)
{
    Model &     model = plater.model();
    SceneUpdate scene(plater);
    Recut::SaveResult        saved;
    const Recut::ApplyResult result = Recut::apply_refresh(model, recipe, plan, options, [&](const Recut::Recipe &next) {
        // The undo step keeps the record as it was.
        saved = Recut::save_recipe(model, next, [&] {
            begin(plater, step);
            scene.drop_connectors(plan);
        });
        return saved.ok;
    });
    if (!result.ok) {
        const Recut::Reason why = saved.full ? Recut::Reason::RecordFull : result.error.value_or(Recut::Reason::PlanOutdated);
        BOOST_LOG_TRIVIAL(error) << "recut: refresh failed: " << Recut::to_string(why);
        return why;
    }
    std::set<ObjectID> changed;
    for (const auto &[object, volume] : result.changed)
        changed.insert(model.objects[object]->id());
    for (size_t object : result.extended)
        changed.insert(model.objects[object]->id());
    scene.finish(changed);
    return {};
}

} // namespace

// Right after a cut or split. Without this the user would find out when the part has changed, weeks later.
static void tell_not_recorded(Plater &plater, const std::string &text) { notify(plater, text, true); }

static void tell_failed(Plater &plater) { tell_not_recorded(plater, _u8L("The cut or split is done, but recording it failed. Undo the cut or split, then try again.")); }

// The cut or split itself is done. When `record` fails the user is told.
template<class Record> static void recording(Plater &plater, const char *what, Record record)
{
    guarded(what, record, [&](const std::string &) { tell_failed(plater); });
}

void note_cut(const ModelObject &object, int instance, const Transform3d &cut_matrix, const Groove *groove, const Transform3d &groove_rotation, bool by_contour)
{
    s_note.reset();
    // The cut can still be canceled, so record_cut() tells it.
    const bool noted = guarded("the note about a cut", [&] {
        std::vector<Recut::ConnectorDef> connectors = Recut::connector_defs(object); // all that can fail
        s_note.emplace();
        s_note->object          = object.id();
        s_note->call.instance   = instance;
        s_note->call.C          = cut_matrix;
        s_note->call.by_contour = by_contour;
        s_note->call.connectors = std::move(connectors);
        if (groove) {
            s_note->groove          = *groove;
            s_note->call.rotation_m = groove_rotation;
            s_note->call.groove     = &s_note->groove;
        }
    });
    s_not_noted = noted ? ObjectID() : object.id();
}

void explain_cut(ImGuiWrapper &imgui)
{
    guarded("the tooltip of the cut", [&] {
        if (ImGui::IsItemHovered())
            imgui.tooltip(shape_is_kept(), ImGui::GetFontSize() * 20.f);
    });
}

static void store_links(Plater &plater, const std::string &links)
{
    if (!Recut::write_link_file(plater.model(), links))
        notify(plater, _u8L("The links of the parts could not be stored in the project."), true);
    plater.set_plater_dirty(true);
}

static void tell_ids_lost(Plater &plater)
{
    Recut::Finding f;
    f.reason = Recut::Reason::PartIdsLost;
    notify(plater, Recut::describe(f, {}), true);
}

struct Made
{
    std::vector<const ModelVolume *> from;
    std::vector<ModelVolume *>       pieces;
};

// Finds the files behind `before` and stores what `record` adds to the recipe for each of `made`. That is nothing when it
// needs no record. Returns whether all is recorded.
template<class Record> static bool record_step(Plater &plater, const char *what, ModelObject &before, const std::vector<Made> &made, Record record)
{
    wxBusyCursor  wait;
    Model &       model = plater.model();
    // So that "Reload from disk" asks for the file, or says it again, however this ends without a record.
    TakeBack      names("the names of pieces without a record", [&] {
        for (const Made &m : made)
            Recut::keep_origin(m.from, m.pieces);
    });
    Recut::Recipe recipe;
    if (Recut::load_recipe(model, recipe) == Recut::LoadStatus::Unreadable) {
        BOOST_LOG_TRIVIAL(warning) << "recut: the record of the project cannot be read, this " << what << " is not recorded";
        tell_not_recorded(plater, Recut::cannot_reload(Recut::has_newer_record(model) ?
                                                           _u8L("the cuts and splits in this project were recorded by a newer version of the app. Update the app before you cut or split parts here.") :
                                                           _u8L("the record of cuts and splits in this project cannot be read.")));
        return false;
    }
    ensure_id(recipe.journal);
    std::vector<ModelVolume *> pieces;
    for (const Made &m : made)
        pieces.insert(pieces.end(), m.pieces.begin(), m.pieces.end());
    if (Recut::follow_ids(model, before, pieces, recipe.journal))
        tell_ids_lost(plater);
    const std::string                        project = project_file(plater);
    const std::map<std::string, std::string> known   = Recut::known_paths(path_memory(), project, recipe.journal);
    auto find_file = [&](const std::string &path) { return Recut::file_of_part(path, project, known); };

    Recut::CutSources sources = Recut::sources_at_cut(before, find_file, known, mesh_settings(), &recipe.journal, Recut::named_paths(path_memory(), recipe.journal));
    const size_t      first   = recipe.journal.ops.size();
    std::string       why; // the first one is told
    bool              all   = true;
    for (const Made &m : made) {
        const std::optional<Recut::RecordResult> result = record(recipe, sources, m);
        if (!result)
            continue;
        for (Recut::Reason reason : result->reasons)
            BOOST_LOG_TRIVIAL(info) << "recut: recording the " << what << ": " << Recut::to_string(reason);
        const std::string text = Recut::not_recorded(m.from, { *result });
        if (text.empty())
            continue;
        all = false;
        // "Split to Objects" splits a part first. When that was not recorded, the user has just read why.
        if (why.empty() && !(before.id() == s_told && std::all_of(m.from.begin(), m.from.end(), [](const ModelVolume *v) { return Recut::lacks_file(*v); })))
            why = text;
    }
    if (!why.empty())
        tell_not_recorded(plater, why);
    if (recipe.journal.ops.size() == first) {
        if (all)
            names.keep();
        return all;
    }
    for (size_t op = first; op < recipe.journal.ops.size(); ++op)
        for (const Recut::Input &input : recipe.journal.ops[op].inputs)
            if (input.solid >= 0) {
                if (const auto it = sources.paths.find(recipe.journal.solids[input.solid].file); it != sources.paths.end())
                    Recut::remember_path(path_memory(), recipe.journal, { input.solid }, it->second);
                if (const auto named = sources.named.find(recipe.journal.solids[input.solid].file); named != sources.named.end())
                    Recut::remember_named(path_memory(), recipe.journal, { input.solid }, named->second);
            }
    const bool saved = Recut::save_recipe(model, recipe).ok;
    BOOST_LOG_TRIVIAL(info) << "recut: " << what << " recorded as " << first << ", saved: " << saved;
    if (saved && all)
        names.keep();
    if (!saved)
        tell_not_recorded(plater, _u8L("The cut or split is done, but its record could not be stored in the project. Undo the cut or split, then try again."));
    return saved && all;
}

void record_cut(Plater &plater, size_t object, const ModelObjectPtrs &pieces)
{
    recording(plater, "the record of a cut", [&] {
        Model &model = plater.model();
        if (object >= model.objects.size())
            return;
        const ObjectID id = model.objects[object]->id();
        ModelObject &before = *model.objects[object];
        std::vector<ModelVolume *> volumes;
        for (ModelObject *piece : pieces)
            volumes.insert(volumes.end(), piece->volumes.begin(), piece->volumes.end());
        if (s_not_noted.valid() && s_not_noted == id) {
            s_not_noted = ObjectID();
            Recut::keep_origin(before, volumes);
            return tell_failed(plater);
        }
        if (!s_note || id != s_note->object)
            return;
        const std::vector<Made> made { { { before.volumes.begin(), before.volumes.end() }, volumes } };
        record_step(plater, "cut", before, made, [&](Recut::Recipe &recipe, const Recut::CutSources &files, const Made &) {
            return std::make_optional(Recut::record_cut(recipe, before, s_note->call, pieces, files, refresh_options()));
        });
        s_note.reset();
    });
}

SplitRecorder::SplitRecorder(Plater &plater, const ModelVolume &volume) : m_plater(plater), m_object(volume.get_object()), m_count(m_object->volumes.size())
{
    guarded("the copy of a part before its split", [&] {
        m_index     = size_t(std::find(m_object->volumes.begin(), m_object->volumes.end(), &volume) - m_object->volumes.begin());
        auto before = std::make_unique<Model>();
        before->add_object(*m_object);
        m_before = std::move(before);
    });
}

SplitRecorder::~SplitRecorder()
{
    s_told        = ObjectID();
    bool recorded = true;
    recording(m_plater, "the record of a split", [&] {
        if (m_index >= m_count || m_object->volumes.size() <= m_count)
            return; // it was not split
        recorded = false;
        if (!m_before)
            return tell_failed(m_plater); // there is no copy
        ModelObject &before = *m_before->objects.front();
        const auto                       first = m_object->volumes.begin() + long(m_index);
        const std::vector<ModelVolume *> pieces(first, first + long(m_object->volumes.size() - m_count + 1));
        recorded = record_step(m_plater, "split", before, { { { before.volumes[m_index] }, pieces } }, [&](Recut::Recipe &recipe, const Recut::CutSources &files, const Made &m) {
            return std::make_optional(Recut::record_split(recipe, *m.from.front(), m.pieces, files, refresh_options()));
        });
    });
    if (!recorded)
        s_told = m_object->id();
}

void record_split_objects(Plater &plater, const ModelObject &before, const ModelObjectPtrs &pieces)
{
    recording(plater, "the record of a split to objects", [&] {
        std::vector<const ModelVolume *> parts;
        for (const ModelVolume *volume : before.volumes)
            if (volume->is_model_part() && volume->mesh().facets_count() >= 3)
                parts.push_back(volume);
        std::vector<ModelVolume *> volumes;
        for (const ModelObject *object : pieces)
            volumes.push_back(object->volumes.empty() ? nullptr : object->volumes.front());
        if (parts.empty() || (parts.size() != 1 && parts.size() != volumes.size()) || std::count(volumes.begin(), volumes.end(), nullptr) != 0)
            return;
        std::vector<Made> made;
        if (parts.size() == 1)
            made.push_back({ parts, volumes });
        else
            for (size_t i = 0; i < parts.size(); ++i)
                made.push_back({ { parts[i] }, { volumes[i] } });
        // `before` is still in the project, which is about to delete it.
        record_step(plater, "split", const_cast<ModelObject &>(before), made, [&](Recut::Recipe &recipe, const Recut::CutSources &files, const Made &m) -> std::optional<Recut::RecordResult> {
            // A recorded piece keeps its guid, so there is nothing to add for it.
            if (std::all_of(m.pieces.begin(), m.pieces.end(), [&](const ModelVolume *v) { return Recut::is_recorded(recipe.journal, *v); }))
                return {};
            return Recut::record_split(recipe, *m.from.front(), m.pieces, files, refresh_options());
        });
    });
}

static bool has_own(const Model &model, const Selection &selection)
{
    const Recut::Journal *journal = journal_of(model);
    for (const ModelVolume *volume : selected_volumes(model, selection))
        if ((journal && Recut::may_be_piece(*journal, *volume) && Recut::is_recorded(*journal, *volume)) || Recut::lacks_file(*volume))
            return true;
    return false;
}

bool can_reload(const Model &model, const Selection &selection)
{
    bool out = false;
    guarded("the look for cut parts in the selection", [&] { out = has_own(model, selection); });
    return out;
}

struct Origin
{
    Recut::OldPieces old;
    std::string      path;
};

// Parts without a record, whose file the project does not know. The user picks the file, and how they were made goes into
// `recipe`, so that the next reload is a normal one. Nothing when the user gave up, or when nothing was found.
static std::optional<Origin> find_origin(Plater &plater, Recut::Recipe &recipe, const std::vector<const ModelVolume *> &selected)
{
    const std::string project = project_file(plater);
    const wxString    folder  = project.empty() ? from_u8(wxGetApp().app_config->get_last_dir()) : from_path(boost::filesystem::path(into_path(from_u8(project))).parent_path());
    const PickerIsOpen guard; // no link update or other project meanwhile
    wxFileDialog      dialog(&plater, _L("Please select the file that this part was made from:"), folder, "", file_wildcards(FT_MODEL), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (window_loop([&] { return dialog.ShowModal(); }) != wxID_OK)
        return {};
    const std::string           path = into_u8(dialog.GetPath());
    std::optional<wxBusyCursor> wait(std::in_place);
    const auto                  mesh = Recut::read_source(path, mesh_settings());
    if (!mesh) {
        wait.reset();
        show_error(&plater, _L("Reload from:") + " " + from_u8(path) + "\n\n" + _L("The file cannot be read."));
        return {};
    }
    const Recut::OldPieces old  = Recut::adopt_old_pieces(plater.model(), recipe, selected, path, *mesh, Recut::known_paths(path_memory(), project, recipe.journal), refresh_options(),
                                                               Recut::read_link_file(plater.model()).value_or(""));
    TakeBack               ids("taking back the ids of old parts", [&old] { Recut::take_back(old); });
    if (old.found.empty()) {
        wait.reset();
        show_error(&plater, from_u8(Recut::describe(old)));
        return {};
    }
    if (!old.doubt.empty()) {
        wait.reset();
        MessageDialog doubt(&plater, from_u8(old.doubt) + "\n\n" + from_u8(old.question), _L("Reload parts"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
        if (!is_yes(doubt))
            return {};
        wait.emplace();
    }
    // One question for each part that fits in several ways.
    for (;;) {
        const Recut::RefreshPlan   open   = Recut::open_readings(plater.model(), recipe, refresh_options());
        const Recut::ReadingChoice choice = Recut::reading_choice(open, recipe);
        if (choice.readings.empty())
            break;
        wait.reset();
        const std::optional<size_t> reading = ask_reading(plater, choice);
        if (!reading || !Recut::use_reading(recipe, open, *reading))
            return {};
        wait.emplace();
    }
    Origin out { old, path };
    ids.keep(); // from here on it is up to the caller
    return out;
}

// Tells the user when the record could not be stored. The ids of the parts stay then: one that no record knows does no harm.
static void store_origin(Plater &plater, Recut::Recipe &recipe, const Origin &origin, std::shared_ptr<void> &step)
{
    const auto &[old, path] = origin;
    ensure_id(recipe.journal);
    if (!Recut::save_recipe(plater.model(), recipe, [&] { begin(plater, step); }).ok) {
        tell_not_recorded(plater, _u8L("How these parts were made could not be stored in the project. Choose \"Reload from disk\" again."));
        return;
    }
    std::vector<int> solids;
    for (int i = 0; i < int(recipe.journal.solids.size()); ++i)
        if (recipe.journal.solids[i].file == old.source)
            solids.push_back(i);
    Recut::remember_path(path_memory(), recipe.journal, solids, path);
    plater.set_plater_dirty(true);
    notify(plater, Recut::describe(old));
}

static bool reload_recorded(Plater &plater, Recut::Recipe &recipe, const Recut::PiecesFound &found, const std::vector<const ModelVolume *> &selected, std::shared_ptr<void> &step);

// `step`: from begin(), so there is something to undo.
static void tell_stopped(Plater &plater, const std::shared_ptr<void> &step, const std::string &why)
{
    const wxString text = step ? _L("The reload stopped before it was finished. Some parts may have changed already. Use Undo, then check these parts.") : _L("The parts could not be reloaded.");
    // guarded() has no reason for what is not a std::exception.
    show_error(&plater, why == "unknown error" ? text : text + "\n\n" + from_u8(why));
}

// True when nothing is left to do for the normal reload. `pieces` gets those that it must not see.
static bool reload_pieces(Plater &plater, const Selection &selection, std::vector<const ModelVolume *> &pieces, std::shared_ptr<void> &step)
{
    Model &model = plater.model();
    if (!has_own(model, selection))
        return false;
    std::optional<Origin> origin;
    close_tools(plater);
    const std::vector<const ModelVolume *> selected = selected_volumes(model, selection);
    Recut::Recipe recipe;
    if (Recut::load_recipe(model, recipe) == Recut::LoadStatus::Unreadable) {
        // The file that such a part names is the project itself. The normal reload would take what stands there in the place
        // that the part once had, and that can be another part by now.
        std::string names;
        for (const ModelVolume *volume : selected)
            if (Recut::lacks_file(*volume)) {
                pieces.push_back(volume);
                names += (names.empty() ? "" : ", ") + shown_name(*volume);
            }
        if (!pieces.empty())
            notify(plater, names + ": " + (Recut::has_newer_record(model) ?
                                               _u8L("Not reloaded, because the cuts and splits in this project were recorded by a newer version of the app. Update the app, then try again.") :
                                               _u8L("Not reloaded, because the record of cuts and splits in this project cannot be read. To change such a part, delete it, add the new file and cut or split it again.")), true);
        return false;
    }
    const Recut::PiecesFound               found    = Recut::find_pieces(recipe.journal, selected);

    pieces = found.volumes;
    std::vector<const ModelVolume *> old;
    for (const ModelVolume *volume : selected)
        if (Recut::lacks_file(*volume) && std::count(found.volumes.begin(), found.volumes.end(), volume) == 0)
            old.push_back(volume);
    if (!old.empty()) {
        pieces.insert(pieces.end(), old.begin(), old.end());
        origin = find_origin(plater, recipe, old);
        if (!origin)
            return true;
    }
    // Whoever cancels a later question gets the project as it was.
    TakeBack ids("taking back the ids of old parts", [&origin, &step] {
        if (origin && !step) // else the parts can be others, and an id that no record knows does no harm
            Recut::take_back(origin->old);
    });
    if (!found.volumes.empty() && reload_recorded(plater, recipe, found, selected, step))
        return true;
    if (origin)
        store_origin(plater, recipe, *origin, step);
    ids.keep();
    return false;
}

// The pieces that the record knows. True when the user canceled, and then nothing was changed, or when it cannot be done.
static bool reload_recorded(Plater &plater, Recut::Recipe &recipe, const Recut::PiecesFound &found, const std::vector<const ModelVolume *> &selected, std::shared_ptr<void> &step)
{
    Model &model = plater.model();
    // An answer can give ids to parts. Who cancels a later question, or gets no undo step, has given none.
    const Recut::NewIds new_ids(model);
    TakeBack            ids("taking back the ids of parts", [&new_ids, &step] {
        if (!step)
            new_ids.take_back();
    });
    std::vector<Recut::RefreshEntry> files;
    Recut::UsedFiles                 paths;
    std::map<std::pair<std::string, std::string>, int> parts; // RefreshEntry::part, by link and path
    // Two recorded parts can have files of one name. When nothing tells whether it is one file, the user does.
    std::vector<Recut::ReloadFile>   sources;
    std::vector<std::set<int>>       same_file;       // what the user said Yes to
    bool                             apart   = false; // a No that the record has to keep
    for (;;) {
        sources       = Recut::files_of_reload(model, recipe.journal, path_memory(), apart ? Recut::find_pieces(recipe.journal, found.volumes) : found, same_file);
        const auto at = std::find_if(sources.begin(), sources.end(), [](const Recut::ReloadFile &s) { return !s.name.empty() && !s.unsure.empty(); });
        if (at == sources.end())
            break;
        const Recut::ReloadFile &source = *at;
        MessageDialog dialog(&plater, from_u8(Recut::same_file_question(model, recipe.journal, source)), _L("Reload parts"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
        const std::optional<bool> yes = yes_or_no(dialog);
        if (!yes)
            return true;
        if (*yes) {
            same_file.emplace_back(source.solids.begin(), source.solids.end());
            same_file.back().insert(source.unsure.begin(), source.unsure.end());
        } else {
            std::map<int, std::string> known; // under the old name
            for (const int solid : source.unsure)
                known[solid] = Recut::remembered_path(path_memory(), recipe.journal, solid);
            Recut::name_apart(recipe.journal, source.unsure);
            for (const auto &[solid, path] : known)
                Recut::remember_path(path_memory(), recipe.journal, { solid }, path);
            apart = true;
        }
    }
    for (const Recut::ReloadFile &source : sources) {
        const std::string &     name   = source.key;
        const std::vector<int> &solids = source.solids;
        if (source.name.empty())
            continue;
        const Recut::SourcePath found_file = find_source(plater, recipe.journal, source.name, solids, source.parts);
        const std::string &     path       = found_file.path;
        if (path.empty())
            return true;
        wxBusyCursor                        wait;
        std::optional<indexed_triangle_set> mesh = Recut::read_source(path, mesh_settings());
        if (!mesh) {
            show_error(&plater, _L("Reload from:") + " " + from_u8(path) + "\n\n" + _L("The file cannot be read."));
            return true;
        }
        files.push_back({ std::move(*mesh), { solids.begin(), solids.end() }, Recut::has_whole_copy(recipe.journal, selected, path) });
        if (!source.link.empty())
            files.back().part = parts.emplace(std::make_pair(source.link, path), int(parts.size())).first->second;
        paths[name] = found_file;
    }
    if (files.empty()) {
        notify(plater, _u8L("The selected parts do not come from a file, so they cannot be reloaded."), true);
        return false;
    }

    // The user may have picked the files just now, and is asked only once. Not when the reload is given up: it may have
    // been the wrong file.
    auto remember = [&] {
        for (const Recut::ReloadFile &source : sources)
            if (const auto it = paths.find(source.key); it != paths.end())
                Recut::remember_path(path_memory(), recipe.journal, source.solids, it->second.path);
    };
    Recut::Options options = refresh_options();
    auto           plan_with = [&](const Recut::Options &with) { wxBusyCursor wait; return Recut::plan_refresh(model, recipe, files, with); };
    const wxString cannot    = _L("The parts cannot be reloaded:");
    Recut::RefreshPlan plan;
    // An answer leads to another plan, and that can bring up the next question.
    Recut::AskedOnce shapes;
    for (bool asked = false, ready = false; !ready;) {
        plan                           = plan_with(options);
        const Recut::Question question = Recut::question(plan, recipe, paths);
        switch (question.ask) {
        case Recut::Ask::Nothing: return false;
        case Recut::Ask::Stays:
        case Recut::Ask::Unchanged: {
            if (recipe.journal.id.empty() || apart) { // recorded by a very old build, or with an answer
                ensure_id(recipe.journal);
                // The undo step begins when nothing can fail any more. Other selected parts may still be reloaded.
                const Recut::SaveResult saved = Recut::save_recipe(model, recipe, [&] {
                    if (apart)
                        begin(plater, step);
                });
                if (saved.ok)
                    ids.keep(); // the record can have them
                else
                    notify(plater, (saved.full ? record_is_full() : not_stored()) + (apart ? " " + _u8L("You will be asked again.") : ""), true);
            }
            remember();
            if (question.ask == Recut::Ask::Stays) {
                notify(plater, question.text, true);
                return false;
            }
            std::string text = _u8L("The parts are up to date, the file did not change.");
            for (const auto &[name, file] : paths)
                text += "\n" + file.path;
            if (!question.text.empty())
                text += "\n" + question.text;
            notify(plater, text);
            return false;
        }
        case Recut::Ask::Refuse: show_error(&plater, cannot + "\n\n" + from_u8(question.text)); return false;
        case Recut::Ask::Reading: {
            const auto reading = ask_reading(plater, Recut::reading_choice(plan, recipe));
            if (!reading)
                return true;
            if (!Recut::use_reading(recipe, plan, *reading)) {
                show_error(&plater, _L("The parts could not be reloaded."));
                return true;
            }
            break;
        }
        case Recut::Ask::Replace:
            if (!ask(plater, _L("One part is gone from the file and another one is new:"), question.text, _L("Is it the same part?")))
                return true;
            options = Recut::overridden(options, plan, Recut::Level::Ask);
            asked   = true;
            break;
        case Recut::Ask::Shape: {
            std::vector<ObjectID> about;
            for (const Recut::ShapeOnly &s : plan.by_shape)
                about.push_back(s.volume_id);
            if (!shapes.is_new({}, Recut::to_string(Recut::Reason::FoundByShape), about)) {
                show_error(&plater, _L("The parts could not be reloaded."));
                return true;
            }
            const std::string text = (question.text.empty() ? "" : question.text + "\n") + question.question + "\n\n" + _u8L("No:") + " " + _u8L(plan.by_shape.size() == 1 ? "It stays as it is." : "They stay as they are.");
            MessageDialog     dialog(&plater, from_u8(text), _L("Reload parts"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
            if (!is_yes(dialog)) {
                notify(plater, Recut::shape_left(plan, recipe, false) + " " + _u8L("No part was reloaded."));
                return true;
            }
            Recut::confirm_shapes(model, recipe.journal, plan);
            break;
        }
        case Recut::Ask::Arrange: {
            MessageDialog dialog(&plater, from_u8(question.text) + "\n\n" + from_u8(question.question), _L("Reload parts"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
            if (!is_yes(dialog)) {
                notify(plater, Recut::left_where_it_is(plan, recipe));
                return true;
            }
            options = Recut::overridden(options, plan, Recut::Level::Ask);
            asked   = true;
            break;
        }
        case Recut::Ask::Override:
            if (!ask(plater, _L("The parts should not be reloaded:"), question.text, _L("Reload them anyway?")))
                return true;
            options = Recut::overridden(options, plan);
            asked   = true;
            break;
        case Recut::Ask::Choose: {
            Recut::Options keep = options, follow = options;
            keep.moved_part            = Recut::MovedPart::KeepPlane;
            follow.moved_part          = Recut::MovedPart::FollowPart;
            const Recut::Choice choice = Recut::choice(plan_with(keep), plan_with(follow), recipe, paths);
            if (!choice.possible) {
                show_error(&plater, cannot + "\n\n" + from_u8(choice.moved + "\n" + choice.keep + "\n" + choice.follow));
                return false;
            }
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
            if (!asked && !ask(plater, _L("Please check the parts after this reload:"), question.text, _L("Reload the parts?")))
                return true;
            ready = true;
            break;
        case Recut::Ask::Apply: ready = true; break;
        }
    }

    const std::string done = Recut::report(plan, recipe, paths);
    wxBusyCursor      wait;
    ensure_id(recipe.journal);
    if (const auto why = apply(plater, recipe, plan, options, step)) {
        const wxString text = _L("The parts could not be reloaded.");
        show_error(&plater, *why == Recut::Reason::RecordNotStored || *why == Recut::Reason::RecordFull ? text + "\n\n" + from_u8(Recut::describe(Recut::Finding { *why }, plan)) : text);
        return true;
    }
    remember();
    // Such a path was in a question before, or was accepted earlier, else it would not get here.
    for (const Recut::ReloadFile &source : sources)
        if (const auto it = paths.find(source.key); it != paths.end() && !it->second.beside)
            Recut::accept_path(path_memory(), recipe.journal, source.solids, it->second.path);
    notify(plater, done);
    return false;
}

PartsReplaced::PartsReplaced(Plater &plater, bool same) : m_plater(plater), m_same(same)
{
    guarded("the list of parts before a replacement", [&] {
        m_parts.emplace(plater.model());
        m_linked = m_parts;
    });
}

void PartsReplaced::parts_changed()
{
    m_linked.reset(); // an old list would give the wrong parts
    guarded("the list of parts after a change", [&] { m_linked.emplace(m_plater.model()); });
}

PartsReplaced::~PartsReplaced()
{
    Model &model    = m_plater.model();
    bool   replaced = true; // also when nobody can say
    guarded("the look for replaced parts", [&] { replaced = !m_parts || m_parts->replaced(model); });
    if (!replaced)
        return;
    if (m_same && m_linked)
        guarded("the ids of parts that were read again", [&] { m_linked->hand_on_ids(model); });
    bool known = false, kept = true;
    guarded("the look at the links of replaced parts", [&] {
        std::string links, error;
        if (!m_linked || !Recut::read_links(model, links, error))
            return;
        bool readable = false;
        if (m_linked->carry(model, links, &kept, &readable))
            store_links(m_plater, links);
        known = readable;
    });
    if (!known)
        guarded("the message about the links of replaced parts", [&] {
            notify(m_plater, _u8L("The app could not check whether replaced parts are linked. Check linked parts before you update them."), true);
        });
    else if (!kept)
        guarded("the message about the links of replaced parts", [&] {
            notify(m_plater, _u8L("The project could not store that a replaced part is not the linked one, because its link data would get too large. Check linked parts before you update them."), true);
        });
    look_at_plates(m_plater);
}

// The file that the normal reload takes without asking, or nothing.
static std::string file_of_reload(const ModelVolume &volume)
{
    namespace fs = boost::filesystem;
    boost::system::error_code ec;
    const fs::path            file(volume.source.input_file), object(volume.get_object()->input_file);
    if (fs::exists(file, ec))
        return file.string();
    const fs::path beside = object.parent_path() / file.filename();
    return object.has_parent_path() && fs::exists(beside, ec) ? beside.string() : std::string();
}

Reload::Reload(Plater &plater, const Selection &selection) : m_model(plater.model()), m_replaced(plater, true)
{
    // The normal reload must not go on then: it would put a whole file in the place of a piece.
    if (guarded("reload from disk", [&] { start(plater, selection); }, [&](const std::string &why) { tell_stopped(plater, m_step, why); }))
        return;
    m_done = true;
    m_replaced.parts_changed(); // connectors can be gone
}

void Reload::start(Plater &plater, const Selection &selection)
{
    std::vector<const ModelVolume *> pieces;
    m_done = reload_pieces(plater, selection, pieces, m_step);
    m_replaced.parts_changed(); // connectors can be gone
    if (m_done)
        return;
    // The parts in one piece. The user is asked before anything is hidden.
    const std::vector<const ModelVolume *> selected = selected_volumes(m_model, selection);
    std::vector<Recut::FileOfParts>        files;
    const Recut::Journal *                 journal = journal_of(m_model);
    for (const ModelVolume *volume : selected)
        if (std::count(pieces.begin(), pieces.end(), volume) == 0 && !volume->source.is_from_builtin_objects)
            if (const std::string path = file_of_reload(*volume); !path.empty())
                files.push_back({ path, { volume } });
    const std::vector<const ModelVolume *> others = not_from_file(plater, journal ? *journal : Recut::Journal(), files);
    if (pieces.empty() && others.empty())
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
    // What is left of the selection. The undo step must begin before the names are hidden, as it keeps them.
    std::string missing, kept;
    bool        more = false;
    for (const ModelVolume *part : selected) {
        if (part->source.is_from_builtin_objects || !boost::filesystem::path(part->source.input_file).has_extension())
            continue;
        const bool other = std::count(others.begin(), others.end(), part) != 0;
        if (!other && !file_of_reload(*part).empty()) {
            more = true;
            continue;
        }
        std::string &names = other ? kept : missing;
        names += (names.empty() ? "" : ", ") + shown_name(*part);
        for (ModelVolume *volume : part->get_object()->volumes)
            if (volume == part) {
                m_hidden.emplace_back(volume, volume->source.input_file);
                volume->source.input_file.clear();
            }
    }
    if (more && !m_step) {
        for (const auto &[hidden, input_file] : m_hidden)
            const_cast<ModelVolume *>(hidden)->source.input_file = input_file;
        begin(plater, m_step);
        for (const auto &[hidden, input_file] : m_hidden)
            const_cast<ModelVolume *>(hidden)->source.input_file.clear();
    }
    if (!missing.empty())
        notify(plater, missing + ": " + _u8L("Not reloaded, because the file was not found. Reload this part on its own to select the file."), true);
    if (!kept.empty())
        notify(plater, kept + ": " + _u8L("Not reloaded, the part stays as it is. To give it the shape of another file, use \"Replace with STL\"."), true);
}

Reload::~Reload()
{
    // The normal reload replaces only volumes that it can see, so these are the same ones. Links find a part by this name.
    // A swap needs no memory, so it cannot fail here.
    for (auto &[hidden, input_file] : m_hidden)
        for (const ModelObject *object : m_model.objects)
            for (ModelVolume *volume : object->volumes)
                if (volume == hidden && volume->source.input_file.empty())
                    volume->source.input_file.swap(input_file);
}

// ---- Linked parts --------------------------------------------------------------------------

std::vector<LinkResult> update_links(Plater &plater, const std::vector<LinkUpdate> &given, const UpdateAnswers &answers)
{
    std::vector<LinkUpdate> updates = given;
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
    const auto canceled = [&] {
        all_failed("The update was canceled. No part was changed.");
        for (LinkResult &r : results)
            r.status = LinkStatus::Declined;
        return results;
    };
    bool begun = false; // there is something to undo
    try {
        close_tools(plater);
        std::optional<wxBusyCursor> wait(std::in_place);
        Model &                     model = plater.model();
        Recut::Recipe               recipe;
        if (Recut::load_recipe(model, recipe) == Recut::LoadStatus::Unreadable)
            return all_failed(Recut::has_newer_record(model) ?
                                  "The cuts and splits in this project were recorded by a newer version of the app. No part was updated. Update the app, then try again." :
                                  "The record of cuts and splits in this project cannot be read. No part was updated.");
        ensure_id(recipe.journal); // it is stored with the first change
        std::string                  before, unreadable;
        if (!Recut::read_links(model, before, unreadable))
            return all_failed(unreadable + " No part was updated.");
        std::string                  links  = before;
        const Recut::NewIds          new_ids(model); // before the first answer
        // Splits of another program. They are only kept when their part is updated.
        const Recut::Recipe              known  = recipe;
        const std::vector<ModelVolume *> marked = Recut::record_link_splits(model, recipe, links, updates, model.get_auxiliary_file_temp_path(), refresh_options());
        TakeBack                         ids("taking back the ids of parts", [&new_ids] { new_ids.take_back(); }); // of split ones, and those of answers
        auto                         plan   = [&] {
            return Recut::plan_links(model, recipe, links, updates, answers, [](const std::string &path) { return Recut::read_source(path, mesh_settings()); }, model.get_auxiliary_file_temp_path(), refresh_options());
        };
        std::vector<Recut::LinkPlan> plans  = plan();
        // The user wants the update, but nobody can say yet how an old cut was made, or whether a new body is the old
        // part. The answer about the cut stays in the project. Who gives none leaves that part as it is, and the others
        // are updated.
        bool                  chosen = false, answered = false; // the second one: a Yes or No about parts that only have the shape
        std::set<std::string> left;
        std::map<std::string, Recut::RefreshPlan> refused;      // by link: what the No was about
        std::multimap<std::string, std::string>   not_linked;   // the same for parts that only have the name: what to say
        const char *const     by_shape = Recut::to_string(Recut::Reason::FoundByShape);
        Recut::AskedOnce      asked;
        for (;;) {
            const auto open = std::find_if(plans.begin(), plans.end(), [&](const Recut::LinkPlan &p) {
                return p.result.status == LinkStatus::Declined && left.count(p.update.link) == 0 &&
                       (p.result.code == by_shape || p.result.code == Recut::SameName || p.result.code == Recut::SameNameOtherShape ? answers.unsure != WhenUnsure::Skip : answers.unsure == WhenUnsure::Apply && (p.result.code == Recut::CutReadingUndecided || p.result.code == Recut::BodyUndecided));
            });
            if (open == plans.end())
                break;
            std::vector<ObjectID> about = open->by_name.volumes;
            if (open->result.code == by_shape)
                for (const Recut::ShapeOnly &s : open->refresh.by_shape)
                    about.push_back(s.volume_id);
            if (!asked.is_new(open->update.link, open->result.code, about)) {
                left.insert(open->update.link);
                notify(plater, _u8L("Your answer was not stored. You will be asked again."), true);
                continue;
            }
            if (open->result.code == Recut::SameName || open->result.code == Recut::SameNameOtherShape) {
                const std::string     link  = open->update.link;
                const Recut::NameOnly parts = open->by_name;
                wait.reset();
                MessageDialog dialog(&plater, from_u8(Recut::name_question(parts) + "\n\n" + _u8L("No:") + " " + Recut::name_no(parts)), _L("Update linked parts"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
                const std::optional<bool> yes = yes_or_no(dialog);
                wait.emplace();
                if (!yes) // nothing is stored yet, and what is changed here are copies
                    return canceled();
                if (bool full = false; !Recut::answer_name(model, links, link, parts, *yes, recipe.journal, &full)) {
                    left.insert(link);
                    notify(plater, (full ? record_is_full() + " " : std::string()) + _u8L("Your answer was not stored. You will be asked again."), true);
                    continue;
                }
                if (!*yes)
                    not_linked.emplace(link, Recut::name_left(parts));
                chosen |= Recut::to_json(recipe.journal) != Recut::to_json(known.journal); // the record has a No, too
                answered = true;
                plans    = plan();
                continue;
            }
            if (open->result.code == by_shape) {
                const std::string        link = open->update.link;
                const Recut::RefreshPlan look = open->refresh;
                const bool others = std::any_of(look.pieces.begin(), look.pieces.end(), [&look](const Recut::PiecePlan &p) {
                    return std::none_of(look.by_shape.begin(), look.by_shape.end(), [&p](const Recut::ShapeOnly &s) { return s.volume_id == p.volume_id; });
                });
                wait.reset();
                MessageDialog dialog(&plater, from_u8(Recut::shape_question(look, recipe) + "\n\n" + _u8L("No:") + " " + Recut::shape_no(look, recipe, others)), _L("Update linked parts"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
                const std::optional<bool> yes = yes_or_no(dialog);
                wait.emplace();
                if (!yes) // nothing is stored yet, and what is changed here are copies
                    return canceled();
                if (*yes)
                    Recut::confirm_shapes(model, recipe.journal, look);
                else if (bool full = false; Recut::leave_by_shape(model, recipe.journal, links, link, look, model.get_auxiliary_file_temp_path(), &full))
                    refused.emplace(link, look);
                else {
                    left.insert(link);
                    notify(plater, (full ? record_is_full() + " " : std::string()) + _u8L("Your answer was not stored. You will be asked again."), true);
                    continue;
                }
                chosen = answered = true;
                plans  = plan();
                continue;
            }
            if (open->result.code == Recut::BodyUndecided) {
                const std::string link = open->update.link;
                wait.reset();
                const std::optional<bool> same = answer_of(plater, _L("One part is gone from the file and another one is new:"), Recut::question(open->refresh, recipe, {}).text, _L("Is it the same part?"));
                wait.emplace();
                if (!same)
                    return canceled();
                if (*same) {
                    for (LinkUpdate &update : updates)
                        update.body_is_same |= update.link == link;
                    plans = plan();
                } else
                    left.insert(link);
                continue;
            }
            const Recut::ReadingChoice choice = Recut::reading_choice(open->refresh, recipe);
            wait.reset();
            const std::optional<size_t> reading = choice.readings.empty() ? std::nullopt : ask_reading(plater, choice);
            wait.emplace();
            if (!reading && !choice.readings.empty())
                return canceled();
            if (reading && Recut::use_reading(recipe, open->refresh, *reading)) {
                chosen = true;
                plans  = plan();
            } else
                left.insert(open->update.link);
        }

        // Without a new mesh there is nothing to undo, at most a newer revision to note down. The undo step begins with the
        // first change, as each update can still be refused.
        std::optional<Plater::TakeSnapshot> snapshot;
        std::optional<SceneUpdate>          scene; // after the snapshot: after an exception it ends first
        struct Path
        {
            std::string      link, file;
            std::vector<int> solids;
        };
        std::vector<Path> paths; // of cuts. Made now, as nothing may fail once the undo step has begun.
        for (const Recut::LinkPlan &plan : plans)
            if (plan.has_refresh)
                for (const Recut::RefreshEntry &entry : plan.entries)
                    paths.push_back({ plan.update.link, plan.update.file, { entry.solids.begin(), entry.solids.end() } });
        if (Recut::changes_model(plans))
            scene.emplace(plater);
        const bool stores = chosen || Recut::stores_recipe(plans, known.journal, recipe.journal);
        if (!stores) {
            recipe = known;
            for (ModelVolume *volume : marked)
                volume->set_part_guid("");
        }
        if (!stores && !answered) // an answer can be in the links alone
            ids.keep(); // nothing is left to take back
        std::set<ObjectID> changed;
        const auto         kept = Recut::project_state(model);
        TakeBack           meshes("putting back the meshes of the links", [&model, &kept] {
            if (!Recut::restore_kept_meshes(model, kept.get()))
                BOOST_LOG_TRIVIAL(error) << "onslicer: not all meshes of the links could be put back";
        });
        const auto begins = [&] {
            snapshot.emplace(&plater, "Update linked parts");
            begun = true;
            ids.keep();    // from here on the parts can be others, and an id that no record knows does no harm
            meshes.keep(); // the changed parts are made from the new ones, and Undo takes back both
        };
        const auto starts = [&](const Recut::LinkPlan &plan) {
            if (!begun)
                begins();
            if (plan.has_refresh)
                scene->drop_connectors(plan.refresh);
        };
        if (answered) {
            // An answer is stored also when no part changes, and Undo takes it back.
            Recut::AnswersApplied done = Recut::apply_answered(model, recipe, links, known, before, new_ids, std::move(plans), changed, model.get_auxiliary_file_temp_path(), begins, starts);
            results                    = std::move(done.results);
            if (done.refused) {
                notify(plater, (done.stored.links ? _u8L("The links of the parts could not be stored in the project.") : done.stored.full ? record_is_full() : not_stored()) + " " + _u8L("No part was changed.") + " " + _u8L("You will be asked again."), true);
                if (scene)
                    scene->finish(changed);
                return results;
            }
            if (begun)
                plater.set_plater_dirty(true);
        } else
            results = Recut::apply_links(model, recipe, links, std::move(plans), changed, model.get_auxiliary_file_temp_path(), starts);
        // The record can have taken over the ids of parts when a link was noted.
        if (stores || Recut::to_json(recipe.journal) != Recut::to_json(known.journal)) {
            // For what belongs to no changed part. The record of those that changed is stored already.
            if (!Recut::is_stored(model, recipe.journal))
                save(plater, recipe, (begun ? _u8L("Not all of the record of cuts and splits could be stored in the project.") : not_stored() + " " + _u8L("No part was changed.")) + (answered ? " " + _u8L("You will be asked again.") : ""));
            if (answered)
                plater.set_plater_dirty(true);
            ids.keep();
            for (const Path &path : paths) {
                const auto is_done = [&path](const LinkResult &r) { return r.link == path.link && r.status == LinkStatus::Updated; };
                if (std::any_of(results.begin(), results.end(), is_done))
                    Recut::remember_path(path_memory(), recipe.journal, path.solids, path.file);
            }
        }
        if (links == Recut::read_link_file(model).value_or(""))
            meshes.keep();
        else {
            if (Recut::write_link_file(model, links)) {
                meshes.keep();
                ids.keep(); // the links list them
            } else
                notify(plater, _u8L("The links of the parts could not be stored in the project.") + " " + _u8L("Update the parts again.") + (answered ? " " + _u8L("You will be asked again.") : ""), true);
            plater.set_plater_dirty(true);
        }
        if (scene)
            scene->finish(changed);
        for (LinkResult &r : results)
            if (r.status != LinkStatus::NeedsDecision && r.status != LinkStatus::Waiting)
                for (auto [it, end] = not_linked.equal_range(r.link); it != end; ++it)
                    r.warnings.push_back(it->second);
        for (LinkResult &r : results)
            if (const auto no = refused.find(r.link); no != refused.end() && r.status != LinkStatus::NeedsDecision && r.status != LinkStatus::Waiting)
                r.warnings.push_back(Recut::shape_left(no->second, recipe, r.status == LinkStatus::Updated));
        for (const LinkResult &r : results)
            BOOST_LOG_TRIVIAL(info) << "onslicer: update of link " << r.link << ": status " << int(r.status) << ", " << r.parts << " parts, " << r.pieces << " pieces. " << r.message;
        return results;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: updating linked parts failed: " << e.what();
        return all_failed((begun ? "The update stopped before it was finished. Some parts may have changed already. Use Undo, then check these parts. " : "The parts could not be updated: ") + std::string(e.what()));
    }
}

std::vector<LinkedVolume> find_link(Plater &plater, const std::string &link)
{
    Model &               model   = plater.model();
    const Recut::Journal *journal = journal_of(model);
    return Recut::find_link(model, journal ? *journal : Recut::Journal(), Recut::read_link_file(model).value_or(""), link, model.get_auxiliary_file_temp_path());
}

LinkState link_state(Plater &plater)
{
    static ::Onslicer::ToldOnce told; // the tab asks each second
    try {
        const Recut::Journal *journal = journal_of(plater.model());
        const LinkState       state   = Recut::link_state(plater.model(), journal ? *journal : Recut::Journal(), refresh_options());
        told.works();
        return state;
    } catch (const std::exception &e) {
        if (told.is_new(e.what()))
            BOOST_LOG_TRIVIAL(error) << "onslicer: the links cannot be listed: " << e.what();
        LinkState out;
        out.readable = false;
        return out;
    }
}

bool set_link(Plater &plater, const std::string &entry, const std::vector<size_t> &objects, std::string &error)
{
    try {
        Model &               model   = plater.model();
        const Recut::Journal *journal = journal_of(model);
        bool                  lost    = false;
        if (!Recut::store_link(model, journal ? *journal : Recut::Journal(), entry, objects, error, &lost))
            return false;
        plater.set_plater_dirty(true);
        if (lost)
            tell_ids_lost(plater);
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}

// ---- Undo ----------------------------------------------------------------------------------

// Made when the program starts, so that it is there when the memory is short.
static const Recut::ProjectState s_unknown = [] {
    Recut::ProjectState state;
    state.known = false;
    return state;
}();

std::shared_ptr<const void> record_for_undo(Model &model)
{
    std::shared_ptr<const void> out(std::shared_ptr<const void>(), &s_unknown);
    guarded("the copy of the record for undo", [&] { out = Recut::project_state(model); });
    return out;
}

static void slice_again(PartPlate &plate)
{
    plate.update_slice_result_valid_state(false);
    for (ThumbnailData *picture : { &plate.thumbnail_data, &plate.no_light_thumbnail_data, &plate.top_thumbnail_data, &plate.pick_thumbnail_data })
        picture->reset();
}

// After undo, redo, a reload or a replacement, a plate whose parts changed is sliced again. The others keep their G-code.
static void check_sliced_plates(const Model &model)
{
    PartPlateList &plates = wxGetApp().plater()->get_partplate_list();
    const Vec2d    stride(plates.plate_stride_x(), plates.plate_stride_y());
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        PartPlate *  plate = plates.get_plate(i);
        const Print *print = plate->fff_print();
        if (!plate->is_slice_result_valid() || !print)
            continue;
        std::set<ObjectID> printed;
        for (const PrintObject *object : print->objects())
            for (const PrintInstance &instance : object->instances())
                printed.insert(instance.model_instance->id());
        // One that undo brought back can have no G-code.
        const GCodeProcessorResult *result = plate->get_slice_result();
        const bool                  known  = !print->model().objects.empty() || (result && !result->filename.empty());
        if (known && Recut::is_as_sliced(print->model(), printed, model, plate->get_obj_and_inst_set(), stride))
            continue;
        slice_again(*plate);
    }
}

// Does not throw. A plate that cannot be checked is sliced again, too.
static void look_at_plates(Plater &plater)
{
    if (guarded("the look at the sliced plates", [&] { check_sliced_plates(plater.model()); }))
        return;
    bool           still  = false; // counts as sliced
    PartPlateList &plates = plater.get_partplate_list();
    for (int i = 0; i < plates.get_plate_count(); ++i)
        if (PartPlate *plate = plates.get_plate(i); plate->is_slice_result_valid())
            guarded("taking back the G-code of a plate", [&] { slice_again(*plate); }, [&](const std::string &) { still |= plate->is_slice_result_valid(); });
    if (still)
        guarded("the message about the sliced plates", [&] {
            notify(plater, _u8L("The app could not check whether the plates are still as they were sliced. Slice them again before you print."), true);
        });
}

void restore_record(Model &model, const std::shared_ptr<const void> &state)
{
    Plater &plater = *wxGetApp().plater();
    bool    all    = false;
    guarded("putting back the record after undo", [&] { all = Recut::restore_project_state(model, static_cast<const Recut::ProjectState *>(state.get())); });
    if (!all)
        guarded("the message about the record after undo", [&] {
            notify(plater, _u8L("What the project knows about cut and linked parts may not fit this step. Check these parts before you reload or update them."), true);
        });
    look_at_plates(plater);
}

void before_save(Model &model)
{
    guarded("leaving out files that the project does not need", [&] { Recut::remove_unneeded_files(model); });
}

}}} // namespace Slic3r::GUI::Onslicer
