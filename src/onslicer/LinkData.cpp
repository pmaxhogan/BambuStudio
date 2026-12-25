#include "LinkData.hpp"

#include "Files.hpp"

#include <algorithm>
#include <array>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <cstring>
#include <ctime>
#include <set>

using namespace Slic3r;

namespace Onslicer {

const char *const ProjectIdName = "OnslicerProjectId";

static const std::string Schema = "onslicer.link/";

std::string triangle_set_hash(const indexed_triangle_set &its)
{
    static_assert(sizeof(float) == 4, "the hash is about the bytes of floats");
    using Bytes = std::array<unsigned char, 36>;
    std::vector<Bytes> rows(its.indices.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        std::array<std::array<unsigned char, 12>, 3> corners;
        for (int k = 0; k < 3; ++k)
            for (int axis = 0; axis < 3; ++axis) {
                uint32_t bits;
                std::memcpy(&bits, &its.vertices[its.indices[i][k]][axis], 4);
                for (int b = 0; b < 4; ++b) // little-endian on every machine
                    corners[size_t(k)][size_t(axis * 4 + b)] = (unsigned char) (bits >> (8 * b));
            }
        const size_t first = size_t(std::min_element(corners.begin(), corners.end()) - corners.begin());
        for (size_t k = 0; k < 3; ++k)
            std::copy(corners[(first + k) % 3].begin(), corners[(first + k) % 3].end(), rows[i].begin() + long(12 * k));
    }
    std::sort(rows.begin(), rows.end());
    std::string data;
    data.reserve(rows.size() * 36);
    for (const Bytes &row : rows)
        data.append(reinterpret_cast<const char *>(row.data()), row.size());
    return sha256(data).substr(0, 32);
}

// The triangles of a binary STL file without any repair, or else what the import makes of the file.
static indexed_triangle_set raw_triangles(const std::string &path)
{
    const std::string data  = read_file(path);
    uint32_t          count = 0;
    for (int b = 0; data.size() > 84 && b < 4; ++b)
        count |= uint32_t((unsigned char) data[size_t(80 + b)]) << (8 * b);
    if (count == 0 || data.size() != 84 + size_t(count) * 50)
        return load_mesh_file(path).its;
    indexed_triangle_set out;
    out.vertices.resize(size_t(count) * 3);
    for (size_t v = 0; v < out.vertices.size(); ++v) {
        for (int axis = 0; axis < 3; ++axis) {
            uint32_t bits = 0;
            for (int b = 0; b < 4; ++b)
                bits |= uint32_t((unsigned char) data[84 + v / 3 * 50 + 12 + v % 3 * 12 + size_t(axis * 4 + b)]) << (8 * b);
            std::memcpy(&out.vertices[v][axis], &bits, 4);
        }
        if (v % 3 == 0)
            out.indices.emplace_back(int(v), int(v + 1), int(v + 2));
    }
    return out;
}

Json triangle_set(const std::string &mesh_file)
{
    const indexed_triangle_set file     = raw_triangles(mesh_file);
    const SourceMesh           imported = load_source(mesh_file);
    std::vector<stl_vertex>    vertices = file.vertices;
    const auto less = [](const stl_vertex &a, const stl_vertex &b) { return std::tie(a.x(), a.y(), a.z()) < std::tie(b.x(), b.y(), b.z()); };
    std::sort(vertices.begin(), vertices.end(), less);
    const auto last = std::unique(vertices.begin(), vertices.end());
    double     area = 0;
    for (const stl_triangle_vertex_indices &t : file.indices) {
        const Vec3d a = file.vertices[t[0]].cast<double>(), b = file.vertices[t[1]].cast<double>(), c = file.vertices[t[2]].cast<double>();
        area += (b - a).cross(c - a).norm() / 2;
    }
    const BoundingBoxf3 box = box_of(file);
    return Json{ { "algo", "tri-set/1" }, { "cad", triangle_set_hash(file) }, { "local", triangle_set_hash(imported.its) }, { "tris", file.indices.size() }, { "verts", size_t(last - vertices.begin()) },
                 { "volume", std::abs(imported.volume) }, { "area", area }, { "bbox_min", to_json(box.min) }, { "bbox_max", to_json(box.max) } };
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
    m_data = Json::parse(text, nullptr, false);
    if (m_data.is_discarded())
        throw Error("the link data is not JSON");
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

int LinkData::find(const PartRef &part) const
{
    if (!m_managed || part.guid.empty())
        return m_managed ? find_file(part.name) : -1;
    const Json &links = child(m_data, "links");
    for (size_t i = 0; i < links.size(); ++i) {
        const Json &bind = child(links[i], "bind");
        for (const Json &guid : child(bind, "guids"))
            if (guid.is_string() && boost::algorithm::iequals(guid.get<std::string>(), part.guid))
                return int(i);
        for (const Json &piece : child(bind, "pieces"))
            if (boost::algorithm::iequals(text_at(piece, "guid"), part.guid))
                return int(i);
    }
    return find_file(part.name);
}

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

bool LinkData::inherit_source_entries(const LinkData &before)
{
    bool any = false;
    for (int i = 0; i < count(); ++i) {
        const std::string id = this->id(i);
        for (int old = 0; old < before.count(); ++old)
            if (source_entry(i).empty() && before.id(old) == id && !before.source_entry(old).empty()) {
                object_at(link(i), "applied")["src_entry"] = before.source_entry(old);
                any = true;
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
