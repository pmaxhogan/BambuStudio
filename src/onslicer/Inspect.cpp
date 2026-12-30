#include "Inspect.hpp"

#include "Centers.hpp"
#include "CutRefresh.hpp"
#include "Files.hpp"
#include "Geometry.hpp"
#include "LinkData.hpp"
#include "MeshLooks.hpp"
#include "Owners.hpp"
#include "OpenProjects.hpp"
#include "Verify.hpp"
#include "Splits.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <set>

using namespace Slic3r;

namespace Onslicer {

static Json settings_json(const std::vector<Setting> &settings, const std::set<std::string> &skip)
{
    Json out = Json::object();
    for (const Setting &s : settings)
        if (!skip.count(s.key))
            out[s.key] = s.value;
    return out;
}

static Json parse_or_text(const std::string &text)
{
    Json out = parse_json(text);
    return out.is_discarded() ? Json(text) : out;
}

static Json file_kind(const Setting *source_file)
{
    if (!source_file || source_file->value.empty())
        return {};
    const std::string &name = source_file->value;
    for (const char *mesh : { ".stl", ".obj", ".amf", ".step", ".stp" })
        if (boost::algorithm::iends_with(name, mesh))
            return "mesh";
    return boost::algorithm::iends_with(name, ".3mf") ? "project" : "other";
}

// Whether the project still has the meshes that its links speak of.
class LinkCheck
{
public:
    LinkCheck(const Project &project, const LinkData &links, MeshLooks &looks) : m_project(project), m_links(links), m_looks(looks), m_states(size_t(links.count())) {}

    void add(int link, const Json &ref, const MeshKey &mesh, const indexed_triangle_set &its, const std::string &hash)
    {
        State &state = m_states[size_t(link)];
        state.parts.push_back(ref);
        const Json &fp = m_links.applied_fingerprint(link);
        if (fp.is_object() && fp.value("local", Json()) == Json(hash))
            return;
        // The app can move vertices by a rounding error when it saves, so the hash alone does not say much.
        state.by = "vertices";
        if (const SourceMesh *source = source_of(link, fp); !source)
            state.unverified = true;
        else if (!m_looks.center_of(mesh, its, *source, {}))
            state.differs = true;
    }
    void add_piece(int link, const Json &ref) { m_states[size_t(link)].pieces.push_back(ref); }

    Json json() const
    {
        Json out = Json::array();
        for (size_t i = 0; i < m_states.size(); ++i) {
            const State      &s     = m_states[i];
            const char *const state = s.parts.empty() ? (s.pieces.empty() ? "no-part" : "only-pieces") : s.differs ? "differs" : s.unverified ? "unverified" : "applied";
            out.push_back(Json{ { "id", m_links.id(int(i)) }, { "mesh_file", m_links.mesh_file(int(i)) }, { "state", state }, { "by", s.parts.empty() || s.unverified ? Json() : Json(s.by) }, { "parts", s.parts }, { "pieces", s.pieces } });
        }
        return out;
    }

private:
    struct State
    {
        Json        parts = Json::array(), pieces = Json::array();
        const char *by = "hash";
        bool        differs = false, unverified = false;
    };

    // The copy of the mesh file, if it is the one that the link speaks of.
    const SourceMesh *source_of(int link, const Json &fp)
    {
        const std::string entry = m_links.source_entry(link);
        const int         index = entry.empty() || !fp.is_object() ? -1 : m_project.zip().find(entry);
        if (index < 0)
            return nullptr;
        auto it = m_cad.find(index);
        if (it == m_cad.end()) {
            const TempFolder  folder;
            const std::string file = folder.path() + "/source.stl";
            write_file(file, m_project.read_kept(entry));
            it = m_cad.emplace(index, triangle_set(file)["cad"]).first;
        }
        return it->second == fp.value("cad", Json()) ? &m_project.kept_mesh(entry) : nullptr;
    }

