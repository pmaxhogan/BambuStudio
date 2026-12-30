// The exit codes, which other programs rely on.
#include <catch2/catch.hpp>

#include "cli.hpp"

#include "onslicer/Files.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/Verify.hpp"

#include <boost/nowide/filesystem.hpp>

using namespace Fixtures;

TEST_CASE("The exit code tells the outcome", "[onslicer][cli]")
{
    const Folder      folder;
    const auto        before = bracket();
    const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", before, Transform3d::Identity(), "normal_part", "paint_color=\"8\"" } }, { on_bed(before, place({ 60, 60, 0 })) } } });
    const std::string hash = sha256(read_file(project));
    const std::string old = folder.stl("bracket.stl", before, "old"), longer = folder.stl("bracket.stl", bracket(48)), moved = folder.stl("bracket.stl", bracket(40, 10, { 23, 5, 7 }), "moved");

    const auto check = [&](const std::vector<std::string> &args, int code, const std::string &status) {
        const Run result = run(args, folder);
        INFO(result.json.dump(1));
        CHECK(result.code == code);
        CHECK(result.json["status"] == status);
        return result.json;
    };
    CHECK(run({ "inspect", project }, folder).code == 0);
    CHECK(std::system((std::string("\"") + ONSLICER_CLI + "\" --version").c_str()) == 0);
    check({ "update", project, "--mesh", old, "--old-mesh", old }, 0, "unchanged");
    CHECK(check({ "update", project, "--mesh", moved, "--old-mesh", old, "--when-moved", "stay", "--dry-run" }, 0, "planned")["level"] == "silent");
    CHECK(check({ "inspect", folder.file("none.3mf") }, 1, "error")["code"] == "error");
    CHECK(check({ "update", project, "--when-moved", "ask" }, 2, "error")["code"] == "usage");
    for (const char *wrong : { "x", "x=", "x=0", "x=-1", "x=1a", "=1" })
        CHECK(check({ "update", project, "--mesh", longer, "--reading", wrong }, 2, "error")["code"] == "usage");
    CHECK(check({ "update", project, "--mesh", longer, "--reading", "x=1" }, 1, "error")["code"] == "error");
    for (const char *wrong : { "x", "x=", "x=1", "=no", "x=yes", "x=yes:", "x=yes:0123456789abcde", "x=yes:0123456789ABCDEF", "x=no:0123456789abcdef" })
        CHECK(check({ "update", project, "--mesh", longer, "--same-part", wrong }, 2, "error")["code"] == "usage");
    CHECK(check({ "update", project, "--mesh", longer, "--same-part", "x=yes:0123456789abcdef" }, 1, "error")["code"] == "error");
    CHECK(check({ "update", project, "--mesh", longer, "--old-mesh", old, "--set", "levels.paint-dropped=refuse" }, 3, "refused")["level"] == "refuse");
    CHECK(check({ "update", project, "--mesh", moved, "--old-mesh", old }, 4, "needs-decision")["level"] == "ask");
    CHECK(check({ "update", project, "--mesh", longer, "--old-mesh", old, "--dry-run" }, 6, "planned")["level"] == "warn");

    const std::string session = folder.folder("tmp/bamboo_model/Mon_Jan_01/00_00_00#1#1");
    write_file(session + "/lock.txt", std::to_string(boost::this_process::get_id()));
    write_file(session + "/origin.txt", project);
    check({ "update", project, "--mesh", longer, "--old-mesh", old }, 5, "project-open");
    CHECK(sha256(read_file(project)) == hash);
    boost::filesystem::remove_all(session);
    check({ "update", project, "--mesh", longer, "--old-mesh", old }, 6, "written");
}

