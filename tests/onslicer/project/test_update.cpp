#include <catch2/catch.hpp>

#include "cli.hpp"
#include "fixtures.hpp"

#include "onslicer/Centers.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/Update.hpp"

#include <boost/nowide/fstream.hpp>
#include <chrono>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/param.h>
#include <unistd.h>
#endif

using namespace Fixtures;

namespace {

const std::string Mesh1 = "3D/Objects/object_1.model", Root = "3D/3dmodel.model", Config = "Metadata/model_settings.config";

bool same_place(const Vec3d &a, const Vec3d &b, double tolerance = 1e-3)
{
    INFO(a.transpose() << "  against  " << b.transpose());
    CHECK((a - b).cwiseAbs().maxCoeff() < tolerance);
    return (a - b).cwiseAbs().maxCoeff() < tolerance;
}

// Whether this process holds the file open. Windows does not let anybody replace such a file; other systems do, so there
// the update itself would not show it.
bool is_open(const std::string &path)
{
#ifdef _WIN32
    boost::system::error_code ec;
    boost::filesystem::rename(path, path + ".away", ec);
    if (!ec)
        boost::filesystem::rename(path + ".away", path);
    return bool(ec);
#else
    const boost::filesystem::path file = boost::filesystem::canonical(path);
    for (int fd = 0; fd < 1024; ++fd) {
#ifdef __APPLE__
        char name[MAXPATHLEN];
        if (fcntl(fd, F_GETPATH, name) == 0 && file == name)
            return true;
#else
        boost::system::error_code ec;
        if (boost::filesystem::read_symlink("/proc/self/fd/" + std::to_string(fd), ec) == file)
            return true;
#endif
    }
    return false;
#endif
}

UpdateOptions with(const std::vector<std::string> &meshes, const std::vector<std::string> &old = {})
{
    UpdateOptions out;
    for (const std::string &m : meshes)
        out.replacements.push_back({ m, {} });
    for (const std::string &m : old)
        out.old_meshes.push_back({ m, {} });
    return out;
}

bool found(const Json &result, const std::string &code)
{
    for (const Json &f : result["findings"])
        if (f["code"] == code)
            return true;
    return false;
}

// On the bed in every pose: the lowest point of the fixture part is put at 0.
const Vec3d Corner(3, 5, 7); // of the bracket, does not move when the arm grows

} // namespace

TEST_CASE("A longer part keeps its unchanged corner in place", "[onslicer][update]")
{
    const Folder folder;
    const auto   before = bracket(), after = bracket(50, 11);
    // One copy as exported, one turned about all axes, one mirrored.
    const std::vector<Transform3d> copies{ on_bed(before, place({ 40, 40, 0 })), on_bed(before, place({ 120, 60, 0 }, { 30, 90, 45 })), on_bed(before, place({ 60, 130, 0 }, { 0, 0, 20 }, { -1.5, 1, 2 })) };
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before } }, copies }, { "other", { { "other.stl", block({ 0, 0, 0 }, { 9, 8, 7 }) } }, { place({ 170, 170, 3.5 }) } } },
                                             { { "Metadata/unknown.json", "{}" }, { "Auxiliaries/empty", "" } });
    const auto   old = contents(project);
    const Loaded was(project);

    UpdateOptions options   = with({ folder.stl("bracket.stl", after) });
    options.dry_run         = true;
    const Json plan         = update(project, options);
    INFO(plan["findings"].dump(1));
    CHECK(plan["status"] == "planned");
    CHECK(contents(project) == old);
    options.dry_run   = false;
    const Json result = update(project, options);
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"] == plan["parts"]);
    CHECK(result["parts"][0]["old_center_from"] == "position in the project, confirmed by the new mesh");

    const Loaded is(project);
    for (size_t copy = 0; copy < copies.size(); ++copy) {
        const double raise = result["objects"][0]["raised"][copy];
        same_place(is.world(0, 0, copy, after, Corner), was.world(0, 0, copy, before, Corner) + Vec3d(0, 0, raise));
        CHECK(std::abs(is.lowest(0, copy)) < 1e-3);
    }
    CHECK(result["objects"][0]["raised"][0] == 0.); // it grew upwards
    CHECK(changed_entries(result["backup"], project) == std::vector<std::string>{ "+Auxiliaries/Onshape/src/bracket.stl", Root, Mesh1, Config });
    CHECK(contents(result["backup"]) == old);

    // Settings, ids and order are as before.
    const Project a(result["backup"].get<std::string>()), b(project);
    REQUIRE(b.objects().size() == 2);
    for (size_t o = 0; o < 2; ++o) {
        CHECK(a.objects()[o].id == b.objects()[o].id);
        CHECK(a.objects()[o].parts[0].uuid == b.objects()[o].parts[0].uuid);
        CHECK(b.objects()[o].parts[0].setting("wall_loops")->value == "5");
        CHECK(b.objects()[o].instances[0].identify == a.objects()[o].instances[0].identify);
    }
    same_place(*stored_center(b.objects()[0].parts[0]), center_of(after), 1e-5);
    CHECK(b.config_text().find("face_count=\"" + std::to_string(after.indices.size()) + "\"") != std::string::npos);

    // The mesh file is in the project now, so the next time nothing has to be guessed.
    const Json again = update(project, options);
    CHECK(again["status"] == "unchanged");
    CHECK(again["parts"][0]["old_center_from"] == "mesh file in the project");
    CHECK(sha256(read_file(project)) == result["sha256_after"]);
    UpdateOptions back = with({ folder.stl("bracket.stl", before, "back") });
    REQUIRE(update(project, back)["status"] == "written");
    const Loaded returned(project);
    for (size_t copy = 0; copy < copies.size(); ++copy) {
        const Vec3d a0 = returned.world(0, 0, copy, before, Corner), b0 = was.world(0, 0, copy, before, Corner);
        same_place(a0, b0);
    }
}

TEST_CASE("A part of an object moves in the frame of the object", "[onslicer][update]")
{
    const Folder      folder;
    const auto        base = block({ 0, 0, 0 }, { 60, 60, 5 }), before = bracket(), after = bracket(55, 10);
    const Transform3d inner = place({ 4, -3, 12 }, { 0, 0, 90 }, { 1, 1.2, 1 });
    const Transform3d copy  = on_bed(base, place({ 100, 100, 0 }, { 0, 0, 30 }));
    const std::string assemble = "   <assemble_item object_id=\"3\" instance_id=\"0\" transform=\"" + matrix_to_3mf(place({ 7, 8, 9 }, { 0, 20, 0 })) + "\" offset=\"0 0 0\" />\n"
                                 "   <assemble_item object_id=\"3\" volume_id=\"1\" transform=\"" + matrix_to_3mf(place({ 1, 2, 3 }, { 45, 0, 0 })) + "\" />\n";
    const std::string project = make_project(folder, "p.3mf", { { "assembly", { { "base.stl", base }, { "bracket.stl", before, inner } }, { copy } } },
                                             { { "Metadata/brim_ear_points.txt", "brim_points_format_version=1\nobject_id=1|1.000000 2.000000 -2.500000 5.000000 0 3.000000 4.000000 -5.000000 5.000000 1\n" } }, assemble);
    const Loaded was(project);
    const Json   result = update(project, with({ folder.stl("bracket.stl", after) }));
    REQUIRE(result["status"] == "written");
    CHECK(found(result, "brim-ears"));
    const Loaded is(project);
    same_place(is.world(0, 1, 0, after, Corner), was.world(0, 1, 0, before, Corner));
    same_place(is.world(0, 0, 0, base, { 0, 0, 0 }), was.world(0, 0, 0, base, { 0, 0, 0 }));
    same_place(is.assembled(0, 1, 0, after, Corner), was.assembled(0, 1, 0, before, Corner));
    // Ears are in the frame of the centered mesh of their part.
    const auto &ears_was = was.model.objects[0]->brim_points, &ears_is = is.model.objects[0]->brim_points;
    REQUIRE(ears_is.size() == 2);
    same_place(ears_is[0].pos.cast<double>(), ears_was[0].pos.cast<double>());
    same_place(ears_is[1].pos.cast<double>() + center_of(after), ears_was[1].pos.cast<double>() + center_of(before));
}

