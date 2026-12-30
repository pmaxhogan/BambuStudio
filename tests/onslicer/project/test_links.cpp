#include <catch2/catch.hpp>

#include "app_project.hpp"
#include "cli.hpp"

#include "onslicer/Centers.hpp"
#include "onslicer/Create.hpp"
#include "onslicer/CutRefresh.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/LinkData.hpp"
#include "onslicer/Verify.hpp"

#include "libslic3r/onslicer/RecutLinks.hpp"

#include <boost/algorithm/string.hpp>
#include <chrono>
#include <functional>
#include <random>
#include <regex>
#include <set>

using namespace Fixtures;

namespace {

Json make_link(const std::string &id, const std::string &mesh_file)
{
    return Json{ { "id", id }, { "future", Json{ { "kept", 1 } } }, { "source", { { "part_id", "JHD" } } }, { "mesh_file", mesh_file },
                 { "applied", { { "sig", "e:1" }, { "sig16", "0011223344556677" }, { "mid", "m1" }, { "exported_at", "2027-01-01T00:00:00Z" } } } };
}

std::string link_data(const std::vector<Json> &links) { return Json{ { "schema", "onslicer.link/1" }, { "project_id", "p_7k2m" }, { "unknown", true }, { "links", links } }.dump(); }

Json links_of(const std::string &project) { return Json::parse(Project(project).zip().read(LinkDataEntry)); }

} // namespace

TEST_CASE("The fingerprint does not depend on the order of the triangles", "[onslicer][links]")
{
    const auto           a = bracket();
    indexed_triangle_set b = a;
    std::reverse(b.indices.begin(), b.indices.end());
    for (Vec3i &t : b.indices)
        t = Vec3i(t[1], t[2], t[0]);
    CHECK(triangle_set_hash(a) == triangle_set_hash(b));
    std::swap(b.indices[0][0], b.indices[0][1]); // turned over
    CHECK(triangle_set_hash(a) != triangle_set_hash(b));

    // One triangle, by hand: the corner with the lowest bytes first, floats in little-endian.
    indexed_triangle_set one;
    one.vertices = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    one.indices  = { { 0, 1, 2 } };
    const std::string I("\x00\x00\x80\x3f", 4), O(4, '\0');
    CHECK(triangle_set_hash(one) == sha256(O + O + I + I + O + O + O + I + O).substr(0, 32));

    // A triangle that faces the wrong way counts in the file, and is turned over in the project.
    const Folder         folder;
    indexed_triangle_set wrong = a;
    std::swap(wrong.indices[0][0], wrong.indices[0][1]);
    const Json fp = triangle_set(folder.stl("a.stl", a)), other = triangle_set(folder.stl("wrong.stl", wrong));
    CHECK(fp["cad"] == triangle_set_hash(a));
    CHECK(other["cad"] == triangle_set_hash(wrong));
    CHECK(other["local"] == fp["local"]);
    CHECK(fp["tris"] == a.indices.size());
    CHECK(fp["verts"] == 12);
    CHECK(fp["volume"].get<double>() == Approx((40 * 6 + 8 * 19) * 10));
    CHECK(fp["bbox_min"] == Json::array({ 3., 5., 7. }));
}

TEST_CASE("Links of a new and of an updated project", "[onslicer][links]")
{
    const Folder      folder;
    const auto        cube = block({ 0, 0, 0 }, { 20, 30, 10 });
    const std::string base = make_project(folder, "template.3mf", { { "old", { { "old.stl", cube } }, { place({ 50, 50, 5 }) } } });
    CreateOptions     options;
    options.template_project = base;
    options.parts            = { { folder.stl("part.stl", bracket()), 2 }, { folder.stl("cube.stl", cube), 1 }, { folder.stl("free.stl", cube), 1 } };
    options.extras.link_data = link_data({ make_link("l_a", "part.stl"), make_link("l_b", "CUBE.stl"), make_link("l_c", "elsewhere.stl") });
    const std::string project = folder.file("new.3mf");
    REQUIRE(create(project, options)["status"] == "written");

    const Json made = links_of(project);
    const Project is(project);
    CHECK(is.metadata("OnslicerProjectId") == "p_7k2m");
    CHECK(made["unknown"] == true);
    CHECK(made["links"][0]["future"]["kept"] == 1);
    const Json &applied = made["links"][0]["applied"];
    CHECK(applied["sig"] == "e:1");
    CHECK(applied["by"] == "create");
    CHECK(applied["src_entry"] == "Auxiliaries/Onshape/src/l_a.stl");
    CHECK(applied["fp"] == triangle_set(folder.file("new/part.stl")));
    CHECK(applied["cad_center"] == Onslicer::to_json(center_of(bracket())));
    CHECK(made["links"][0]["bind"]["guids"] == Json::array({ is.objects()[0].parts[0].uuid }));
    CHECK(made["links"][0]["bind"]["object_names"] == Json::array({ "part.stl" }));
    CHECK(made["links"][1]["applied"]["src_entry"] == "Auxiliaries/Onshape/src/l_b.stl");
    CHECK(made["links"][2] == make_link("l_c", "elsewhere.stl")); // not touched
    CHECK(is.zip().has("Auxiliaries/Onshape/src/l_a.stl"));
    CHECK(is.zip().has("Auxiliaries/Onshape/src/free.stl"));
    const Json shown = inspect(project, {});
    CHECK(shown["objects"][0]["parts"][0]["source"]["link"] == "l_a");
    CHECK(shown["objects"][0]["parts"][0]["source"]["computed_from"] == "Auxiliaries/Onshape/src/l_a.stl");
    CHECK(shown["objects"][0]["parts"][0]["mesh"]["hash"] == applied["fp"]["local"]); // the mesh in the project proves the revision
    CHECK(shown["objects"][2]["parts"][0]["source"]["link"].is_null());

    // Without new link data nobody knows the revision of the new mesh.
    UpdateOptions change;
    change.replacements = { { folder.stl("part.stl", bracket(60)), {} } };
    Json result         = update(project, change);
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"][0]["old_center_from"] == "mesh file in the project");
    Json now = links_of(project);
    CHECK(now["links"][0]["applied"]["sig"].is_null());
    CHECK(now["links"][0]["applied"]["mid"].is_null());
    CHECK(now["links"][0]["applied"]["by"] == "patch");
    CHECK(now["links"][0]["applied"]["fp"]["cad"] == triangle_set_hash(bracket(60)));
    CHECK(now["links"][0]["future"]["kept"] == 1);
    CHECK(now["links"][0]["bind"] == made["links"][0]["bind"]);
    CHECK(now["links"][1] == made["links"][1]);
    CHECK(Project(project).zip().read("Auxiliaries/Onshape/src/l_a.stl") == read_file(folder.file("new/part.stl")));
    CHECK(update(project, change)["status"] == "unchanged");

    // With new link data the caller knows it.
    now["links"][0]["applied"]["sig"] = "e:2";
    change.replacements               = { { folder.stl("part.stl", bracket(50)), {} } };
    change.extras.link_data           = now.dump();
    REQUIRE(update(project, change)["status"] == "written");
    now = links_of(project);
    CHECK(now["links"][0]["applied"]["sig"] == "e:2");
    CHECK(now["links"][0]["applied"]["fp"]["cad"] == triangle_set_hash(bracket(50)));
}

TEST_CASE("The app and the tool write the same about an update", "[onslicer][links]")
{
    namespace CR = Slic3r::Recut;
    const Folder  folder;
    CreateOptions options;
    options.template_project = make_project(folder, "template.3mf", { { "old", { { "old.stl", bracket() } }, { place({ 50, 50, 5 }) } } });
    options.parts            = { { folder.stl("part.stl", bracket()), 2 } };
    options.extras.link_data = link_data({ make_link("l_a", "part.stl") });
    const std::string project = folder.file("new.3mf"), changed = folder.stl("part.stl", bracket(60, 10, { 4, 5, 7 }), "changed");
    REQUIRE(create(project, options)["status"] == "written");

    UpdateOptions change;
    change.replacements  = { { changed, {} } };
    change.output        = folder.file("tool.3mf");
    change.policy.moved  = "stay";
    REQUIRE(update(project, change)["status"] == "written");
    const Json tool = links_of(change.output)["links"][0]["applied"];

    LoadedProject      app(project);
    CR::Recipe         recipe;
    std::string        links = CR::read_link_file(app.model).value();
    const std::string  auxiliaries = app.model.get_auxiliary_file_temp_path();
    std::set<ObjectID> objects;
    const auto         read    = [](const std::string &path) -> std::optional<indexed_triangle_set> { return load_mesh_file(path).its; };
    const auto         plans   = CR::plan_links(app.model, recipe, links, { { "l_a", changed, {} } }, { CR::WhenMoved::Stay, CR::WhenUnsure::Ask }, read, auxiliaries);
    const auto         results = CR::apply_links(app.model, recipe, links, plans, objects, auxiliaries);
    REQUIRE(results.size() == 1);
    INFO(results[0].message);
    REQUIRE(results[0].status == CR::LinkStatus::Updated);
    const Json is = Json::parse(links)["links"][0]["applied"];

    INFO("tool " << tool.dump() << "\napp  " << is.dump());
    CHECK(tool["fp"] == triangle_set(changed));
    CHECK(nlohmann::json(is["fp"]) == nlohmann::json(tool["fp"])); // in any order
    CHECK(is["src_entry"] == tool["src_entry"]);
    REQUIRE(is["cad_center"].size() == 3);
    for (size_t i = 0; i < 3; ++i)
        CHECK(is["cad_center"][i].get<double>() == Approx(tool["cad_center"][i].get<double>()).margin(1e-6));
    CHECK(Project(change.output).zip().read("Auxiliaries/Onshape/src/l_a.stl") == read_file(auxiliaries + "/Onshape/src/l_a.stl"));
}