TEST_CASE("Any character can be in a path", "[onslicer][cli]")
{
    boost::nowide::nowide_filesystem(); // like the program itself
    // An e with an accent, which most code pages of Windows have, a Chinese character, which few have, and an emoji.
    const std::string Odd = "caf\xC3\xA9 \xE4\xB8\xAD \xF0\x9F\x98\x80 x";
    const Folder      base;
    const std::string dir = base.folder(Odd), temp = base.folder(Odd + "/temp"), project = dir + "/" + Odd + ".3mf", cut = dir + "/cut " + Odd + ".3mf";
    write_file(cut, read_file(std::string(ONSLICER_SAMPLE_DIR) + "/cut.3mf"));
    const std::string mesh = base.stl("a.stl", bracket()), longer = base.stl("b.stl", bracket(48)), old_name = dir + "/" + Odd + ".stl", new_name = base.folder(Odd + "/new") + "/" + Odd + ".stl";
    boost::filesystem::copy_file(mesh, old_name);
    boost::filesystem::copy_file(longer, new_name);

    const OtherTemp other(temp);
    const auto      check = [&](const std::vector<std::string> &args, int code, const std::string &status) {
        const Run result = run(args, base);
        INFO(result.json.dump(1));
        CHECK(result.code == code);
        CHECK(result.json["status"] == status);
        CHECK(boost::filesystem::is_empty(temp));
        return result.json;
    };
    const std::string template_project = std::string(ONSLICER_SAMPLE_DIR) + "/sample.3mf";
    check({ "create", project, "--template", template_project, "--mesh", old_name }, 0, "written");
    REQUIRE(boost::filesystem::exists(project));
    const Json updated = check({ "update", project, "--mesh", new_name }, 0, "written");
    REQUIRE(updated.count("backup") == 1);
    CHECK(updated["output"].get<std::string>().find(Odd) != std::string::npos);
    CHECK(boost::filesystem::exists(updated["backup"].get<std::string>()));
    const Run shown = run({ "inspect", project }, base);
    CHECK(shown.code == 0);
    CHECK(shown.json["objects"][0]["parts"][0]["name"] == Odd + ".stl");
    const Json   stripped = check({ "strip", cut, "--backup-dir", base.folder(Odd + "/kept " + Odd) }, 0, "written"); // unpacks the files of a project, too
    CHECK(boost::filesystem::exists(stripped["backup"].get<std::string>()));
    CHECK(run({ "inspect", cut }, base).json["links"].empty());

    // On Windows this program has the code page of the PC, like onslicer-cli before Windows 10 version 1903.
    if (encode_path(temp.c_str()) != temp) {
        CHECK_THROWS_WITH(LoadedProject(template_project), Catch::Contains("version 1903"));
        CHECK(boost::filesystem::is_empty(temp));
    }
}

TEST_CASE("A part without settings cannot get a new mesh, and nothing is written", "[onslicer][cli]")
{
    const Folder      folder;
    const std::string made = make_project(folder, "made.3mf", { { "both", { { "a.stl", bracket() }, { "b.stl", block({ 60, 0, 0 }, { 80, 30, 10 }) } }, { place({ 60, 60, 5 }) } } }), project = folder.file("p.3mf");
    std::string       config = Project(made).config_text();
    const std::string end    = "</part>";
    const size_t      from   = config.find("<part "), to = config.find(end);
    REQUIRE((from != std::string::npos && to != std::string::npos && from < to));
    config.erase(from, to + end.size() - from);
    ZipChanges changes;
    changes.replace[ModelSettingsEntry] = config;
    rewrite_zip(ZipReader(made), project, changes);
    const std::string hash = sha256(read_file(project)), part = "part:" + std::to_string(Project(project).objects()[0].id) + "/0=" + folder.stl("a.stl", bracket(48));
    for (const bool dry_run : { false, true }) {
        std::vector<std::string> args{ "update", project, "--part", part, "--backup-dir", folder.file("backups") };
        if (dry_run)
            args.push_back("--dry-run");
        const Run result = run(args, folder);
        INFO(result.json.dump(1));
        CHECK(result.code == 1);
        CHECK(result.json["status"] == "error");
        CHECK(result.json["error"] == "a part has no settings: both");
        CHECK(sha256(read_file(project)) == hash);
        CHECK_FALSE(boost::filesystem::exists(folder.file("backups")));
    }
}

TEST_CASE("Other programs can ask what this version can do", "[onslicer][cli]")
{
    const Run version = run_exactly({ "--version" });
    CHECK(version.code == 0);
    const std::string number = std::to_string(version.json["contract"].get<int>());
    const std::string text   = read_file(std::string(ONSLICER_SAMPLE_DIR) + "/../../../../onslicer/CLI.md");
    for (const std::string &said : { "# onslicer-cli: contract, version " + number, "`contract`** (now " + number + ")", "{\"contract\": " + number + "," })
        CHECK(text.find(said) != std::string::npos);
    // Only ever longer. In CLI.md each number has its features.
    CHECK(version.json["features"] == Json::array({ "add", "new-bodies", "old-splits", "one-object", "parent-pid", "reading", "same-name", "same-part", "split", "strip", "when-unsure" }));
    for (const std::string feature : version.json["features"]) {
        const Run result = run_exactly({ "--supports", feature });
        CHECK(result.code == 0);
        CHECK(result.json["feature"] == feature);
        CHECK(result.json["supported"] == true);
    }
    for (const std::string feature : { "", "Reading", "--reading", "time-travel" }) {
        const Run result = run_exactly({ "--supports", feature });
        CHECK(result.code == 1);
        CHECK(result.json["supported"] == false);
    }
    CHECK(run_exactly({ "--supports" }).code == 2);
    CHECK(run_exactly({ "--supports", "add", "strip" }).code == 2);
}
