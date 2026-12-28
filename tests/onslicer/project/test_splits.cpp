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
        std::vector<std::string> out;
        for (const Part &part : is.objects()[0].parts)
            out.push_back(split_parent(is, part));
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
        best = std::min(best, seconds([&] { CHECK(split_parent(project, part) == "x.stl"); }));
    INFO("copies " << copies << " s, name " << best << " s");
    CHECK(best < copies / 5);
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
