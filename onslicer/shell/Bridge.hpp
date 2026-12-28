#ifndef ONSLICER_BRIDGE_HPP
#define ONSLICER_BRIDGE_HPP

// Messages between the page in the Onshape tab and the app, as described in onslicer/bridge/protocol.json.
// Only checks and builds messages; src/slic3r/GUI/onslicer/OnshapePanel.cpp acts on them.

#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Onslicer {

struct LinkedUpdate
{
    std::string link_id;
    std::string    old_file; // empty when it is not known
    std::string    new_file;
    nlohmann::json link;     // the new entry for the link data
};

// What the user said to the questions of question_message(). Empty: not asked yet.
struct Answers
{
    std::string when_moved;  // stay, follow
    std::string when_unsure; // apply, skip
};

struct AddedPart
{
    std::string    file;
    int            copies = 1;
    nlohmann::json link;
};

struct HostMessage
{
    enum Type { Invalid, Ready, OpenProject, SaveTemplate, ReloadLinked, AddParts, Notify, Focus, UpdatesAvailable, WebCheck } type = Invalid;
    std::string               id;    // empty: the page wants no answer
    std::string               error; // why it is Invalid
    std::string               path;  // OpenProject, ReloadLinked, AddParts: the project; SaveTemplate: the file to write
    std::vector<LinkedUpdate> updates;
    Answers                   answers;            // ReloadLinked
    std::vector<AddedPart>    parts;
    std::string               one_object;         // AddParts: name of the object for all parts; empty: one object per part
    std::string               level, title, text; // Notify
    int                        count = 0;         // UpdatesAvailable
    std::map<std::string, int> projects;          // the same per project file
    std::string               url, cookie;        // WebCheck
};

// Also the two line separators of Unicode.
bool has_line_or_control_character(const std::string &text);
// Is the file below this folder, after links are followed? False for the folder itself.
bool is_inside(const std::string &file, const std::string &folder);
// The mesh from before an update, if it is a file in one of these folders, otherwise empty: it only helps, so an update goes
// on without it.
std::string usable_old_file(const std::string &file, const std::vector<std::string> &folders);

// Never throws. A message that asks for something the page may not ask for is Invalid.
HostMessage parse_host_message(const std::string &text);

// How many linked parts have a newer version, in all projects and per project file.
struct UpdateCount
{
    int                        total = 0;
    std::map<std::string, int> projects;
    int                        to_front = 0; // higher than last time: show the app and the tab
};
// The answer of the engine to GET /api/host/status. False when it is something else.
bool parse_update_count(const std::string &text, UpdateCount &count);

struct LinkOutcome
{
    std::string link_id;
    std::string status; // see host.applyResult
    std::string error;
    std::vector<std::string> warnings;
    std::string              code; // of a refusal, for the page to act on
};

// The same outcome for each link of the message.
std::vector<LinkOutcome> outcome_for_all(const HostMessage &message, const std::string &status, const std::string &error, const std::string &code = {});

// Every status that host.applyResult can have, as in onslicer/bridge/protocol.json.
const std::vector<std::string> &link_statuses();

nlohmann::json result_message(const std::string &id, bool ok, const std::string &error = {});
// The answer to host.ready: lists the messages that this version of the app acts on.
// parts: whether it can change the parts of the open project.
nlohmann::json ready_message(const std::string &id, bool parts);
nlohmann::json project_changed_message(const std::string &path, const std::string &project_id, bool dirty);
nlohmann::json apply_result_message(const std::string &project, const std::vector<LinkOutcome> &results);

// A part that was moved as a whole in Onshape. stay, follow: what each answer means, as a sentence.
struct MovedPart
{
    std::string link_id, mesh_file;
    bool        cut = false;
    std::string stay, follow;
};
// A cut part that changed so much that its cuts may be in the wrong place. Sizes in mm.
struct UnsurePart
{
    std::string         link_id, mesh_file;
    std::vector<double> size_before, size_after; // x, y, z; size_after is empty when the part was not found in the new mesh
    double              stayed = -1;             // share of the old surface that is still there; < 0: not known
    std::string         message, code;           // what is unsure, for the user; code: after "apply" the app asks the user something itself
};
// Instead of apply_result_message(), when the user has to decide first. Nothing has changed then.
nlohmann::json question_message(const std::string &project, const std::vector<MovedPart> &parts);
nlohmann::json question_message(const std::string &project, const std::vector<UnsurePart> &parts);

nlohmann::json theme_message(bool dark);

// The script that hands a message to the page.
std::string deliver_script(const nlohmann::json &message);

// True for pages of the engine itself, the only ones that may stay in the tab and send messages.
bool is_engine_page(const std::string &url, unsigned short port);
// True for https pages of onshape.com and its subdomains.
bool is_onshape_page(const std::string &url);

} // namespace Onslicer

#endif
