#include <catch2/catch.hpp>

#include "fixtures.hpp"

#include "onslicer/Create.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/Splits.hpp"
#include "onslicer/Update.hpp"

#include <algorithm>
#include <boost/algorithm/string/replace.hpp>
#include <chrono>
#include <functional>
#include <random>

using namespace Fixtures;

namespace {

const std::string Config = "Metadata/model_settings.config";

indexed_triangle_set both(indexed_triangle_set a, const indexed_triangle_set &b)
{
    its_merge(a, b);
    return a;
}

indexed_triangle_set large_body() { return block({ 5, 5, 0 }, { 45, 35, 10 }); }
indexed_triangle_set small_body(float height = 12) { return block({ 60, 5, 0 }, { 70, 15, height }); }

// As "split to parts" and "split to objects" leave the project: no word about a source file.
void remove_sources(const std::string &project)
{
    const std::string text = Project(project).zip().read(Config);
    std::string       out;
    for (size_t at = 0; at < text.size();) {
        const size_t      end  = std::min(text.find('\n', at), text.size() - 1) + 1;
        const std::string line = text.substr(at, end - at);
        if (line.find("key=\"source_") == std::string::npos)
            out += line;
        at = end;
    }
    ZipChanges changes;
    changes.replace[Config] = out;
    rewrite_zip(ZipReader(project), project + ".new", changes);
    boost::filesystem::rename(project + ".new", project);
}

std::string split_project(const Folder &folder)
{
    const std::string project = make_project(folder, "p.3mf", { { "x.stl_1", { { "x.stl_1", large_body() } }, { on_bed(large_body(), place({ 50, 50, 0 })) } }, { "x.stl_2", { { "x.stl_2", small_body() } }, { on_bed(small_body(), place({ 120, 50, 0 })) } } });
    remove_sources(project);
    return project;
}

std::vector<std::string> codes(const Json &result)
{
    std::vector<std::string> out;
    for (const Json &f : result["findings"])
        out.push_back(f["code"].get<std::string>() + " " + f["level"].get<std::string>());
    return out;
}

} // namespace

TEST_CASE("Bodies of a mesh that was split are recognized", "[onslicer][splits]")
{
    const Folder      folder;
    const std::string project = split_project(folder);
    Json              parts   = inspect(project, {})["objects"];
    CHECK(parts[0]["parts"][0]["source"]["split_from"] == Json{ { "mesh", "x.stl" }, { "by", "name" }, { "bodies", Json::array() }, { "of", nullptr } });

    // The mesh file proves it and gives the position.
    InspectOptions look;
    look.sources = { folder.stl("x.stl", both(large_body(), small_body())) };
    parts        = inspect(project, look)["objects"];
    for (size_t o = 0; o < 2; ++o) {
        const Json source = parts[o]["parts"][0]["source"];
        CHECK(source["split_from"] == Json{ { "mesh", "x.stl" }, { "by", "mesh" }, { "bodies", { o + 1 } }, { "of", 2 } });
        CHECK(source["computed_from"] == "x.stl");
        CHECK(source["cut_from"].is_null());
        const Vec3d center = center_of(o == 0 ? large_body() : small_body());
        for (int i = 0; i < 3; ++i)
            CHECK(source["computed_offset"][size_t(i)].get<double>() == Approx(center[i]));
    }

    // Two bodies that are alike: nobody knows which one it is, so there is no position.
    indexed_triangle_set twin = small_body();
    for (stl_vertex &v : twin.vertices)
        v.y() += 50.f;
    look.sources      = { folder.stl("x.stl", both(both(large_body(), small_body()), twin)) };
    const Json source = inspect(project, look)["objects"][1]["parts"][0]["source"];
    CHECK(source["split_from"]["bodies"] == Json::array({ 2, 3 }));
    CHECK(source["computed_offset"].is_null());
}

TEST_CASE("Names that only look like a split", "[onslicer][splits]")
{
    const Folder      folder;
    const auto        cube    = block({ 0, 0, 0 }, { 20, 30, 10 });
    const std::string project = make_project(folder, "p.3mf", { { "a", { { "arm_2", cube }, { "leg_1", cube }, { "leg_2", cube }, { "y.stl_1_2", cube }, { "_1", cube }, { "7", cube } }, { place({ 50, 50, 5 }) } } });
    const auto        parents = [&project] {
        const Project            is(project);
        const SplitParents       parents(is);
        std::vector<std::string> out;
        for (const Part &part : is.objects()[0].parts)
            out.push_back(parents.of(part));
        return out;
    };
    CHECK(parents() == std::vector<std::string>(6)); // they have a source file
    remove_sources(project);
    CHECK(parents() == std::vector<std::string>{ "", "leg", "leg", "y.stl", "", "" });
}

