#include <catch2/catch.hpp>

#include "test_utils.hpp"

#ifdef __APPLE__
#include <sys/xattr.h>
#endif

using namespace Slic3r::Onslicer;
namespace fs = std::filesystem;

TEST_CASE("Two folders change places, or nothing changes", "[update][swap]")
{
    TempFolder  temp;
    std::string error;
    write_file(temp.path / "App" / "who", "old");
    write_file(temp.path / "state" / "new" / "Other name" / "who", "new");
    const fs::path fresh = temp.path / "state" / "new" / "Other name";
    REQUIRE(swap_folders(temp.path / "App", fresh, error));
    CHECK(read_file(temp.path / "App" / "who") == "new");
    CHECK(read_file(fresh / "who") == "old");
    CHECK(files_in(fresh.parent_path()) == 1);

    CHECK_FALSE(swap_folders(temp.path / "App", temp.path / "nothing", error));
    CHECK_FALSE(error.empty());
    CHECK(read_file(temp.path / "App" / "who") == "new");
}

TEST_CASE("Arguments of the helper", "[update][swap]")
{
    TempFolder temp;
    SwapPlan   plan, back;
    plan.pid       = 1234;
    plan.installed = temp.path / "My \"App\" \xC3\xBC.app";
    plan.fresh     = temp.path / "b";
    plan.state     = temp.path / "c";
    plan.launch    = { "/usr/bin/open", "a b" };
    REQUIRE(from_arguments(to_arguments("helper", plan), back));
    CHECK(back.pid == plan.pid);
    CHECK(back.installed == plan.installed);
    CHECK(back.fresh == plan.fresh);
    CHECK(back.state == plan.state);
    CHECK(back.launch == plan.launch);
    CHECK_FALSE(from_arguments({ "helper" }, back));
    CHECK_FALSE(from_arguments({ "helper", "12x", "/a", "/b", "/c", "/d" }, back));
    CHECK_FALSE(from_arguments({ "helper", "0", "/a", "/b", "/c", "/d" }, back));
    CHECK_FALSE(from_arguments({ "helper", "12", "a", "/b", "/c", "/d" }, back));
}

TEST_CASE("The folder for updates is only touched when it is ours", "[update][swap]")
{
    TempFolder     temp;
    std::string    error;
    const fs::path state = state_folder(temp.path / "App");
    CHECK(state.parent_path() == temp.path);
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "x", "1");
    REQUIRE(prepare_state_folder(state, error));
    CHECK_FALSE(fs::exists(state / "new"));
    remove_state_folder(state);
    CHECK_FALSE(fs::exists(state));

    write_file(state / "someone's", "data");
    CHECK_FALSE(prepare_state_folder(state, error));
    remove_state_folder(state);
    CHECK(read_file(state / "someone's") == "data");
}

TEST_CASE("A build that is not installed is not replaced", "[update][swap]")
{
    CHECK(install_problem(installed_app(this_program())) == InstallProblem::NotPackaged);
    CHECK(install_problem({}) == InstallProblem::NotPackaged);
    for (const std::string &argument : this_arguments()) CHECK(argument != this_program());
}

#ifndef _WIN32

namespace {

// An "app" is a folder with a script. The real helper exchanges it.
struct Apps
{
    TempFolder temp;
    fs::path   app = temp.path / "App", state = temp.path / ".onslicer-update", fresh = state / "new" / "App", log = temp.path / "starts";
    SwapPlan   plan;

