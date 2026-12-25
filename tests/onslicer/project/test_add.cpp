// New objects in a project that exists.
#include <catch2/catch.hpp>

#include "fixtures.hpp"

#include "onslicer/Centers.hpp"
#include "onslicer/Create.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/LinkData.hpp"
#include "onslicer/Update.hpp"

using namespace Fixtures;

namespace {

const std::string Root = "3D/3dmodel.model", Config = "Metadata/model_settings.config", Rels = "3D/_rels/3dmodel.model.rels";

Json finding(const Json &result, const std::string &code)
{
    for (const Json &f : result["findings"])
        if (f["code"] == code)
            return f;
    return {};
}

BoundingBoxf3 box_of_copy(const Loaded &project, size_t object, size_t copy)
{
    BoundingBoxf3      out;
    const ModelObject &o = *project.model.objects[object];
    for (const ModelVolume *v : o.volumes)
        out.merge(box_of(v->mesh().its, o.instances[copy]->get_matrix() * v->get_matrix()));
    return out;
}

// Every copy is on the plate that the project says, and none is above another one.
void check_layout(const std::string &path, int plates)
{
    const Project   project(path);
    const Loaded    loaded(path);
    const PlateGrid grid = *read_plate_grid(project.zip().read(ProjectSettingsEntry), plates);
    CHECK(int(project.plates().size()) == plates);
    std::set<int>              identify;
    std::vector<BoundingBoxf3> boxes;
    for (size_t o = 0; o < project.objects().size(); ++o)
        for (size_t i = 0; i < project.objects()[o].instances.size(); ++i) {
            INFO(project.objects()[o].name << " " << i);
            const Instance     &instance = project.objects()[o].instances[i];
            const BoundingBoxf3 box      = box_of_copy(loaded, o, i);
            CHECK(identify.insert(instance.identify).second);
            CHECK(std::abs(box.min.z()) < 1e-3);
            if (instance.plate > 0)
                CHECK(grid.contains(instance.plate - 1, box));
            for (const BoundingBoxf3 &other : boxes)
                CHECK((box.max.x() < other.min.x() || other.max.x() < box.min.x() || box.max.y() < other.min.y() || other.max.y() < box.min.y()));
            boxes.push_back(box);
        }
}

std::string link_data(const std::vector<std::string> &files)
{
    Json links = Json::array();
    for (const std::string &file : files)
        links.push_back(Json{ { "id", "l_" + std::to_string(links.size()) }, { "mesh_file", file }, { "applied", { { "sig", "e:1" } } } });
    return Json{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", links } }.dump();
}

// A new project with one object of this kind on each plate.
std::string make_plates(const Folder &folder, int count)
{
    CreateOptions options;
    options.template_project = make_project(folder, "template.3mf", { { "old", { { "old.stl", bracket() } }, { place({ 50, 50, 5 }) } } });
    options.parts            = { { folder.stl("wide.stl", block({ 0, 0, 0 }, { 150, 150, 3 })), count } };
    const std::string out    = folder.file("plates.3mf");
    REQUIRE(create(out, options)["plates"] == count);
    return out;
}

} // namespace

TEST_CASE("New objects go on free space", "[onslicer][add]")
{
    const Folder      folder;
    const auto        before = bracket(), cube = block({ 0, 0, 0 }, { 30, 20, 10 });
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before } }, { on_bed(before, place({ 40, 40, 0 })), on_bed(before, place({ 100, 100, 0 }, { 0, 0, 30 })) } } },
                                             { { "Metadata/plate_1.gcode", "G1" }, { "Metadata/unknown.json", "{}" }, { "Metadata/plate_1.png", "png" } });
    const auto   old = contents(project);
    const Loaded was(project);

    UpdateOptions options;
    options.additions        = { { folder.stl("cube & co.stl", cube), 3 }, { folder.stl("long.stl", block({ 5, 5, 5 }, { 185, 10, 10 })), 1 } };
    options.extras.link_data = link_data({ "bracket.stl", "cube & co.stl", "long.stl" });
    options.dry_run          = true;
    const Json plan          = update(project, options);
    CHECK(plan["status"] == "planned");
    CHECK(contents(project) == old);
    options.dry_run   = false;
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"].empty());
    CHECK(result["objects"].empty());
    CHECK(finding(result, "stale-gcode").is_object());
    REQUIRE(result["added"].size() == 2);
    CHECK(result["added"][0]["instances"].size() == 3);
    CHECK(result["added"][0]["instances"] == plan["added"][0]["instances"]);
    check_layout(project, 1);

    for (const std::string &entry : changed_entries(result["backup"], project)) {
        INFO(entry);
        CHECK((entry == Root || entry == Config || entry == Rels || entry == "-Metadata/plate_1.gcode" || entry.rfind("+3D/Objects/", 0) == 0 || entry.rfind("+Auxiliaries/Onshape/", 0) == 0));
    }
    const Loaded  is(project);
    const Project text(project);
    REQUIRE(is.model.objects.size() == 3);
    for (size_t i = 0; i < 2; ++i)
        CHECK(is.model.objects[0]->instances[i]->get_matrix().isApprox(was.model.objects[0]->instances[i]->get_matrix(), 0));
    CHECK(is.model.objects[1]->name == "cube & co.stl");
    CHECK(is.model.objects[1]->volumes[0]->name == "cube & co.stl");
    for (size_t o = 0; o < 2; ++o)
        CHECK(result["added"][o]["guid"] == text.objects()[o + 1].parts[0].uuid);

    // The links know the new parts, and the next update finds everything that it needs in the project.
    const Json links = inspect(project, {})["links"];
    CHECK(links[1]["state"] == "applied");
    CHECK(links[1]["parts"].size() == 1);
    CHECK(links[0]["state"] != "no-part");
    UpdateOptions next;
    next.replacements  = { { folder.stl("cube & co.stl", block({ 0, 0, 0 }, { 34, 20, 10 })), "guid:" + text.objects()[1].parts[0].uuid } };
    const Json changed = update(project, next);
    INFO(changed.dump(1));
    REQUIRE(changed["status"] == "written");
    CHECK(changed["parts"][0]["old_center_from"] == "mesh file in the project");
    CHECK((Loaded(project).world(1, 0, 0, block({ 0, 0, 0 }, { 34, 20, 10 }), Vec3d::Zero()) - is.world(1, 0, 0, cube, Vec3d::Zero())).norm() < 1e-3);
}