TEST_CASE("Each object finds its own lines in the files with numbers of objects", "[onslicer][update]")
{
    const Folder      folder;
    const auto        cube = block({ 0, 0, 0 }, { 20, 20, 10 }), higher = block({ 0, 0, 0 }, { 20, 20, 11 });
    const auto        object = [&](const std::string &name, double x) { return FixtureObject{ name, { { name + ".stl", cube } }, { on_bed(cube, place({ x, 60, 0 })) } }; };
    std::string       ears = "brim_points_format_version=1\nobject_id=4|3.500000 2.000000 -5.000000 5.000000 0\nobject_id=2|2.000000 2.000000 -5.000000 5.000000 0\n"
                             "object_id=1|3.000000 2.000000 -5.000000 5.000000 0 4.000000 2.000000 -5.000000 5.000000 0";
    if (GENERATE(false, true)) // the line ends stay as they are
        boost::replace_all(ears, "\n", "\r\n");
    const std::string project = make_project(folder, "p.3mf", { object("a", 30), object("b", 60), object("a", 90), object("a", 120) },
                                             { { "Metadata/brim_ear_points.txt", ears }, { "Metadata/layer_heights_profile.txt", "object_id=3|0;1\nobject_id=2|0;1\n" }, { "Metadata/layer_config_ranges.xml", "<objects><object id=\"4\"/><object id=\"2\"/></objects>" } });
    const Json result = update(project, with({ folder.stl("a.stl", higher) }));
    INFO(result["findings"].dump(1));
    REQUIRE(result["status"] == "written");
    std::string codes;
    for (const Json &f : result["findings"])
        if (const std::string code = f["code"]; code == "brim-ears" || code == "layer-heights" || code == "layer-ranges")
            codes += code + " " + std::to_string(f["object_id"].get<int>()) + ", ";
    CHECK(codes == "brim-ears 2, layer-heights 6, brim-ears 8, layer-ranges 8, "); // the objects have the ids 2, 4, 6 and 8
    // The center of the new mesh is 0.5 mm higher.
    std::string expected = ears;
    for (const char *x : { "3.500000", "3.000000", "4.000000" })
        boost::replace_first(expected, std::string(x) + " 2.000000 -5.000000", std::string(x) + " 2.000000 -5.500000");
    CHECK(Project(project).zip().read("Metadata/brim_ear_points.txt") == expected);
}

TEST_CASE("The only part of an object keeps its place in the assembly view", "[onslicer][update]")
{
    const Folder      folder;
    const auto        before = bracket(), after = bracket(60);
    const bool        own_matrix = GENERATE(false, true);
    std::string       assemble   = "   <assemble_item object_id=\"2\" instance_id=\"0\" transform=\"" + matrix_to_3mf(place({ 7, 8, 9 }, { 0, 20, 70 })) + "\" offset=\"0 0 0\" />\n";
    if (own_matrix)
        assemble += "   <assemble_item object_id=\"2\" volume_id=\"0\" transform=\"" + matrix_to_3mf(place({ 1, 2, 3 }, { 45, 0, 0 })) + "\" />\n";
    // Version 0: ears in the frame of the object.
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before } }, { on_bed(before, place({ 60, 60, 0 }, { 0, 0, 10 })) } } },
                                             { { "Metadata/brim_ear_points.txt", "object_id=1|1.000000 2.000000 -5.000000 5.000000\n" } }, assemble);
    const Loaded was(project);
    REQUIRE(update(project, with({ folder.stl("bracket.stl", after) }))["status"] == "written");
    const Loaded is(project);
    same_place(is.world(0, 0, 0, after, Corner), was.world(0, 0, 0, before, Corner));
    same_place(is.assembled(0, 0, 0, after, Corner), was.assembled(0, 0, 0, before, Corner));
    same_place(is.model.objects[0]->instances[0]->get_matrix() * is.model.objects[0]->brim_points[0].pos.cast<double>(),
         was.model.objects[0]->instances[0]->get_matrix() * was.model.objects[0]->brim_points[0].pos.cast<double>());
}

TEST_CASE("Brim ears of a part that is not in the object stay as they are", "[onslicer][update]")
{
    const Folder folder;
    const auto   before = bracket(), after = bracket(55, 10);
    std::string  ears   = "brim_points_format_version=1\nobject_id=1|1.000000 2.000000 -2.500000 5.000000 0";
    for (int i = 0; i < 2; ++i)
        ears += " 3.000000 4.000000 -5.000000 5.000000 2000000000";
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before } }, { on_bed(before, place({ 60, 60, 0 })) } } }, { { "Metadata/brim_ear_points.txt", ears + "\n" } });
    const auto        began   = std::chrono::steady_clock::now();
    REQUIRE(update(project, with({ folder.stl("bracket.stl", after) }))["status"] == "written");
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() < 10.);
    const Loaded is(project);
    REQUIRE(is.model.objects[0]->brim_points.size() == 3);
    CHECK(is.model.objects[0]->brim_points[0].volume_idx == 0);
    same_place(is.model.objects[0]->brim_points[0].pos.cast<double>() + center_of(after), Vec3d(1, 2, -2.5) + center_of(before));
    CHECK(is.model.objects[0]->brim_points[2].volume_idx == 2000000000);
    same_place(is.model.objects[0]->brim_points[2].pos.cast<double>(), Vec3d(3, 4, -5));
}

TEST_CASE("All parts with a shared mesh change together", "[onslicer][update]")
{
    const Folder      folder;
    const auto        before = bracket(), after = bracket(50, 10);
    const Transform3d turned = place({ 0, 50, 0 }, { 0, 0, 180 });
    const std::string project = make_project(folder, "p.3mf", { { "pair", { { "bracket.stl", before }, { "renamed", before, turned, "normal_part", "", 0 } }, { on_bed(before, place({ 80, 80, 0 })) } } });
    const Loaded      was(project);
    UpdateOptions     options = with({ folder.stl("bracket.stl", after) });
    if (GENERATE(true, false)) { // both of them by name, as a program does
        const std::string file = options.replacements.front().mesh_file;
        options.replacements.clear();
        const Project shown(project);
        for (const Part &part : shown.objects()[0].parts)
            options.replacements.push_back({ file, "guid:" + part.uuid });
    }
    const Json result = update(project, options);
    REQUIRE(result["status"] == "written");
    CHECK(found(result, "shared-mesh"));
    CHECK(result["parts"].size() == 1);
    CHECK(result["parts"][0]["used_by"].size() == 2);
    const Loaded is(project);
    for (size_t part : { 0, 1 }) {
        same_place(is.world(0, part, 0, after, Corner), was.world(0, part, 0, before, Corner));
        CHECK(is.model.objects[0]->volumes[part]->mesh().its.indices.size() == after.indices.size());
    }
}