    void make(const fs::path &folder, const std::string &name, const std::string &body)
    {
        write_file(folder / "run", "#!/bin/sh\necho " + name + " \"$1\" >> '" + log.string() + "'\n" + body + "\n");
        fs::permissions(folder / "run", fs::perms::owner_all);
    }
    explicit Apps(const std::string &new_body)
    {
        std::string error;
        REQUIRE(prepare_state_folder(state, error));
        make(app, "old", "exit 0");
        make(fresh, "new", new_body);
        plan.installed = app;
        plan.fresh     = fresh;
        plan.state     = state;
        plan.launch    = { (app / "run").string(), "argument" };
    }
    // The app that quits is a process that nobody has to collect.
    long quitting(const std::string &seconds)
    {
        ChildProcess sh;
        std::string  error;
        REQUIRE(sh.start({ "/bin/sh", "-c", "sleep " + seconds + " >/dev/null 2>&1 & echo $! > '" + (temp.path / "pid").string() + "'" }, error));
        REQUIRE(sh.wait(10.));
        return std::stol(read_file(temp.path / "pid"));
    }
    int run()
    {
        ChildProcess helper;
        std::string  error;
        REQUIRE(helper.start(to_arguments(ONSLICER_HELPER, plan), error, state.string()));
        const auto code = helper.wait(30.);
        REQUIRE(code);
        return *code;
    }
    std::string starts() { return read_file(log); }
    std::string installed() { return read_file(app / "run").find("echo new") != std::string::npos ? "new" : "old"; }
};

} // namespace

TEST_CASE("The helper tells its version", "[update][helper]")
{
    FILE *pipe = popen("\"" ONSLICER_HELPER "\" --version", "r");
    REQUIRE(pipe);
    char       text[200] = "";
    const bool read      = std::fgets(text, sizeof(text), pipe) != nullptr;
    CHECK(pclose(pipe) == 0);
    REQUIRE(read);
    CHECK(std::string(text).rfind("onslicer-updater ", 0) == 0);
    CHECK(std::string(text).find(" build ") != std::string::npos);
    // Anything else that is not a whole plan does nothing.
    ChildProcess helper;
    std::string  error;
    REQUIRE(helper.start({ ONSLICER_HELPER, "--help" }, error));
    CHECK(helper.wait(10.) == 2);
}

TEST_CASE("The new version comes up and stays", "[update][swap][helper]")
{
    Apps apps("");
    apps.make(apps.fresh, "new", "touch '" + (apps.state / STARTED_FILE).string() + "'\nsleep 2");
    apps.plan.pid = apps.quitting("1");
    CHECK(apps.run() == 0);
    CHECK_FALSE(process_is_running(apps.plan.pid));
    CHECK(apps.installed() == "new");
    CHECK(apps.starts() == "new argument\n");
    CHECK(read_file(apps.state / RESULT_FILE) == "updated\n");
}

TEST_CASE("A new version that does not come up is taken back", "[update][swap][helper]")
{
    Apps apps("exit 3");
    apps.plan.pid = apps.quitting("0.2");
    CHECK(apps.run() == 1);
    CHECK(apps.installed() == "old");
    sleep_seconds(0.5);
    CHECK(apps.starts() == "new argument\nold argument\n");
    CHECK(read_file(apps.state / RESULT_FILE).rfind("failed: ", 0) == 0);
}

TEST_CASE("A slow new version is left alone while it runs", "[update][swap][helper]")
{
    Apps apps("sleep 3");
    apps.plan.pid = apps.quitting("0.1");
    ChildProcess helper;
    std::string  error;
    REQUIRE(helper.start(to_arguments(ONSLICER_HELPER, apps.plan), error, apps.state.string()));
    sleep_seconds(1.5);
    CHECK(apps.installed() == "new"); // running, and has not said that it is up
    CHECK(apps.starts() == "new argument\n");
    CHECK_FALSE(fs::exists(apps.state / RESULT_FILE));
    CHECK(helper.wait(30.) == 1); // it ended without a word
    CHECK(apps.installed() == "old");
}

#ifdef __APPLE__
TEST_CASE("The copy of the helper has no download mark", "[update][swap]")
{
    TempFolder temp;
    write_file(temp.path / "a", "x");
    const std::string mark = "0083;00000000;Browser;";
    REQUIRE(setxattr((temp.path / "a").c_str(), "com.apple.quarantine", mark.data(), mark.size(), 0, 0) == 0);
    std::string error;
    REQUIRE(copy_helper(temp.path / "a", temp.path / "b", error));
    CHECK(read_file(temp.path / "b") == "x");
    CHECK((fs::status(temp.path / "b").permissions() & fs::perms::owner_exec) != fs::perms::none);
    CHECK_FALSE(copy_helper(temp.path / "missing", temp.path / "c", error));
    CHECK(getxattr((temp.path / "a").c_str(), "com.apple.quarantine", nullptr, 0, 0, 0) > 0);
    CHECK(getxattr((temp.path / "b").c_str(), "com.apple.quarantine", nullptr, 0, 0, 0) < 0);
}
#endif

