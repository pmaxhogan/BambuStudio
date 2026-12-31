#include "LinkFile.hpp"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <optional>
#include <set>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>

#include "PlainLog.hpp"
#include "WholeFile.hpp"
#include "libslic3r/onslicer/Json.hpp"

namespace Onslicer {

using json = nlohmann::json;
using Slic3r::Recut::parse_json;

boost::filesystem::path link_file(const boost::filesystem::path &auxiliaries) { return auxiliaries / "Onshape" / "link.json"; }

// Discarded when there is no file or it makes no sense.
static json parse(std::istream &file) { return parse_json(std::string(std::istreambuf_iterator<char>(file), {})); }

std::string read_project_id(const boost::filesystem::path &link_file, const std::string &last)
{
    boost::nowide::ifstream   file(link_file.string(), std::ios::binary);
    boost::system::error_code ec;
    if (boost::filesystem::exists(link_file, ec) && (!file || !boost::filesystem::is_regular_file(link_file, ec)))
        return last;
    const json data = parse(file);
    if (!data.is_object())
        return {};
    const auto schema = data.find("schema");
    const auto id     = data.find("project_id");
    if (schema == data.end() || *schema != "onslicer.link/1" || id == data.end() || !id->is_string())
        return {};
    return id->get<std::string>();
}

static std::string text_at(const json &object, const char *key)
{
    const auto it = object.is_object() ? object.find(key) : object.end();
    return object.is_object() && it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string current_links(const std::string &link_data, const std::vector<std::string> &without_part)
{
    json links = json::array();
    if (!link_data.empty()) {
        const json data = parse_json(link_data);
        if (text_at(data, "schema") != "onslicer.link/1" || (data.contains("links") && (!data["links"].is_array() || data["links"].size() > MaxLinks)))
            return {};
        if (data.contains("links")) // libslic3r/onslicer/RecutLinks.cpp takes a file without them too
            links = data["links"];
    }
    return json{ { "links", links }, { "withoutPart", without_part } }.dump(-1, ' ', false, json::error_handler_t::replace);
}

LinkTrouble link_trouble(bool readable, const std::string &link_data, const std::string &links)
{
    if (readable && !links.empty())
        return LinkTrouble::None;
    static const std::string NAME = "onslicer.link/";
    const std::string        schema  = readable ? text_at(parse_json(link_data), "schema") : std::string();
    const std::string        version = boost::algorithm::starts_with(schema, NAME) ? schema.substr(NAME.size()) : std::string();
    const bool               number  = !version.empty() && version[0] != '0' && version.find_first_not_of("0123456789") == std::string::npos;
    return number && version != "1" ? LinkTrouble::NewerVersion : LinkTrouble::NotReadable;
}

std::string link_trouble_key(LinkTrouble trouble, const std::string &project, const std::string &link_data)
{
    return std::to_string(int(trouble)) + "\n" + project + "\n" + link_data;
}

static std::atomic<size_t> s_noes_read { 0 };
size_t noes_read() { return s_noes_read; }

// Which parts belong to a link: the program writes these three anew for the parts that it adds.
static bool is_about_parts(const std::string &key) { return key == "guids" || key == "pieces" || key == "object_names"; }

// Equal for the same value; guids may be written in either case.
static json key_of(const json &value)
{
    ++s_noes_read;
    return value.is_string() ? json(boost::algorithm::to_upper_copy(value.get<std::string>())) : value;
}

// Puts what else `link` has in "bind" into the entry, also fields that this version does not know. A field that the entry has
// stays as it is, but not_this gets the guids that it does not have yet. `known`: what not_this of the entry has, as soon as it is
// needed. The lists can have any length, and many links can go for one entry.
static void take_over_bind(json &entry, const json &link, std::optional<std::set<json>> &known)
{
    if (!entry.is_object() || !link.contains("bind") || !link["bind"].is_object())
        return;
    for (const auto &[key, value] : link["bind"].items()) {
        if (is_about_parts(key))
            continue;
        json &bind = entry["bind"];
        if (!bind.is_object())
            bind = json::object();
        if (!bind.contains(key))
            bind[key] = value;
        else if (json &list = bind[key]; key == "not_this" && list.is_array() && value.is_array()) {
            if (!known) {
                known.emplace();
                for (const json &one : list)
                    known->insert(key_of(one));
            }
            for (const json &one : value)
                if (known->insert(key_of(one)).second)
                    list.push_back(one);
        }
    }
}

Dropped drop_replaced_links(const boost::filesystem::path &link_file, std::vector<std::string> &new_entries, const std::function<bool(const std::string &)> &has_part)
{
    std::set<std::string> keys, ids;
    for (const std::string &text : new_entries) {
        const json entry = parse_json(text);
        keys.insert(text_at(entry, "request_key"));
        ids.insert(text_at(entry, "id"));
    }
    keys.erase(std::string());
    if (keys.empty())
        return Dropped::Nothing;

    json data;
    {
        boost::nowide::ifstream file(link_file.string(), std::ios::binary);
        data = parse(file);
    }
    if (text_at(data, "schema") != "onslicer.link/1" || !data.contains("links") || !data["links"].is_array() || data["links"].size() > MaxLinks)
        return Dropped::Nothing;
    json &links = data["links"];
    const auto replaced = [&](const json &link) {
        const std::string id = text_at(link, "id");
        // An entry with the id of a new one is replaced in place, which keeps the order.
        return !id.empty() && ids.count(id) == 0 && keys.count(text_at(link, "request_key")) != 0 && !has_part(id);
    };
    json kept = json::array();
    for (const json &link : links)
        if (!replaced(link))
            kept.push_back(link);
    if (kept.size() == links.size())
        return Dropped::Nothing;
    std::vector<std::string> entries = new_entries;
    for (std::string &text : entries) {
        json              entry = parse_json(text);
        const std::string key   = text_at(entry, "request_key");
        std::optional<std::set<json>> known;
        for (const json &link : links)
            if (replaced(link) && text_at(link, "request_key") == key)
                take_over_bind(entry, link, known);
        if (!entry.is_discarded())
            text = entry.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    links = std::move(kept);
    // When it is too long also without spaces, nobody could read it again, and undo does not replace a file that it cannot read.
    const std::optional<std::string> text = Slic3r::Recut::json_file_text(data);
    if (!text) {
        plain_log("the link data was not written: it would have more than " + std::to_string(Slic3r::Recut::MaxJsonBytes) + " bytes");
        return Dropped::TooLong;
    }
    if (!write_whole_file(link_file, *text))
        return Dropped::Failed;
    new_entries = std::move(entries);
    return Dropped::Done;
}

} // namespace Onslicer