TEST_CASE("A question that no answer settles is asked once and planned once", "[onslicer][update]")
{
    // Made up: no policy can set this level. It stands for all reasons that an answer leaves open, also those to come.
    const Folder      folder;
    const auto        before  = bracket();
    const std::string project = make_project(folder, "p.3mf", { { "pair", { { "bracket.stl", before }, { "bracket.stl", before, place({ 0, 50, 0 }), "normal_part", "", 0 } }, { on_bed(before, place({ 80, 80, 0 })) } } });
    auto              after   = bracket(50, 10);
    const bool        moved   = GENERATE(false, true); // then there is another question before it
    if (moved)
        after = before;
    if (moved)
        for (stl_vertex &v : after.vertices)
            v.x() += 10.f;
    UpdateOptions options                = with({ folder.stl("bracket.stl", after) }, { folder.stl("bracket.stl", before, "old") });
    options.policy.levels["shared-mesh"] = "ask";
    const std::string hash               = sha256(read_file(project));
    const Json        result             = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "needs-decision");
    CHECK(result["decision"]["about"] == (moved ? "moved" : "unsure"));
    REQUIRE(result["decision"]["choices"].size() == 2);
    for (const Json &choice : result["decision"]["choices"])
        CHECK(choice.at("status") == "needs-decision");
    for (const char *answer : { "apply", "skip" }) {
        options.policy.apply("unsure", answer);
        options.policy.apply("moved", "stay");
        CHECK(update(project, options)["status"] == "needs-decision");
    }
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("The same mesh changes nothing", "[onslicer][update]")
{
    const Folder      folder;
    const auto        its     = bracket();
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", its, Transform3d::Identity(), "normal_part", "paint_supports=\"4\"" } }, { on_bed(its, place({ 40, 40, 0 })) } } });
    const std::string hash    = sha256(read_file(project));
    CHECK(update(project, with({ folder.stl("bracket.stl", its) }))["status"] == "unchanged");
    CHECK(sha256(read_file(project)) == hash);
    CHECK_FALSE(boost::filesystem::exists(folder.file(".onslicer")));

    // Written anyway, it still means the same.
    const Loaded  was(project);
    UpdateOptions options     = with({ folder.stl("bracket.stl", its) });
    options.rewrite_unchanged = true;
    options.policy.paint      = "keep";
    REQUIRE(update(project, options)["status"] == "written");
    const Loaded is(project);
    same_place(is.world(0, 0, 0, its, Corner), was.world(0, 0, 0, its, Corner), 1e-5);
    CHECK_FALSE(is.model.objects[0]->volumes[0]->supported_facets.empty());
}

TEST_CASE("A part that was moved inside its file", "[onslicer][update]")
{
    const Folder      folder;
    const auto        before = bracket(), moved = bracket(40, 10, { 23, 5, 7 }), moved_and_longer = bracket(48, 10, { 23, 5, 7 });
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before, Transform3d::Identity(), "normal_part", "paint_color=\"8\"" } }, { on_bed(before, place({ 60, 60, 0 }, { 0, 0, 90 })) } } });
    const Loaded      was(project);
    const Vec3d       corner = was.world(0, 0, 0, before, Corner), new_corner(23, 5, 7);

    SECTION("follows on the plate when the old mesh file proves it")
    {
        UpdateOptions options = with({ folder.stl("bracket.stl", moved) }, { folder.stl("bracket.stl", before, "old") });
        options.policy.moved  = "follow";
        const Json result     = update(project, options);
        REQUIRE(result["status"] == "written");
        CHECK(found(result, "moved-in-file"));
        CHECK(result["parts"][0]["action"] == "move");
        const Loaded is(project);
        same_place(is.world(0, 0, 0, moved, new_corner), corner + Vec3d(0, 20, 0)); // turned by 90 degrees
        CHECK_FALSE(is.model.objects[0]->volumes[0]->mmu_segmentation_facets.empty()); // same shape, so the paint is still right
    }
    SECTION("is a question at first")
    {
        const auto        mesh    = GENERATE_COPY(as<indexed_triangle_set>(), moved, moved_and_longer);
        const std::string hash    = sha256(read_file(project));
        UpdateOptions     options = with({ folder.stl("bracket.stl", mesh) }, { folder.stl("bracket.stl", before, "old") });
        options.dry_run           = GENERATE(true, false);
        options.extras.link_data  = Json{ { "schema", "onslicer.link/1" }, { "links", { { { "id", "l_a" }, { "mesh_file", "bracket.stl" } } } } }.dump();
        const Json result         = update(project, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "needs-decision");
        CHECK(result["level"] == "ask");
        CHECK(sha256(read_file(project)) == hash);
        CHECK_FALSE(boost::filesystem::exists(folder.file(".onslicer")));
        const Json &decision = result["decision"];
        CHECK(decision["about"] == "moved");
        REQUIRE(decision["moved"].size() == 1);
        CHECK(decision["moved"][0]["link"] == "l_a");
        CHECK(decision["moved"][0]["mesh_file"] == "bracket.stl");
        CHECK(decision["moved"][0]["cut"] == false);
        CHECK(decision["moved"][0]["parts"][0]["name"] == "bracket.stl");
        same_place(Vec3d(decision["moved"][0]["by"][0], decision["moved"][0]["by"][1], decision["moved"][0]["by"][2]), Vec3d(20, 0, 0), 1e-4);

        // Each answer does what its plan said.
        for (const std::string choice : { "stay", "follow" }) {
            UpdateOptions answer = options;
            answer.dry_run       = false;
            answer.policy.moved  = choice;
            answer.output        = folder.file(choice + ".3mf");
            const Json done      = update(project, answer), &plan = decision["choices"][choice];
            REQUIRE(plan["status"] == "planned");
            REQUIRE(done["status"] == "written");
            for (const char *key : { "level", "parts", "objects", "findings" })
                CHECK(plan[key] == done[key]);
            same_place(Loaded(answer.output).world(0, 0, 0, mesh, new_corner), choice == "stay" ? corner : Vec3d(corner + Vec3d(0, 20, 0)));
        }
    }
    SECTION("a refusal comes before the question")
    {
        UpdateOptions options = with({ folder.stl("bracket.stl", moved_and_longer) }, { folder.stl("bracket.stl", before, "old") });
        options.policy.apply("levels.paint-dropped", "refuse");
        const Json result = update(project, options);
        CHECK(result["status"] == "refused");
        CHECK(result.count("decision") == 0);
    }
    SECTION("stays when the policy says so")
    {
        const auto    mesh   = GENERATE_COPY(as<indexed_triangle_set>(), moved, moved_and_longer);
        UpdateOptions options = with({ folder.stl("bracket.stl", mesh) }, { folder.stl("bracket.stl", before, "old") });
        options.policy.moved  = "stay";
        REQUIRE(update(project, options)["status"] == "written");
        same_place(Loaded(project).world(0, 0, 0, mesh, new_corner), corner);
        same_place(*stored_center(Project(project).objects()[0].parts[0]), center_of(mesh), 1e-5);
        CHECK(update(project, options)["status"] == "unchanged");
    }
    SECTION("is refused without the old mesh file, unless the policy picks a side")
    {
        UpdateOptions options = with({ folder.stl("bracket.stl", moved_and_longer) });
        const Json    refused = update(project, options);
        CHECK(refused["status"] == "refused");
        CHECK(found(refused, "center-unverified"));
        options.policy.old_center = "geometry";
        options.output            = folder.file("geometry.3mf");
        REQUIRE(update(project, options)["status"] == "written");
        same_place(Loaded(options.output).world(0, 0, 0, moved_and_longer, new_corner), corner);
        options.policy.old_center = "stored";
        options.policy.moved      = "follow";
        options.output            = folder.file("stored.3mf");
        REQUIRE(update(project, options)["status"] == "written");
        same_place(Loaded(options.output).world(0, 0, 0, moved_and_longer, new_corner), corner + Vec3d(0, 20, 0));
    }
}

