#ifndef ONSLICER_TROUBLE_HPP
#define ONSLICER_TROUBLE_HPP

// What the user is told when something in the Onshape tab went wrong that nobody expected.

#include <functional>
#include <optional>
#include <string>

#include "Bridge.hpp"

namespace Onslicer {

// How far an action from the page has come. Checks: everything before the one step that can change the project. That step is
// Plater::load_project for "open", reload_linked() for "update" and add_parts() for "add".
enum class Step { Checks, Change };

// What is known about the open project when an action failed. NotSaid: the action also leaves the tab where the user is,
// and the app may ask about unsaved changes there.
enum class Project { Unchanged, MaybeChanged, NotSaid };
// The one table for this. An action that is not in it may have changed the project.
Project project_after(HostMessage::Type action, Step step);

// The status of each link in host.applyResult after such a failure. With "failed" the page takes the mesh files back that it
// put beside the project for "add", so that is said only when no part can need them.
const char *status_after(HostMessage::Type action, Step step);

// The action from the page did not come to its end.
std::string trouble_text(HostMessage::Type action, Step step);
// The same for what does not come from the page. Says nothing about the project.
std::string trouble_text();
// The look at the project, each second, failed.
std::string look_trouble_text();

// A problem that comes back again and again, such as each second, is told once. Again after it worked in between.
class ToldOnce
{
public:
    bool is_new(const std::string &problem);
    void works() { m_told.clear(); }

private:
    std::string m_told;
};

// A change to the project of which either all or nothing stays.
struct AllOrNothing
{
    enum State { Done, Unchanged, LeftInPart, NotKnown } state = Unchanged;
    bool        begun = false;
    std::string problem; // from an exception
};
// change: sets `begun` once there is a step to take back, and returns whether everything went through. take_back runs when
// it did not, after change has ended, and never without `begun`: it would take back a step of the user. It returns whether
// the project is as it was before, because undo can do nothing without a word, or nothing when that is not known.
AllOrNothing all_or_nothing(const std::function<bool(bool &begun)> &change, const std::function<std::optional<bool>()> &take_back);

// What the page hears of each link when all_or_nothing() did not add the parts of the message. at: the part with the problem.
std::vector<LinkOutcome> not_added(const HostMessage &message, const AllOrNothing &result, size_t at, const std::string &error);
// The same before anything was tried, because link.json is there and makes no sense, or cannot be opened.
std::vector<LinkOutcome> not_added_links_unreadable(const HostMessage &message);

// One run of host.reloadLinked or host.addParts. It has its own step, which nothing else can see or leave behind.
struct PartsRun
{
    nlohmann::json message; // host.applyResult for the page
    Step           step = Step::Checks;
    std::string    trouble; // for the user, when something failed that nobody expected
    std::string    why;     // for the log
};
// why_not: the reason not to start, or empty. It only looks. change: the step that can change the project.
PartsRun run_parts(const HostMessage &message, const std::function<std::string()> &why_not, const std::function<nlohmann::json()> &change);

} // namespace Onslicer

#endif
