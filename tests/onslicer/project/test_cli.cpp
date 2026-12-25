// The exit codes, which other programs rely on.
#include <catch2/catch.hpp>

#include "fixtures.hpp"

#include "onslicer/Files.hpp"
#include "onslicer/Inspect.hpp"

#include <boost/process.hpp>

using namespace Fixtures;

namespace {

struct Run
{
    int  code;
    Json json;
};

Run run(std::vector<std::string> args, const Folder &folder)
{
    args.insert(args.end(), { "--temp-dir", folder.folder("tmp") });
    boost::process::ipstream out;
    boost::process::child    child(ONSLICER_CLI, boost::process::args(args), boost::process::std_out > out, boost::process::std_err > boost::process::null);
    const std::string        text{ std::istreambuf_iterator<char>(out), std::istreambuf_iterator<char>() };
    child.wait();
    return { child.exit_code(), Json::parse(text) };
}

} // namespace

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
