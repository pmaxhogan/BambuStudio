#include "Bridge.hpp"

#include <stdexcept>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/path.hpp>

namespace Onslicer {

using json = nlohmann::json;

static const int    VERSION       = 1;
static const size_t MAX_TEXT      = 500;
static const int    MAX_COUNT     = 100000;
static const char  *TEMPLATE_NAME = "onslicer-template.3mf"; // the only file the page may have written
static const char  *CHECK_COOKIE  = "aws-waf-token"; // the only cookie the page may ask for

static std::string text_field(const json &payload, const char *name)
{
    const auto field = payload.find(name);
    if (field == payload.end() || !field->is_string())
        throw std::runtime_error(std::string("missing text: ") + name);
    return field->get<std::string>();
}

static std::string file_field(const json &payload, const char *name, const char *extension)
{
    const std::string             text = text_field(payload, name);
    const boost::filesystem::path path(text);
    if (!path.is_absolute() || !boost::iequals(path.extension().string(), extension) || text.find('\0') != std::string::npos)
        throw std::runtime_error(std::string("not an absolute path of a ") + extension + " file: " + name);
    for (const auto &part : path)
        if (part == "..")
            throw std::runtime_error(std::string("not a plain path: ") + name);
    return text;
}

static json object_field(const json &payload, const char *name)
{
    const auto field = payload.find(name);
    if (field == payload.end() || !field->is_object())
        throw std::runtime_error(std::string("missing object: ") + name);
    return *field;
}

static const json &list_field(const json &payload, const char *name)
{
    const auto field = payload.find(name);
    if (field == payload.end() || !field->is_array() || field->empty())
        throw std::runtime_error(std::string("missing list: ") + name);
    for (const json &item : *field)
        if (!item.is_object())
            throw std::runtime_error(std::string("not an object in ") + name);
    return *field;
}

static bool is_null(const json &payload, const char *name) { return !payload.contains(name) || payload[name].is_null(); }

static int number_field(const json &payload, const char *name, int least, int most)
{
    const auto field = payload.find(name);
    if (field == payload.end() || !field->is_number_integer() || *field < least || *field > most)
        throw std::runtime_error(std::string("missing number: ") + name);
    return field->get<int>();
}

static std::string choice_field(const json &payload, const char *name, const char *one, const char *other)
{
    if (is_null(payload, name))
        return {};
    const std::string value = text_field(payload, name);
    if (value != one && value != other)
        throw std::runtime_error(std::string("unknown answer: ") + name);
    return value;
}

static void read_payload(const std::string &type, const json &payload, HostMessage &message)
{
    if (type == "host.ready")
        message.type = HostMessage::Ready;
    else if (type == "host.focus")
        message.type = HostMessage::Focus;
    else if (type == "host.openProject") {
        message.path = file_field(payload, "path", ".3mf");
        message.type = HostMessage::OpenProject;
    } else if (type == "host.saveTemplate") {
        message.path = file_field(payload, "path", ".3mf");
        if (boost::filesystem::path(message.path).filename() != TEMPLATE_NAME)
            throw std::runtime_error(std::string("the file must be named ") + TEMPLATE_NAME);
        message.type = HostMessage::SaveTemplate;
    } else if (type == "host.reloadLinked") {
        message.path = file_field(payload, "projectPath", ".3mf");
        for (const json &update : list_field(payload, "updates"))
            message.updates.push_back({ text_field(update, "linkId"), is_null(update, "oldFile") ? std::string() : file_field(update, "oldFile", ".stl"),
                                        file_field(update, "newFile", ".stl"), object_field(update, "link") });
        if (!is_null(payload, "answers")) {
            const json answers          = object_field(payload, "answers");
            message.answers.when_moved  = choice_field(answers, "whenMoved", "stay", "follow");
            message.answers.when_unsure = choice_field(answers, "whenUnsure", "apply", "skip");
        }
        message.type = HostMessage::ReloadLinked;
    } else if (type == "host.addParts") {
        message.path = file_field(payload, "projectPath", ".3mf");
        for (const json &part : list_field(payload, "parts")) {
            text_field(object_field(part, "link"), "id");
            message.parts.push_back({ file_field(part, "file", ".stl"), is_null(part, "copies") ? 1 : number_field(part, "copies", 1, 1000), object_field(part, "link") });
        }
        if (!is_null(payload, "oneObject"))
            message.one_object = text_field(payload, "oneObject");
        message.type = HostMessage::AddParts;
    } else if (type == "host.notify") {
        message.level = text_field(payload, "level");
        message.title = text_field(payload, "title");
        message.text  = text_field(payload, "text");
        if (message.level != "info" && message.level != "warning" && message.level != "error")
            throw std::runtime_error("unknown level");
        if (message.title.size() > MAX_TEXT || message.text.size() > MAX_TEXT)
            throw std::runtime_error("text is too long");
        message.type = HostMessage::Notify;
    } else if (type == "host.updatesAvailable") {
        message.count = number_field(payload, "count", 0, MAX_COUNT);
        if (payload.contains("projects") && !payload["projects"].empty())
            for (const json &project : list_field(payload, "projects"))
                message.projects[file_field(project, "path", ".3mf")] = number_field(project, "count", 0, MAX_COUNT);
        message.type  = HostMessage::UpdatesAvailable;
    } else if (type == "host.webCheck") {
        message.url    = text_field(payload, "url");
        message.cookie = text_field(payload, "cookie");
        if (!is_onshape_page(message.url))
            throw std::runtime_error("not a page of onshape.com");
        if (message.cookie != CHECK_COOKIE)
            throw std::runtime_error("not the cookie of the check");
        message.type = HostMessage::WebCheck;
    } else
        throw std::runtime_error("unknown type");
}

bool parse_update_count(const std::string &text, UpdateCount &count)
{
    const json root = json::parse(text, nullptr, false);
    if (!root.is_object())
        return false;
    try {
        count.total    = number_field(root, "updatesAvailable", 0, MAX_COUNT);
        count.to_front = root.contains("toFront") ? number_field(root, "toFront", 0, MAX_COUNT) : 0;
        count.projects.clear();
        if (root.contains("perProject") && !root["perProject"].empty())
            for (const json &project : list_field(root, "perProject"))
                count.projects[file_field(project, "path", ".3mf")] = number_field(project, "count", 0, MAX_COUNT);
    } catch (const std::exception &) {
        return false;
    }
    return true;
}

HostMessage parse_host_message(const std::string &text)
{
    HostMessage message;
    const json  root = json::parse(text, nullptr, false);
    if (!root.is_object()) {
        message.error = "not a JSON object";
        return message;
    }
    try {
        // The id first, so that a bad message can be answered.
        if (root.contains("id") && root["id"].is_string())
            message.id = root["id"].get<std::string>();
        if (!root.contains("v") || root["v"] != VERSION)
            throw std::runtime_error("unknown version");
        const json payload = root.value("payload", json::object());
        if (!payload.is_object())
            throw std::runtime_error("payload is not an object");
        read_payload(text_field(root, "type"), payload, message);
    } catch (const std::exception &problem) {
        const std::string id = message.id;
        message              = {};
        message.id           = id;
        message.error        = problem.what();
    }
    return message;
}

static json host_message(const char *type) { return { { "v", VERSION }, { "type", type } }; }

json result_message(const std::string &id, bool ok, const std::string &error)
{
    json message  = host_message("host.result");
    message["id"] = id;
    message["ok"] = ok;
    if (!ok)
        message["error"] = error;
    return message;
}

json ready_message(const std::string &id, bool parts)
{
    json message       = result_message(id, true);
    message["methods"] = { "host.openProject", "host.saveTemplate", "host.notify", "host.focus", "host.updatesAvailable", "host.webCheck" };
    if (parts) {
        message["methods"].push_back("host.reloadLinked");
        message["methods"].push_back("host.addParts");
    }
    return message;
}

json project_changed_message(const std::string &path, const std::string &project_id, bool dirty)
{
    json message       = host_message("host.projectChanged");
    message["payload"] = { { "path", path.empty() ? json() : json(path) }, { "projectId", project_id.empty() ? json() : json(project_id) }, { "dirty", dirty } };
    return message;
}

json apply_result_message(const std::string &project, const std::vector<LinkOutcome> &results)
{
    json list = json::array();
    for (const LinkOutcome &result : results)
        list.push_back({ { "linkId", result.link_id },
                         { "ok", result.status == "updated" || result.status == "unchanged" },
                         { "status", result.status },
                         { "error", result.error },
                         { "warnings", result.warnings },
                         { "code", result.code } });
    json message       = host_message("host.applyResult");
    message["payload"] = { { "projectPath", project }, { "results", list } };
    return message;
}

static json question(const std::string &project, const char *kind, json parts)
{
    json message                   = apply_result_message(project, {});
    message["payload"]["question"] = { { "kind", kind }, { "parts", std::move(parts) } };
    return message;
}

json question_message(const std::string &project, const std::vector<MovedPart> &parts)
{
    json list = json::array();
    for (const MovedPart &part : parts)
        list.push_back({ { "linkId", part.link_id }, { "meshFile", part.mesh_file }, { "cut", part.cut }, { "stay", part.stay }, { "follow", part.follow } });
    return question(project, "moved", std::move(list));
}

json question_message(const std::string &project, const std::vector<UnsurePart> &parts)
{
    json list = json::array();
    for (const UnsurePart &part : parts)
        list.push_back({ { "linkId", part.link_id },
                         { "meshFile", part.mesh_file },
                         { "sizeBefore", part.size_before },
                         { "sizeAfter", part.size_after },
                         { "stayed", part.stayed < 0 ? json() : json(part.stayed) } });
    return question(project, "unsure", std::move(list));
}

json theme_message(bool dark)
{
    json message       = host_message("host.theme");
    message["payload"] = { { "dark", dark } };
    return message;
}

std::string deliver_script(const json &message)
{
    return "window.onslicerHost&&window.onslicerHost.receive(" + message.dump(-1, ' ', true, json::error_handler_t::replace) + ");";
}

bool is_engine_page(const std::string &url, unsigned short port)
{
    return port != 0 && boost::starts_with(url, "http://127.0.0.1:" + std::to_string(port) + "/");
}

bool is_onshape_page(const std::string &url)
{
    const std::string scheme = "https://";
    if (!boost::istarts_with(url, scheme))
        return false;
    std::string host = url.substr(scheme.size(), url.find_first_of("/?#", scheme.size()) - scheme.size());
    boost::to_lower(host);
    if (host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") != std::string::npos) // also no user name and no port
        return false;
    return host == "onshape.com" || boost::ends_with(host, ".onshape.com");
}

} // namespace Onslicer