TEST_CASE("A full project gets new plates, and the old objects stay on theirs", "[onslicer][add]")
{
    const Folder      folder;
    const int         count   = GENERATE(1, 2, 4, 5); // with 1, 4 the number of columns changes
    const std::string project = make_plates(folder, count);
    const bool        locked  = GENERATE(false, true);
    if (locked) { // there is room for a small part, but nobody may use it
        auto              entries = contents(project);
        std::string      &config  = entries[Config];
        const std::string open    = "key=\"locked\" value=\"false\"";
        for (size_t at = 0; (at = config.find(open, at)) != std::string::npos;)
            config.replace(at, open.size(), "key=\"locked\" value=\"true\"");
        write_zip(project, entries);
    }
    const Loaded  was(project);
    UpdateOptions options;
    options.additions = { locked ? NewPart{ folder.stl("small.stl", block({ 0, 0, 0 }, { 10, 10, 10 })), 1 } : NewPart{ folder.stl("tall.stl", block({ 0, 0, 0 }, { 60, 180, 10 })), 4 } };
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const int plates = locked ? count + 1 : count + 2; // three of them fit on one
    check_layout(project, plates);
    CHECK(result["added"][0]["instances"][0]["plate"] == count + 1);

    const Loaded    is(project);
    const PlateGrid a = *read_plate_grid(settings_json(), count), b = *read_plate_grid(settings_json(), plates);
    bool            moved = false;
    for (int i = 0; i < count; ++i) {
        const Vec3d by = is.model.objects[0]->instances[i]->get_offset() - was.model.objects[0]->instances[i]->get_offset();
        const Vec2d plate = b.origin(i) - a.origin(i);
        CHECK((by - Vec3d(plate.x(), plate.y(), 0)).norm() < 1e-4);
        moved |= plate.norm() > 0;
    }
    CHECK(finding(result, "plates-moved").is_object() == moved);
    CHECK(moved == (count == 4 || (count == 2 && plates > 4)));
}

