#include <catch2/catch.hpp>

#include "fixtures.hpp"

#include "onslicer/Centers.hpp"
#include "onslicer/Create.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/Plates.hpp"

using namespace Fixtures;

TEST_CASE("A new project from a template", "[onslicer][create]")
{
    const Folder      folder;
    const auto        cube = block({ 0, 0, 0 }, { 20, 30, 10 });
    const std::string base = make_project(folder, "template.3mf", { { "old", { { "old.stl", cube } }, { place({ 50, 50, 5 }) } } },
                                          { { "Metadata/filament_settings_1.config", "{\"name\":\"mine\"}" }, { "Metadata/plate_1.png", "png" }, { "Auxiliaries/note.txt", "n" }, { "Metadata/layer_heights_profile.txt", "object_id=1|0;0.2" } });
    CreateOptions options;
    options.template_project   = base;
    options.parts              = { { folder.stl("a & b.stl", bracket()), 1 }, { folder.stl("cube.stl", cube), 3 }, { folder.stl("wide.stl", block({ 0, 0, 0 }, { 180, 180, 3 })), 1 } };
    options.extras.link_data   = "{\"links\": []}";
    options.extras.metadata    = { { "OnslicerProjectId", "p_1" } };
    const std::string output   = folder.file("new.3mf");
    options.dry_run            = true;
    CHECK(create(output, options)["status"] == "planned");
    CHECK_FALSE(boost::filesystem::exists(output));
    options.dry_run = false;
    const Json result = create(output, options);
    REQUIRE(result["status"] == "written");
    CHECK(result["plates"] == 2); // the wide one needs its own

    const Project is(output);
    CHECK(is.zip().read(ProjectSettingsEntry) == Project(base).zip().read(ProjectSettingsEntry));
    CHECK(is.zip().read("Metadata/filament_settings_1.config") == "{\"name\":\"mine\"}");
    CHECK_FALSE(is.zip().has("Metadata/plate_1.png"));
    CHECK_FALSE(is.zip().has("Auxiliaries/note.txt"));
    CHECK_FALSE(is.zip().has("Metadata/layer_heights_profile.txt"));
    CHECK(is.metadata("OnslicerProjectId") == "p_1");
    CHECK(is.metadata("Title").empty());
    REQUIRE(is.objects().size() == 3);
    CHECK(is.objects()[0].parts[0].name == "a & b.stl");
    CHECK(is.objects()[0].parts[0].setting("source_file")->value == "a & b.stl");
    CHECK(is.objects()[1].instances.size() == 3);

    const Loaded loaded(output);
    CHECK(loaded.config.opt_float("layer_height") == Approx(0.16));
    std::vector<BoundingBoxf3> boxes;
    for (size_t o = 0; o < 3; ++o)
        for (size_t i = 0; i < is.objects()[o].instances.size(); ++i) {
            CHECK(std::abs(loaded.lowest(o, i)) < 1e-3);
            const ModelObject  &object = *loaded.model.objects[o];
            const BoundingBoxf3 box    = box_of(object.volumes[0]->mesh().its, object.instances[i]->get_matrix() * object.volumes[0]->get_matrix());
            PlateGrid           grid   = *read_plate_grid(is.zip().read(ProjectSettingsEntry), 2);
            CHECK(grid.contains(is.objects()[o].instances[i].plate - 1, box));
            for (const BoundingBoxf3 &other : boxes)
                CHECK((box.min.x() >= other.max.x() || other.min.x() >= box.max.x() || box.min.y() >= other.max.y() || other.min.y() >= box.max.y()));
            boxes.push_back(box);
        }

    // Where each part was in its file can be computed from the file inside of the project.
    const Json report = inspect(output, {});
    CHECK(report["link_data"]["links"].is_array());
    for (const Json &o : report["objects"])
        CHECK(o["parts"][0]["source"]["computed_offset"].is_array());
    CHECK(report["objects"][0]["parts"][0]["source"]["computed_offset"][0].get<double>() == Approx(center_of(bracket()).x()));

    CHECK_THROWS_AS(create(output, options), Error); // never overwrites
}

TEST_CASE("What can not become a project", "[onslicer][create]")
{
    const Folder  folder;
    const auto    cube = block({ 0, 0, 0 }, { 20, 30, 10 });
    CreateOptions options;
    options.template_project = make_project(folder, "template.3mf", { { "old", { { "old.stl", cube } }, { place({ 50, 50, 5 }) } } });
    const std::string output = folder.file("new.3mf");
    CHECK_THROWS_AS(create(output, options), Error);
    options.parts = { { folder.stl("Cube.stl", cube, "one"), 1 }, { folder.stl("cube.stl", cube, "two"), 1 } };
    CHECK_THROWS_AS(create(output, options), Error);
    options.parts = { { folder.stl("big.stl", block({ 0, 0, 0 }, { 199, 20, 20 })), 1 } };
    CHECK(create(output, options)["status"] == "refused");
    options.policy.spacing = 0.5;
    CHECK(create(output, options)["status"] == "written");
    write_file(folder.file("bad.stl"), "solid");
    options.parts = { { folder.file("bad.stl"), 1 } };
    CHECK_THROWS_AS(create(folder.file("bad.3mf"), options), Error);
}

TEST_CASE("Plates are where the app puts them", "[onslicer][plates]")
{
    PlateGrid grid;
    grid.size  = { 100, 50 };
    grid.count = 5; // three columns
    CHECK(grid.origin(0) == Vec2d(0, 0));
    CHECK(grid.origin(2) == Vec2d(240, 0));
    CHECK(grid.origin(3) == Vec2d(0, -60));
    grid.excluded.push_back(BoundingBoxf(Vec2d(0, 0), Vec2d(18, 28)));
    const auto places = place_on_plates({ { 30, 20, 1 }, { 30, 20, 1 }, { 30, 20, 1 }, { 200, 1, 1 } }, grid, {}, 1);
    CHECK(places[0].corner.x() == Approx(19));
    CHECK(places[1].corner.x() == Approx(50));
    CHECK(places[2].plate == 0);
    CHECK(places[2].corner.y() == Approx(22));
    CHECK(places[3].plate == -1);
}
