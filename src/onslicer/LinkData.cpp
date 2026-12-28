#include "LinkData.hpp"

#include "Centers.hpp"
#include "Files.hpp"
#include "Project.hpp"

#include "libslic3r/onslicer/RecutLinks.hpp" // MaxLinks

#include <algorithm>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <ctime>
#include <set>

using namespace Slic3r;

namespace Onslicer {

const char *const ProjectIdName = "OnslicerProjectId";

static const std::string Schema = "onslicer.link/";

Json triangle_set(const std::string &mesh_file)
{
    load_mesh_file(mesh_file); // says what is wrong
    return Slic3r::Recut::mesh_fingerprint(mesh_file);
}

static std::string text_at(const Json &object, const char *key)
{
    const auto it = object.is_object() ? object.find(key) : object.end();
    return object.is_object() && it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

static const Json &child(const Json &object, const char *key)
{
    static const Json none;
    return object.is_object() && object.contains(key) ? object.at(key) : none;
}

// Gives an object under the key, also when there is null or nothing.
static Json &object_at(Json &object, const char *key)
{
    Json &out = object[key];
    if (!out.is_object())
        out = Json::object();
    return out;
}

LinkData::LinkData(const std::string &text)
{
    if (text.empty())
        return;
    m_data = parse_json(text);
    if (m_data.is_discarded())
        throw Error("the link data is not JSON, too long or nested too deeply");
    const std::string schema = text_at(m_data, "schema");
    if (schema.compare(0, Schema.size(), Schema) != 0)
        return;
    if (schema != Schema + "1")
        throw Error("the link data was made by a newer version: " + schema);
    m_managed = true;
    if (!m_data.contains("links"))
        return;
    if (!m_data["links"].is_array())
        throw Error("the links in the link data are not a list");
    if (const size_t count = m_data["links"].size(); count > Recut::MaxLinks)
        throw TooManyLinks("the link data has " + std::to_string(count) + " links, and a project can have " + std::to_string(Recut::MaxLinks) + " of them");
    std::set<std::string> ids, files;
    for (const Json &l : m_data["links"]) {
        const std::string id = text_at(l, "id");
        // It becomes part of a file name.
        if (id.empty() || !std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }))
            throw Error("a link has no usable id");
        // Parts and recorded cuts are found by these names.
        const std::string file = boost::algorithm::to_lower_copy(text_at(l, "mesh_file"));
        if (!ids.insert(id).second || (!file.empty() && !files.insert(file).second))
            throw Error("two links have the same id or the same mesh file: " + id);
    }
}

std::string LinkData::project_id() const { return m_managed ? text_at(m_data, "project_id") : std::string(); }

int LinkData::find_bound(const std::string &guid) const
{
    if (!m_managed || guid.empty())
        return -1;
    const Json &links = child(m_data, "links");
    for (size_t i = 0; i < links.size(); ++i) {
        const Json &bind = child(links[i], "bind");
        for (const Json &bound : child(bind, "guids"))
            if (bound.is_string() && boost::algorithm::iequals(bound.get<std::string>(), guid))
                return int(i);
        for (const Json &piece : child(bind, "pieces"))
            if (boost::algorithm::iequals(text_at(piece, "guid"), guid))
                return int(i);
    }
    return -1;
}

int LinkData::find(const Part &part) const
{
    if (const auto assigned = m_assigned.find(&part); assigned != m_assigned.end())
        return assigned->second;
    if (const int bound = find_bound(part.uuid); bound >= 0)
        return bound;
    return is_left_out(part) ? -1 : find_file(part.name);
}

void LinkData::leave_out(const Part &part) { m_left_out.insert(&part); }
bool LinkData::is_left_out(const Part &part) const { return m_left_out.count(&part) > 0; }
void LinkData::assign(const Part &part, int link)
{
    m_left_out.erase(&part);
    m_assigned[&part] = link;
}

void LinkData::add_guid(int link, const std::string &guid)
{
    Json &list = object_at(this->link(link), "bind")["guids"];
    if (!list.is_array())
        list = Json::array();
    if (std::find(list.begin(), list.end(), Json(guid)) == list.end())
        list.push_back(guid);
}

bool LinkData::has_known_a_part(int link) const
{
    const Json &bind = child(m_data.at("links").at(size_t(link)), "bind");
    const auto  any  = [&bind](const char *key) { return child(bind, key).is_array() && !child(bind, key).empty(); };
    return any("guids") || any("pieces");
}

void LinkData::set_left(int link, const Json &pieces)
{
    Json &bind = object_at(this->link(link), "bind");
    if (pieces.empty())
        bind.erase("left");
    else
        bind["left"] = pieces;
}
const Json &LinkData::left(int link) const { return child(child(m_data.at("links").at(size_t(link)), "bind"), "left"); }

int LinkData::find_file(const std::string &mesh_file) const
{
    const Json &links = child(m_data, "links");
    if (m_managed && !mesh_file.empty())
        for (size_t i = 0; i < links.size(); ++i)
            if (boost::algorithm::iequals(text_at(links[i], "mesh_file"), mesh_file))
                return int(i);
    return -1;
}

int LinkData::find_key(const std::string &id_or_mesh_file) const
{
    for (int i = 0; i < count(); ++i)
        if (id(i) == id_or_mesh_file)
            return i;
    return find_file(id_or_mesh_file);
}