TEST_CASE("A part without a uuid gets one when the data of its link is written", "[onslicer][links]")
{
    // As an app writes it that does not know the uuids of parts yet.
    const auto without_uuids = [](const std::string &project) {
        ZipChanges changes;
        changes.replace[ModelSettingsEntry] = std::regex_replace(Project(project).config_text(), std::regex(" uuid=\"[^\"]*\""), "");
        rewrite_zip(ZipReader(project), project + ".new", changes);
        boost::filesystem::rename(project + ".new", project);
    };
    const auto uuids = [](const std::string &project) {
        std::vector<std::string> out;
        const Project            is(project);
        for (const Object &object : is.objects())
            for (const Part &part : object.parts)
                out.push_back(part.uuid);
        return out;
    };
    const auto length = [](const std::string &project, size_t object) {
        const Project is(project);
        return int(std::lround(box_of(to_its(is.mesh(is.objects().at(object).parts.at(0).mesh))).size().x()));
    };
    const Folder folder;

    SECTION("and the next update knows the part by it")
    {
        const std::string project = make_project(folder, "p.3mf", { { "linked", { { "part.stl", bracket() } }, { place({ 40, 40, 5 }) } }, { "free", { { "free.stl", bracket() } }, { place({ 100, 40, 5 }) } } },
                                                 { { LinkDataEntry, link_data({ make_link("l_a", "part.stl") }) } });
        without_uuids(project);
        REQUIRE(uuids(project) == std::vector<std::string>{ "", "" });
        const std::string old = read_file(project);
        UpdateOptions     options;
        // With the mesh file in the project, that says which part it is, too.
        options.policy.embed_sources = GENERATE(true, false);
        INFO("embedded " << options.policy.embed_sources);

        // Nothing to write is still nothing to write.
        options.replacements = { { folder.stl("part.stl", bracket(), "same"), {} } };
        CHECK(update(project, options)["status"] == "unchanged");
        CHECK(read_file(project) == old);

        options.replacements = { { folder.stl("part.stl", bracket(48), "longer"), {} } };
        const Json first     = update(project, options);
        INFO(first.dump(1));
        REQUIRE(first["status"] == "written");
        CHECK(length(project, 0) == 48);
        const std::vector<std::string> now = uuids(project);
        REQUIRE(now.size() == 2);
        CHECK(now[0].size() == 36);
        CHECK(now[1].empty()); // it has no link
        Json links = links_of(project);
        CHECK(links["links"][0]["bind"]["guids"] == Json::array({ now[0] }));

        // The app has it as the uuid of the part, and writes the same one. Somebody adds another part with the same name there.
        const std::string saved = folder.file("saved.3mf");
        {
            LoadedProject app(project);
            REQUIRE(app.model.objects.size() == 2);
            CHECK(app.model.objects[0]->volumes.front()->part_guid() == now[0]);
            ModelObject *other = app.model.add_object();
            other->name        = "other";
            other->add_volume(TriangleMesh(bracket(36)))->name = "part.stl";
            other->add_instance()->set_offset(Vec3d(120., 120., 5.));
            save(app.model, saved);
        }
        const std::vector<std::string> then = uuids(saved);
        REQUIRE(then.size() == 3);
        CHECK(then[0] == now[0]);
        CHECK_FALSE(then[2].empty());

        options.replacements = { { folder.stl("part.stl", bracket(52), "longest"), {} } };
        const Json second    = update(saved, options);
        INFO(second.dump(1));
        REQUIRE(second["status"] == "written");
        CHECK(length(saved, 0) == 52);
        CHECK(length(saved, 2) == 36);
        const Json *left = finding(second, "same-name-not-linked");
        CHECK((left && (*left)["guid"] == then[2]));
        CHECK(uuids(saved) == then);
    }

    SECTION("and that counts when the app has given the part another mesh")
    {
        // Then it is no longer the one of the mesh file that the project keeps. A post with fewer sides is what "Simplify
        // model" can leave: all its corners are still those of the file. A shorter part is not found in the new file.
        const auto with_post = [](float arm, double angle) { return RT::operator+(bracket(arm), RT::moved(its_make_cylinder(3., 8., angle), Vec3d(7., 18., 14.))); };
        const double fine = PI / 18., coarse = PI / 9.;
        const bool   simplified = GENERATE(true, false), embedded = GENERATE(true, false);
        INFO("simplified " << simplified << ", embedded " << embedded);
        const std::string project = make_project(folder, "p.3mf", { { "linked", { { "part.stl", with_post(40, fine) } }, { place({ 40, 40, 7.5 }) } } }, { { LinkDataEntry, link_data({ make_link("l_a", "part.stl") }) } });
        without_uuids(project);
        UpdateOptions options;
        options.policy.embed_sources = embedded;
        options.replacements         = { { folder.stl("part.stl", with_post(48, fine), "longer"), {} } };
        const Json first             = update(project, options);
        INFO(first.dump(1));
        REQUIRE(first["status"] == "written");

        const std::string saved = folder.file("saved.3mf");
        {
            LoadedProject app(project);
            REQUIRE(app.model.objects.size() == 1);
            ModelVolume &linked = *app.model.objects[0]->volumes.front();
            REQUIRE(linked.mesh().its.indices.size() == with_post(48, fine).indices.size());
            const indexed_triangle_set mesh = simplified ? with_post(48, coarse) : with_post(47, fine);
            linked.set_mesh(RT::moved(mesh, -center_of(mesh)));
            linked.calculate_convex_hull();
            app.model.objects[0]->invalidate_bounding_box();
            ModelObject *other = app.model.add_object();
            other->name        = "other";
            other->add_volume(TriangleMesh(with_post(36, fine)))->name = "part.stl";
            other->add_instance()->set_offset(Vec3d(120., 120., 7.5));
            save(app.model, saved);
        }
        REQUIRE(length(saved, 0) == (simplified ? 48 : 47));
        REQUIRE(length(saved, 1) == 36);
        const std::string before = read_file(saved);

        options.replacements = { { folder.stl("part.stl", with_post(52, fine), "longest"), {} } };
        const Json second    = update(saved, options);
        INFO(second.dump(1));
        // Whatever comes of it, the update is about the linked part only.
        const Project  is(saved);
        std::set<Json> about;
        for (const Json &change : second["parts"])
            for (const Json &part : change["used_by"])
                about.insert(part["object_id"]);
        CHECK(about == std::set<Json>{ Json(is.objects().at(0).id) });
        const Json *left = finding(second, "same-name-not-linked");
        CHECK((left && (*left)["object_id"] == is.objects().at(1).id));
        CHECK(length(saved, 1) == 36);
        CHECK(second["status"] == (simplified ? "written" : "refused"));
        if (simplified)
            CHECK(length(saved, 0) == 52);
        else {
            CHECK(finding(second, "center-unverified"));
            CHECK(read_file(saved) == before);
        }
    }

    SECTION("and so does a renamed part, by its source file")
    {
        const bool embedded = GENERATE(true, false);
        INFO("embedded " << embedded);
        const std::string project = make_project(folder, "p.3mf", { { "linked", { { "part.stl", bracket() } }, { place({ 40, 40, 5 }) } } }, { { LinkDataEntry, link_data({ make_link("l_a", "part.stl") }) } });
        without_uuids(project);
        {
            const std::string was = "<metadata key=\"name\" value=\"part.stl\"/>";
            std::string       text = Project(project).config_text();
            const size_t      at   = text.find(was);
            REQUIRE(at != std::string::npos);
            text.replace(at, was.size(), "<metadata key=\"name\" value=\"renamed\"/>");
            ZipChanges changes;
            changes.replace[ModelSettingsEntry] = text;
            rewrite_zip(ZipReader(project), project + ".new", changes);
            boost::filesystem::rename(project + ".new", project);
        }
        const Json seen = inspect(project, {});
        CHECK(seen["objects"][0]["parts"][0]["name"] == "renamed");
        CHECK(seen["objects"][0]["parts"][0]["source"]["link"] == "l_a");
        CHECK(seen["links"][0]["parts"].size() == 1);

        UpdateOptions options;
        options.policy.embed_sources = embedded;
        options.replacements         = { { folder.stl("part.stl", bracket(48), "longer"), {} } };
        const Json first             = update(project, options);
        INFO(first.dump(1));
        REQUIRE(first["status"] == "written");
        const std::string uuid = uuids(project).at(0);
        CHECK(uuid.size() == 36);
        Json links = links_of(project);
        CHECK(links["links"][0]["bind"]["guids"] == Json::array({ uuid }));
        CHECK(links["links"][0]["applied"]["fp"].is_object());

        // Another part that is called like the file is not it.
        const std::string saved = folder.file("saved.3mf");
        {
            LoadedProject app(project);
            ModelObject  *other = app.model.add_object();
            other->name         = "other";
            other->add_volume(TriangleMesh(bracket(36)))->name = "part.stl";
            other->add_instance()->set_offset(Vec3d(120., 120., 5.));
            save(app.model, saved);
        }
        options.replacements = { { folder.stl("part.stl", bracket(52), "longest"), {} } };
        const Json second    = update(saved, options);
        INFO(second.dump(1));
        REQUIRE(second["status"] == "written");
        CHECK(length(saved, 0) == 52);
        CHECK(length(saved, 1) == 36);
        const Json *left = finding(second, "same-name-not-linked");
        CHECK((left && (*left)["guid"] == uuids(saved).at(1)));
    }

    SECTION("each part its own, and only for the links of the call")
    {
        const std::string project = make_project(folder, "p.3mf", { { "one", { { "part.stl", bracket() } }, { place({ 40, 40, 5 }) } }, { "two", { { "part.stl", bracket() } }, { place({ 100, 40, 5 }) } }, { "other", { { "other.stl", bracket() } }, { place({ 40, 100, 5 }) } } },
                                                 { { LinkDataEntry, link_data({ make_link("l_a", "part.stl"), make_link("l_b", "other.stl") }) } });
        without_uuids(project);
        UpdateOptions options;
        options.replacements = { { folder.stl("part.stl", bracket(48)), {} } };
        REQUIRE(update(project, options)["status"] == "written");
        const std::vector<std::string> now = uuids(project);
        REQUIRE(now.size() == 3);
        CHECK(now[0].size() == 36);
        CHECK(now[1].size() == 36);
        CHECK(now[0] != now[1]);
        CHECK(now[2].empty());
        Json links = links_of(project);
        CHECK(links["links"][0]["bind"]["guids"] == Json::array({ now[0], now[1] }));
    }

    SECTION("but not without a link")
    {
        const std::string project = make_project(folder, "p.3mf", { { "o", { { "part.stl", bracket() } }, { place({ 40, 40, 5 }) } } });
        without_uuids(project);
        UpdateOptions options;
        options.replacements = { { folder.stl("part.stl", bracket(48)), {} } };
        REQUIRE(update(project, options)["status"] == "written");
        CHECK(uuids(project) == std::vector<std::string>{ "" });
    }
}

