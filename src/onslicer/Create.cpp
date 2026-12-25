#include "Create.hpp"

#include "Centers.hpp"
#include "Files.hpp"
#include "Geometry.hpp"
#include "LinkData.hpp"
#include "Plates.hpp"
#include "Verify.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <ctime>
#include <set>

using namespace Slic3r;

namespace Onslicer {

static const char *const ModelHead = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                                     "<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
                                     "xmlns:BambuStudio=\"http://schemas.bambulab.com/package/2021\" "
                                     "xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\" requiredextensions=\"p\">\n";
static const char *const RelsHead  = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                                     "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n";
static const char *const ModelType = "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel";

static std::string new_uuid() { return boost::uuids::to_string(boost::uuids::random_generator()()); }

// What describes the settings, and not the objects, pictures or results of the template.
static bool is_setting(const std::string &entry)
{
    if (entry == ProjectSettingsEntry || entry == "[Content_Types].xml")
        return true;
    for (const char *kind : { "Metadata/filament_settings_", "Metadata/process_settings_", "Metadata/machine_settings_", "Metadata/print_setting_" })
        if (entry.rfind(kind, 0) == 0)
            return true;
    return false;
}

Json create(const std::string &output, const CreateOptions &options)
{
    namespace fs = boost::filesystem;
    options.extras.check();
    Extras   extras = options.extras;
    LinkData links(extras.link_data);
    if (!links.project_id().empty())
        extras.metadata.emplace(ProjectIdName, links.project_id()); // unless it was given
    if (options.parts.empty())
        throw Error("there are no mesh files");
    if (fs::exists(output))
        throw Error("the output file exists already");
    const Project           base(options.template_project);
    Findings                findings(options.policy);
    std::vector<SourceMesh> sources;
    std::set<std::string>   names;
    for (const NewPart &part : options.parts) {
        sources.push_back(load_source(part.mesh_file));
        if (part.copies < 1)
            throw Error("the number of copies must be at least 1");
        // The app finds a part by the name of its file, without looking at the case.
        if (!names.insert(boost::to_lower_copy(sources.back().name)).second)
            throw Error("two mesh files have the same name: " + sources.back().name);
        if (sources.back().open_edges > 0)
            findings.add("open-edges", "the mesh is not closed", Json{ { "name", sources.back().name }, { "open_edges", sources.back().open_edges } });
    }

    std::optional<PlateGrid> grid = read_plate_grid(base.zip().read(ProjectSettingsEntry), 1);
    if (!grid)
        throw Error("the template has no printable area");
    std::vector<Vec3d> sizes;
    for (size_t i = 0; i < sources.size(); ++i)
        sizes.insert(sizes.end(), size_t(options.parts[i].copies), box_of(sources[i].its).size());
    const std::vector<Place> places = place_in_rows(sizes, *grid, options.policy.spacing);
    // The number of plates decides where each of them is.
    for (const Place &place : places)
        grid->count = std::max(grid->count, place.plate + 1);

    std::string metadata, resources, build, rels = RelsHead, objects_config;
    ZipChanges  zip;
    std::vector<std::string> plate_instances(size_t(grid->count));
    Expected    expected;
    Json        objects = Json::array();
    size_t      copy    = 0;
    int         identify = 1;
    for (size_t i = 0; i < sources.size(); ++i) {
        const SourceMesh   &source = sources[i];
        const int           mesh_id = int(i) * 2 + 1, object_id = mesh_id + 1;
        const std::string   entry = "3D/Objects/object_" + std::to_string(i + 1) + ".model", name = xml_escape(source.name), guid = new_uuid(), triangles = std::to_string(source.its.indices.size());
        const BoundingBoxf3 box   = box_of(source.its);
        zip.add[entry] = std::string(ModelHead) + " <metadata name=\"BambuStudio:3mfVersion\">1</metadata>\n <resources>\n  <object id=\"" + std::to_string(mesh_id) + "\" p:UUID=\"" + new_uuid() +
                         "\" type=\"model\">\n   <mesh>" + mesh_to_xml(source.its) + "</mesh>\n  </object>\n </resources>\n <build/>\n</model>\n";
        rels += " <Relationship Target=\"/" + entry + "\" Id=\"rel-" + std::to_string(i + 1) + "\" Type=\"" + ModelType + "\"/>\n";
        resources += "  <object id=\"" + std::to_string(object_id) + "\" p:UUID=\"" + new_uuid() + "\" type=\"model\">\n   <components>\n    <component p:path=\"/" + entry + "\" objectid=\"" +
                     std::to_string(mesh_id) + "\" p:UUID=\"" + new_uuid() + "\" transform=\"1 0 0 0 1 0 0 0 1 0 0 0\"/>\n   </components>\n  </object>\n";

        char offsets[3][64];
        for (int axis = 0; axis < 3; ++axis)
            std::snprintf(offsets[axis], sizeof(offsets[axis]), "%.17g", source.center[axis] == 0. ? 0. : source.center[axis]);
        objects_config += "  <object id=\"" + std::to_string(object_id) + "\">\n    <metadata key=\"name\" value=\"" + name + "\"/>\n    <metadata key=\"extruder\" value=\"1\"/>\n    <metadata face_count=\"" + triangles +
                          "\"/>\n    <part id=\"" + std::to_string(mesh_id) + "\" subtype=\"normal_part\" uuid=\"" + guid + "\">\n      <metadata key=\"name\" value=\"" + name +
                          "\"/>\n      <metadata key=\"matrix\" value=\"1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1\"/>\n      <metadata key=\"source_file\" value=\"" + name +
                          "\"/>\n      <metadata key=\"source_object_id\" value=\"0\"/>\n      <metadata key=\"source_volume_id\" value=\"0\"/>\n      <metadata key=\"source_offset_x\" value=\"" + offsets[0] +
                          "\"/>\n      <metadata key=\"source_offset_y\" value=\"" + offsets[1] + "\"/>\n      <metadata key=\"source_offset_z\" value=\"" + offsets[2] + "\"/>\n      <mesh_stat face_count=\"" + triangles +
                          "\" edges_fixed=\"0\" degenerate_facets=\"0\" facets_removed=\"0\" facets_reversed=\"0\" backwards_edges=\"0\"/>\n    </part>\n  </object>\n";

        expected.boxes.emplace_back();
        expected.triangles.push_back({ source.its.indices.size() });
        Json instances = Json::array();
        for (int c = 0; c < options.parts[i].copies; ++c, ++copy) {
            Place place = places[copy];
            if (place.plate < 0) {
                findings.add("too-large", "the part does not fit on the plate", Json{ { "name", source.name }, { "size", to_json(box.size()) } });
                place = { 0, grid->min }; // when the policy allows it
            }
            const Vec2d corner    = grid->origin(place.plate) + place.corner;
            Transform3d transform = Transform3d::Identity();
            transform.translation() = Vec3d(corner.x(), corner.y(), 0.) - box.min;
            build += "  <item objectid=\"" + std::to_string(object_id) + "\" p:UUID=\"" + new_uuid() + "\" transform=\"" + matrix_to_3mf(transform) + "\" printable=\"1\"/>\n";
            plate_instances[size_t(place.plate)] += "    <model_instance>\n      <metadata key=\"object_id\" value=\"" + std::to_string(object_id) + "\"/>\n      <metadata key=\"instance_id\" value=\"" + std::to_string(c) +
                                                    "\"/>\n      <metadata key=\"identify_id\" value=\"" + std::to_string(identify++) + "\"/>\n    </model_instance>\n";
            expected.boxes.back().push_back({ box_of(source.its, transform) });
            instances.push_back(Json{ { "plate", place.plate + 1 }, { "world", to_json(expected.boxes.back().back().front()) } });
        }
        objects.push_back(Json{ { "object_id", object_id }, { "name", source.name }, { "guid", guid }, { "mesh_entry", entry }, { "triangles", source.its.indices.size() }, { "center", to_json(source.center) }, { "instances", instances } });
        const int         link   = links.find_file(source.name);
        const std::string copy   = link >= 0 ? links.new_source_entry(link) : SourcesFolder + source.name;
        const bool        embeds = options.policy.embed_sources;
        if (embeds && !extras.auxiliaries.count(copy.substr(12)))
            zip.add[copy] = read_file(options.parts[i].mesh_file);
        if (link >= 0) {
            links.set_applied(link, triangle_set(options.parts[i].mesh_file), source.center, embeds ? copy : std::string(), "create", false);
            links.bind(link, { { guid, source.name } });
            extras.link_data = links.dump();
        }
    }

    // The app reads the settings by the rules of the version that wrote them, so the version is that of the template.
    for (const char *key : { "Application", "BambuStudio:3mfVersion" })
        if (const std::string value = base.metadata(key); !value.empty() && !extras.metadata.count(key))
            metadata += " <metadata name=\"" + std::string(key) + "\">" + xml_escape(value) + "</metadata>\n";
    char              today[16];
    const std::time_t now = std::time(nullptr);
    std::strftime(today, sizeof(today), "%Y-%m-%d", std::localtime(&now));
    for (const char *key : { "CreationDate", "ModificationDate" })
        if (!extras.metadata.count(key))
            metadata += " <metadata name=\"" + std::string(key) + "\">" + today + "</metadata>\n";
    for (const auto &[key, value] : extras.metadata)
        metadata += " <metadata name=\"" + xml_escape(key) + "\">" + xml_escape(value) + "</metadata>\n";
    zip.add[base.root_entry()] = std::string(ModelHead) + metadata + " <resources>\n" + resources + " </resources>\n <build p:UUID=\"" + new_uuid() + "\">\n" + build + " </build>\n</model>\n";
    zip.add["3D/_rels/" + fs::path(base.root_entry()).filename().string() + ".rels"] = rels + "</Relationships>\n";
    zip.add["_rels/.rels"] = std::string(RelsHead) + " <Relationship Target=\"/" + base.root_entry() + "\" Id=\"rel-1\" Type=\"" + ModelType + "\"/>\n</Relationships>\n";

    // Plates are like the first one of the template: bed type, order of printing, use of the nozzles.
    std::string plate_settings;
    if (!base.plates().empty())
        for (const Setting &s : base.plates().front().settings)
            if (s.key != "plater_id" && s.key != "plater_name" && s.key != "locked" && s.key != "gcode_file" && !boost::algorithm::ends_with(s.key, "_file"))
                plate_settings += "    <metadata key=\"" + xml_escape(s.key) + "\" value=\"" + xml_escape(s.value) + "\"/>\n";
    std::string plates;
    for (size_t p = 0; p < plate_instances.size(); ++p)
        plates += "  <plate>\n    <metadata key=\"plater_id\" value=\"" + std::to_string(p + 1) + "\"/>\n    <metadata key=\"plater_name\" value=\"\"/>\n    <metadata key=\"locked\" value=\"false\"/>\n" + plate_settings +
                  plate_instances[p] + "  </plate>\n";
    zip.add[ModelSettingsEntry] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<config>\n" + objects_config + plates + "</config>\n";
    extras.add_to(zip);
    for (const std::string &entry : base.zip().names())
        if (!is_setting(entry) && !zip.add.count(entry))
            zip.remove.push_back(entry);

    Json out{ { "status", findings.refused() ? "refused" : options.dry_run ? "planned" : "written" }, { "level", findings.level() }, { "schema", "onslicer.create/1" }, { "output", output }, { "plates", grid->count },
              { "objects", objects }, { "policy", options.policy.to_json() }, { "findings", findings.json() } };
    if (findings.refused() || options.dry_run)
        return out;
    const std::string finished = temporary_name(output);
    try {
        rewrite_zip(base.zip(), finished, zip);
        verify_with_loader(finished, expected);
        out["sha256_after"] = sha256(read_file(finished));
        if (fs::exists(output))
            throw Error("the output file exists already");
        fs::rename(finished, output);
    } catch (...) {
        boost::system::error_code ec;
        fs::remove(finished, ec);
        throw;
    }
    return out;
}

} // namespace Onslicer