std::string LinkData::id(int link) const { return link < 0 ? std::string() : text_at(m_data.at("links").at(size_t(link)), "id"); }

std::string LinkData::source_entry(int link) const { return link < 0 ? std::string() : text_at(child(m_data.at("links").at(size_t(link)), "applied"), "src_entry"); }

std::string LinkData::mesh_file(int link) const { return link < 0 ? std::string() : text_at(m_data.at("links").at(size_t(link)), "mesh_file"); }

Json LinkData::applied_fingerprint(int link) const { return link < 0 ? Json() : child(child(m_data.at("links").at(size_t(link)), "applied"), "fp"); }

std::string LinkData::new_source_entry(int link) const { return "Auxiliaries/Onshape/src/" + id(link) + ".stl"; }

std::map<std::string, int> LinkData::by_id() const
{
    std::map<std::string, int> out;
    for (int i = 0; i < count(); ++i)
        out.emplace(id(i), i);
    return out;
}

bool LinkData::inherit_source_entries(const LinkData &before)
{
    bool       any  = false;
    const auto olds = before.by_id();
    for (int i = 0; i < count(); ++i)
        if (const auto old = olds.find(id(i)); old != olds.end() && source_entry(i).empty() && !before.source_entry(old->second).empty()) {
            object_at(link(i), "applied")["src_entry"] = before.source_entry(old->second);
            any                                        = true;
        }
    return any;
}

bool LinkData::inherit_binding(const LinkData &before)
{
    bool       any  = false;
    const auto olds = before.by_id();
    for (int i = 0; i < count(); ++i) {
        const auto old = olds.find(id(i));
        if (old == olds.end())
            continue;
        const Json &bind = child(before.m_data.at("links").at(size_t(old->second)), "bind");
        if (!bind.is_object())
            continue;
        if (!link(i).contains("bind")) {
            link(i)["bind"] = bind;
            any             = true;
            continue;
        }
        if (!link(i)["bind"].is_object())
            continue;
        for (const auto &[key, value] : bind.items())
            if (key != "guids" && key != "pieces" && key != "object_names" && !link(i)["bind"].contains(key)) {
                link(i)["bind"][key] = value;
                any                  = true;
            }
    }
    return any;
}

bool LinkData::adopt_source_entries(const LinkData &before, const std::vector<std::string> &entries)
{
    bool                               any  = false;
    const auto                         olds = before.by_id();
    std::map<std::string, std::string> stored; // by the name in lower case, the first one counts
    for (const std::string &entry : entries)
        stored.emplace(boost::algorithm::to_lower_copy(entry), entry);
    for (int i = 0; i < count(); ++i) {
        const std::string file = mesh_file(i); // no other link has it
        if (olds.count(id(i)) || !source_entry(i).empty() || file.empty())
            continue;
        if (const auto entry = stored.find(boost::algorithm::to_lower_copy(SourcesFolder + file)); entry != stored.end()) {
            object_at(link(i), "applied")["src_entry"] = entry->second;
            any                                        = true;
        }
    }
    return any;
}

static std::string utc_now()
{
    char              text[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    return text;
}

void LinkData::set_applied(int link, const Json &fingerprint, const Vec3d &center, const std::string &source_entry, const std::string &by, bool forget_revision)
{
    Json &applied = object_at(this->link(link), "applied");
    if (forget_revision) {
        for (const char *key : { "sig", "sig16", "mid", "exported_at" })
            applied[key] = nullptr;
        applied["applied_at"] = utc_now();
        applied["by"]         = by;
    }
    // A caller that knows the revision may leave these two to us.
    if (text_at(applied, "applied_at").empty())
        applied["applied_at"] = utc_now();
    if (text_at(applied, "by").empty())
        applied["by"] = by;
    applied["cad_center"] = to_json(center);
    applied["fp"]         = fingerprint;
    applied["src_entry"]  = source_entry.empty() ? Json() : Json(source_entry);
}

void LinkData::restore(int link, const LinkData &before)
{
    const int old = before.find_key(id(link));
    if (old >= 0)
        this->link(link) = before.m_data.at("links").at(size_t(old));
    else
        for (const char *key : { "sig", "sig16", "mid", "exported_at", "applied_at", "by" })
            object_at(this->link(link), "applied")[key] = nullptr;
}

void LinkData::bind(int link, const std::vector<PartRef> &parts)
{
    Json guids = Json::array(), names = Json::array();
    for (const PartRef &p : parts) {
        if (!p.guid.empty() && std::find(guids.begin(), guids.end(), Json(p.guid)) == guids.end())
            guids.push_back(p.guid);
        if (std::find(names.begin(), names.end(), Json(p.name)) == names.end())
            names.push_back(p.name);
    }
    Json &bind           = object_at(this->link(link), "bind");
    bind["guids"]        = guids;
    if (!names.empty() || !bind.contains("object_names"))
        bind["object_names"] = names;
    if (!bind.contains("pieces"))
        bind["pieces"] = Json::array();
}

void LinkData::bind_pieces(int link, const Json &pieces) { object_at(this->link(link), "bind")["pieces"] = pieces; }

} // namespace Onslicer
