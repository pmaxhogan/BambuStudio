#include "PartActions.hpp"
#include "Shell.hpp"

#include <algorithm>
#include <exception>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/onslicer/ProjectLook.hpp"
#include "onslicer/shell/FreePlace.hpp"
#include "onslicer/shell/LinkFile.hpp"
#include "onslicer/shell/Trouble.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"

// Comes with the re-cut work. Without it, this build only says that it cannot change parts.
#if __has_include("LinkedParts.hpp")
#include "LinkedParts.hpp"
#define ONSLICER_LINKED_PARTS 1
#else
#define ONSLICER_LINKED_PARTS 0
#endif

namespace Slic3r { namespace GUI { namespace Onslicer {

namespace fs = boost::filesystem;
using ::Onslicer::HostMessage;
using ::Onslicer::LinkOutcome;
using nlohmann::json;

bool can_change_parts() { return ONSLICER_LINKED_PARTS != 0; }

#if ONSLICER_LINKED_PARTS

// Else one side takes out links of parts that the other side does not find.
static_assert(::Onslicer::MaxLinks == Recut::MaxLinks, "LinkFile.hpp and RecutLinks.hpp must have the same limit");

static bool same_file(const fs::path &a, const fs::path &b)
{
    boost::system::error_code ec;
    return a == b || fs::equivalent(a, b, ec);
}

std::string why_not(Plater &plater, const HostMessage &message, const std::string &engine_folder)
{
    if (a_dialog_is_open())
        return "Close the open window first.";
    if (!same_file(into_u8(plater.get_project_filename(".3mf")), message.path))
        return "This project is not open any more.";
    const std::string project_folder = fs::path(message.path).parent_path().string();
    const auto        may_read       = [&](const std::string &file) { return ::Onslicer::is_inside(file, project_folder) || ::Onslicer::is_inside(file, engine_folder); };
    for (const auto &update : message.updates)
        if (!may_read(update.new_file))
            return "The file of a part is not beside the project.";
    for (const auto &part : message.parts)
        if (!may_read(part.file))
            return "The file of a part is not beside the project.";
    if (plater.is_background_process_slicing())
        return "The app is slicing. Try again when it is done.";
    // It has an undo history of its own.
    if (plater.get_current_canvas3D()->get_canvas_type() == GLCanvas3D::CanvasAssembleView)
        return "Leave the assembly view first.";
    if (message.type == HostMessage::AddParts && !message.one_object.empty())
        for (const auto &part : message.parts)
            if (part.copies != message.parts.front().copies)
                return "The parts of one object must have the same number of copies.";
    return {};
}

// An open tool keeps data of the old meshes, such as triangle numbers for painting, and some have an undo history of their
// own. False: it does not close.
static bool close_tool(Plater &plater)
{
    GLGizmosManager &tools = plater.canvas3D()->get_gizmos_manager();
    tools.reset_all_states();
    return tools.get_current_type() == GLGizmosManager::Undefined;
}
static const char *const CLOSE_TOOL = "Close the open tool first.";

static const char *status_text(LinkStatus status)
{
    switch (status) {
    case LinkStatus::Updated: return "updated";
    case LinkStatus::Unchanged: return "unchanged";
    case LinkStatus::Declined: return "declined";
    case LinkStatus::Refused: return "refused";
    case LinkStatus::NotFound: return "notFound";
    default: return "failed";
    }
}

static json results_or_question(const std::string &project, const std::vector<::Onslicer::LinkedUpdate> &updates, const std::vector<LinkResult> &results)
{
    const auto open = std::find_if(results.begin(), results.end(), [](const LinkResult &r) { return r.status == LinkStatus::NeedsDecision; });
    if (open != results.end()) {
        std::vector<::Onslicer::MovedPart>  moved;
        std::vector<::Onslicer::UnsurePart> unsure;
        for (size_t i = 0; i < results.size() && i < updates.size(); ++i) {
            const LinkResult &result = results[i];
            if (result.status != LinkStatus::NeedsDecision || result.decision != open->decision)
                continue;
            const std::string file = fs::path(updates[i].new_file).filename().string();
            if (result.decision == "moved")
                moved.push_back({ result.link, file, result.cut, result.stay, result.follow });
            else
                unsure.push_back({ result.link, file, result.size_before, result.size_after, result.stayed, result.message, result.code });
        }
        return moved.empty() ? ::Onslicer::question_message(project, unsure) : ::Onslicer::question_message(project, moved);
    }
    std::vector<LinkOutcome> outcomes;
    for (const LinkResult &result : results) {
        const bool ok = result.status == LinkStatus::Updated || result.status == LinkStatus::Unchanged;
        std::vector<std::string> warnings; // each copy of a part has the same one
        for (const std::string &warning : result.warnings)
            if (std::find(warnings.begin(), warnings.end(), warning) == warnings.end())
                warnings.push_back(warning);
        outcomes.push_back({ result.link, status_text(result.status), ok ? std::string() : result.message, warnings, result.code });
    }
    return ::Onslicer::apply_result_message(project, outcomes);
}

json reload_linked(Plater &plater, const HostMessage &message, const std::string &engine_folder)
{
    const std::vector<std::string> folders{ fs::path(message.path).parent_path().string(), engine_folder };
    if (!close_tool(plater)) {
        std::vector<LinkOutcome> outcomes;
        for (const auto &update : message.updates)
            outcomes.push_back({ update.link_id, "failed", CLOSE_TOOL });
        return ::Onslicer::apply_result_message(message.path, outcomes);
    }
    std::vector<LinkUpdate> updates;
    for (const auto &update : message.updates)
        updates.push_back({ update.link_id, update.new_file, update.link.dump(), ::Onslicer::usable_old_file(update.old_file, folders) });
    UpdateAnswers answers;
    if (!message.answers.when_moved.empty())
        answers.moved = message.answers.when_moved == "follow" ? WhenMoved::Follow : WhenMoved::Stay;
    if (!message.answers.when_unsure.empty())
        answers.unsure = message.answers.when_unsure == "apply" ? WhenUnsure::Apply : WhenUnsure::Skip;
    return results_or_question(message.path, message.updates, update_links(plater, updates, answers));
}

static std::string link_id(const json &entry) { return entry.contains("id") && entry["id"].is_string() ? entry["id"].get<std::string>() : std::string(); }

// Adds an object made of all parts for each copy, on free places of the current plate. The parts keep their positions to each
// other. A copy is an object of its own, as with the app's own "Clone": when a project is opened, the app puts only the first
// instance of an object on a plate, and slices no other.
static std::vector<size_t> add_objects(Plater &plater, const std::vector<const ModelObject *> &parts, const std::string &name, int copies)
{
    Model                &model = plater.model();
    const BoundingBoxf3   build = plater.get_partplate_list().get_curr_plate()->get_build_volume();
    const ::Onslicer::Box2 plate{ build.min.x(), build.min.y(), build.max.x(), build.max.y() };
    std::vector<::Onslicer::Box2> taken;
    for (const ModelObject *other : model.objects)
        for (size_t i = 0; i < other->instances.size(); ++i) {
            const BoundingBoxf3 box = other->instance_bounding_box(i);
            taken.push_back({ box.min.x(), box.min.y(), box.max.x(), box.max.y() });
        }

    std::vector<size_t> added;
    for (int copy = 0; copy < copies; ++copy) {
        ModelObject *object = model.add_object(*parts.front());
        for (size_t i = 1; i < parts.size(); ++i)
            for (const ModelVolume *volume : parts[i]->volumes)
                object->add_volume(*volume);
        if (!name.empty())
            object->name = name;
        object->sort_volumes(true);
        object->invalidate_bounding_box();
        object->center_around_origin();

        const Vec3d              size  = object->raw_mesh_bounding_box().size();
        const ::Onslicer::Point2 place = ::Onslicer::find_free_place(plate, taken, size.x(), size.y());
        taken.push_back({ place.x - size.x() / 2, place.y - size.y() / 2, place.x + size.x() / 2, place.y + size.y() / 2 });
        object->clear_instances();
        object->add_instance()->set_offset(Vec3d(place.x, place.y, 0.));
        object->ensure_on_bed();
        model.set_assembly_pos(object);
        plater.ensure_model_object_volume_assemble_initialized(object);
        Slic3r::save_object_mesh(*object); // the backup of the open project
        added.push_back(model.objects.size() - 1);
    }
    wxGetApp().obj_list()->paste_objects_into_list(added);
    return added;
}

json add_parts(Plater &plater, const HostMessage &message)
{
    // All parts or none: read everything before the project changes, and take it all back when a later step fails.
    using ::Onslicer::AllOrNothing;
    const auto failed = [&message](size_t i, const std::string &error) { return ::Onslicer::apply_result_message(message.path, ::Onslicer::not_added(message, AllOrNothing(), i, error)); };

    std::vector<Model> models(message.parts.size());
    for (size_t i = 0; i < models.size(); ++i) {
        try {
            // A second entry would take the link away from the part that has it.
            if (!find_link(plater, link_id(message.parts[i].link)).empty())
                return failed(i, "This part is already in the project.");
            models[i] = Model::read_from_file(message.parts[i].file, nullptr, nullptr, LoadStrategy::LoadModel);
        } catch (const std::exception &problem) {
            return failed(i, problem.what());
        }
        if (models[i].objects.size() != 1)
            return failed(i, "The file does not contain exactly one part.");
    }

    const auto look = [&plater] {
        bool       readable = false;
        const auto links    = Recut::read_link_file(plater.model(), &readable);
        return Slic3r::Onslicer::look_at_project(plater.model(), links, readable);
    };
    std::string                   error;
    Slic3r::Onslicer::ProjectLook before;
    bool                          links_unreadable = false;
    size_t                        at               = 0;
    const auto                    result           = ::Onslicer::all_or_nothing([&](bool &begun) {
        if (!close_tool(plater)) {
            error = CLOSE_TOOL;
            return false;
        }
        // Taken for "no links yet", such a file would be written over.
        bool              readable = false;
        const std::string links    = Recut::read_link_file(plater.model(), &readable).value_or("");
        if (::Onslicer::link_trouble(readable, links, ::Onslicer::current_links(links, {})) == ::Onslicer::LinkTrouble::NotReadable) {
            links_unreadable = true;
            return false;
        }
        before = look();
        Plater::TakeSnapshot snapshot(&plater, "Add parts from Onshape");
        begun = true;
        // Before the new parts are there: a link without a part would be found again by the name of its file. In the undo step.
        std::vector<std::string> entries;
        for (const auto &part : message.parts)
            entries.push_back(part.link.dump());
        const ::Onslicer::Dropped dropped = ::Onslicer::drop_replaced_links(::Onslicer::link_file(plater.model().get_auxiliary_file_temp_path()), entries,
                                                                            [&plater](const std::string &id) { return !find_link(plater, id).empty(); });
        // The words of set_link().
        if (dropped == ::Onslicer::Dropped::Failed)
            error = "The links could not be stored in the project.";
        else if (dropped == ::Onslicer::Dropped::TooLong)
            error = "This link was not stored. With it, the app could no longer read the link data of this project.";
        if (!error.empty())
            return false;
        if (message.one_object.empty()) {
            for (; at < models.size(); ++at)
                if (!set_link(plater, entries[at], add_objects(plater, { models[at].objects.front() }, {}, message.parts[at].copies), error))
                    return false;
        } else {
            std::vector<const ModelObject *> parts;
            for (const Model &model : models)
                parts.push_back(model.objects.front());
            const std::vector<size_t> objects = add_objects(plater, parts, message.one_object, message.parts.front().copies);
            for (; at < models.size(); ++at)
                if (!set_link(plater, entries[at], objects, error))
                    return false;
        }
        return true;
    }, [&] {
        plater.undo(); // does nothing when the stack has no step before this one
        return Slic3r::Onslicer::is_same_project(look(), before);
    });
    if (links_unreadable) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: no part is added, the link data cannot be read";
        return ::Onslicer::apply_result_message(message.path, ::Onslicer::not_added_links_unreadable(message));
    }
    if (result.state != AllOrNothing::Done) {
        if (!result.problem.empty())
            error = result.problem;
        BOOST_LOG_TRIVIAL(error) << "onslicer: cannot add part " << at << ": " << error;
        return ::Onslicer::apply_result_message(message.path, ::Onslicer::not_added(message, result, at, error));
    }
    return ::Onslicer::apply_result_message(message.path, ::Onslicer::outcome_for_all(message, "updated", {}));
}

#else

std::string why_not(Plater &, const HostMessage &message, const std::string &)
{
    return message.type == HostMessage::AddParts ? "This version of the app cannot add parts yet." : "This version of the app cannot update parts yet.";
}
json reload_linked(Plater &, const HostMessage &message, const std::string &) { return ::Onslicer::apply_result_message(message.path, {}); }
json add_parts(Plater &, const HostMessage &message) { return ::Onslicer::apply_result_message(message.path, {}); }

#endif

}}} // namespace Slic3r::GUI::Onslicer
