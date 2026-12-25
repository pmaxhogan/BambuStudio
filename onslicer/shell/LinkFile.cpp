#include "LinkFile.hpp"

#include <set>

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>

#include <nlohmann/json.hpp>

namespace Onslicer {

using json = nlohmann::json;

boost::filesystem::path link_file(const boost::filesystem::path &auxiliaries) { return auxiliaries / "Onshape" / "link.json"; }

std::string read_project_id(const boost::filesystem::path &link_file, const std::string &last)
{
    boost::nowide::ifstream   file(link_file.string(), std::ios::binary);
    boost::system::error_code ec;
    if (boost::filesystem::exists(link_file, ec) && (!file || !boost::filesystem::is_regular_file(link_file, ec)))
        return last;
    const json data = file ? json::parse(file, nullptr, false) : json();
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
        const json data = json::parse(link_data, nullptr, false);
        if (text_at(data, "schema") != "onslicer.link/1" || !data.contains("links") || !data["links"].is_array())
            return {};
        links = data["links"];
    }
    return json{ { "links", links }, { "withoutPart", without_part } }.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool drop_replaced_links(const boost::filesystem::path &link_file, const std::vector<std::string> &new_entries, const std::function<bool(const std::string &)> &has_part)
{
    std::set<std::string> keys, ids;
    for (const std::string &text : new_entries) {
        const json entry = json::parse(text, nullptr, false);
        keys.insert(text_at(entry, "request_key"));
        ids.insert(text_at(entry, "id"));
    }
    keys.erase(std::string());
    if (keys.empty())
        return false;

    json data;
    {
        boost::nowide::ifstream file(link_file.string(), std::ios::binary);
        data = file ? json::parse(file, nullptr, false) : json();
    }
    if (text_at(data, "schema") != "onslicer.link/1" || !data.contains("links") || !data["links"].is_array())
        return false;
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
        return false;
    links = std::move(kept);
    boost::nowide::ofstream file(link_file.string(), std::ios::binary | std::ios::trunc);
    file << data.dump(2, ' ', false, json::error_handler_t::replace) << '\n';
    return bool(file.flush());
}

} // namespace Onslicer