TEST_CASE("Link data that is refused", "[onslicer][links]")
{
    INFO(link_data({ make_link("l_a", "a.stl") }));
    CHECK_THROWS_WITH(LinkData("{\"schema\":\"onslicer.link/2\"}"), Catch::Contains("newer version"));
    CHECK_THROWS_AS(LinkData("{"), Error);
    CHECK_THROWS_WITH(LinkData(link_data({ make_link("../../x", "a.stl") })), Catch::Contains("no usable id"));
    CHECK_THROWS_WITH(LinkData(link_data({ make_link("l_a", "a.stl"), make_link("l_b", "A.stl") })), Catch::Contains("same mesh file"));
    CHECK_THROWS_WITH(LinkData(link_data({ make_link("l_a", "a.stl"), make_link("l_a", "b.stl") })), Catch::Contains("same id"));
    CHECK_FALSE(LinkData("{\"a\":1}").managed());
    Part part;
    part.name = "A.STL";
    CHECK(LinkData(link_data({ make_link("l_a", "a.stl") })).find(part) == 0);
}

TEST_CASE("The names in a link and in a record of cuts have a limit", "[onslicer][links]")
{
    const std::string longest(1024, 'x'), longer(1025, 'x');
    const auto        link = [](const std::string &id, const std::string &file, const std::string &entry) {
        return link_data({ Json{ { "id", id }, { "mesh_file", file }, { "applied", { { "src_entry", entry } } } } });
    };
    CHECK(LinkData(link(longest, longest, longest)).id(0) == longest);
    const std::string id = "the id of a link in the link data is too long (1025, the limit is 1024)";
    CHECK_THROWS_WITH(LinkData(link(longer, "a.stl", "")), Catch::Contains(id));
    CHECK_THROWS_WITH(LinkData(link("l_a", longer, "")), Catch::Contains("the mesh_file of a link in the link data is too long (1025, the limit is 1024)"));
    CHECK_THROWS_WITH(LinkData(link("l_a", "a.stl", longer)), Catch::Contains("the src_entry of a link in the link data is too long (1025, the limit is 1024)"));

    const auto record = [](const std::string &file, const std::string &object = "half") {
        Slic3r::Recut::Journal journal;
        journal.solids.emplace_back();
        journal.solids.back().file = file;
        journal.solids.back().versions.push_back({ "a" });
        journal.ops.emplace_back();
        journal.ops.back().inputs.push_back({ 0 });
        journal.ops.back().outputs.push_back({ 0, true, "", object, { {} } });
        return Slic3r::Recut::to_json(journal);
    };
    const CutRecord read = parse_cut_record(record(longest));
    REQUIRE(read.readable);
    CHECK(read.files.count(longest) == 1);
    const auto is_unreadable = [](const std::string &text) { // a record that is there
        const CutRecord is = parse_cut_record(text);
        return is.present && !is.readable && is.files.empty() && is.file_of_guid.empty();
    };
    CHECK(is_unreadable(record(longer)));
    CHECK(parse_cut_record(record("a.stl", longest)).readable);
    const std::string object = "the name of an object in the record of the cuts is too long (1025, the limit is 1024)";
    CHECK_THROWS_WITH(parse_cut_record(record("a.stl", longer)), Catch::Contains(object));
    const auto with_uuid = [&record](const std::string &uuid) {
        Slic3r::Recut::Journal journal        = *Slic3r::Recut::from_json(record("a.stl"));
        journal.ops.back().outputs.back().guid = uuid;
        return Slic3r::Recut::to_json(journal);
    };
    CHECK(parse_cut_record(with_uuid(longest)).file_of_guid.count(longest) == 1);
    CHECK(is_unreadable(with_uuid(longer)));
    // Those of all cuts count.
    const auto with_connectors = [&record](size_t count) {
        Slic3r::Recut::Journal journal = *Slic3r::Recut::from_json(record("a.stl"));
        journal.ops.push_back(journal.ops.back());
        journal.ops.front().connectors.resize(6000);
        journal.ops.back().connectors.resize(count - 6000);
        return Slic3r::Recut::to_json(journal);
    };
    CHECK(parse_cut_record(with_connectors(10000)).readable);
    CHECK(is_unreadable(with_connectors(10001)));

    // Nothing is written then.
    const Folder      folder;
    const std::string mesh = folder.stl("new.stl", block({ 0, 0, 0 }, { 10, 10, 10 })), sample = make_project(folder, "sample.3mf", { { "old", { { "old.stl", block({ 0, 0, 0 }, { 20, 30, 10 }) } }, { place({ 50, 50, 5 }) } } });
    ZipChanges        named;
    named.add["Auxiliaries/Onshape/link.json"] = link(longer, "a.stl", "");
    rewrite_zip(ZipReader(sample), folder.file("named.3mf"), named);
    for (const auto &[name, text] : { std::pair("cut.3mf", record(longer)), std::pair("half.3mf", record("a.stl", longer)), std::pair("uuid.3mf", with_uuid(longer)), std::pair("many.3mf", with_connectors(10001)) }) {
        ZipChanges  cut;
        std::string root = ZipReader(sample).read("3D/3dmodel.model");
        root.insert(root.find("<resources>"), "<metadata name=\"OnslicerRecut\">" + boost::algorithm::replace_all_copy(text, "\"", "&quot;") + "</metadata>");
        cut.replace["3D/3dmodel.model"] = root;
        rewrite_zip(ZipReader(sample), folder.file(name), cut);
    }
    // The others do not read it, or do without it.
    const std::map<std::string, std::string> refused{ { "update named", id }, { "update half", object }, { "inspect half", object } };
    const std::set<std::string>              unreadable{ "cut", "uuid", "many" };
    for (const std::string which : { "named", "cut", "half", "uuid", "many" }) {
        const std::string project = folder.file(which + ".3mf"), hash = sha256(read_file(project)), made = folder.file("new of " + which + ".3mf");
        for (const std::vector<std::string> &args : { std::vector<std::string>{ "inspect", project }, { "update", project, "--add", mesh }, { "create", made, "--template", project, "--mesh", mesh }, { "strip", project, "--dry-run" } }) {
            const Run  result = run(args, folder);
            const auto words  = refused.find(args.front() + " " + which);
            INFO(args.front() << " " << which << " " << result.json.dump());
            const bool no_record = unreadable.count(which) > 0 && args.front() == "update";
            CHECK(result.code == (words != refused.end() ? 1 : no_record ? 3 : 0));
            if (no_record)
                CHECK(result.json["findings"][0]["code"] == "cut-record-unreadable");
            if (unreadable.count(which) > 0 && args.front() == "inspect")
                CHECK(result.json["cut_record"]["readable"] == false);
            CHECK((words == refused.end() || result.json.value("error", "").find(words->second) != std::string::npos));
            if (args.front() == "inspect" && which == "named")
                CHECK((result.json["links"].empty() && result.json["link_data"] == id && result.json["objects"].size() == 1)); // it says why
            CHECK(sha256(read_file(project)) == hash);
        }
    }
}