TEST_CASE("The time for a name with many numbers grows with its length only", "[onslicer][splits]")
{
    const Folder  folder;
    const Project project(split_project(folder));
    const SplitParents parents(project);
    Part          part;
    part.type = "normal_part";
    part.name = "x.stl";
    for (int i = 0; i < 100000; ++i)
        part.name += "_1";
    const auto seconds = [](const std::function<void()> &work) {
        const auto began = std::chrono::steady_clock::now();
        work();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    };
    // One copy of what is left for each number, in the same run, so that a slow computer slows both.
    size_t       copied = 0;
    const double copies = seconds([&] {
        for (std::string rest = part.name; rest.size() > 5; rest = rest.substr(0, rest.size() - 2))
            copied += rest.size();
    });
    CHECK(copied > 0);
    double best = copies;
    for (int run = 0; run < 3; ++run)
        best = std::min(best, seconds([&] { CHECK(parents.of(part) == "x.stl"); }));
    INFO("copies " << copies << " s, name " << best << " s");
    CHECK(best < copies / 5);
}

// The search that the tool had before it looked at the names once: each part was compared with each one.
static std::string parent_one_by_one(const Project &project, const Part &part)
{
    const auto without_number = [](const std::string &name) {
        const size_t end = name.find_last_not_of("0123456789") + 1;
        return end == name.size() || end < 2 || name[end - 1] != '_' ? std::string() : name.substr(0, end - 1);
    };
    const std::string parent = without_number(part.name);
    if (parent.empty() || part.type != "normal_part" || has_source_file(part))
        return {};
    std::string file = parent;
    for (std::string next = without_number(file); !next.empty(); next = without_number(file))
        file = next;
    if (boost::algorithm::iends_with(file, ".stl"))
        return file;
    for (const Object &object : project.objects())
        for (const Part &other : object.parts)
            if (&other != &part && other.name != part.name && !has_source_file(other) && without_number(other.name) == parent)
                return parent;
    return {};
}

TEST_CASE("Brothers of a split are found as by comparing each part with each one", "[onslicer][splits]")
{
    const std::vector<std::string> Names{ "arm_1", "arm_2", "leg_1", "leg_2", "leg_1_1", "leg_1_2", "x.stl_1", "x.STL_1_2", "_1", "arm", "arm_", "7", "" }, Types{ "normal_part", "normal_part", "negative_part" };
    std::mt19937                   random(5);
    const auto                     one_of = [&random](const auto &list) { return list[random() % list.size()]; };
    const Folder                   folder;
    const auto                     cube  = block({ 0, 0, 0 }, { 20, 30, 10 });
    int                            found = 0;
    for (int round = 0; round < 40; ++round) {
        std::vector<FixtureObject> objects;
        for (int o = 0; o < 2; ++o) {
            objects.push_back({ "o", {}, { place({ 50, 50, 5 }) } });
            for (size_t p = 1 + random() % 4; p > 0; --p) {
                FixturePart part{ one_of(Names), cube };
                part.type       = one_of(Types);
                part.has_source = random() % 4 == 0;
                objects.back().parts.push_back(part);
            }
        }
        const Project      project(make_project(folder, "p.3mf", objects));
        const SplitParents parents(project);
        for (const Object &object : project.objects())
            for (const Part &part : object.parts) {
                INFO(part.name);
                CHECK(parents.of(part) == parent_one_by_one(project, part));
                found += !parents.of(part).empty();
            }
    }
    CHECK(found > 20);
}

TEST_CASE("Parts with numbers in their names are not compared with each one", "[onslicer][splits]")
{
    // Names that differ in their last characters only, and no two of them are brothers.
    const Folder  folder;
    FixtureObject object{ "o", {}, { place({ 50, 50, 5 }) } };
    for (int i = 0; i < 1500; ++i) {
        FixturePart part{ std::string(200, 'n') + std::to_string(i) + "_1", block({ 0, 0, 0 }, { 20, 30, 10 }) };
        part.has_source     = false;
        part.shares_mesh_of = i > 0 ? 0 : -1;
        object.parts.push_back(part);
    }
    const std::string path = make_project(folder, "p.3mf", { object });
    const Project     project(path);
    const auto        seconds = [](const std::function<void()> &work) {
        const auto began = std::chrono::steady_clock::now();
        work();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    };
    size_t       found      = 0;
    const double one_by_one = seconds([&] {
        for (const Part &part : project.objects()[0].parts)
            found += !parent_one_by_one(project, part).empty();
    });
    double best = one_by_one;
    for (int run = 0; run < 3; ++run)
        best = std::min(best, seconds([&] {
            const SplitParents parents(project);
            for (const Part &part : project.objects()[0].parts)
                found += !parents.of(part).empty();
        }));
    INFO("one by one " << one_by_one << " s, names once " << best << " s");
    CHECK(found == 0);
    CHECK(best < one_by_one / 5);
}