TEST_CASE("An object beside the plates does not end up on a new one", "[onslicer][add]")
{
    const Folder folder;
    const auto   cube = block({ 0, 0, 0 }, { 20, 20, 20 });
    // One copy is where the app keeps what is on no plate, the other one far away.
    const double      x       = GENERATE(300., 1300.);
    const std::string project = make_project(folder, "p.3mf", { { "wide", { { "wide.stl", block({ 0, 0, 0 }, { 180, 180, 5 }) } }, { place({ 100, 100, 2.5 }) } }, { "cube", { { "cube.stl", cube } }, { place({ x, 50, 10 }) } } });
    auto              entries = contents(project);
    std::string      &config  = entries[Config];
    const size_t      at = config.rfind("    <model_instance>"), end = config.find("</model_instance>\n", at) + 18;
    config.erase(at, end - at);
    write_zip(project, entries);
    REQUIRE(Project(project).objects()[1].instances[0].plate == 0);

    UpdateOptions options;
    options.additions = { { folder.stl("new.stl", block({ 0, 0, 0 }, { 60, 60, 5 })), 1 } };
    const Json result = update(project, options);
    REQUIRE(result["status"] == "written");
    check_layout(project, 2);
    CHECK(Project(project).objects()[1].instances[0].plate == 0);
    const PlateGrid grid = *read_plate_grid(settings_json(), 2);
    const auto      box  = box_of_copy(Loaded(project), 1, 0);
    CHECK_FALSE(grid.contains(1, box));
    CHECK((box.center().x() == Approx(1300)) == (x == 1300.));
}

TEST_CASE("Several files as one object", "[onslicer][add]")
{
    const Folder folder;
    // The way they lie in the CAD file: a peg above a plate.
    const auto        base = block({ 100, 100, 100 }, { 140, 130, 105 }), peg = block({ 110, 110, 105 }, { 116, 116, 125 });
    const std::string first = folder.stl("base.stl", base), second = folder.stl("peg.stl", peg);
    const std::string other = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", bracket() } }, { on_bed(bracket(), place({ 40, 40, 0 })) } } });
    std::string       project;
    Json              made;
    size_t            at = 0;
    if (GENERATE(true, false)) {
        UpdateOptions options;
        options.additions        = { { first, 1 }, { second, 1 } };
        options.one_object       = "Base <1>";
        options.extras.link_data = link_data({ "base.stl", "peg.stl" });
        const Json result        = update(other, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        project = other;
        made    = result["added"];
        at      = 1;
    } else {
        CreateOptions options;
        options.template_project = other;
        options.parts            = { { first, 1 }, { second, 1 } };
        options.one_object       = "Base <1>";
        options.extras.link_data = link_data({ "base.stl", "peg.stl" });
        project                  = folder.file("new.3mf");
        const Json result        = create(project, options);
        REQUIRE(result["status"] == "written");
        made = result["objects"];
    }
    check_layout(project, 1);
    REQUIRE(made.size() == 1);
    CHECK(made[0]["name"] == "Base <1>");
    CHECK(made[0]["guid"].is_null());
    REQUIRE(made[0]["parts"].size() == 2);
    const Loaded is(project);
    REQUIRE(is.model.objects.size() == at + 1);
    CHECK(is.model.objects[at]->name == "Base <1>");
    REQUIRE(is.model.objects[at]->volumes.size() == 2);
    const Vec3d point(110, 110, 105);
    CHECK((is.world(at, 0, 0, base, point) - is.world(at, 1, 0, peg, point)).norm() < 1e-3);
    const Json links = inspect(project, {})["links"];
    CHECK(links[0]["state"] == "applied");
    CHECK(links[1]["state"] == "applied");

    // One of them changes, and the other one stays.
    const auto    longer = block({ 110, 110, 105 }, { 116, 116, 130 });
    UpdateOptions next;
    next.replacements = { { folder.stl("peg.stl", longer), "guid:" + made[0]["parts"][1]["guid"].get<std::string>() } };
    REQUIRE(update(project, next)["status"] == "written");
    const Loaded now(project);
    CHECK((now.world(at, 0, 0, base, point) - is.world(at, 0, 0, base, point)).norm() < 1e-3);
    CHECK((now.world(at, 1, 0, longer, point) - is.world(at, 1, 0, peg, point)).norm() < 1e-3);
}

TEST_CASE("One call changes a part and adds another one", "[onslicer][add]")
{
    const Folder      folder;
    const auto        before = bracket(), after = bracket(120);
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before } }, { on_bed(before, place({ 30, 20, 0 })) } } });
    UpdateOptions     options;
    options.replacements = { { folder.stl("bracket.stl", after), "guid:guid-bracket-0" } };
    options.old_meshes   = { { folder.stl("bracket.stl", before, "old"), {} } };
    options.additions    = { { folder.stl("cube.stl", block({ 0, 0, 0 }, { 25, 25, 25 })), 2 } }; // beside the longer arm
    const Json result    = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"].size() == 1);
    CHECK(result["objects"].size() == 1);
    CHECK(result["added"].size() == 1);
    check_layout(project, 1);
}