TEST_CASE("The tool writes no name that it refuses", "[onslicer][links][cli]")
{
    const Folder      folder;
    const std::string mesh = folder.stl("new.stl", block({ 0, 0, 0 }, { 10, 10, 10 })), sample = make_project(folder, "sample.3mf", { { "old", { { "old.stl", block({ 0, 0, 0 }, { 20, 30, 10 }) } }, { place({ 50, 50, 5 }) } } });
    const std::string hash = sha256(read_file(sample)), out = folder.file("out.3mf");
    SECTION("the one of an object from the caller")
    {
        const std::vector<std::vector<std::string>> calls{ { "update", sample, "--add", mesh, "--output", out, "--one-object" }, { "create", out, "--template", sample, "--mesh", mesh, "--one-object" } };
        for (std::vector<std::string> args : calls) {
            INFO(args.front());
            args.emplace_back(1025, 'x');
            const Run refused = run(args, folder);
            CHECK(refused.code == 1);
            CHECK(refused.json.value("error", "") == "the name of an object is too long (1025, the limit is 1024)");
            CHECK_FALSE(boost::filesystem::exists(out));
            args.back().pop_back();
            CHECK(run(args, folder).code == 0);
            REQUIRE(boost::filesystem::exists(out));
            CHECK(Project(out).objects().back().name.size() == 1024);
            boost::filesystem::remove(out);
        }
        CHECK(sha256(read_file(sample)) == hash);
    }
    SECTION("the one of a stored mesh file")
    {
        const std::string what = "the src_entry of a link in the link data is too long (1025, the limit is 1024)", src = "Auxiliaries/Onshape/src/";
        CHECK(LinkData(link_data({ make_link(std::string(996, 'x'), "a.stl") })).new_source_entry(0).size() == 1024);
        CHECK_THROWS_WITH(LinkData(link_data({ make_link(std::string(997, 'x'), "a.stl") })).new_source_entry(0), Catch::Contains(what));
        const std::string longest = std::string(996, 'x') + ".stl", longer = "x" + longest;
        LinkData          fits(link_data({ make_link("l_a", longest) })), not_fits(link_data({ make_link("l_a", longer) }));
        CHECK(fits.adopt_source_entries(LinkData(""), { src + longest }));
        CHECK(fits.source_entry(0).size() == 1024);
        CHECK_THROWS_WITH(not_fits.adopt_source_entries(LinkData(""), { src + longer }), Catch::Contains(what));
    }
}

TEST_CASE("The number of links has a limit", "[onslicer][links]")
{
    const auto links = [](size_t count) {
        std::vector<Json> out;
        for (size_t i = 0; i < count; ++i)
            out.push_back(Json{ { "id", "l_" + std::to_string(i) }, { "mesh_file", "part " + std::to_string(i) + ".stl" } });
        return link_data(out);
    };
    const size_t      limit = Slic3r::Recut::MaxLinks;
    const std::string full = links(limit), more = links(limit + 1), number = std::to_string(limit);
    const std::string at_most = "a project can have " + number + " of them", too_many = "the link data has " + std::to_string(limit + 1) + " links, and " + at_most;
    CHECK(LinkData(full).count() == int(limit));
    CHECK_THROWS_WITH(LinkData(more), Catch::Equals(too_many));
    CHECK(read_file(std::string(ONSLICER_SAMPLE_DIR) + "/../../../../onslicer/CLI.md").find("and " + number + " links;") != std::string::npos);

    const Folder      folder;
    const std::string sample = make_project(folder, "sample.3mf", { { "old", { { "old.stl", block({ 0, 0, 0 }, { 20, 30, 10 }) } }, { place({ 50, 50, 5 }) } } });
    const auto        with   = [&](const std::string &name, const std::string &data) {
        auto entries                            = contents(sample);
        entries["Auxiliaries/Onshape/link.json"] = data;
        const std::string path                  = folder.file(name);
        write_zip(path, entries);
        return path;
    };
    const auto refused = [](const std::string &project, const std::string &data) {
        UpdateOptions options;
        options.extras.link_data = data;
        const std::string before = read_file(project);
        std::string       error;
        try {
            update(project, options);
        } catch (const Error &e) {
            error = e.what();
        }
        CHECK((read_file(project) == before)); // not printed
        return error;
    };

    // All that are allowed.
    const std::string project = with("full.3mf", full);
    UpdateOptions     options;
    options.extras.link_data = full;
    options.dry_run          = true;
    CHECK_NOTHROW(update(project, options));

    // One more.
    CHECK(refused(project, more) == "A project cannot have more than " + number + " links.");
    CHECK(refused(sample, more) == too_many);
    CreateOptions made;
    made.template_project = sample;
    made.parts            = { { folder.stl("part.stl", bracket()), 1 } };
    made.extras.link_data = more;
    CHECK_THROWS_WITH(create(folder.file("new.3mf"), made), Catch::Equals(too_many));
    CHECK_FALSE(boost::filesystem::exists(folder.file("new.3mf")));

    // A project that has too many can be shown, but not updated.
    const std::string broken = with("broken.3mf", more);
    const Json        shown  = inspect(broken, {});
    CHECK(shown["objects"].size() == 1);
    CHECK((shown["link_data"] == Json(too_many)));
    CHECK(refused(broken, {}) == "in the project, " + too_many);
    CHECK(refused(broken, full) == "in the project, " + too_many); // not in the file of the call
}

TEST_CASE("The length of link data is counted without making its text", "[onslicer][links]")
{
    // The text is the same as that of the library, with all kinds of values, also text that is no UTF-8.
    Json link      = make_link("l_a", "part.stl");
    link["future"] = Json::parse(R"([{}, [], "", "a\"\u00e4\n", null, true, -1, 0.1, 1e300, {"x": [1, [2, {"y": {}}]]}])");
    Json data      = Json::parse(link_data({ link }));
    data["broken"] = "x\xffy";
    CHECK((LinkData(data.dump(-1, ' ', false, Json::error_handler_t::replace)).dump() == data.dump(2, ' ', false, Json::error_handler_t::replace) + "\n"));

    // At the limit, and one byte more.
    data["broken"]    = "";
    const size_t rest = Slic3r::Recut::MaxJsonBytes - LinkData(data.dump()).dump().size();
    data["broken"]    = std::string(rest, 'x');
    CHECK(LinkData(data.dump()).dump().size() == Slic3r::Recut::MaxJsonBytes);
    data["broken"] = std::string(rest + 1, 'x');
    CHECK_THROWS_WITH(LinkData(data.dump()).dump(), Catch::Equals("the link data would have 16777217 bytes in the project, and it can have 16777216"));

    // 4 MB as it was read, and 60 levels deep. With its spaces it would have more than 200 MB, which only the number says.
    link["future"] = std::vector<int>(2000000);
    for (int i = 0; i < 56; ++i)
        link["future"] = Json::array({ link["future"] });
    std::string error;
    try {
        LinkData(link_data({ link })).dump();
    } catch (const Error &e) {
        error = e.what();
    }
    const std::string before = "the link data would have ";
    REQUIRE(error.compare(0, before.size(), before) == 0);
    CHECK(std::stoul(error.substr(before.size())) > 200000000);
}

TEST_CASE("Link data that would be too long to be read again is not written", "[onslicer][links]")
{
    // Short in the file of the call. The tool writes it with a line for each number.
    const Folder folder;
    Json         link = make_link("l_a", "part.stl");
    link["future"]    = std::vector<int>(2000000);
    const std::string data = link_data({ link });
    REQUIRE(data.size() < 5000000);
    CreateOptions options;
    options.template_project = make_project(folder, "template.3mf", { { "old", { { "old.stl", block({ 0, 0, 0 }, { 20, 30, 10 }) } }, { place({ 50, 50, 5 }) } } });
    options.parts            = { { folder.stl("part.stl", bracket()), 1 } };
    options.extras.link_data = data;
    CHECK_THROWS_WITH(create(folder.file("long.3mf"), options), Catch::Contains("the link data would have") && Catch::Contains("bytes in the project, and it can have 16777216"));
    CHECK_FALSE(boost::filesystem::exists(folder.file("long.3mf")));

    // Its levels are counted in the whole file, and the tool adds none below those of the caller: 64 with the root, the list and the link.
    const auto deep = [&link](int levels) {
        link["future"] = Json::array();
        for (int i = 4; i < levels; ++i)
            link["future"] = Json::array({ link["future"] });
        return link_data({ link });
    };
    options.extras.link_data = deep(65);
    CHECK_THROWS_WITH(create(folder.file("deep.3mf"), options), Catch::Contains("nested too deeply"));
    CHECK_FALSE(boost::filesystem::exists(folder.file("deep.3mf")));
    options.extras.link_data  = deep(64);
    const std::string project = folder.file("new.3mf");
    REQUIRE(create(project, options)["status"] == "written");
    CHECK(links_of(project)["links"][0]["future"] == link["future"]);
    CHECK_NOTHROW(LinkData(Project(project).zip().read(LinkDataEntry)));
    const std::string before = read_file(project);
    UpdateOptions     change;
    change.replacements     = { { folder.stl("part.stl", bracket(60.)), {} } };
    change.extras.link_data = data;
    CHECK_THROWS_WITH(update(project, change), Catch::Contains("the link data would have"));
    CHECK((read_file(project) == before));
}