TEST_CASE("A part that grew on one side did not move", "[onslicer][update]")
{
    // Towers on a base. A thicker base moves nearly all vertices, but not the underside.
    const auto towers = [](float thick, const Vec3f &at) {
        indexed_triangle_set out = block(at, at + Vec3f(40, 40, thick));
        for (int i = 0; i < 9; ++i) {
            const Vec3f low = at + Vec3f(2.f + 13.f * float(i % 3), 2.f + 13.f * float(i / 3), thick);
            its_merge(out, block(low, low + Vec3f(10, 10, 20)));
        }
        return out;
    };
    const Folder      folder;
    const Vec3f       at(3, 5, 7);
    const auto        before = towers(3, at), grown = towers(5, at);
    const std::string project = make_project(folder, "p.3mf", { { "towers", { { "towers.stl", before } }, { on_bed(before, place({ 60, 60, 0 }, { 0, 90, 0 })) } } });
    const Loaded      was(project);
    UpdateOptions     options = with({ folder.stl("towers.stl", grown) }, { folder.stl("towers.stl", before, "old") });
    options.policy.moved      = GENERATE(as<std::string>{}, "ask", "stay", "follow");
    options.policy.bed        = "leave";
    const Json result         = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK_FALSE(found(result, "moved-in-file"));
    const Vec3d corner = at.cast<double>(); // of the underside
    same_place(Loaded(project).world(0, 0, 0, grown, corner), was.world(0, 0, 0, before, corner));

    // The same part, moved, and also with another base.
    options.policy.moved = "ask";
    for (const auto &mesh : { towers(5, at + Vec3f(0, 0, 2)), towers(5, at + Vec3f(4, 0, 0)) }) {
        options.replacements = with({ folder.stl("towers.stl", mesh) }).replacements;
        options.old_meshes   = { { folder.stl("towers.stl", grown, "old"), {} } };
        CHECK(update(project, options)["status"] == "needs-decision");
    }
    // By the distance of the towers: most walls are where another wall was.
    for (const float thick : { 5.f, 6.f }) {
        options.replacements = with({ folder.stl("towers.stl", towers(thick, at + Vec3f(13, 0, 0))) }).replacements;
        CHECK(update(project, options)["status"] == "needs-decision");
    }
}

TEST_CASE("A part that moved in its file, changed a little, or both, lands at the right place", "[onslicer][update]")
{
    // Nine towers on a base; 13 is the distance from one to the next.
    const auto towers = [](float thick, const Vec3f &at) {
        indexed_triangle_set out = block(at, at + Vec3f(40, 40, thick));
        for (int i = 0; i < 9; ++i) {
            const Vec3f low = at + Vec3f(2.f + 13.f * float(i % 3), 2.f + 13.f * float(i / 3), thick);
            its_merge(out, block(low, low + Vec3f(10, 10, 20)));
        }
        return out;
    };
    const Vec3f at(3, 5, 7);
    const Vec3f by    = GENERATE(Vec3f(0, 0, 0), Vec3f(4, 0, 0), Vec3f(0, 4, 0), Vec3f(13, 0, 0), Vec3f(13, 13, 0));
    const float thick = GENERATE(5.f, 6.f, 4.f);
    const bool  moved = by.norm() > 0;
    if (!moved && thick == 5.f)
        return;
    const Folder      folder;
    const auto        before = towers(5, at), after = towers(thick, at + by);
    const std::string project = make_project(folder, "p.3mf", { { "towers", { { "towers.stl", before } }, { on_bed(before, place({ 60, 60, 0 })) } } });
    const Loaded      was(project);
    UpdateOptions     options = with({ folder.stl("towers.stl", after) }, { folder.stl("towers.stl", before, "old") });
    const bool        by_name = GENERATE(true, false);
    if (!by_name)
        options.replacements[0].part = "guid:" + Project(project).objects()[0].parts[0].uuid;
    INFO("by " << by.transpose() << ", base " << thick << ", by name " << by_name);
    const Vec3d corner = at.cast<double>(), now = (at + by).cast<double>(); // of the underside
    for (const std::string answer : { "ask", "stay", "follow" }) {
        INFO("answer " << answer);
        options.policy.moved = answer;
        options.output       = folder.file(answer + ".3mf");
        const Json result    = update(project, options);
        INFO(result.dump(1));
        CHECK(found(result, "moved-in-file") == moved);
        if (moved && answer == "ask") {
            CHECK(result["status"] == "needs-decision");
            CHECK(result["decision"]["about"] == "moved");
            continue;
        }
        REQUIRE(result["status"] == "written");
        same_place(Loaded(options.output).world(0, 0, 0, after, now), was.world(0, 0, 0, before, corner) + (answer == "follow" ? by : Vec3f(0, 0, 0)).cast<double>());
    }
}

