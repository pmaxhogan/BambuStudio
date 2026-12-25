#include "Create.hpp"

#include "Files.hpp"
#include "Verify.hpp"

#include <boost/filesystem.hpp>
#include <ctime>

using namespace Slic3r;

namespace Onslicer {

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
    check_paths_to_write(output, false, {});
    if (fs::exists(output))
        throw Error("the output file exists already");
    const Project          base(options.template_project);
    Findings               findings(options.policy);
    std::vector<NewObject> objects = load_new_objects(options.parts, options.one_object, findings);

    std::optional<PlateGrid> grid = read_plate_grid(base.zip().read(ProjectSettingsEntry), 1);
    if (!grid)
        throw Error("the template has no printable area");
    check_settings(base.zip().read(ProjectSettingsEntry), findings);
    std::vector<Vec3d>            sizes;
    std::vector<const NewObject *> copies;
    for (const NewObject &object : objects) {
        sizes.insert(sizes.end(), size_t(object.copies), object.box.size());
        copies.insert(copies.end(), size_t(object.copies), &object);
    }
    std::vector<Place> places = place_on_plates(sizes, *grid, {}, options.policy.spacing);
    // The number of plates decides where each of them is.
    for (size_t i = 0; i < places.size(); ++i) {
        if (places[i].plate < 0) {
            findings.add("too-large", "the part does not fit on the plate", Json{ { "name", copies[i]->name }, { "size", to_json(sizes[i]) } });
            places[i] = { 0, grid->min }; // when the policy allows it
        }
        grid->count = std::max(grid->count, places[i].plate + 1);
    }

    const NewObjectsText text = write_new_objects(objects, places, *grid, {}, [](const std::string &) { return false; });
    ZipChanges           zip;
    zip.add = text.entries;
    Expected expected;
    add_expected(expected, objects, places, *grid);
    if (link_new_objects(objects, links, extras, options.policy.embed_sources, false, "create", zip))
        extras.link_data = links.dump();

    std::string metadata;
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
    zip.add[base.root_entry()] = std::string(ModelHead) + metadata + " <resources>\n" + text.resources + " </resources>\n <build p:UUID=\"" + new_uuid() + "\">\n" + text.build + " </build>\n</model>\n";
    zip.add["3D/_rels/" + fs::path(base.root_entry()).filename().string() + ".rels"] = RelsHead + text.relationships + "</Relationships>\n";
    zip.add["_rels/.rels"] = std::string(RelsHead) + " <Relationship Target=\"/" + base.root_entry() + "\" Id=\"rel-1\" Type=\"" + ModelType + "\"/>\n</Relationships>\n";

    const std::string settings = plate_settings_of(base);
    std::string       plates;
    for (int p = 0; p < grid->count; ++p)
        plates += new_plate(p + 1, settings, text.instances.count(p) ? text.instances.at(p) : std::string());
    zip.add[ModelSettingsEntry] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<config>\n" + text.config + plates + "</config>\n";
    extras.add_to(zip);
    for (const std::string &entry : base.zip().names())
        if (!is_setting(entry) && !zip.add.count(entry))
            zip.remove.push_back(entry);

    Json out{ { "status", findings.refused() ? "refused" : options.dry_run ? "planned" : "written" }, { "level", findings.level() }, { "schema", "onslicer.create/1" }, { "output", output }, { "plates", grid->count },
              { "objects", new_objects_json(objects, places, *grid) }, { "policy", options.policy.to_json() }, { "findings", findings.json() } };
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