// The code that LinkData had before it looked links up by their id, their mesh file and their guids: one link after the other.
struct OneByOne
{
    Json       m_data;
    const bool m_managed = true;

    int   count() const { return int(m_data.at("links").size()); }
    Json &link(int i) { return m_data["links"][size_t(i)]; }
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
    static Json &object_at(Json &object, const char *key)
    {
        Json &out = object[key];
        if (!out.is_object())
            out = Json::object();
        return out;
    }

    std::string id(int link) const { return link < 0 ? std::string() : text_at(m_data.at("links").at(size_t(link)), "id"); }
    std::string source_entry(int link) const { return link < 0 ? std::string() : text_at(child(m_data.at("links").at(size_t(link)), "applied"), "src_entry"); }
    std::string mesh_file(int link) const { return link < 0 ? std::string() : text_at(m_data.at("links").at(size_t(link)), "mesh_file"); }
    int find_file(const std::string &mesh_file) const
    {
        const Json &links = child(m_data, "links");
        if (m_managed && !mesh_file.empty())
            for (size_t i = 0; i < links.size(); ++i)
                if (boost::algorithm::iequals(text_at(links[i], "mesh_file"), mesh_file))
                    return int(i);
        return -1;
    }
    int find_bound(const std::string &guid) const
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
    int find_key(const std::string &id_or_mesh_file) const
    {
        for (int i = 0; i < count(); ++i)
            if (id(i) == id_or_mesh_file)
                return i;
        return find_file(id_or_mesh_file);
    }

    bool inherit_source_entries(const OneByOne &before)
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