TEST_CASE("A part that moved in its file and got longer or shorter at one end is asked about", "[onslicer][update]")
{
    // Nine towers on a base. The base begins earlier than the move alone would say, or ends earlier.
    const auto towers = [](const Vec3f &at, float at_start, float at_end) {
        indexed_triangle_set out = block(at + Vec3f(-at_start, 0, 0), at + Vec3f(40 + at_end, 40, 5));
        for (int i = 0; i < 9; ++i) {
            const Vec3f low = at + Vec3f(2.f + 13.f * float(i % 3), 2.f + 13.f * float(i / 3), 5);
            its_merge(out, block(low, low + Vec3f(10, 10, 20)));
        }
        return out;
    };
    struct Row { float by, at_start, at_end; };
    const Row row = GENERATE(Row{ 2, 1.1f, 0 }, Row{ 2, 0, -1.1f }, Row{ 4, 1, 0 }, Row{ 4, 2.2f, 0 }, Row{ 4, 8, 0 }, Row{ 4, 0, 4 }, Row{ 7, 3.8f, 0 },
                             Row{ 7, 0, -3.8f }, Row{ 10, 5.4f, 0 }, Row{ 20, 10.8f, 0 }, Row{ 50, 27, 0 });
    INFO("by " << row.by << ", longer by " << row.at_start << " and " << row.at_end);
    const Vec3f       at(3, 5, 7), by(row.by, 0, 0);
    const Folder      folder;
    const auto        before = towers(at, 0, 0), after = towers(at + by, row.at_start, row.at_end);
    const std::string project = make_project(folder, "p.3mf", { { "towers", { { "towers.stl", before } }, { on_bed(before, place({ 60, 60, 0 })) } } });
    const std::string mesh = folder.stl("towers.stl", after), old = folder.stl("towers.stl", before, "old");
    const Loaded      was(project);
    const Vec3d       tower = (at + Vec3f(2, 2, 25)).cast<double>();
    for (const std::string answer : { "", "stay", "follow" }) {
        INFO("answer " << answer);
        const std::string        out  = folder.file("out" + answer + ".3mf");
        std::vector<std::string> args = { "update", project, "--mesh", mesh, "--old-mesh", old, "--output", out };
        if (!answer.empty())
            args.insert(args.end(), { "--when-moved", answer });
        const Run result = run(args, folder);
        INFO(result.json.dump(1));
        CHECK(found(result.json, "moved-in-file"));
        if (answer.empty()) {
            CHECK(result.code == 4);
            CHECK(result.json["status"] == "needs-decision");
            CHECK((result.json.contains("decision") && result.json["decision"]["about"] == "moved"));
            CHECK_FALSE(boost::filesystem::exists(out));
            continue;
        }
        CHECK(result.code == 0);
        CHECK(result.json["status"] == "written");
        if (result.json["status"] == "written")
            same_place(Loaded(out).world(0, 0, 0, after, tower + by.cast<double>()), was.world(0, 0, 0, before, tower) + (answer == "follow" ? by : Vec3f(0, 0, 0)).cast<double>());
    }
}

TEST_CASE("The towers say whether a part with another base moved", "[onslicer][update]")
{
    // High towers on a thin plate: nearly all of the surface is theirs.
    const auto part = [](float left, float right, float towers, float high) {
        indexed_triangle_set out = block({ left, 0, 0 }, { right, 40, 3 });
        for (int i = 0; i < 8; ++i) {
            const Vec3f low(towers + 15.f + 20.f * float(i % 4), 6.f + 18.f * float(i / 4), 3);
            its_merge(out, block(low, low + Vec3f(8, 8, high)));
        }
        return out;
    };
    struct Row { bool moved; float high; };
    const auto [moved, high] = GENERATE(Row{ false, 40 }, Row{ false, 60 }, Row{ true, 60 });
    const bool        by_name = GENERATE(true, false);
    const float       by      = moved ? 10.f : 0.f;
    const Folder      folder;
    // The towers moved with the right end and the left end stayed, or they stayed and both ends of the base went the same way.
    const auto        before = part(0, 100, 0, high), after = part(moved ? 0.f : 10.f, 110, by, high);
    const std::string project = make_project(folder, "p.3mf", { { "plate", { { "plate.stl", before } }, { on_bed(before, place({ 60, 60, 0 })) } } });
    const std::string mesh = folder.stl("plate.stl", after), old = folder.stl("plate.stl", before, "old");
    const std::string guid = Project(project).objects()[0].parts[0].uuid;
    const Loaded      was(project);
    const Vec3d       tower(15, 6, 3 + high), now = tower + Vec3d(by, 0, 0);
    INFO("moved " << moved << ", by name " << by_name << ", height " << high);
    for (const std::string answer : { "", "stay", "follow" }) {
        INFO("answer " << answer);
        const std::string        out  = folder.file("out" + answer + ".3mf");
        std::vector<std::string> args = { "update", project, "--output", out };
        if (by_name)
            args.insert(args.end(), { "--mesh", mesh, "--old-mesh", old });
        else
            args.insert(args.end(), { "--part", "guid:" + guid + "=" + mesh, "--old-part", "guid:" + guid + "=" + old });
        if (!answer.empty())
            args.insert(args.end(), { "--when-moved", answer });
        const Run result = run(args, folder);
        INFO(result.json.dump(1));
        CHECK(found(result.json, "moved-in-file") == moved);
        if (moved && answer.empty()) {
            CHECK(result.code == 4);
            CHECK(result.json["status"] == "needs-decision");
            CHECK_FALSE(boost::filesystem::exists(out));
            continue;
        }
        CHECK(result.code == 0);
        CHECK(result.json["status"] == "written");
        if (result.json["status"] == "written")
            same_place(Loaded(out).world(0, 0, 0, after, now), was.world(0, 0, 0, before, tower) + Vec3d(answer == "follow" ? by : 0., 0, 0));
    }
}

TEST_CASE("A part that got thicker on both sides grows in its place, without a question", "[onslicer][update]")
{
    // Seen from the side with the bed, a move with one end made longer looks the same. Only a cut makes that a question.
    struct Plate { float x, z; bool boss; };
    const Plate plate = GENERATE(Plate{ 60, 20, true }, Plate{ 60, 4, false }, Plate{ 40, 6.5f, false }, Plate{ 60, 7, false });
    const int   axis  = GENERATE(0, 2);
    const auto  base  = [&plate, axis](float below, float above) {
        const float          x = axis == 0 ? 1.f : 0.f, z = 1.f - x;
        indexed_triangle_set out = block({ -x * below, 0, -z * below }, { plate.x + x * above, 40, plate.z + z * above });
        if (plate.boss)
            its_merge(out, block({ 5, 5, plate.z + z * above }, { 20, 23, plate.z + z * above + 8 }));
        return out;
    };
    const Folder      folder;
    const auto        before  = base(0, 0);
    const std::string links   = Json{ { "schema", "onslicer.link/1" }, { "links", { { { "id", "l_a" }, { "mesh_file", "plate.stl" } } } } }.dump();
    const std::string project = make_project(folder, "p.3mf", { { "plate", { { "plate.stl", before } }, { on_bed(before, place({ 60, 60, 0 })) } } }, { { LinkDataEntry, links } });
    const auto        box_in  = [&project] { return Loaded(project).model.objects[0]->instance_bounding_box(0); };
    const auto        was     = box_in();
    const std::string old     = folder.stl("plate.stl", before, "old");
    const bool        by_name = GENERATE(true, false);
    INFO("plate " << plate.x << " x 40 x " << plate.z << ", axis " << axis << ", by name " << by_name);
    // To both sides, and then to one side only. By name a thin plate that got a third thicker at one side is refused.
    for (const auto &grown : { std::pair<float, float>{ 1.f, 1.f }, { 1.f, 3.f } }) {
        if (by_name && !plate.boss && axis == 2 && grown.second > 1.f)
            break;
        UpdateOptions options = with({ folder.stl("plate.stl", base(grown.first, grown.second)) }, { old });
        if (!by_name)
            options.replacements[0].part = "guid:" + Project(project).objects()[0].parts[0].uuid;
        if (grown.second > 1.f)
            options.old_meshes = { { folder.stl("plate.stl", base(1.f, 1.f), "old2"), {} } };
        const Json result = update(project, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK_FALSE(found(result, "moved-in-file"));
        if (grown.second == 1.f)
            CHECK_FALSE(found(result, "different-part"));
        const BoundingBoxf3 is = box_in();
        CHECK(is.min.z() == Approx(0.).margin(1e-3)); // on the bed again
        CHECK(is.size()[axis] == Approx(was.size()[axis] + grown.first + grown.second).margin(1e-3));
        if (axis == 0) {
            CHECK(is.min.x() == Approx(was.min.x() - grown.first).margin(1e-3));
            CHECK(is.max.x() == Approx(was.max.x() + grown.second).margin(1e-3));
        }
        CHECK(update(project, options)["status"] == "unchanged");
    }
}

TEST_CASE("A stale position in the project is not believed", "[onslicer][update]")
{
    const Folder      folder;
    const auto        before = bracket(), after = bracket(60);
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before } }, { on_bed(before, place({ 40, 40, 0 })) } } }, {}, {}, { 10, 0, 0 });
    CHECK(update(project, with({ folder.stl("bracket.stl", after) }))["status"] == "refused");
    const Loaded was(project);
    const Json   result = update(project, with({ folder.stl("bracket.stl", after) }, { folder.stl("bracket.stl", before, "old") }));
    REQUIRE(result["status"] == "written");
    same_place(Loaded(project).world(0, 0, 0, after, Corner), was.world(0, 0, 0, before, Corner));
    // An old file that is not the mesh in the project proves nothing.
    CHECK(found(update(project, with({ folder.stl("bracket.stl", before) }, { folder.stl("bracket.stl", bracket(33), "wrong") })), "old-mesh-differs"));
}