TEST_CASE("A project whose meshes are in the model itself", "[onslicer][add]")
{
    const Folder      folder;
    const std::string project = make_project(folder, "p.3mf", { { "cube", { { "cube.stl", block({ 0, 0, 0 }, { 20, 20, 20 }) } }, { place({ 50, 50, 10 }) } } });
    auto              entries = contents(project);
    // Moves the mesh to where old versions had it.
    std::string      &root = entries[Root], mesh = entries["3D/Objects/object_1.model"];
    const size_t      from = mesh.find("  <object"), to = mesh.find(" </resources>");
    root.insert(root.find("  <object"), mesh.substr(from, to - from));
    for (const std::string text : { " p:path=\"/3D/Objects/object_1.model\"", " xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\"", " requiredextensions=\"p\"" })
        root.erase(root.find(text), text.size());
    entries.erase("3D/Objects/object_1.model");
    entries.erase(Rels);
    write_zip(project, entries);
    REQUIRE(Loaded(project).model.objects.size() == 1);

    UpdateOptions options;
    options.additions = { { folder.stl("new.stl", bracket()), 1 } };
    REQUIRE(update(project, options)["status"] == "written");
    check_layout(project, 1);
    CHECK(Loaded(project).model.objects.size() == 2);
}

TEST_CASE("Incomplete print settings are not passed on silently", "[onslicer][add]")
{
    // Bambu Studio reads each of these without a look whether it is there.
    const Folder      folder;
    const std::string complete = make_project(folder, "p.3mf", { { "cube", { { "cube.stl", block({ 0, 0, 0 }, { 20, 20, 20 }) } }, { place({ 50, 50, 10 }) } } });
    const std::string key      = GENERATE(as<std::string>{}, "", "printer_settings_id", "print_settings_id", "filament_settings_id", "filament_diameter", "nozzle_diameter", "printable_height");
    auto              entries  = contents(complete);
    Json              settings = Json::parse(entries["Metadata/project_settings.config"]);
    settings.erase(key);
    entries["Metadata/project_settings.config"] = settings.dump();
    const std::string project = folder.file("changed.3mf");
    write_zip(project, entries);
    INFO(key);
    CreateOptions from;
    from.template_project = project;
    from.parts            = { { folder.stl("new.stl", bracket()), 1 } };
    UpdateOptions options;
    options.additions = from.parts;
    for (const Json &result : { create(folder.file("new.3mf"), from), update(project, options) }) {
        CHECK(result["status"] == "written");
        CHECK(result["level"] == (key.empty() ? "silent" : "warn"));
        const Json f = finding(result, "settings-incomplete");
        REQUIRE(f.is_object() == !key.empty());
        if (!key.empty())
            CHECK(f["missing"] == Json::array({ key }));
    }
}