    const Project                           &m_project;
    const LinkData                          &m_links;
    MeshLooks                               &m_looks;
    std::vector<State>                       m_states;
    std::map<int, Json>                      m_cad; // hashes of the mesh files that the project keeps, by their number in the archive
};

Json inspect(const std::string &path, const InspectOptions &options)
{
    const std::string       hash = sha256(read_file(path));
    const Project           project(path);
    std::vector<SourceMesh> sources;
    for (const std::string &file : options.sources)
        sources.push_back(load_source(file));

    Json out;
    out["schema"] = "onslicer.inspect/1";
    out["path"]   = path;
    out["sha256"] = hash;
    const std::vector<long> pids = open_in(path, options.temp_folders);
    out["open"]    = Json{ { "open", !pids.empty() }, { "pids", pids } };
    out["metadata"] = Json::object();
    for (const Setting &m : project.metadata())
        if (!m.value.empty())
            out["metadata"][m.key] = m.value;

    // Such a project can still be shown, without the text that is too long.
    const Json settings = length_problem(project.zip(), ProjectSettingsEntry).empty() ? parse_json(project.zip().read(ProjectSettingsEntry)) : Json();
    out["presets"]      = Json::object();
    if (settings.is_object())
        for (const char *key : { "printer_settings_id", "print_settings_id", "filament_settings_id", "printer_model", "version" })
            if (const auto value = settings.find(key); value != settings.end())
                out["presets"][key] = *value;

    const std::string link_problem = length_problem(project.zip(), LinkDataEntry), link_text = link_problem.empty() ? read_data(project.zip(), LinkDataEntry) : std::string();
    out["link_data"]               = !link_problem.empty() ? Json(link_problem) : project.zip().has(LinkDataEntry) ? parse_or_text(link_text) : Json();
    // A project from a newer version can still be shown.
    LinkData links;
    try {
        links = LinkData(link_text);
    } catch (const LinkDataLimit &e) {
        out["link_data"] = e.what();
    } catch (const Error &) {
    }
    MeshLooks       looks(project, options.mesh_tolerance);
    const CutRecord cuts = read_cut_record(project);
    CutRecord       record = cuts; // with keys
    const Owners    owners = [&] {
        try {
            return Owners(path, project, record, links, {});
        } catch (const Error &) { // it can still be shown. Then a part is only of the link that lists it.
            for (const Object &object : project.objects())
                for (const Part &part : object.parts)
                    links.leave_out(part);
            LinkData none;
            return Owners(path, project, record, none, {});
        }
    }();
    out["auxiliaries"] = Json::array();
    bool gcode         = false;
    for (const std::string &name : project.zip().names()) {
        if (name.rfind("Auxiliaries/", 0) == 0 && name.back() != '/')
            out["auxiliaries"].push_back(Json{ { "name", name }, { "size", project.zip().size(name) } });
        gcode |= name.size() > 6 && name.compare(name.size() - 6, 6, ".gcode") == 0;
    }
    out["has_gcode"] = gcode;

    out["plates"] = Json::array();
    for (const Plate &plate : project.plates()) {
        Json instances = Json::array();
        for (const auto &[object, instance] : plate.instances)
            instances.push_back(Json{ { "object_id", object }, { "instance", instance } });
        out["plates"].push_back(Json{ { "index", plate.index }, { "name", plate.name }, { "instances", instances } });
    }

    out["cut_record"]    = cuts.present ? Json{ { "readable", cuts.readable }, { "files", cuts.files } } : Json();

    LinkCheck               link_check(project, links, looks);
    const SplitParents      split_parents(project);
    std::map<MeshKey, Mesh> meshes;
    std::map<int, Json>     unclear; // pieces that only the name says something about, by link
    out["objects"] = Json::array();
    for (size_t position = 0; position < project.objects().size(); ++position) {
        const Object &object = project.objects()[position];
        Json          o{ { "id", object.id }, { "position", position }, { "name", object.name } };
        o["cut"]        = object.is_cut() ? Json{ { "id", object.cut_id }, { "check_sum", object.cut_check_sum }, { "connectors_count", object.cut_connectors } } : Json();
        o["connectors"] = Json::array();
        for (const Connector &c : object.connectors)
            o["connectors"].push_back(Json{ { "part", c.part }, { "type", c.type }, { "radius", c.radius }, { "height", c.height }, { "radius_tolerance", c.radius_tolerance }, { "height_tolerance", c.height_tolerance } });
        o["settings"]  = settings_json(object.settings, { "name" });
        o["instances"] = Json::array();
        for (const Instance &i : object.instances)
            o["instances"].push_back(Json{ { "plate", i.plate }, { "printable", i.printable }, { "identify_id", i.identify }, { "transform", to_json(i.transform) } });
        o["parts"] = Json::array();
        for (size_t index = 0; index < object.parts.size(); ++index) {
            const Part &part = object.parts[index];
            auto        mesh = meshes.find(part.mesh);
            if (mesh == meshes.end())
                mesh = meshes.emplace(part.mesh, project.mesh(part.mesh)).first;
            const indexed_triangle_set its   = to_its(mesh->second);
            const PaintCount          &paint = mesh->second.paint;
            const BoundingBoxf3        box   = box_of(its);
            const Fingerprint          print = fingerprint(its);

            Json p{ { "index", index }, { "id", part.id }, { "type", part.type }, { "name", part.name }, { "guid", part.uuid } };
            p["mesh"] = Json{ { "entry", part.mesh.entry }, { "id", part.mesh.id }, { "users", project.users(part.mesh) }, { "vertices", print.vertices }, { "triangles", print.triangles }, { "hash", triangle_set_hash(its) }, { "volume", print.volume }, { "size", to_json(print.size) }, { "box_center", its.vertices.empty() ? Json() : to_json(box.center()) } };
            p["paint"] = Json{ { "supports", paint.supports }, { "seam", paint.seam }, { "color", paint.color }, { "fuzzy_skin", paint.fuzzy_skin }, { "face_property", paint.face_property } };
            Json source = Json::object();
            for (const char *key : { "source_file", "source_object_id", "source_volume_id" })
                if (const Setting *s = part.setting(key))
                    source[std::string(key).substr(7)] = s->value;
            // A name is not a link. The app also puts the name of the project itself here, for pieces of a cut.
            source["file_kind"] = file_kind(part.setting("source_file"));
            const std::optional<Vec3d> stored = stored_center(part);
            // Only a hint: a reload inside the app does not update it.
            source["stored_offset"]   = stored ? to_json(*stored) : Json();
            source["computed_offset"] = Json();
            for (const SourceMesh &s : sources)
                if (is_source_of(s.name, part))
                    if (const std::optional<Vec3d> center = looks.center_of(part.mesh, its, s, stored)) {
                        source["computed_offset"] = to_json(*center);
                        source["computed_from"]   = s.name;
                    }
            if (source["computed_offset"].is_null())
                if (const std::optional<KeptCenter> kept = center_in_project(project, links, part, its, stored, looks)) {
                    source["computed_offset"] = to_json(kept->center);
                    source["computed_from"]   = kept->entry;
                }
            const auto cut_from = cuts.file_of_guid.find(part.uuid);
            const bool recorded = cut_from != cuts.file_of_guid.end();
            source["cut_from"]  = recorded ? Json(cut_from->second) : Json();
            const int link      = recorded ? owners.link_of_piece(part.uuid, record.file_of_guid.at(part.uuid), links) : links.find(part);
            source["link"]      = link < 0 ? Json() : Json(links.id(link));
            source["split_from"] = Json();
            if (source["computed_offset"].is_null() && part.type == "normal_part" && !has_source_file(part)) {
                const std::string parent = split_parents.of(part);
                const auto        look   = [&](const SourceMesh &file, const std::string &from) {
                    const SplitBodies &found = looks.bodies_in(part.mesh, its, file);
                    if (found.bodies.empty() || !source["split_from"].is_null())
                        return;
                    source["split_from"]      = Json{ { "mesh", parent.empty() ? file.name : parent }, { "by", "mesh" }, { "bodies", found.bodies }, { "of", found.count } };
                    source["computed_offset"] = found.center ? to_json(*found.center) : Json();
                    source["computed_from"]   = from;
                };
                for (const SourceMesh &file : sources)
                    look(file, file.name);
                if (!parent.empty())
                    if (const std::optional<EmbeddedSource> file = embedded_source_file(project, links, parent))
                        look(file->mesh, file->entry);
                if (!parent.empty() && source["split_from"].is_null())
                    source["split_from"] = Json{ { "mesh", parent }, { "by", "name" }, { "bodies", Json::array() }, { "of", Json() } };
            }
            // A piece of a cut or a split belongs to a link, but its mesh is not the one of the link.
            const Json ref{ { "object_id", object.id }, { "part", index } };
            const std::string parent = recorded || source["split_from"].is_null() ? std::string() : source["split_from"]["mesh"].get<std::string>();
            if (links.is_left_out(part)) {
                // see same_names
            } else if (recorded || !parent.empty() || object.is_cut()) {
                if (const int of = link >= 0 || parent.empty() ? link : links.find_key(parent); of >= 0 && !links.is_not_this(of, part.uuid))
                    link_check.add_piece(of, ref);
                if (recorded && link < 0)
                    for (const int of : owners.asked_by(record.file_of_guid.at(part.uuid)))
                        unclear[of].push_back(ref);
            } else if (link >= 0 && part.type == "normal_part")
                link_check.add(link, ref, part.mesh, its, p["mesh"]["hash"].get<std::string>());
            p["source"]         = source;
            p["settings"]  = settings_json(part.settings, { "name", "matrix", "source_file", "source_object_id", "source_volume_id", "source_offset_x", "source_offset_y", "source_offset_z" });
            p["transform"] = to_json(part.transform);
            p["world"]     = Json::array();
            for (const Instance &i : object.instances)
                p["world"].push_back(its.vertices.empty() ? Json() : to_json(box_of(its, i.transform * part.transform)));
            o["parts"].push_back(std::move(p));
        }
        out["objects"].push_back(std::move(o));
    }
    out["links"] = link_check.json();
    for (Json &l : out["links"])
        l["same_name"] = l["undecided"] = l["left"] = Json::array();
    // Without those that are gone or that a later cut or split has a record of.
    std::map<std::string, Json> parts_of_guid;
    for (const Object &object : project.objects())
        for (size_t p = 0; p < object.parts.size(); ++p)
            if (!cuts.file_of_guid.count(object.parts[p].uuid))
                parts_of_guid[object.parts[p].uuid].push_back(Json{ { "object_id", object.id }, { "part", p } });
    for (int i = 0; i < links.count(); ++i) {
        std::set<std::string> named; // each part once
        for (const Json &piece : links.left(i))
            if (const Json guid = piece.is_object() ? piece.value("guid", Json()) : Json(); guid.is_string())
                if (const auto parts = parts_of_guid.find(guid.get<std::string>()); parts != parts_of_guid.end() && named.insert(parts->first).second)
                    for (const Json &part : parts->second)
                        out["links"][size_t(i)]["left"].push_back(part);
    }
    for (const auto &[link, pieces] : unclear) {
        Json &l        = out["links"][size_t(link)];
        l["undecided"] = pieces;
        if (l["state"] == "no-part")
            l["state"] = "undecided";
    }
    for (const SameName &other : owners.same_names()) {
        if (!other.file.empty())
            continue; // see `unclear`
        Json &l = out["links"][size_t(other.link)];
        l[other.undecided ? "undecided" : "same_name"].push_back(Json{ { "object_id", project.objects()[other.object].id }, { "part", other.part } });
        if (other.undecided && l["state"] == "no-part")
            l["state"] = "undecided";
    }
    return out;
}

} // namespace Onslicer
