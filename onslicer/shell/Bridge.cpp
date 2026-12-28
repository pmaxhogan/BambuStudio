#include "Bridge.hpp"

#include <algorithm>

#include <stdexcept>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>

#include "libslic3r/onslicer/Json.hpp"

namespace Onslicer {

using json = nlohmann::json;
using Slic3r::Recut::parse_json;

static const int    VERSION       = 1;
static const size_t MAX_TEXT      = 500;
static const int    MAX_COUNT     = 100000;
static const size_t MAX_NAME      = 200; // bytes
static const char  *TEMPLATE_NAME = "onslicer-template.3mf"; // the only file the page may have written
static const char  *CHECK_COOKIE  = "aws-waf-token"; // the only cookie the page may ask for

static std::string text_field(const json &payload, const char *name)
{
    const auto field = payload.find(name);
    if (field == payload.end() || !field->is_string())
        throw std::runtime_error(std::string("missing text: ") + name);
    return field->get<std::string>();
}

bool has_line_or_control_character(const std::string &text)
{
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x20 || c == 0x7f)
            return true;
        // U+2028 and U+2029, line and paragraph separator
        if (c == 0xe2 && text.compare(i + 1, 1, "\x80") == 0 && (text.compare(i + 2, 1, "\xa8") == 0 || text.compare(i + 2, 1, "\xa9") == 0))
            return true;
    }
    return false;
}

// Names are one line of plain text.
static void check_name(const std::string &text, const char *what)
{
    if (has_line_or_control_character(text))
        throw std::runtime_error(std::string("a name has a control character: ") + what);
    if (text.size() > MAX_NAME)
        throw std::runtime_error(std::string("a name is too long: ") + what);
}

// Every text in the entry for link.json. Its names have the same limit as other names.
static void check_texts(const json &value, const std::string &key)
{
    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        if (key == "name" || boost::ends_with(key, "_name") || boost::ends_with(key, "Name"))
            check_name(text, key.c_str());
        else if (has_line_or_control_character(text))
            throw std::runtime_error("a text in the link has a control character: " + key);
    } else if (value.is_object()) {
        for (auto item = value.begin(); item != value.end(); ++item)
            check_texts(*item, item.key());
    } else if (value.is_array())
        for (const json &item : value)
            check_texts(item, key);
}

static std::string path_field(const json &payload, const char *name, const char *extension)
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

// A path that the app opens or writes, not only compares.
static std::string file_field(const json &payload, const char *name, const char *extension)
{
    const std::string text = path_field(payload, name, extension);
    if (text.size() > 1 && (text[0] == '/' || text[0] == '\\') && (text[1] == '/' || text[1] == '\\')) // another computer, or a device
        throw std::runtime_error(std::string("not a path on this computer: ") + name);
    if (has_line_or_control_character(text))
        throw std::runtime_error(std::string("a path has a control character: ") + name);
    check_name(boost::filesystem::path(text).stem().string(), name);
    return text;
}

static json object_field(const json &payload, const char *name)
{
    const auto field = payload.find(name);
    if (field == payload.end() || !field->is_object())
        throw std::runtime_error(std::string("missing object: ") + name);
    return *field;
}

static json link_field(const json &payload, const char *name)
{
    const json link = object_field(payload, name);
    check_texts(link, {});
    return link;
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
                                        file_field(update, "newFile", ".stl"), link_field(update, "link") });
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
            message.parts.push_back({ file_field(part, "file", ".stl"), is_null(part, "copies") ? 1 : number_field(part, "copies", 1, 1000), link_field(part, "link") });
        }
        if (!is_null(payload, "oneObject"))
            message.one_object = text_field(payload, "oneObject");
        check_name(message.one_object, "oneObject");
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
                message.projects[path_field(project, "path", ".3mf")] = number_field(project, "count", 0, MAX_COUNT);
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
    const json root = parse_json(text);
    if (!root.is_object())
        return false;
    try {
        count.total    = number_field(root, "updatesAvailable", 0, MAX_COUNT);
        count.to_front = root.contains("toFront") ? number_field(root, "toFront", 0, MAX_COUNT) : 0;
        count.projects.clear();
        if (root.contains("perProject") && !root["perProject"].empty())
            for (const json &project : list_field(root, "perProject"))
                count.projects[path_field(project, "path", ".3mf")] = number_field(project, "count", 0, MAX_COUNT);
    } catch (const std::exception &) {
        return false;
    }
    return true;
}

