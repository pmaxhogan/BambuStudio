#include "Trouble.hpp"

#include <algorithm>

#include "onslicer/process/Guard.hpp"

namespace Onslicer {

Project project_after(HostMessage::Type action, Step)
{
    switch (action) {
    case HostMessage::Invalid: // nothing is done
    case HostMessage::Ready:
    case HostMessage::SaveTemplate: // writes a file of its own, from the presets
    case HostMessage::Notify:
    case HostMessage::UpdatesAvailable: return Project::Unchanged;
    case HostMessage::Focus:
    case HostMessage::WebCheck: return Project::NotSaid;
    case HostMessage::OpenProject:
    case HostMessage::ReloadLinked:
    case HostMessage::AddParts: return Project::MaybeChanged;
    }
    return Project::MaybeChanged;
}

const char *status_after(HostMessage::Type action, Step step)
{
    return action == HostMessage::AddParts && project_after(action, step) == Project::MaybeChanged ? "left-in-part" : "failed";
}

std::string trouble_text(HostMessage::Type action, Step step)
{
    std::string out = trouble_text();
    switch (action) {
    case HostMessage::OpenProject: out = "Opening the project did not finish because something went wrong in the Onshape tab."; break;
    case HostMessage::ReloadLinked: out = "Updating parts did not finish because something went wrong in the Onshape tab."; break;
    case HostMessage::AddParts: out = "Adding parts did not finish because something went wrong in the Onshape tab."; break;
    default: break;
    }
    switch (project_after(action, step)) {
    case Project::Unchanged: return out + " Your project was not changed.";
    case Project::MaybeChanged: return out + " Your project may be changed in part. Check it before you save it.";
    case Project::NotSaid: break;
    }
    return out;
}

std::string trouble_text() { return "Something went wrong in the Onshape tab, and the last action did not finish."; }
std::string look_trouble_text() { return "Something went wrong in the Onshape tab, and what it shows may be out of date."; }

bool ToldOnce::is_new(const std::string &problem)
{
    if (problem == m_told)
        return false;
    m_told = problem;
    return true;
}

AllOrNothing all_or_nothing(const std::function<bool(bool &begun)> &change, const std::function<std::optional<bool>()> &take_back)
{
    AllOrNothing        out;
    bool                all = false;
    std::optional<bool> as_before; // stays empty when taking back or the look at the project fails
    Slic3r::Onslicer::guarded("a change of the project", [&] { all = change(out.begun); }, [&](const std::string &why) { out.problem = why; });
    if (all)
        out.state = AllOrNothing::Done;
    else if (out.begun) {
        Slic3r::Onslicer::guarded("taking back a change of the project", [&] { as_before = take_back(); });
        out.state = !as_before ? AllOrNothing::NotKnown : *as_before ? AllOrNothing::Unchanged : AllOrNothing::LeftInPart;
    }
    return out;
}

std::vector<LinkOutcome> not_added(const HostMessage &message, const AllOrNothing &result, size_t at, const std::string &error)
{
    if (result.state == AllOrNothing::LeftInPart)
        return outcome_for_all(message, "left-in-part", "The parts were not added completely, and the app could not put your project back. Check it before you save it.");
    if (result.state == AllOrNothing::NotKnown)
        return outcome_for_all(message, "left-in-part", "The parts were not added completely, and it is not known whether your project is as before. Check it before you save it.");
    if (result.begun) // the look says that all is as before
        return outcome_for_all(message, "left-in-part", trouble_text(message.type, Step::Change));
    std::vector<LinkOutcome> out = outcome_for_all(message, "failed", "Not added because of a problem with another part.");
    if (!out.empty())
        out[std::min(at, out.size() - 1)].error = error.empty() ? "The part could not be added." : error;
    return out;
}

std::vector<LinkOutcome> not_added_links_unreadable(const HostMessage &message)
{
    return outcome_for_all(message, "failed", "The link data of this project cannot be read, so no part can be linked to it.", "links-unreadable");
}

PartsRun run_parts(const HostMessage &message, const std::function<std::string()> &why_not, const std::function<nlohmann::json()> &change)
{
    PartsRun out;
    Slic3r::Onslicer::guarded("work on the parts of the project", [&] {
        const std::string refused = why_not();
        if (!refused.empty()) {
            out.message = apply_result_message(message.path, outcome_for_all(message, "failed", refused));
            return;
        }
        out.step    = Step::Change;
        out.message = change();
    }, [&](const std::string &why) {
        out.why     = why;
        out.trouble = trouble_text(message.type, out.step);
        out.message = apply_result_message(message.path, outcome_for_all(message, status_after(message.type, out.step), out.trouble));
    });
    return out;
}

} // namespace Onslicer