TEST_CASE("One side of a part moves against the other", "[onslicer][update]")
{
    // The far end with its many vertices moves, and the near end, which is smaller, has to stay.
    const Folder folder;
    auto         comb = [](float x) {
        indexed_triangle_set out = block({ 0, 0, 0 }, { 10, 30, 5 });
        for (int i = 0; i < 3; ++i)
            its_merge(out, block({ x, float(10 * i), 0 }, { x + 10, float(10 * i + 7), 5 }));
        return out;
    };
    const auto        before = comb(20), after = comb(24);
    const std::string project = make_project(folder, "p.3mf", { { "comb", { { "comb.stl", before } }, { on_bed(before, place({ 60, 60, 0 })) } } });
    const Loaded      was(project);
    const auto        old = GENERATE(false, true);
    const Json        result = update(project, with({ folder.stl("comb.stl", after) }, old ? std::vector<std::string>{ folder.stl("comb.stl", before, "old") } : std::vector<std::string>{}));
    REQUIRE(result["status"] == "written");
    CHECK_FALSE(found(result, "moved-in-file"));
    same_place(Loaded(project).world(0, 0, 0, after, { 0, 0, 0 }), was.world(0, 0, 0, before, { 0, 0, 0 }));
}

TEST_CASE("Paint that is split deeper than 64 levels is refused", "[onslicer][update][cli]")
{
    const Folder folder;
    const auto   before = bracket();
    // One side is split at each level. The digits are in reverse order.
    const int         levels  = GENERATE(64, 65, 100);
    const std::string layer   = GENERATE("paint_supports", "paint_seam", "paint_color", "paint_fuzzy_skin");
    const std::string paint   = std::string(size_t(levels) + 1, '4') + std::string(size_t(levels), '1');
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before, Transform3d::Identity(), "normal_part", layer + "=\"" + paint + "\"" } }, { on_bed(before, place({ 40, 40, 0 })) } } });
    const std::string hash = sha256(read_file(project)), after = folder.stl("bracket.stl", bracket(60));
    const Run         keep = run({ "update", project, "--mesh", after, "--set", "paint=keep" }, folder);
    INFO(levels << "\n" << layer << "\n" << keep.json.dump(1));
    if (levels <= 64)
        CHECK(keep.json["status"] == "written");
    else {
        CHECK(keep.code == 1);
        CHECK(keep.json.value("error", "").find("the paint of bracket.stl is split too deeply") != std::string::npos);
        CHECK(sha256(read_file(project)) == hash);
        for (const auto &file : boost::filesystem::directory_iterator(boost::filesystem::path(project).parent_path())) // no backup and nothing half finished
            CHECK(file.path().filename().string().find("onslicer") == std::string::npos);
        CHECK(run({ "update", project, "--mesh", after, "--set", "paint=keep", "--dry-run" }, folder).code == 1);
        // Without the paint it is updated.
        CHECK(run({ "update", project, "--mesh", after, "--set", "paint=drop" }, folder).json["status"] == "written");
    }
}

TEST_CASE("Paint on a changed part", "[onslicer][update]")
{
    const Folder      folder;
    const auto        before = bracket(), after = bracket(60);
    // The first triangle is at the bottom.
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before, Transform3d::Identity(), "normal_part", "paint_supports=\"4\" paint_seam=\"8\"" } }, { on_bed(before, place({ 40, 40, 0 })) } } });
    UpdateOptions     options = with({ folder.stl("bracket.stl", after) });
    SECTION("is dropped and reported")
    {
        const Json result = update(project, options);
        REQUIRE(result["status"] == "written");
        CHECK(found(result, "paint-dropped"));
        CHECK(Loaded(project).model.objects[0]->volumes[0]->supported_facets.empty());
    }
    SECTION("can stop the update")
    {
        options.policy.apply("levels.paint-dropped", "refuse");
        CHECK(update(project, options)["status"] == "refused");
    }
    SECTION("can be put on the new mesh")
    {
        const Loaded was(project);
        options.policy.paint = "keep";
        REQUIRE(update(project, options)["status"] == "written");
        const Loaded       is(project);
        const ModelVolume &a = *was.model.objects[0]->volumes[0], &b = *is.model.objects[0]->volumes[0];
        const auto         area = [](const indexed_triangle_set &its, double *lowest) {
            double out = 0;
            for (const auto &t : its.indices) {
                const Vec3d p = its.vertices[t[0]].cast<double>(), q = its.vertices[t[1]].cast<double>(), r = its.vertices[t[2]].cast<double>();
                out += (q - p).cross(r - p).norm() / 2;
                *lowest = std::max({ *lowest, p.z(), q.z(), r.z() });
            }
            return out;
        };
        double       top_a = -1e9, top_b = -1e9;
        const double painted_a = area(a.supported_facets.get_facets(a, EnforcerBlockerType::ENFORCER), &top_a);
        const double painted_b = area(b.supported_facets.get_facets(b, EnforcerBlockerType::ENFORCER), &top_b);
        CHECK(painted_a > 0);
        CHECK(painted_b > 0.5 * painted_a);
        CHECK(top_b < b.mesh().bounding_box().min.z() + 1); // still only at the bottom
        CHECK_FALSE(b.seam_facets.empty());
    }
}

