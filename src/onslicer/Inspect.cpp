#include "Inspect.hpp"

#include "Centers.hpp"
#include "CutRefresh.hpp"
#include "Files.hpp"
#include "Geometry.hpp"
#include "LinkData.hpp"
#include "OpenProjects.hpp"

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
    Json out = Json::parse(text, nullptr, false);
    return out.is_discarded() ? Json(text) : out;
}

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

    const Json settings = Json::parse(project.zip().read(ProjectSettingsEntry), nullptr, false);
    out["presets"]      = Json::object();
    if (settings.is_object())
        for (const char *key : { "printer_settings_id", "print_settings_id", "filament_settings_id", "printer_model", "version" })
            if (const auto value = settings.find(key); value != settings.end())
                out["presets"][key] = *value;

    out["link_data"] = project.zip().has(LinkDataEntry) ? parse_or_text(project.zip().read(LinkDataEntry)) : Json();
    // A project from a newer version can still be shown.
    LinkData links;
    try {
        links = LinkData(project.zip().has(LinkDataEntry) ? project.zip().read(LinkDataEntry) : std::string());
    } catch (const Error &) {
    }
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

    const CutRecord cuts = read_cut_record(project);
    out["cut_record"]    = cuts.present ? Json{ { "readable", cuts.readable }, { "files", cuts.files } } : Json();

    std::map<MeshKey, Mesh> meshes;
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
            const std::optional<Vec3d> stored = stored_center(part);
            // Only a hint: a reload inside the app does not update it.
            source["stored_offset"]   = stored ? to_json(*stored) : Json();
            source["computed_offset"] = Json();
            for (const SourceMesh &s : sources)
                if (is_source_of(s.name, part))
                    if (const std::optional<Vec3d> center = center_in_file(its, s, stored, options.mesh_tolerance)) {
                        source["computed_offset"] = to_json(*center);
                        source["computed_from"]   = s.name;
                    }
            if (source["computed_offset"].is_null())
                if (const std::optional<EmbeddedSource> s = embedded_source(project, links, part))
                    if (const std::optional<Vec3d> center = center_in_file(its, s->mesh, stored, options.mesh_tolerance)) {
                        source["computed_offset"] = to_json(*center);
                        source["computed_from"]   = s->entry;
                    }
            const auto cut_from = cuts.file_of_guid.find(part.uuid);
            source["cut_from"]  = cut_from == cuts.file_of_guid.end() ? Json() : Json(cut_from->second);
            const int link      = links.find({ part.uuid, part.name });
            source["link"]      = link < 0 ? Json() : Json(links.id(link));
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
    return out;
}

} // namespace Onslicer
