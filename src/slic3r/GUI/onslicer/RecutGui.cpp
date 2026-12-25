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

// ---- Where the files are. Full paths stay on this computer, by the content of the first version of a solid.
const char *const PathSection = "onslicer_sources";

std::string remembered_path(const Recut::Solid &solid)
{
    return solid.versions.empty() ? std::string() : wxGetApp().app_config->get(PathSection, solid.versions.front().id);
}
void remember_path(const Recut::Solid &solid, const std::string &path)
{
    if (!solid.versions.empty() && !path.empty())
        wxGetApp().app_config->set(PathSection, solid.versions.front().id, path);
}

bool is_file(const std::string &path)
{
    boost::system::error_code ec;
    return !path.empty() && boost::filesystem::is_regular_file(path, ec);
}

// Next to the project, for a file that is known by name only or was moved.
std::string beside_project(const Plater &plater, const std::string &name)
{
    const std::string project = into_u8(plater.get_project_filename(".3mf"));
    if (project.empty() || name.empty())
        return {};
    const std::string path = (boost::filesystem::path(project).parent_path() / name).string();
    return is_file(path) ? path : std::string();
}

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

// The full path of the file behind some solids, or nothing when the user gives up.
std::string find_source(Plater &plater, const Recut::Journal &journal, const std::string &name, const std::vector<int> &solids)
{
    for (int i : solids)
        if (const std::string path = remembered_path(journal.solids[i]); is_file(path))
            return path;
    const std::string file = Recut::file_name_of(name);
    if (const std::string path = beside_project(plater, file); !path.empty())
        return path;
    wxFileDialog dialog(&plater, _L("Please select a file") + " (" + from_u8(file) + "):", from_u8(wxGetApp().app_config->get_last_dir()), from_u8(file), file_wildcards(FT_MODEL), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    return dialog.ShowModal() == wxID_OK ? into_u8(dialog.GetPath()) : std::string();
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
    plater.changed_objects({ objects.begin(), objects.end() });
    for (size_t i : objects) {
        wxGetApp().obj_list()->update_item_error_icon(int(i), -1);
        wxGetApp().obj_list()->update_info_items(i);
    }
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
        std::map<std::string, std::string> known;
        for (const Recut::Solid &solid : recipe.journal.solids)
            if (const std::string path = remembered_path(solid); !path.empty())
                known[solid.file] = path;
        auto find_file = [&](const std::string &path) { return is_file(path) ? path : beside_project(plater, Recut::source_name(path)); };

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
                    remember_path(recipe.journal.solids[input.solid], it->second);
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

        Recut::SourceFiles                 files;
        std::map<std::string, std::string> paths;
        for (const auto &[name, solids] : found.solids) {
            if (name.empty())
                continue;
            const std::string path = find_source(plater, recipe.journal, name, solids);
            if (path.empty())
                return true;
            wxBusyCursor                        wait;
            std::optional<indexed_triangle_set> mesh = Recut::read_source(path, mesh_settings());
            if (!mesh) {
                show_error(&plater, _L("Reload from:") + " " + from_u8(path) + "\n\n" + _L("The file cannot be read."));
                return true;
            }
            files[name] = std::move(*mesh);
            paths[name] = path;
        }
        if (files.empty()) {
            notify(plater, _u8L("The selected cut parts do not come from a file, so they cannot be reloaded."), true);
            return false;
        }

        Recut::Options options = refresh_options();
        auto           plan_it = [&]() { wxBusyCursor wait; return Recut::plan_refresh(model, recipe, files, options); };
        Recut::RefreshPlan plan     = plan_it();
        Recut::Question    question = Recut::question(plan, recipe);
        const wxString     cannot   = _L("The cut parts cannot be reloaded:");
        switch (question.ask) {
        case Recut::Ask::Nothing: return false;
        case Recut::Ask::Unchanged: notify(plater, _u8L("The cut parts are up to date, the file did not change.")); return false;
        case Recut::Ask::Refuse: show_error(&plater, cannot + "\n\n" + from_u8(question.text)); return false;
        case Recut::Ask::Override:
            if (!ask(plater, _L("The cut parts should not be reloaded:"), question.text, _L("Reload them anyway?")))
                return true;
            options = Recut::overridden(options, plan);
            plan    = plan_it();
            if (!plan.can_apply()) {
                show_error(&plater, cannot + "\n\n" + from_u8(Recut::question(plan, recipe).text));
                return false;
            }
            break;
        case Recut::Ask::Confirm:
            if (!ask(plater, _L("Please check the cut parts after this reload:"), question.text, _L("Reload the cut parts?")))
                return true;
            break;
        case Recut::Ask::Apply: break;
        }

        const std::string done = Recut::report(plan, recipe);
        wxBusyCursor      wait;
        if (!apply(plater, recipe, plan, options)) {
            show_error(&plater, _L("The cut parts could not be reloaded. Nothing was changed."));
            return true;
        }
        for (const auto &[name, solids] : found.solids)
            if (const auto it = paths.find(name); it != paths.end())
                for (int i : solids)
                    remember_path(recipe.journal.solids[i], it->second);
        notify(plater, done);
        return false;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "recut: reload failed: " << e.what();
        show_error(&plater, _L("The cut parts could not be reloaded.") + "\n\n" + from_u8(e.what()));
        return true;
    }
}

}}} // namespace Slic3r::GUI::Onslicer