TEST_CASE("Things that stop an update", "[onslicer][update]")
{
    const Folder      folder;
    const auto        its     = bracket();
    std::string       cut     = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<objects>\n <object id=\"1\">\n  <cut_id id=\"12345\" check_sum=\"2\" connectors_cnt=\"0\"/>\n </object>\n</objects>\n";
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", its } }, { on_bed(its, place({ 40, 40, 0 })) } } });
    const std::string hash    = sha256(read_file(project)), longer = folder.stl("bracket.stl", bracket(60));

    SECTION("the project is open in a running app")
    {
        const std::string session = folder.folder("tmp/bamboo_model/Mon_Jan_01/00_00_00#1#1");
#ifdef _WIN32
        const long self = long(_getpid());
#else
        const long self = long(getpid());
#endif
        write_file(session + "/lock.txt", std::to_string(self));
        write_file(session + "/origin.txt", project);
        UpdateOptions options = with({ longer });
        options.temp_folders  = { folder.file("tmp") };
        const Json result     = update(project, options);
        CHECK(result["status"] == "project-open");
        CHECK(found(result, "project-open"));
        CHECK_THROWS_AS(options.policy.apply("levels.project-open", "warn"), Error);
        InspectOptions look;
        look.temp_folders = options.temp_folders;
        CHECK(inspect(project, look)["open"]["open"] == true);
        // A process that is younger than the lock file only got the same number.
        const std::time_t now = std::time(nullptr);
        boost::filesystem::last_write_time(session + "/lock.txt", now - 365 * 24 * 3600);
        CHECK_FALSE(inspect(project, look)["open"]["open"] == true);
        boost::filesystem::last_write_time(session + "/lock.txt", now);
        // A dead process does not count, another project does not either.
        write_file(session + "/lock.txt", "99999999");
        CHECK_FALSE(inspect(project, look)["open"]["open"] == true);
        write_file(session + "/lock.txt", std::to_string(self));
        write_file(session + "/origin.txt", project + "x");
        CHECK_FALSE(inspect(project, look)["open"]["open"] == true);
    }
    SECTION("the part was cut")
    {
        const std::string other = make_project(folder, "cut.3mf", { { "bracket", { { "bracket.stl", its } }, { on_bed(its, place({ 40, 40, 0 })) } } }, { { "Metadata/cut_information.xml", cut } });
        const Json        result = update(other, with({ longer }));
        CHECK(result["status"] == "refused");
        CHECK(found(result, "cut-part"));
    }
    SECTION("the new mesh is another part")
    {
        // Turned by 90 degrees and in inches.
        const auto mesh = GENERATE(block({ 0, 0, 0 }, { 300, 2, 2 }), bracket(40.f / 25.4f, 10.f / 25.4f));
        const Json result = update(project, with({ folder.stl("bracket.stl", mesh) }));
        CHECK(result["status"] == "refused");
        CHECK(found(result, "different-part"));
    }
    SECTION("a simple part changes a lot, and the caller knows that it is the same one")
    {
        struct Edit { Vec3f before, after; };
        const Edit        edit = GENERATE(Edit{ { 30, 20, 5 }, { 30, 20, 10 } }, Edit{ { 40, 30, 20 }, { 40, 30, 35 } });
        const auto        was  = block(Vec3f::Zero(), edit.before), is = block(Vec3f::Zero(), edit.after);
        const std::string simple = make_project(folder, "simple.3mf", { { "plate", { { "plate.stl", was } }, { on_bed(was, place({ 60, 60, 0 })) } } });
        UpdateOptions     options = with({ folder.stl("plate.stl", is) }, { folder.stl("plate.stl", was, "old") });
        Json              result  = update(simple, options);
        CHECK(result["status"] == "refused");
        CHECK(found(result, "different-part"));
        options.replacements.front().part = "guid:guid-plate-0";
        options.policy.apply("levels.different-part", "refuse"); // the policy still wins
        CHECK(update(simple, options)["status"] == "refused");
        options.policy.levels.clear();
        const Loaded before(simple);
        result = update(simple, options);
        REQUIRE(result["status"] == "written");
        CHECK(result["level"] == "warn");
        CHECK(found(result, "different-part"));
        same_place(Loaded(simple).world(0, 0, 0, is, Vec3d::Zero()), before.world(0, 0, 0, was, Vec3d::Zero()));
    }
    SECTION("the edit is too large, unless the policy allows it")
    {
        UpdateOptions options = with({ folder.stl("bracket.stl", bracket(60, 14)) });
        CHECK(found(update(project, options), "different-part"));
        options.policy.min_fit = 0.4;
        options.dry_run        = true;
        CHECK(update(project, options)["status"] == "planned");
    }
    SECTION("there is no such part") { CHECK_THROWS_AS(update(project, with({ folder.stl("other.stl", its) })), Error); }
    SECTION("the project is broken")
    {
        write_file(project, "PK nothing");
        CHECK_THROWS_AS(update(project, with({ longer })), Error);
        write_file(project, "");
        CHECK_THROWS_AS(update(project, with({ longer })), Error);
        return;
    }
    CHECK(sha256(read_file(project)) == hash);
    for (boost::filesystem::directory_iterator it(folder.file("")), end; it != end; ++it)
        CHECK(it->path().string().find("onslicer-tmp") == std::string::npos);
}

TEST_CASE("Selecting parts, extra data and sliced results", "[onslicer][update]")
{
    const Folder      folder;
    const auto        before = bracket(), after = bracket(60);
    const std::string project = make_project(folder, "p.3mf", { { "a", { { "same.stl", before } }, { on_bed(before, place({ 40, 40, 0 })) } }, { "b", { { "same.stl", before } }, { on_bed(before, place({ 40, 120, 0 })) } } },
                                             { { "Metadata/plate_1.gcode", "G1" }, { "Metadata/plate_1.gcode.md5", "x" }, { "Metadata/plate_1.png", "png" } });
    UpdateOptions options;
    options.replacements              = { { folder.stl("whatever.stl", after), "guid:GUID-b-0" } };
    options.extras.link_data          = "{\"schema\": \"onslicer.link/1\"}";
    options.extras.metadata           = { { "OnslicerProjectId", "p_1 <&>" }, { "Title", "new" } };
    options.extras.auxiliaries        = { { ".recut/a.bin", std::string("a\0b", 3) } };
    const Json result                 = update(project, options);
    REQUIRE(result["status"] == "written");
    CHECK(found(result, "stale-gcode"));
    CHECK(found(result, "stale-thumbnails"));
    const Project is(project);
    CHECK_FALSE(is.zip().has("Metadata/plate_1.gcode"));
    CHECK_FALSE(is.zip().has("Metadata/plate_1.gcode.md5"));
    CHECK(is.zip().read(LinkDataEntry) == options.extras.link_data);
    CHECK(is.zip().read("Auxiliaries/.recut/a.bin") == std::string("a\0b", 3));
    CHECK(is.metadata("OnslicerProjectId") == "p_1 <&>");
    CHECK(is.metadata("Title") == "new");
    CHECK(is.objects()[0].parts[0].setting("source_file")->value == "same.stl");
    CHECK(is.objects()[1].parts[0].setting("source_file")->value == "whatever.stl");
    CHECK(is.objects()[1].parts[0].name == "same.stl");
    CHECK(changed_entries(result["backup"], project) == std::vector<std::string>{ "+Auxiliaries/.recut/a.bin", "+Auxiliaries/Onshape/link.json", "+Auxiliaries/Onshape/src/whatever.stl", "-Metadata/plate_1.gcode", "-Metadata/plate_1.gcode.md5", Root, "3D/Objects/object_2.model", Config });

    // Only link data, no mesh.
    UpdateOptions links;
    links.extras.link_data = "{}";
    const std::string mesh = is.zip().read("3D/Objects/object_2.model");
    CHECK(update(project, links)["status"] == "written");
    CHECK(Project(project).zip().read(LinkDataEntry) == "{}");
    CHECK(Project(project).zip().read("3D/Objects/object_2.model") == mesh);
    links.extras.link_data = "{";
    CHECK_THROWS_AS(update(project, links), Error);
    links.extras.link_data   = "{}";
    links.extras.auxiliaries = { { "../x", "y" } };
    CHECK_THROWS_AS(update(project, links), Error);
    // These two would get past their limits.
    for (const std::string name : { "Onshape/link.json", "onshape/LINK.json" }) {
        links.extras.auxiliaries = { { name, "{}" } };
        CHECK_THROWS_WITH(update(project, links), Catch::Contains("the link data can only be given with --link-data: " + name));
    }
    // On a disk these can be the same file.
    for (const std::string name : { "./Onshape/link.json", "Onshape//link.json", "Onshape/./link.json", "Onshape./link.json", "Onshape/link.json.", "Onshape /link.json", "Onshape/link.json " }) {
        links.extras.auxiliaries = { { name, "{}" } };
        CHECK_THROWS_WITH(update(project, links), Catch::Contains("this is no name for an auxiliary file: " + name));
    }
    links.extras.auxiliaries.clear();
    links.extras.metadata = { { "OnslicerRecut", "{}" } };
    CHECK_THROWS_WITH(update(project, links), Catch::Contains("the record of the cuts cannot be given: OnslicerRecut"));
}