TEST_CASE("A body that was split off never becomes the whole mesh", "[onslicer][splits]")
{
    const Folder      folder;
    const std::string project = split_project(folder);
    const auto        old     = contents(project);
    // The first body has most of the surface, so the comparison of the meshes would let it pass.
    const std::string whole = folder.stl("x.stl", both(large_body(), small_body(13)));
    UpdateOptions     options;
    SECTION("by the name of the file")
    {
        options.replacements = { { whole, {} } };
        const Json result    = update(project, options);
        CHECK(result["status"] == "refused");
        CHECK(codes(result) == std::vector<std::string>{ "split-part refuse", "split-part refuse" });
    }
    SECTION("by the name of the part")
    {
        options.replacements = { { whole, "x.stl_1" } };
        const Json result    = update(project, options);
        CHECK(result["status"] == "refused");
        CHECK(codes(result) == std::vector<std::string>{ "split-part refuse" });
    }
    SECTION("without a name, by the old mesh")
    {
        std::string config = Project(project).zip().read(Config);
        boost::replace_all(config, "x.stl_", "body ");
        ZipChanges changes;
        changes.replace[Config] = config;
        const std::string named = folder.file("named.3mf");
        rewrite_zip(ZipReader(project), named, changes);
        options.replacements = { { whole, "body 1" } };
        options.old_meshes   = { { folder.stl("x.stl", both(large_body(), small_body()), "old"), "body 1" } };
        const Json result    = update(named, options);
        CHECK(result["status"] == "written");
        CHECK(codes(result) == std::vector<std::string>{ "cut-inferred-split warn" });
        CHECK(result["parts"][0]["triangles_after"] == large_body().indices.size()); // only its body
    }
    CHECK(contents(project) == old);
}

TEST_CASE("A name that is too long is refused before the parts of a split are looked for", "[onslicer][splits]")
{
    // The old mesh does not fit, so nothing after that loads the project again.
    const Folder      folder;
    const std::string project = split_project(folder), text = Project(project).zip().read(Config);
    UpdateOptions     options;
    options.replacements = { { folder.stl("x.stl", both(large_body(), small_body(13))), {} } };
    options.old_meshes   = { { folder.stl("x.stl", block({ 0, 0, 0 }, { 7, 8, 9 }), "old"), {} } };
    const auto with_second_name = [&](size_t length) {
        const std::string row = "<metadata key=\"name\" value=\"";
        std::string       config = text;
        size_t            at     = config.find(row, config.find("<object "));
        REQUIRE(at != std::string::npos);
        at = config.find("/>", at) + 2;
        config.insert(at, row + std::string(length, 'x') + "\"/>");
        ZipChanges changes;
        changes.replace[Config] = config;
        const std::string out = folder.file("twice.3mf");
        rewrite_zip(ZipReader(project), out, changes);
        return out;
    };
    const Json result = update(with_second_name(1024), options);
    CHECK(result["status"] == "refused");
    CHECK(codes(result) == std::vector<std::string>{ "split-part refuse", "split-part refuse" });
    CHECK_THROWS_WITH(update(with_second_name(1025), options), Catch::Contains("the name of an object is too long (1025, the limit is 1024)"));
}

TEST_CASE("Whole parts beside bodies that were split off", "[onslicer][splits]")
{
    const Folder folder;
    const auto   before = both(large_body(), small_body()), after = both(large_body(), small_body(13));
    // A part that gets a second body is not a split part, even though its old mesh is one body of the new file.
    const std::string grown = make_project(folder, "grown.3mf", { { "x.stl", { { "x.stl", large_body() } }, { on_bed(large_body(), place({ 50, 50, 0 })) } } });
    UpdateOptions     options;
    options.replacements = { { folder.stl("x.stl", after), {} } };
    options.old_meshes   = { { folder.stl("x.stl", large_body(), "old"), {} } };
    options.dry_run      = true;
    CHECK(update(grown, options)["status"] == "planned");

    // The whole one is updated, and the caller hears about the other one.
    const std::string mixed = make_project(folder, "mixed.3mf", { { "x.stl", { { "x.stl", before } }, { on_bed(before, place({ 50, 50, 0 })) } }, { "x.stl_2", { { "x.stl_2", small_body() } }, { on_bed(small_body(), place({ 120, 120, 0 })) } } });
    std::string       config = Project(mixed).zip().read(Config);
    const size_t      second = config.find("x.stl_2");
    for (size_t at = config.find("<metadata key=\"source_", second); at != std::string::npos; at = config.find("<metadata key=\"source_", at))
        config.erase(at, config.find("/>", at) + 2 - at);
    ZipChanges changes;
    changes.replace[Config] = config;
    const std::string project = folder.file("mixed2.3mf");
    rewrite_zip(ZipReader(mixed), project, changes);
    options.old_meshes.clear();
    options.dry_run   = false;
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"].size() == 1);
    const std::vector<std::string> found = codes(result);
    CHECK(std::count(found.begin(), found.end(), "split-part-left warn") == 1);
    CHECK(Project(project).zip().read("3D/Objects/object_2.model") == Project(mixed).zip().read("3D/Objects/object_2.model"));
}