    bool inherit_binding(const OneByOne &before)
    {
        bool any = false;
        for (int i = 0; i < count(); ++i)
            for (int old = 0; old < before.count(); ++old) {
                const Json &bind = child(before.m_data.at("links").at(size_t(old)), "bind");
                if (before.id(old) != id(i) || !bind.is_object())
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

    bool adopt_source_entries(const OneByOne &before, const std::vector<std::string> &entries)
    {
        bool any = false;
        for (int i = 0; i < count(); ++i) {
            const std::string id = this->id(i), file = mesh_file(i);
            bool              known = false;
            for (int old = 0; old < before.count(); ++old)
                known |= before.id(old) == id;
            if (known || !source_entry(i).empty() || file.empty() || find_file(file) != i)
                continue;
            const auto entry = std::find_if(entries.begin(), entries.end(), [&file](const std::string &e) { return boost::algorithm::iequals(e, SourcesFolder + file); });
            if (entry != entries.end()) {
                object_at(link(i), "applied")["src_entry"] = *entry;
                any                                        = true;
            }
        }
        return any;
    }

    bool take_over(const OneByOne &before, const std::vector<std::string> &entries)
    {
        bool any = inherit_source_entries(before);
        any |= adopt_source_entries(before, entries);
        any |= inherit_binding(before);
        return any;
    }
};

TEST_CASE("Link data takes the same over from a project as by comparing each pair of links", "[onslicer][links]")
{
    const std::string Src = "Auxiliaries/Onshape/src/";
    const auto        both = [](const std::vector<Json> &given, const std::vector<Json> &old, const std::vector<std::string> &entries) {
        LinkData       links(link_data(given));
        const LinkData before(link_data(old));
        bool           any = links.inherit_source_entries(before);
        any |= links.adopt_source_entries(before, entries);
        any |= links.inherit_binding(before);
        OneByOne       expected{ Json::parse(link_data(given)) };
        const bool     expected_any = expected.take_over({ Json::parse(link_data(old)) }, entries);
        INFO(Json(given).dump(1) << "\n" << Json(old).dump(1) << "\n" << Json(entries).dump(1));
        CHECK(any == expected_any);
        CHECK(Json::parse(links.dump()) == expected.m_data); // with the order of the links
        return any;
    };
    const Json a = { { "id", "l_a" }, { "mesh_file", "a.stl" }, { "applied", { { "src_entry", Src + "l_a.stl" } } }, { "bind", { { "guids", { "g" } }, { "left", { "x" } } } } };
    CHECK_FALSE(both({}, {}, {}));
    CHECK_FALSE(both({}, { a }, { Src + "a.stl" }));
    CHECK_FALSE(both({ a }, {}, { Src + "a.stl" }));
    CHECK_FALSE(both({ a }, { a }, {}));
    CHECK_FALSE(both({ { { "id", "l_b" } } }, { a }, { Src + "a.stl" }));                       // an id that is not there
    CHECK_FALSE(both({ { { "id", "L_A" } } }, { a }, {}));                                      // ids are not names of files
    CHECK(both({ { { "id", "l_a" } } }, { a }, {}));
    CHECK(both({ { { "id", "l_b" }, { "mesh_file", "A.STL" } } }, { a }, { Src + "a.stl", Src + "A.stl" })); // the first one
    CHECK_THROWS_WITH(both({ a }, { a, a }, {}), Catch::Contains("same id")); // so an id has one link on both sides

    std::mt19937 random(7);
    const auto   one_of = [&random](size_t count) { return size_t(random() % count); };
    int          taken  = 0;
    for (int round = 0; round < 2000; ++round) {
        const auto some_links = [&](const char *who) {
            std::vector<Json>     out;
            std::set<std::string> ids, files;
            const size_t          count = one_of(7);
            for (size_t i = 0; i < count; ++i) {
                static const std::vector<std::string> Ids{ "l_a", "l_b", "l_c", "L_A", "l_d", "l_e" }, Files{ "a.stl", "A.STL", "b.stl", "c d.stl", "\xc3\xa4.stl", "\xc3\x84.stl", "" };
                Json              link{ { "id", Ids[one_of(Ids.size())] } };
                const std::string file = Files[one_of(Files.size())];
                if (!ids.insert(link["id"].get<std::string>()).second || (!file.empty() && !files.insert(boost::algorithm::to_lower_copy(file)).second))
                    continue;
                if (one_of(5) > 0)
                    link["mesh_file"] = file;
                switch (one_of(5)) {
                case 0: link["applied"] = nullptr; break;
                case 1: link["applied"] = Json{ { "src_entry", nullptr } }; break;
                case 2: link["applied"] = Json{ { "src_entry", "" } }; break;
                case 3: link["applied"] = Json{ { "src_entry", std::string(who) + std::to_string(i) } }; break;
                }
                switch (one_of(5)) {
                case 0: link["bind"] = nullptr; break;
                case 1: link["bind"] = "text"; break;
                case 2: link["bind"] = Json{ { "guids", { who } }, { "left", { who } } }; break;
                case 3: link["bind"] = Json{ { "pieces", { who } }, { "object_names", { who } }, { std::string("future_") + who, i } }; break;
                }
                out.push_back(link);
            }
            return out;
        };
        const std::vector<Json>  given = some_links("new"), old = some_links("old");
        std::vector<std::string> entries{ "3D/3dmodel.model" };
        for (const char *name : { "a.stl", "A.stl", "b.STL", "C D.stl", "\xc3\xa4.stl" })
            if (one_of(2) == 0)
                entries.insert(entries.begin() + int(one_of(entries.size() + 1)), Src + name);
        taken += both(given, old, entries);
    }
    CHECK(taken > 500);
    CHECK(taken < 2000);
}

TEST_CASE("Link data is not compared link by link", "[onslicer][links]")
{
    // Both ways in the same run, so that a slow computer slows both. With this many links the old way takes many times as long. 5 is
    // far below that, for the case that another program comes between, and far above the 1 of the same way twice.
    std::vector<Json>        given, old;
    std::vector<std::string> entries;
    for (int i = 0; i < 2000; ++i) {
        const std::string n = std::to_string(i), back = std::to_string(1999 - i);
        given.push_back(Json{ { "id", "l_" + n }, { "mesh_file", "part " + n + ".stl" } });
        old.push_back(Json{ { "id", "l_" + back }, { "bind", { { "left", { back } } } }, { "applied", { { "src_entry", "from " + back } } } });
        entries.push_back("Auxiliaries/Onshape/src/PART " + back + ".stl");
    }
    const bool known = GENERATE(true, false); // whether the project has the links
    if (!known)
        old.clear();
    const auto seconds = [](const std::function<void()> &work) {
        const auto began = std::chrono::steady_clock::now();
        work();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    };
    OneByOne       expected{ Json::parse(link_data(given)) };
    const OneByOne project{ Json::parse(link_data(old)) };
    const LinkData before(link_data(old));
    const double   one_by_one = seconds([&] { expected.take_over(project, entries); });
    double         best       = one_by_one;
    for (int run = 0; run < 3; ++run) { // the best of three, as another program can come between
        LinkData links(link_data(given));
        best = std::min(best, seconds([&] {
            links.inherit_source_entries(before);
            links.adopt_source_entries(before, entries);
            links.inherit_binding(before);
        }));
        CHECK((Json::parse(links.dump()) == expected.m_data));
    }
    INFO("one by one " << one_by_one << " s, link data " << best << " s");
    CHECK(best < one_by_one / 5);
}

TEST_CASE("Links are found as by looking at one after the other, also after changes", "[onslicer][links]")
{
    std::mt19937                   random(11);
    const auto                     one_of = [&random](size_t count) { return size_t(random() % count); };
    const std::vector<std::string> Ids{ "l_a", "l_b", "l_c", "l_d" }, Files{ "a.stl", "A.STL", "b.stl", "\xc3\xa4.stl", "\xc3\x84.stl", "l_a", "l_b", "" }, Guids{ "g1", "G1", "g2", "g3", "" };
    int                            found = 0;
    for (int round = 0; round < 1000; ++round) {
        const auto some_guids = [&] {
            Json out = Json::array();
            for (size_t i = one_of(4); i > 0; --i)
                out.push_back(one_of(6) == 0 ? Json(7) : Json(Guids[one_of(Guids.size())]));
            return out;
        };
        const auto some_pieces = [&] {
            Json out = Json::array();
            for (size_t i = one_of(3); i > 0; --i)
                out.push_back(one_of(6) == 0 ? Json("text") : Json{ { "guid", Guids[one_of(Guids.size())] } });
            return out;
        };
        const auto some_links = [&] {
            std::vector<Json>     out;
            std::set<std::string> files;
            for (const std::string &id : Ids)
                if (const std::string file = Files[one_of(Files.size())]; one_of(3) > 0 && (file.empty() || files.insert(boost::algorithm::to_lower_copy(file)).second)) {
                    out.push_back(Json{ { "id", id }, { "mesh_file", file } });
                    if (one_of(3) > 0)
                        out.back()["bind"] = Json{ { "guids", some_guids() }, { "pieces", some_pieces() } };
                }
            return out;
        };
        const LinkData before(link_data(some_links()));
        LinkData       links(link_data(some_links()));
        const auto     same = [&] {
            const OneByOne expected{ Json::parse(links.dump()) };
            INFO(links.dump());
            for (const std::string &guid : Guids) {
                CHECK(links.find_bound(guid) == expected.find_bound(guid));
                found += links.find_bound(guid) >= 0;
            }
            for (const std::string &file : Files) {
                CHECK(links.find_file(file) == expected.find_file(file));
                CHECK(links.find_key(file) == expected.find_key(file));
            }
            for (const std::string &id : Ids)
                CHECK(links.find_key(id) == expected.find_key(id));
        };
        same();
        links.inherit_binding(before);
        same();
        for (int step = 0; step < 4 && links.count() > 0; ++step) {
            const int link = int(one_of(size_t(links.count())));
            switch (one_of(4)) {
            case 0: links.add_guid(link, "g3"); break;
            case 1: links.bind(link, { { "g2", "x" }, { "g2", "y" }, { "", "x" } }); break;
            case 2: links.bind_pieces(link, some_pieces()); break;
            case 3: links.restore(link, before); break; // two links can have the same mesh file then
            }
            same();
        }
    }
    CHECK(found > 1000);
}

TEST_CASE("A part does not look at each link and each guid", "[onslicer][links]")
{
    // Names that differ at their end only, and one link with many guids. As above, the way from before in the same run.
    const std::string long_name(300, 'n');
    std::vector<Json> many;
    Json              guids = Json::array();
    for (int i = 0; i < 2000; ++i) {
        many.push_back(Json{ { "id", "l_" + std::to_string(i) }, { "mesh_file", long_name + std::to_string(i) + ".stl" } });
        guids.push_back("guid-" + std::to_string(i));
    }
    many.back()["bind"] = Json{ { "guids", guids } };
    const LinkData links(link_data(many));
    const OneByOne expected{ Json::parse(link_data(many)) };
    const auto     seconds = [](const std::function<void()> &work) {
        const auto began = std::chrono::steady_clock::now();
        work();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    };
    const auto look = [&](const auto &data, bool by_name) {
        long sum = 0;
        for (int i = 0; i < 2000; i += 4)
            sum += by_name ? data.find_key(long_name + std::to_string(i) + ".STL") : data.find_bound("GUID-" + std::to_string(i));
        return sum;
    };
    for (const bool by_name : { true, false }) {
        long         sum = 0, expected_sum = 0;
        const double one_by_one = seconds([&] { expected_sum = look(expected, by_name); });
        double       best       = one_by_one;
        for (int run = 0; run < 3; ++run)
            best = std::min(best, seconds([&] { sum = look(LinkData(links), by_name); })); // a copy has to make its table, too
        INFO((by_name ? "names" : "guids") << ": one by one " << one_by_one << " s, link data " << best << " s");
        CHECK(sum == expected_sum);
        CHECK(best < one_by_one / 5);
    }
}

TEST_CASE("Mesh files that nothing needs any more are found by their names", "[onslicer][links]")
{
    // Those that stay: of a link, in another case too, and of parts without a link, by their name or by their source file.
    const Folder      folder;
    const std::string Src = "Auxiliaries/Onshape/src/";
    const auto        cube = block({ 0, 0, 0 }, { 20, 30, 10 });
    Json              link = make_link("l_a", "a.stl");
    link["applied"]["src_entry"] = Src + "L_A.stl";
    std::map<std::string, std::string> files{ { LinkDataEntry, link_data({ link }) } };
    for (const char *name : { "l_a.stl", "B.stl", "c.stl", "a.stl", "gone.stl", "sub/b.stl" })
        files[Src + name] = "no mesh";
    const std::string project = make_project(folder, "p.3mf", { { "o", { { "b.stl", cube }, { "C.STL", cube } }, { place({ 50, 50, 5 }) } } }, files);
    UpdateOptions     options;
    options.extras.link_data = link_data({ link, make_link("l_new", "new.stl") });
    options.dry_run          = true;
    CHECK(update(project, options)["entries"]["removed"] == Json({ Src + "a.stl", Src + "gone.stl", Src + "sub/b.stl" }));
}

TEST_CASE("Mesh files that are kept are not compared with each link", "[onslicer][links]")
{
    const Folder                       folder;
    const std::string                  Src = "Auxiliaries/Onshape/src/" + std::string(100, 'n');
    std::vector<Json>                  links;
    std::vector<std::string>           names;
    std::map<std::string, std::string> files;
    for (int i = 0; i < 2000; ++i) {
        links.push_back(make_link("l_" + std::to_string(i), "part " + std::to_string(i) + ".stl"));
        names.push_back(Src + std::to_string(i) + ".stl");
        links.back()["applied"]["src_entry"] = names.back();
        files[names.back()]                  = "x";
    }
    files[LinkDataEntry]      = link_data(links);
    const std::string project = make_project(folder, "p.3mf", { { "o", { { "other.stl", block({ 0, 0, 0 }, { 20, 30, 10 }) } }, { place({ 50, 50, 5 }) } } }, files);
    links.push_back(make_link("l_new", "new.stl"));
    UpdateOptions options;
    options.extras.link_data = link_data(links);
    options.dry_run          = true;
    const auto seconds = [](const std::function<void()> &work) {
        const auto began = std::chrono::steady_clock::now();
        work();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    };
    // Only this comparison, as it was done before, against the whole call.
    size_t       same = 0;
    const double each = seconds([&] {
        for (const std::string &a : names)
            for (const std::string &b : names)
                if (boost::algorithm::iequals(a, b)) {
                    ++same;
                    break;
                }
    });
    CHECK(same == names.size());
    double best = each;
    for (int run = 0; run < 3; ++run)
        best = std::min(best, seconds([&] { CHECK(update(project, options)["entries"]["removed"].empty()); }));
    INFO("each with each " << each << " s, the call " << best << " s");
    CHECK(best < each / 5);
}

TEST_CASE("The time for a mesh file that many links name grows in a straight line", "[onslicer][links]")
{
    const Folder         folder;
    const std::string    entry = "Auxiliaries/Onshape/src/shared.stl";
    indexed_triangle_set large = block({ 0, 0, 0 }, { 20, 30, 10 });
    for (int i = 0; i < 2000; ++i) // away from each other
        its_merge(large, block({ float(i % 100) * 2, 40 + float(i / 100) * 2, 0 }, { float(i % 100) * 2 + 1, 41 + float(i / 100) * 2, 1 }));
    const std::string file    = read_file(folder.stl("shared.stl", large));
    const auto        seconds = [&](int count) {
        FixtureObject     object{ "o", {}, { place({ 50, 50, 5 }) } };
        std::vector<Json> links;
        for (int i = 0; i < count; ++i) {
            const std::string name = "part " + std::to_string(i) + ".stl";
            object.parts.push_back({ name, block({ 0, 0, 0 }, { 20, 30, 10 }) });
            links.push_back(make_link("l_" + std::to_string(i), name));
            links.back()["applied"]["src_entry"] = entry;
            links.back()["applied"]["fp"]        = Json{ { "cad", "another" }, { "local", "another" } }; // so nothing is compared
        }
        const std::string project = make_project(folder, "p.3mf", { object }, { { LinkDataEntry, link_data(links) }, { entry, file } });
        double            best    = 1e9;
        for (int run = 0; run < 3; ++run) {
            const auto began = std::chrono::steady_clock::now();
            const Json out   = inspect(project, {});
            best             = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
            for (const Json &link : out["links"])
                CHECK(link["state"] == "undecided"); // the parts have not the mesh that is kept
        }
        return best;
    };
    const double one = seconds(1), many = seconds(80);
    INFO("one link " << one << " s, 80 links " << many << " s");
    CHECK(many < one * 80); // the app reads it for each of them
}

TEST_CASE("The name of a source file is not a link", "[onslicer][links]")
{
    const Folder      folder;
    const auto        cube    = block({ 0, 0, 0 }, { 20, 30, 10 });
    const std::string project = make_project(folder, "p.3mf", { { "a", { { "a.stl", cube }, { "p.3mf", cube }, { "a.STEP", cube }, { "text", cube } }, { place({ 50, 50, 5 }) } } });
    const Json        parts   = inspect(project, {})["objects"][0]["parts"];
    CHECK(parts[0]["source"]["file_kind"] == "mesh");
    CHECK(parts[1]["source"]["file_kind"] == "project"); // the app does this to pieces of a cut
    CHECK(parts[2]["source"]["file_kind"] == "mesh");
    CHECK(parts[3]["source"]["file_kind"] == "other");
    for (const Json &p : parts) {
        CHECK(p["source"]["link"].is_null());
        CHECK_FALSE(p["source"].contains("computed_from"));
    }
}

// For other programs that compute the same hashes. "cad" in expected.json comes from another implementation.
TEST_CASE("The fingerprints of the example files", "[onslicer][links]")
{
    const std::string folder = ONSLICER_TRI_SET_DIR;
    const Json        all    = Json::parse(read_file(folder + "/expected.json"));
    CHECK(all.size() == 4);
    for (const auto &[file, expected] : all.items()) {
        INFO(file);
        const Json is = triangle_set(folder + "/" + file);
        CHECK(is["cad"] == expected["cad"]);
        CHECK(is["local"] == expected["local"]);
    }
    CHECK(all["other-order.stl"] == all["tetrahedron.stl"]);
    CHECK(all["turned-over.stl"]["cad"] != all["tetrahedron.stl"]["cad"]);
    CHECK(all["turned-over.stl"]["local"] == all["tetrahedron.stl"]["local"]);
}

TEST_CASE("A project has one mesh file for each link", "[onslicer][links]")
{
    // As `inspect` shows them.
    const auto files = [](const std::string &project) {
        std::vector<std::string> out;
        const Json               shown = inspect(project, {});
        for (const Json &a : shown["auxiliaries"])
            if (const std::string name = a["name"]; name.rfind("Auxiliaries/Onshape/src/", 0) == 0)
                out.push_back(name.substr(24));
        std::sort(out.begin(), out.end());
        return out;
    };
    using Names = std::vector<std::string>;
    const std::string Src = "Auxiliaries/Onshape/src/";
    const Folder      folder;
    const auto        cube = block({ 0, 0, 0 }, { 20, 30, 10 });
    CreateOptions     options;
    options.template_project  = make_project(folder, "template.3mf", { { "old", { { "old.stl", cube } }, { place({ 50, 50, 5 }) } } });
    options.parts             = { { folder.stl("part.stl", bracket()), 1 }, { folder.stl("cube.stl", cube), 1 }, { folder.stl("free.stl", cube), 1 } };
    options.extras.link_data  = link_data({ make_link("l_a", "part.stl"), make_link("l_b", "cube.stl") });
    const std::string project = folder.file("new.3mf");
    REQUIRE(create(project, options)["status"] == "written");
    REQUIRE(files(project) == Names{ "free.stl", "l_a.stl", "l_b.stl" });

    // As if another program had stored them: under another name, with a file that nothing names any more.
    auto entries = contents(project);
    Json data    = links_of(project);
    entries[Src + "l_a.0011223344556677.stl"] = entries[Src + "l_a.stl"];
    entries[Src + "l_a.8899aabbccddeeff.stl"] = entries[Src + "l_b.stl"];
    entries.erase(Src + "l_a.stl");
    data["links"][0]["applied"]["src_entry"] = Src + "l_a.0011223344556677.stl";
    entries["Auxiliaries/Onshape/link.json"] = data.dump();
    write_zip(project, entries);

    for (const double length : { 60., 50., 70. }) {
        UpdateOptions change;
        change.replacements = { { folder.stl("part.stl", bracket(length)), {} } };
        if (length == 50.) // a caller that says nothing about the files, not even of the part that it does not update
            change.extras.link_data = link_data({ make_link("l_a", "part.stl"), make_link("l_b", "cube.stl") });
        const Json result = update(project, change);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK(result["parts"][0]["old_center_from"] == "mesh file in the project");
        CHECK(files(project) == Names{ "free.stl", "l_a.stl", "l_b.stl" });
        const Json links = links_of(project)["links"];
        CHECK(links[0]["applied"]["src_entry"] == Src + "l_a.stl");
        CHECK(links[1]["applied"]["src_entry"] == Src + "l_b.stl");
        CHECK(Project(project).zip().read(Src + "l_a.stl") == read_file(change.replacements[0].mesh_file));
    }

    // The part without a link can still be updated from its own file.
    UpdateOptions free;
    free.replacements = { { folder.stl("free.stl", block({ 0, 0, 0 }, { 20, 30, 12 })), {} } };
    const Json result = update(project, free);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"][0]["old_center_from"] == "mesh file in the project");
    CHECK(files(project) == Names{ "free.stl", "l_a.stl", "l_b.stl" });
}

TEST_CASE("The mesh file of a renamed part of a link stays until that link is updated", "[onslicer][links]")
{
    // The part is only known by its source file. An update without link data has put its mesh file under that name.
    const std::string Src     = "Auxiliaries/Onshape/src/";
    const Folder      folder;
    const auto        renamed = [&](const Json &link, std::map<std::string, std::string> files, const Vec3d &offset_error) {
        files[LinkDataEntry]      = link_data({ link, make_link("l_b", "other.stl") });
        const std::string project = make_project(folder, "p.3mf", { { "one", { { "part.stl", bracket() } }, { place({ 40, 40, 5 }) } }, { "two", { { "other.stl", bracket(36) } }, { place({ 100, 40, 5 }) } } }, files, {}, offset_error);
        const std::string was     = "<metadata key=\"name\" value=\"part.stl\"/>";
        std::string       text    = Project(project).config_text();
        REQUIRE(text.find(was) != std::string::npos);
        text.replace(text.find(was), was.size(), "<metadata key=\"name\" value=\"renamed\"/>");
        ZipChanges changes;
        changes.replace[ModelSettingsEntry] = text;
        rewrite_zip(ZipReader(project), project + ".new", changes);
        boost::filesystem::rename(project + ".new", project);
        return project;
    };
    const std::string present = read_file(folder.stl("part.stl", bracket(), "present"));
    UpdateOptions     options;
    options.policy.embed_sources = GENERATE(true, false);
    INFO("embedded " << options.policy.embed_sources);

    SECTION("an update of another link does not remove it")
    {
        const std::string project = renamed(make_link("l_a", "part.stl"), { { Src + "part.stl", present } }, Vec3d::Zero());
        options.replacements      = { { folder.stl("other.stl", bracket(44)), {} } };
        const Json first          = update(project, options);
        INFO(first.dump(1));
        REQUIRE(first["status"] == "written");
        REQUIRE(Project(project).zip().has(Src + "part.stl"));
        CHECK(Project(project).zip().read(Src + "part.stl") == present);

        // The update of its own link goes by it, and then nothing needs it any more.
        options.replacements = { { folder.stl("part.stl", bracket(48)), {} } };
        const Json second    = update(project, options);
        INFO(second.dump(1));
        REQUIRE(second["status"] == "written");
        CHECK(second["parts"][0]["old_center_from"] == "mesh file in the project");
        const Project now(project);
        CHECK_FALSE(now.zip().has(Src + "part.stl"));
        CHECK(now.zip().has(Src + "l_a.stl") == options.policy.embed_sources);
    }

    SECTION("it is used when the file of the link has another mesh")
    {
        Json link                    = make_link("l_a", "part.stl");
        link["applied"]["src_entry"] = Src + "l_a.stl";
        // The position in the project is wrong, so only the right file can say where the mesh was.
        const std::string project = renamed(link, { { Src + "part.stl", present }, { Src + "l_a.stl", read_file(folder.stl("l_a.stl", bracket(33), "older")) } }, Vec3d(0, 0, 3));
        const Json        shown   = inspect(project, {});
        const Json       &source  = shown["objects"][0]["parts"][0]["source"];
        INFO(source.dump(1));
        CHECK(shown["links"][0]["undecided"].size() == 1); // the link keeps another mesh, and lists nothing
        CHECK(source.value("computed_from", std::string()) == Src + "part.stl");
        options.replacements = { { folder.stl("part.stl", bracket(48)), {} } };
        const Json asked     = update(project, options);
        REQUIRE(asked["status"] == "needs-decision");
        options.same_names   = { { "l_a", asked["decision"]["unsure"][0]["same_name"][0]["id"] } };
        const Json result    = update(project, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK(result["parts"][0]["old_center_from"] == "mesh file in the project");
        CHECK_FALSE(Project(project).zip().has(Src + "part.stl"));
    }
}

TEST_CASE("What a project still has of its links", "[onslicer][links]")
{
    const Folder  folder;
    const auto    cube = block({ 0, 0, 0 }, { 20, 30, 10 });
    CreateOptions options;
    options.template_project  = make_project(folder, "template.3mf", { { "old", { { "old.stl", cube } }, { place({ 50, 50, 5 }) } } });
    options.parts             = { { folder.stl("part.stl", bracket()), 1 }, { folder.stl("cube.stl", cube), 1 } };
    options.extras.link_data  = link_data({ make_link("l_a", "part.stl"), make_link("l_b", "cube.stl"), make_link("l_c", "gone.stl") });
    const std::string project = folder.file("new.3mf");
    REQUIRE(create(project, options)["status"] == "written");
    const auto states = [&project] {
        std::vector<std::string> out;
        const Json               links = inspect(project, {})["links"];
        for (const Json &l : links)
            out.push_back(l["id"].get<std::string>() + " " + l["state"].get<std::string>() + (l["by"].is_null() ? "" : " " + l["by"].get<std::string>()));
        return out;
    };
    CHECK(states() == std::vector<std::string>{ "l_a applied hash", "l_b applied hash", "l_c no-part" });

    // Saved by the app: a vertex moved by a rounding error. Edited: it moved more than that.
    const auto rewrite = [&project](const std::string &entry, const std::function<void(std::string &)> &edit, bool remove = false) {
        ZipChanges  changes;
        std::string text = Project(project).zip().read(entry);
        if (remove)
            changes.remove.push_back(entry);
        else {
            edit(text);
            changes.replace[entry] = text;
        }
        rewrite_zip(ZipReader(project), project + ".new", changes);
        boost::filesystem::rename(project + ".new", project);
    };
    const auto move = [](const char *to) {
        return [to](std::string &text) {
            const size_t at = text.find("x=\"") + 3;
            text.replace(at, text.find('"', at) - at, to);
        };
    };
    const std::string mesh  = Project(project).objects()[1].parts[0].mesh.entry;
    const std::string first = Project(project).zip().read(mesh);
    const size_t      at    = first.find("x=\"") + 3;
    const double      x     = std::stod(first.substr(at));
    rewrite(mesh, move(std::to_string(x + 1e-4).c_str()));
    CHECK(states()[1] == "l_b applied vertices");
    rewrite(mesh, move(std::to_string(x + 0.5).c_str()));
    CHECK(states()[1] == "l_b differs vertices");
    rewrite("Auxiliaries/Onshape/src/l_b.stl", {}, true);
    CHECK(states()[1] == "l_b unverified");
    CHECK(states()[0] == "l_a applied hash");
}

TEST_CASE("A part that only has the name of a linked one is left alone and named", "[onslicer][links]")
{
    const Folder folder;
    // The linked part, a copy of it as the app pastes it, an older version kept for comparison, and something else.
    const std::string project = make_project(folder, "p.3mf", { { "linked", { { "part.stl", bracket() } }, { place({ 40, 40, 5 }) } }, { "copy", { { "part.stl", bracket() } }, { place({ 100, 40, 5 }, { 0, 0, 30 }, { -1.5, 1, 1 }) } },
                                                                { "older", { { "part.stl", bracket(36) } }, { place({ 40, 100, 5 }) } }, { "other", { { "part.stl", block({ 0, 0, 0 }, { 15, 12, 40 }) } }, { place({ 120, 120, 20 }) } } });
    const auto guid = [&](size_t object) { return Project(project).objects()[object].parts[0].uuid; };
    const auto bind = [&](const Json &guids) {
        Json link    = make_link("l_a", "part.stl");
        link["bind"] = Json{ { "guids", guids } };
        ZipChanges changes;
        changes.add[LinkDataEntry] = link_data({ link });
        rewrite_zip(ZipReader(project), project + ".new", changes);
        boost::filesystem::rename(project + ".new", project);
    };
    const std::string longer = folder.stl("part.stl", bracket(48));
    const auto        sizes  = [&](const std::string &path) {
        std::vector<int> out;
        const Project    now(path);
        for (const Object &object : now.objects())
            out.push_back(int(std::lround(box_of(to_its(now.mesh(object.parts[0].mesh))).size().x())));
        return out;
    };

    bind({ guid(0) });
    const Json link = inspect(project, {})["links"][0];
    CHECK(link["parts"].size() == 2);
    CHECK(link["same_name"].size() == 2);
    UpdateOptions options;
    options.output       = folder.file("out.3mf");
    options.replacements = { { longer, {} } };
    if (GENERATE(true, false))
        options.replacements = { { longer, "guid:" + guid(0) }, { longer, "guid:" + guid(1) } };
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(sizes(options.output) == std::vector<int>{ 48, 48, 36, 15 });
    std::set<std::string> named;
    for (const Json &f : result["findings"])
        if (f["code"] == "same-name-not-linked") {
            CHECK(f["level"] == "warn");
            CHECK(f["name"] == "part.stl");
            CHECK(f["link"] == "l_a");
            named.insert(f["guid"].get<std::string>());
        }
    CHECK(named == std::set<std::string>{ guid(2), guid(3) });
    CHECK(inspect(options.output, {})["links"][0]["parts"].size() == 2); // the link does not take the others later either

    // Somebody who names one of the others by its guid means it. Then it is no news.
    options.output       = folder.file("out2.3mf");
    options.replacements = { { longer, "guid:" + guid(0) }, { longer, "guid:" + guid(2) } };
    const Json chosen    = update(project, options);
    INFO(chosen.dump(1));
    CHECK(chosen["status"] == "written");
    CHECK(sizes(options.output) == std::vector<int>{ 48, 40, 48, 15 });

    // One that got the new shape in the app is up to date.
    options.output       = folder.file("out3.3mf");
    options.replacements = { { folder.stl("part.stl", bracket(36), "older"), {} } };
    const Json reloaded  = update(project, options);
    INFO(reloaded.dump(1));
    size_t left = 0;
    for (const Json &f : reloaded["findings"])
        left += f["code"] == "same-name-not-linked";
    CHECK(left == 1);

    // When the link never knew a part, the name does not say which of them it is. See test_same_name.cpp.
    bind(Json::array());
    CHECK(inspect(project, {})["links"][0]["undecided"].size() == 4);
    CHECK(inspect(project, {})["links"][0]["parts"].empty());
    CHECK(inspect(project, {})["links"][0]["same_name"].empty());
}

TEST_CASE("A renamed part and a recorded piece count for the rule about names", "[onslicer][links]")
{
    const Folder folder;
    const bool   pieces = GENERATE(false, true), kept = GENERATE(false, true), by_id = GENERATE(false, true);
    INFO("the linked part was cut " << pieces << ", its mesh file is in the project " << kept);
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project project;
    const auto  add = [&](const std::string &name, const indexed_triangle_set &mesh, double x) {
        ModelObject *object                          = project.import(name, { mesh });
        object->volumes.front()->name                = name;
        object->volumes.front()->source.input_file   = "part.stl";
        object->instances.front()->set_offset(Vec3d(x, 60., 20.));
        return object;
    };
    const std::string key = by_id ? "l_a" : "part.stl"; // both can be in the record
    ModelObject      *object = add("part.stl", RT::bracket(), 50.);
    add("copy", RT::bracket(), 120.);
    add("other", RT::box({ 0., 0., 0. }, { 15., 12., 40. }), 190.);
    project.files = { { key, RT::bracket() } };
    if (pieces) {
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(0., 0., 4.), Transform3d::Identity());
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int op          = -1;
        project.cut(object, call, op);
        REQUIRE(project.recorded.can_refresh);
        REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
    }
    const std::string path = save(project.model, folder.file("p.3mf"));
    const Project     was(path);
    Json              link = make_link("l_a", "part.stl");
    // A cut in the app gives new guids, so the link knows none of the pieces.
    link["bind"] = Json{ { "guids", { pieces ? std::string("gone") : was.objects()[0].parts[0].uuid } } };
    ZipChanges changes;
    if (kept) {
        link["applied"]["src_entry"]                       = "Auxiliaries/Onshape/src/l_a.stl";
        changes.add["Auxiliaries/Onshape/src/l_a.stl"] = read_file(folder.stl("l_a.stl", RT::bracket()));
    }
    changes.add[LinkDataEntry] = link_data({ link });
    rewrite_zip(ZipReader(path), folder.file("q.3mf"), changes);

    UpdateOptions options;
    options.replacements = { { folder.stl("part.stl", RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 20. }))), {} } };
    // The link had a part, and nothing says whether the pieces were cut from that one: not the record, and there is no mesh to compare with.
    // With the id of the link in the record it is said.
    if (pieces && !kept && !by_id) {
        const std::string hash = sha256(read_file(folder.file("q.3mf")));
        const Json asked = update(folder.file("q.3mf"), options);
        INFO(asked.dump(1));
        CHECK(asked["status"] == "needs-decision"); // about the parts in one piece
        CHECK(asked["findings"].dump().find("same-name-other-shape") != std::string::npos);
        CHECK(sha256(read_file(folder.file("q.3mf"))) == hash);
        return;
    }
    const Json result    = update(folder.file("q.3mf"), options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const bool            known = kept || !pieces; // else there is nothing to compare with
    std::set<std::string> left;
    for (const Json &f : result["findings"])
        if (f["code"] == "same-name-not-linked") {
            left.insert(f["name"].get<std::string>());
            CHECK((f["text"].get<std::string>().find("nothing tells") == std::string::npos) == known);
        }
    CHECK(left == (known ? std::set<std::string>{ "other" } : std::set<std::string>{ "copy", "other" }));
    CHECK(result["objects"].size() == (pieces ? 2u : 1u) + (known ? 1u : 0u));
}