TEST_CASE("Backups are kept up to a number and links stay links", "[onslicer][update]")
{
    const Folder      folder;
    const auto        its     = bracket();
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", its } }, { on_bed(its, place({ 40, 40, 0 })) } } });
    const std::string backups = folder.folder("backups");
    write_file(backups + "/p.mine.3mf", "x");
    write_file(backups + "/pq.20200101T000000Z-00.3mf", "x");
    std::string path = project;
#ifndef _WIN32
    path = folder.file("link.3mf");
    boost::filesystem::create_symlink(project, path);
    boost::filesystem::permissions(project, boost::filesystem::owner_read | boost::filesystem::owner_write);
#endif
    for (int i = 0; i < 4; ++i) {
        UpdateOptions options       = with({ folder.stl("bracket.stl", bracket(float(41 + i))) });
        options.backup_folder       = backups;
        options.policy.keep_backups = 2;
        REQUIRE(update(path, options)["status"] == "written");
    }
    size_t count = 0;
    for (boost::filesystem::directory_iterator it(backups), end; it != end; ++it)
        ++count;
    CHECK(count == 4); // two of ours, two of others
#ifndef _WIN32
    CHECK(boost::filesystem::is_symlink(path));
    CHECK(boost::filesystem::status(project).permissions() == (boost::filesystem::owner_read | boost::filesystem::owner_write));
#endif
    // Someone saved in the meantime.
    write_file(folder.file("finished"), "new");
    const std::string now = sha256(read_file(project));
    CHECK_THROWS_AS(replace_project(folder.file("finished"), project, std::string(64, '0'), {}), Error);
    CHECK(sha256(read_file(project)) == now);
}

TEST_CASE("Nobody holds the project open when the new one takes its place", "[onslicer][update]")
{
    const Folder      folder;
    const auto        its     = bracket();
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", its } }, { on_bed(its, place({ 40, 40, 0 })) } } });
    {
        boost::nowide::ifstream other(project, std::ios::binary);
        REQUIRE(is_open(project)); // the check sees something
    }
    const Project read(project); // whoever has read it does not hold it either
    CHECK_FALSE(is_open(project));
    UpdateOptions options  = with({ folder.stl("bracket.stl", bracket(60)) });
    options.additions      = { { folder.stl("cube.stl", block({ 0, 0, 0 }, { 20, 20, 20 })), 1 } };
    int calls              = 0;
    options.before_replace = [&] {
        ++calls;
        CHECK_FALSE(is_open(project));
        for (boost::filesystem::directory_iterator it(folder.file("")), end; it != end; ++it)
            if (it->path().extension() == ".3mf" || it->path().string().find("p.3mf") != std::string::npos) {
                INFO(it->path().string());
                CHECK_FALSE(is_open(it->path().string())); // nor the finished one
            }
    };
    CHECK(update(project, options)["status"] == "written");
    CHECK(calls == 1);
}

TEST_CASE("At most 100 pairs that overlap after the update are named", "[onslicer][update]")
{
    // Pairs of copies, 5 mm apart in each pair, and all pairs away from each other.
    const Folder folder;
    const auto   before = block({ 0, 0, 0 }, { 20, 20, 20 });
    const auto   pairs  = GENERATE(as<size_t>(), 99, 100, 101, 102, 300);
    INFO(pairs);
    FixtureObject first{ "first", { { "first.stl", before } }, {} }, second{ "second", { { "second.stl", before } }, {} };
    for (size_t i = 0; i < pairs; ++i) {
        first.copies.push_back(on_bed(before, place({ 100. * double(i), 60, 0 })));
        second.copies.push_back(on_bed(before, place({ 100. * double(i) + 25, 60, 0 })));
    }
    const std::string project = make_project(folder, "p.3mf", { first, second });
    UpdateOptions     options = with({ folder.stl("first.stl", block({ 0, 0, 0 }, { 26, 20, 20 })) });
    options.dry_run           = true;
    const Json  result = update(project, options);
    size_t      named  = 0;
    std::string last;
    for (const Json &f : result["findings"])
        if (f["code"] == "overlap") {
            if (named < 99) // the same text as always
                CHECK(f["text"] == "the boxes around two objects overlap now");
            CHECK(f["level"] == "warn");
            CHECK(f["first"]["name"] == "first"); // the first ones, in the order of the copies
            CHECK(f["first"]["instance"] == named);
            CHECK(f["second"]["instance"] == named);
            ++named;
            last = f["text"];
        }
    CHECK(named == std::min<size_t>(pairs, 100));
    const std::string text = "the boxes around two objects overlap now";
    CHECK(last == (pairs <= 100 ? text : pairs == 101 ? text + ". 1 more pair overlaps now, too" : text + ". " + std::to_string(pairs - 100) + " more pairs overlap now, too"));
    CHECK(result["level"] == "warn");
    CHECK(result["status"] == "planned");
}

TEST_CASE("Boxes that overlap after the update are named, boxes that touch are not", "[onslicer][update]")
{
    // Two blocks of 20 mm, 5 mm apart. The first gets longer towards the second.
    const Folder folder;
    const auto   before = block({ 0, 0, 0 }, { 20, 20, 20 });
    const auto [grown, found] = GENERATE(table<float, bool>({ { 24.9999f, false }, { 25.f, false }, { 25.0001f, false }, { 25.1f, true }, { 26.f, true } }));
    INFO(grown);
    const std::string project = make_project(folder, "p.3mf", { { "first", { { "first.stl", before } }, { on_bed(before, place({ 60, 60, 0 })) } }, { "second", { { "second.stl", before } }, { on_bed(before, place({ 85, 60, 0 })) } } });
    const Json result = update(project, with({ folder.stl("first.stl", block({ 0, 0, 0 }, { grown, 20, 20 })) }));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    size_t overlaps = 0;
    for (const Json &f : result["findings"])
        overlaps += f["code"] == "overlap";
    CHECK(overlaps == (found ? 1 : 0));
}
