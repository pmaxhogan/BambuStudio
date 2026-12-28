#include "NewObjects.hpp"

#include "Centers.hpp"
#include "Files.hpp"
#include "Verify.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <set>

using namespace Slic3r;

namespace Onslicer {

const char *const ModelHead = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                                     "<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
                                     "xmlns:BambuStudio=\"http://schemas.bambulab.com/package/2021\" "
                                     "xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\" requiredextensions=\"p\">\n";
const char *const RelsHead  = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                                     "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n";
const char *const ModelType = "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel";

std::string new_uuid() { return boost::uuids::to_string(boost::uuids::random_generator()()); }

std::string mesh_model(int id, const std::string &mesh)
{
    return std::string(ModelHead) + " <metadata name=\"BambuStudio:3mfVersion\">1</metadata>\n <resources>\n  <object id=\"" + std::to_string(id) + "\" p:UUID=\"" + new_uuid() +
           "\" type=\"model\">\n   <mesh>" + mesh + "</mesh>\n  </object>\n </resources>\n <build/>\n</model>\n";
}

std::string relationship(const std::string &entry, const std::string &guid)
{
    return " <Relationship Target=\"/" + entry + "\" Id=\"rel-" + guid + "\" Type=\"" + ModelType + "\"/>\n";
}

Transform3d NewObject::part_transform(size_t part) const { return Transform3d(Eigen::Translation3d(parts[part].source.center - center)); }

std::vector<NewObject> load_new_objects(const std::vector<NewPart> &files, const std::string &one_object, Findings &findings)
{
    check_name(one_object, "the name of an object"); // or the next call would refuse the project
    std::vector<NewObject> out;
    std::set<std::string>  names;
    for (const NewPart &file : files) {
        if (file.copies < 1)
            throw Error("the number of copies must be at least 1");
        SourceMesh source = load_source(file.mesh_file);
        // The app finds a part by the name of its file, without looking at the case.
        if (!names.insert(boost::to_lower_copy(source.name)).second)
            throw Error("two mesh files have the same name: " + source.name);
        if (source.open_edges > 0)
            findings.add("open-edges", "the mesh is not closed", Json{ { "name", source.name }, { "open_edges", source.open_edges } });
        if (one_object.empty() || out.empty()) {
            out.emplace_back();
            out.back().name   = one_object.empty() ? source.name : one_object;
            out.back().copies = file.copies;
        }
        out.back().parts.push_back({ file.mesh_file, std::move(source), 0, {}, {} });
    }
    for (NewObject &object : out) {
        BoundingBoxf3 in_file;
        for (const NewObject::Solid &part : object.parts)
            in_file.merge(box_of(part.source.its, Transform3d(Eigen::Translation3d(part.source.center))));
        // Exactly the center of the file when there is one, so that the part itself has no offset.
        object.center = object.parts.size() == 1 ? object.parts.front().source.center : in_file.center();
        for (size_t p = 0; p < object.parts.size(); ++p)
            object.box.merge(box_of(object.parts[p].source.its, object.part_transform(p)));
    }
    return out;
}

static Transform3d instance_transform(const NewObject &object, const Place &place, const PlateGrid &grid)
{
    const Vec2d corner = grid.origin(place.plate) + place.corner;
    return Transform3d(Eigen::Translation3d(Vec3d(corner.x(), corner.y(), 0.) - object.box.min));
}

NewObjectsText write_new_objects(std::vector<NewObject> &objects, const std::vector<Place> &places, const PlateGrid &grid, NewIds ids, const std::function<bool(const std::string &)> &taken)
{
    NewObjectsText out;
    size_t         copy = 0;
    for (NewObject &object : objects) {
        std::string components, parts;
        size_t      triangles = 0;
        for (size_t p = 0; p < object.parts.size(); ++p) {
            NewObject::Solid  &part = object.parts[p];
            const std::string  name = xml_escape(part.source.name), count = std::to_string(part.source.its.indices.size());
            const Transform3d  transform = object.part_transform(p);
            triangles += part.source.its.indices.size();
            part.mesh_id = ids.id++;
            part.guid    = new_uuid();
            do
                part.entry = "3D/Objects/object_" + std::to_string(ids.entry++) + ".model";
            while (taken(part.entry));
            out.entries[part.entry] = mesh_model(part.mesh_id, mesh_to_xml(part.source.its));
            out.relationships += relationship(part.entry, part.guid);
            components += "    <component p:path=\"/" + part.entry + "\" objectid=\"" + std::to_string(part.mesh_id) + "\" p:UUID=\"" + new_uuid() + "\" transform=\"" + matrix_to_3mf(transform) + "\"/>\n";
            parts += "    <part id=\"" + std::to_string(part.mesh_id) + "\" subtype=\"normal_part\" uuid=\"" + part.guid + "\">\n      <metadata key=\"name\" value=\"" + name +
                     "\"/>\n      <metadata key=\"matrix\" value=\"" + matrix_to_config(transform) + "\"/>\n      <metadata key=\"source_file\" value=\"" + name +
                     "\"/>\n      <metadata key=\"source_object_id\" value=\"0\"/>\n      <metadata key=\"source_volume_id\" value=\"0\"/>\n";
            for (int axis = 0; axis < 3; ++axis) {
                char offset[64];
                std::snprintf(offset, sizeof(offset), "%.17g", part.source.center[axis] == 0. ? 0. : part.source.center[axis]);
                parts += std::string("      <metadata key=\"source_offset_") + "xyz"[axis] + "\" value=\"" + offset + "\"/>\n";
            }
            parts += "      <mesh_stat face_count=\"" + count + "\" edges_fixed=\"0\" degenerate_facets=\"0\" facets_removed=\"0\" facets_reversed=\"0\" backwards_edges=\"0\"/>\n    </part>\n";
        }
        object.id = ids.id++;
        const std::string id = std::to_string(object.id);
        out.resources += "  <object id=\"" + id + "\" p:UUID=\"" + new_uuid() + "\" type=\"model\">\n   <components>\n" + components + "   </components>\n  </object>\n";
        out.config += "  <object id=\"" + id + "\">\n    <metadata key=\"name\" value=\"" + xml_escape(object.name) + "\"/>\n    <metadata key=\"extruder\" value=\"1\"/>\n    <metadata face_count=\"" +
                      std::to_string(triangles) + "\"/>\n" + parts + "  </object>\n";
        for (int c = 0; c < object.copies; ++c, ++copy) {
            out.build += "  <item objectid=\"" + id + "\" p:UUID=\"" + new_uuid() + "\" transform=\"" + matrix_to_3mf(instance_transform(object, places[copy], grid)) + "\" printable=\"1\"/>\n";
            out.instances[places[copy].plate] += "    <model_instance>\n      <metadata key=\"object_id\" value=\"" + id + "\"/>\n      <metadata key=\"instance_id\" value=\"" + std::to_string(c) +
                                                 "\"/>\n      <metadata key=\"identify_id\" value=\"" + std::to_string(ids.identify++) + "\"/>\n    </model_instance>\n";
        }
    }
    return out;
}

void add_expected(Expected &expected, const std::vector<NewObject> &objects, const std::vector<Place> &places, const PlateGrid &grid)
{
    size_t copy = 0;
    for (const NewObject &object : objects) {
        expected.boxes.emplace_back();
        expected.triangles.emplace_back();
        for (const NewObject::Solid &part : object.parts)
            expected.triangles.back().push_back(part.source.its.indices.size());
        for (int c = 0; c < object.copies; ++c, ++copy) {
            expected.boxes.back().emplace_back();
            for (size_t p = 0; p < object.parts.size(); ++p)
                expected.boxes.back().back().push_back(box_of(object.parts[p].source.its, instance_transform(object, places[copy], grid) * object.part_transform(p)));
        }
    }
}

Json new_objects_json(const std::vector<NewObject> &objects, const std::vector<Place> &places, const PlateGrid &grid)
{
    Json   out  = Json::array();
    size_t copy = 0;
    for (const NewObject &object : objects) {
        Json parts = Json::array(), instances = Json::array();
        for (const NewObject::Solid &part : object.parts)
            parts.push_back(Json{ { "name", part.source.name }, { "guid", part.guid }, { "mesh_entry", part.entry }, { "triangles", part.source.its.indices.size() }, { "center", to_json(part.source.center) } });
        for (int c = 0; c < object.copies; ++c, ++copy) {
            BoundingBoxf3 box = object.box;
            box.translate(instance_transform(object, places[copy], grid).translation());
            instances.push_back(Json{ { "plate", places[copy].plate + 1 }, { "world", to_json(box) } });
        }
        Json entry{ { "object_id", object.id }, { "name", object.name } };
        for (const char *key : { "guid", "mesh_entry", "triangles", "center" })
            entry[key] = parts.size() == 1 ? parts[0][key] : Json();
        entry["parts"]     = parts;
        entry["instances"] = instances;
        out.push_back(entry);
    }
    return out;
}

bool link_new_objects(const std::vector<NewObject> &objects, LinkData &links, const Extras &extras, bool embed, bool forget_revision, const std::string &by, ZipChanges &zip)
{
    bool changed = false;
    for (const NewObject &object : objects)
        for (const NewObject::Solid &part : object.parts) {
            const int         link = links.find_file(part.source.name);
            const std::string copy = link >= 0 ? links.new_source_entry(link) : SourcesFolder + part.source.name;
            if (embed && !extras.auxiliaries.count(copy.substr(12)))
                zip.add[copy] = read_file(part.path);
            if (link >= 0) {
                links.set_applied(link, triangle_set(part.path), part.source.center, embed ? copy : std::string(), by, forget_revision);
                links.bind(link, { { part.guid, part.source.name } });
                changed = true;
            }
        }
    return changed;
}

std::string new_plate(int number, const std::string &settings, const std::string &instances)
{
    return "  <plate>\n    <metadata key=\"plater_id\" value=\"" + std::to_string(number) + "\"/>\n    <metadata key=\"plater_name\" value=\"\"/>\n    <metadata key=\"locked\" value=\"false\"/>\n" + settings + instances + "  </plate>\n";
}

// Bed type, order of printing, use of the nozzles.
std::string plate_settings_of(const Project &project)
{
    std::string out;
    if (!project.plates().empty())
        for (const Setting &s : project.plates().front().settings)
            if (s.key != "plater_id" && s.key != "plater_name" && s.key != "locked" && s.key != "gcode_file" && !boost::algorithm::ends_with(s.key, "_file"))
                out += "    <metadata key=\"" + xml_escape(s.key) + "\" value=\"" + xml_escape(s.value) + "\"/>\n";
    return out;
}

} // namespace Onslicer
