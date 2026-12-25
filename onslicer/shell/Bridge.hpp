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
    std::vector<AddedPart>    parts;
    std::string               one_object;         // AddParts: name of the object for all parts; empty: one object per part
    std::string               level, title, text; // Notify
    int                        count = 0;         // UpdatesAvailable
    std::map<std::string, int> projects;          // the same per project file
    std::string               url, cookie;        // WebCheck
};

// Never throws. A message that asks for something the page may not ask for is Invalid.
HostMessage parse_host_message(const std::string &text);

struct LinkOutcome
{
    std::string link_id;
    std::string status; // see host.applyResult
    std::string error;
};

nlohmann::json result_message(const std::string &id, bool ok, const std::string &error = {});
// The answer to host.ready: lists the messages that this version of the app acts on.
nlohmann::json ready_message(const std::string &id);
nlohmann::json project_changed_message(const std::string &path, const std::string &project_id, bool dirty);
nlohmann::json apply_result_message(const std::string &project, const std::vector<LinkOutcome> &results);
nlohmann::json theme_message(bool dark);

// The script that hands a message to the page.
std::string deliver_script(const nlohmann::json &message);

// True for pages of the engine itself, the only ones that may stay in the tab and send messages.
bool is_engine_page(const std::string &url, unsigned short port);
// True for https pages of onshape.com and its subdomains.
bool is_onshape_page(const std::string &url);

} // namespace Onslicer

#endif