TEST_CASE("A new version that cannot be started at all is taken back", "[update][swap][helper]")
{
    Apps apps("");
    fs::remove(apps.fresh / "run");
    apps.plan.pid = apps.quitting("0.2");
    CHECK(apps.run() == 1);
    CHECK(apps.installed() == "old");
    sleep_seconds(0.5);
    CHECK(apps.starts() == "old argument\n");
}

TEST_CASE("Nothing happens while the app is still open", "[update][swap][helper]")
{
    Apps apps("");
    apps.plan.pid          = apps.quitting("3");
    apps.plan.quit_timeout = 0.5;
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(apps.installed() == "old");
    CHECK(apps.starts().empty());
}

TEST_CASE("A new version that is gone leaves the old one", "[update][swap][helper]")
{
    Apps apps("");
    fs::remove_all(apps.fresh);
    apps.plan.pid          = apps.quitting("0.1");
    apps.plan.lock_timeout = 0.5;
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(apps.installed() == "old");
    sleep_seconds(0.5);
    CHECK(apps.starts() == "old argument\n");
}

TEST_CASE("The app tells the helper that it is up, and hears about a failure once", "[update][swap]")
{
    Apps apps("");
    CHECK(report_started(apps.app).empty());
    CHECK(fs::exists(apps.state / STARTED_FILE));
    write_file(apps.state / RESULT_FILE, "failed: a reason\n");
    CHECK(report_started(apps.app) == "a reason");
    CHECK(report_started(apps.app).empty());
    write_file(apps.state / RESULT_FILE, "updated\n");
    CHECK(report_started(apps.app).empty());
    CHECK(report_started(apps.temp.path / "elsewhere" / "App").empty());
}

TEST_CASE("Other processes of a program are found", "[update][swap]")
{
    ChildProcess sleeper;
    std::string  error;
    const std::string sleep = fs::canonical("/bin/sleep").string();
    REQUIRE(sleeper.start({ sleep, "5" }, error));
#ifdef __APPLE__
    const std::vector<long> found = other_processes_of(sleep);
    CHECK(std::find(found.begin(), found.end(), sleeper.pid()) != found.end());
#endif
    sleeper.kill();
    CHECK(sleeper.wait(5.));
    CHECK(other_processes_of(this_program()).empty());
    CHECK_FALSE(sleeper.start({ "/no/such/program" }, error));
}

#endif // _WIN32

#ifdef __APPLE__
TEST_CASE("A new version is only accepted when its start check ends with 0", "[update][swap]")
{
    const auto try_app = [](const std::string &body) {
        TempFolder     temp;
        const fs::path app = temp.path / "New.app", program = app / "Contents" / "MacOS" / "New";
        write_file(app / "Contents" / "Info.plist", "<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>New</string><key>CFBundleIdentifier</key><string>test.new</string></dict></plist>");
        write_file(program, body);
        fs::permissions(program, fs::perms::owner_all);
        ChildProcess sign;
        std::string  error;
        REQUIRE(sign.start({ "/usr/bin/codesign", "--force", "-s", "-", app.string() }, error));
        REQUIRE(sign.wait(30.) == 0);
        const bool ok = starts(app, error);
        CHECK(ok == error.empty());
        return ok;
    };
    CHECK(try_app("#!/bin/sh\nexit 0\n"));
    CHECK_FALSE(try_app("#!/bin/sh\nexit 3\n"));
    CHECK_FALSE(try_app("#!/no/such/interpreter\n")); // cannot be started at all
}
#endif