namespace {

// Finds "id" at the top level of a text and builds no value, so the text may be as deep and as long as it likes. The parser of
// nlohmann goes through a text without calling itself.
class FindId : public nlohmann::json_sax<json>
{
public:
    std::string id;

    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(number_integer_t) override { return true; }
    bool number_unsigned(number_unsigned_t) override { return true; }
    bool number_float(number_float_t, const string_t &) override { return true; }
    bool binary(binary_t &) override { return true; }
    bool string(string_t &value) override
    {
        if (!m_is_id)
            return true;
        id = value;
        return false; // enough
    }
    bool key(string_t &name) override { m_is_id = m_depth == 1 && name == "id"; return true; }
    bool start_object(std::size_t) override { return start(true); }
    bool start_array(std::size_t) override { return start(false); }
    bool end_object() override { --m_depth; return true; }
    bool end_array() override { --m_depth; return true; }
    bool parse_error(std::size_t, const std::string &, const nlohmann::detail::exception &) override { return false; }

private:
    bool start(bool object)
    {
        m_is_id = false; // the value of this key is no text
        return ++m_depth > 1 || object;
    }

    size_t m_depth = 0;
    bool   m_is_id = false; // only for a key at the top; each value that is a list or an object clears it
};

} // namespace

HostMessage parse_host_message(const std::string &text)
{
    HostMessage message;
    const json  root = parse_json(text);
    if (!root.is_object()) {
        FindId find; // the page waits for an answer to a message that is too deep or too long, too
        json::sax_parse(text, &find);
        message.id    = find.id;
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

std::vector<LinkOutcome> outcome_for_all(const HostMessage &message, const std::string &status, const std::string &error, const std::string &code)
{
    std::vector<LinkOutcome> out;
    for (const auto &update : message.updates)
        out.push_back({ update.link_id, status, error, {}, code });
    for (const auto &part : message.parts)
        out.push_back({ part.link.value("id", std::string()), status, error, {}, code });
    return out;
}

const std::vector<std::string> &link_statuses()
{
    static const std::vector<std::string> all = { "updated", "unchanged", "declined", "refused", "notFound", "failed", "left-in-part" };
    return all;
}

json apply_result_message(const std::string &project, const std::vector<LinkOutcome> &results)
{
    // A page that does not know a status shows the error, and without one the bare word. Only the user's own "no" needs none.
    const auto error = [](const LinkOutcome &result) {
        const bool needs_none = result.status == "updated" || result.status == "unchanged" || result.status == "declined";
        return !result.error.empty() || needs_none ? result.error : "Something went wrong in the Onshape tab, and the last action did not finish.";
    };
    json list = json::array();
    for (const LinkOutcome &result : results)
        list.push_back({ { "linkId", result.link_id },
                         { "ok", result.status == "updated" || result.status == "unchanged" },
                         { "status", result.status },
                         { "error", error(result) },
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
                         { "stayed", part.stayed < 0 ? json() : json(part.stayed) },
                         { "message", part.message },
                         { "code", part.code } });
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

bool is_inside(const std::string &file, const std::string &folder)
{
    namespace fs = boost::filesystem;
    boost::system::error_code ec;
    if (folder.empty() || !fs::path(folder).is_absolute())
        return false;
    // A file that is missing is still in its folder, so that the user reads that it is missing.
    fs::path path = fs::path(file);
    path          = fs::exists(fs::symlink_status(path, ec)) ? fs::canonical(path, ec) : fs::canonical(path.parent_path(), ec) / path.filename();
    if (ec)
        return false;
    const fs::path relative = path.lexically_relative(fs::canonical(folder, ec));
    return !ec && !relative.empty() && relative != "." && *relative.begin() != "..";
}

std::string usable_old_file(const std::string &file, const std::vector<std::string> &folders)
{
    boost::system::error_code ec;
    const bool                usable = !file.empty() && boost::filesystem::is_regular_file(file, ec) &&
                        std::any_of(folders.begin(), folders.end(), [&file](const std::string &folder) { return is_inside(file, folder); });
    return usable ? file : std::string();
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