TEST_CASE("What can not be added", "[onslicer][add]")
{
    const Folder      folder;
    const auto        cube = block({ 0, 0, 0 }, { 20, 20, 20 });
    const std::string project = make_project(folder, "p.3mf", { { "cube", { { "cube.stl", cube } }, { place({ 50, 50, 10 }) } }, { "split", { { "both.stl_1", cube } }, { place({ 90, 50, 10 }) } }, { "split", { { "both.stl_2", cube } }, { place({ 90, 90, 10 }) } } });
    auto              entries = contents(project);
    for (const std::string number : { "1", "2" }) { // the app forgets the file when it splits
        const std::string row = "      <metadata key=\"source_file\" value=\"both.stl_" + number + "\"/>\n";
        entries[Config].erase(entries[Config].find(row), row.size());
    }
    write_zip(project, entries);
    const auto        old = contents(project);
    UpdateOptions     options;
    for (const std::string name : { "CUBE.stl", "both.stl" }) {
        INFO(name);
        options.additions = { { folder.stl(name, bracket()), 1 } };
        CHECK_THROWS_AS(update(project, options), Error);
    }
    options.additions = { { folder.stl("a.stl", cube, "one"), 1 }, { folder.stl("a.stl", cube, "two"), 1 } };
    CHECK_THROWS_AS(update(project, options), Error);
    options.additions = { { folder.stl("many.stl", block({ 0, 0, 0 }, { 150, 150, 3 })), 40 } };
    CHECK_THROWS_AS(update(project, options), Error); // more plates than the app has
    options.additions = { { folder.stl("big.stl", block({ 0, 0, 0 }, { 250, 20, 20 })), 1 } };
    const Json result = update(project, options);
    CHECK(result["status"] == "refused");
    CHECK(finding(result, "too-large").is_object());
    CHECK(result["added"].empty());
    CHECK(contents(project) == old);
}

// To make tests/onslicer/project/sample again: set ONSLICER_KEEP to a folder and run "[.sample]".
TEST_CASE("Make the sample project", "[.sample]")
{
    const char *const keep = std::getenv("ONSLICER_KEEP");
    REQUIRE(keep);
    const Folder folder;
    const auto   its = bracket();
    REQUIRE(its_write_stl_binary((std::string(keep) + "/bracket.stl").c_str(), "", its));
    CreateOptions options;
    options.template_project = make_project(folder, "template.3mf", { { "old", { { "old.stl", its } }, { place({ 50, 50, 5 }) } } });
    options.parts            = { { std::string(keep) + "/bracket.stl", 2 }, { folder.stl("cube.stl", block({ 0, 0, 0 }, { 20, 30, 10 })), 1 } };
    options.extras.link_data = link_data({ "bracket.stl", "cube.stl" });
    REQUIRE(create(std::string(keep) + "/sample.3mf", options)["status"] == "written");
}

TEST_CASE("The sample project of another computer", "[onslicer][add]")
{
    const Folder      folder;
    const std::string project = folder.file("sample.3mf"), dir = ONSLICER_SAMPLE_DIR;
    write_file(project, read_file(dir + "/sample.3mf"));
    CHECK(inspect(project, {})["links"][0]["state"] == "applied");
    UpdateOptions options;
    options.replacements = { { dir + "/bracket.stl", {} } };
    CHECK(update(project, options)["status"] == "unchanged");
    options.replacements = { { folder.stl("bracket.stl", bracket(42)), {} } };
    options.additions    = { { folder.stl("new.stl", bracket()), 1 } };
    CHECK(update(project, options)["status"] == "written");
    check_layout(project, 1);
}
