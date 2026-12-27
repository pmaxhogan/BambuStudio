#include "Trouble.hpp"

#include "onslicer/process/Guard.hpp"

namespace Onslicer {

bool can_change_project(HostMessage::Type action)
{
    switch (action) {
    case HostMessage::Invalid: // nothing is done
    case HostMessage::Ready:
    case HostMessage::SaveTemplate: // writes a file of its own, from the presets
    case HostMessage::Notify:
    case HostMessage::Focus:
    case HostMessage::UpdatesAvailable:
    case HostMessage::WebCheck: return false;
    case HostMessage::OpenProject:
    case HostMessage::ReloadLinked:
    case HostMessage::AddParts: return true;
    }
    return true;
}

std::string trouble_text(HostMessage::Type action)
{
    if (!can_change_project(action))
        return trouble_text();
    const std::string end = " Your project may be changed in part. Check it before you save it.";
    switch (action) {
    case HostMessage::OpenProject: return "Opening the project did not finish because something went wrong in the Onshape tab." + end;
    case HostMessage::ReloadLinked: return "Updating parts did not finish because something went wrong in the Onshape tab." + end;
    case HostMessage::AddParts: return "Adding parts did not finish because something went wrong in the Onshape tab." + end;
    default: return "Something went wrong in the Onshape tab, and the last action did not finish." + end;
    }
}

std::string trouble_text() { return "Something went wrong in the Onshape tab, and the last action did not finish. Your project was not changed."; }

bool ToldOnce::is_new(const std::string &problem)
{
    if (problem == m_told)
        return false;
    m_told = problem;
    return true;
}

AllOrNothing all_or_nothing(const std::function<bool(bool &begun)> &change, const std::function<bool()> &take_back)
{
    AllOrNothing out;
    bool         begun = false, all = false, as_before = false;
    Slic3r::Onslicer::guarded("a change of the project", [&] { all = change(begun); }, [&](const std::string &why) { out.problem = why; });
    if (all)
        out.state = AllOrNothing::Done;
    else if (begun) {
        Slic3r::Onslicer::guarded("taking back a change of the project", [&] { as_before = take_back(); });
        if (!as_before)
            out.state = AllOrNothing::LeftInPart;
    }
    return out;
}

} // namespace Onslicer
