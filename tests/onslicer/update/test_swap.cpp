// The exchange of the app folder, also with folders that are locked on purpose and with the real helper program.
#include <catch2/catch.hpp>

#include "stand_ins.hpp"
#include "test_utils.hpp"

#include "onslicer/update/FileList.hpp"

#include <chrono>
#include <csignal>
#include <memory>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace Slic3r::Onslicer;
namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
const char RUN[] = "run.exe", OTHER_NAME[] = "renamed.exe";
#else
const char RUN[] = "run", OTHER_NAME[] = "renamed";
#endif

// While it lives, nobody can rename the folder. Windows: a file in it is open, as with a virus scanner.
struct Lock
{
    fs::path folder;
#ifdef _WIN32
    HANDLE file;
    explicit Lock(const fs::path &locked) : folder(locked)
    {
        file = CreateFileW((folder / "what.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE(file != INVALID_HANDLE_VALUE);
    }
    ~Lock() { CloseHandle(file); }
#else
    explicit Lock(const fs::path &locked) : folder(locked) { REQUIRE(chflags(folder.c_str(), UF_IMMUTABLE) == 0); }
    ~Lock() { chflags(folder.c_str(), 0); }
#endif
    Lock(const Lock &) = delete;
};

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Renames for real. Before rename number `from_call` the folders get locked, for some seconds.
struct LockedRename
{
    int                                from_call;
    double                             seconds;
    std::vector<fs::path>              folders; // those that are there at that moment
    int                                calls{0}, refused{0};
    double                             until{0};
    std::vector<std::unique_ptr<Lock>> locks{};

    void operator()(const fs::path &from, const fs::path &to, std::error_code &ec)
    {
        if (++calls == from_call) {
            for (const fs::path &folder : folders)
                if (fs::exists(folder)) locks.push_back(std::make_unique<Lock>(folder));
            until = now() + seconds;
        }
        if (now() > until) locks.clear();
        fs::rename(from, to, ec);
        if (!locks.empty() && ec) ++refused;
    }
};

// An "app" is a folder with the program of test_app.cpp.
struct Apps
{
    TempFolder               temp;
    fs::path                 app = temp.path / "App", state = temp.path / ".onslicer-update", fresh = state / "new" / "App", aside = state / "new" / "App.old", log = temp.path / "starts", note = temp.path / "App - where is it.txt";
    SwapPlan                 plan;
    std::vector<std::string> told;
    long                     quits{ 0 };

    // The app that quits ends by itself. What was started from the folder: see TempFolder.
    ~Apps()
    {
        for (int i = 0; i < 100 && quits && process_is_running(quits); ++i) sleep_seconds(0.05);
    }

    void make(const fs::path &folder, const std::string &name, const std::string &steps, const char *program = RUN)
    {
        fs::remove_all(folder);
        fs::create_directories(file_list_in(folder).parent_path());
        fs::copy_file(path_from_utf8(ONSLICER_TEST_APP), folder / program);
        write_file(folder / "who", name);
        write_file(folder / "what.txt", "ran|" + path_to_utf8(marks_in(temp.path)) + "\nadd|" + path_to_utf8(log) + "|" + name + "\n" + steps);
        std::string error;
        REQUIRE(write_file_list(folder, error));
    }
    std::string up(int build) const { return "write|" + path_to_utf8(state / STARTED_FILE) + "|" + std::to_string(build) + "\n"; }

    // The installed app is build 1, the other one build 2.
    explicit Apps(const std::string &new_steps)
    {
        std::string error;
        fs::create_directories(marks_in(temp.path));
        REQUIRE(prepare_state_folder(state, error));
        make(app, "old", "");
        make(fresh, "new", new_steps);
        plan.build       = 2;
        plan.installed   = app;
        plan.fresh       = fresh;
        plan.state       = state;
        plan.launch      = { path_to_utf8(app / RUN), "argument" };
        plan.program     = plan.launch.front();
        plan.tell        = [this](const std::string &text) { told.push_back(text); return true; };
    }
    // The app that quits is a process that nobody has to collect.
    long quitting(const std::string &seconds)
    {
        ChildProcess parent;
        std::string  error;
        REQUIRE(parent.start({ ONSLICER_TEST_APP, "--orphan", seconds, path_to_utf8(temp.path / "pid") }, error));
        REQUIRE(parent.wait(10.) == 0);
        return quits = std::stol(read_file(temp.path / "pid"));
    }
    int run(const char *program = ONSLICER_HELPER)
    {
        Helper      helper;
        std::string error;
        REQUIRE(helper.start(to_arguments(program, plan), error, path_to_utf8(state)));
        const auto code = helper.wait(30.);
        REQUIRE(code);
        return *code;
    }
    // The old app is started last and nobody waits for it.
    std::string starts(const std::string &expected)
    {
        for (int i = 0; i < 50 && read_file(log).size() < expected.size(); ++i) sleep_seconds(0.1);
        return read_file(log);
    }
    std::string installed() { return read_file(app / "who"); }
    std::string result() { return read_file(state / RESULT_FILE); }
};

// The file has CRLF on Windows, the message has not.
bool has_line(const std::string &text, const std::string &line)
{
    return text.find("\n" + line + "\n") != std::string::npos || text.find("\n" + line + "\r\n") != std::string::npos;
}

const Rename PLAIN = [](const fs::path &from, const fs::path &to, std::error_code &ec) { fs::rename(from, to, ec); };

} // namespace

TEST_CASE("Two folders change places, or nothing changes", "[update][swap]")
{
    for (const Rename &rename : { Rename(), PLAIN }) {
        TempFolder  temp;
        std::string error;
        write_file(temp.path / "App" / "who", "old");
        write_file(temp.path / "state" / "new" / "Other name" / "who", "new");
        const fs::path fresh = temp.path / "state" / "new" / "Other name";
        REQUIRE(swap_folders(temp.path / "App", fresh, error, 1., rename));
        CHECK(read_file(temp.path / "App" / "who") == "new");
        CHECK(read_file(fresh / "who") == "old");
        CHECK(files_in(fresh.parent_path()) == 1);

        CHECK_FALSE(swap_folders(temp.path / "App", temp.path / "nothing", error, 1., rename));
        CHECK_FALSE(error.empty());
        CHECK(read_file(temp.path / "App" / "who") == "new");
    }
}

TEST_CASE("An exchange that stopped half done is finished", "[update][swap]")
{
    std::string error;
    SECTION("before the second rename: there is no app")
    {
        Apps apps("");
        fs::rename(apps.app, apps.aside);
        REQUIRE(swap_folders(apps.app, apps.fresh, error, 1., PLAIN));
        CHECK(apps.installed() == "new");
        CHECK(read_file(apps.fresh / "who") == "old");
    }
    SECTION("the same, and the new version is gone: the old one returns")
    {
        Apps apps("");
        fs::rename(apps.app, apps.aside);
        fs::remove_all(apps.fresh);
        CHECK_FALSE(swap_folders(apps.app, apps.fresh, error, 1., PLAIN));
        CHECK(apps.installed() == "old");
    }
    SECTION("before the third rename: the way back works")
    {
        Apps apps("");
        fs::rename(apps.app, apps.aside);
        fs::rename(apps.fresh, apps.app);
        REQUIRE(swap_folders(apps.app, apps.fresh, error, 1., PLAIN));
        CHECK(apps.installed() == "old");
        CHECK(read_file(apps.fresh / "who") == "new");
    }
}

TEST_CASE("While there is no app in its place, a text beside it says where the old one is", "[update][swap]")
{
    struct Killed {};
    TempFolder     temp;
    const fs::path place = temp.path / "The App", fresh = temp.path / ".onslicer-update" / "new" / "The App", note = temp.path / "The App - where is it.txt";
    fs::path       aside = fresh;
    aside += ".old";
    write_file(place / "what.txt", "old");
    write_file(fresh / "what.txt", "new");
    int          calls = 0;
    const Rename dies  = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
        if (++calls == 2) throw Killed();
        fs::rename(from, to, ec);
    };
    std::string error;
    CHECK_THROWS_AS(swap_folders(place, fresh, error, 0., dies), Killed);
    REQUIRE_FALSE(fs::exists(place));
    const std::string text = read_file(note);
    INFO(text);
    CHECK(text.find(path_to_utf8(aside)) != std::string::npos);
    CHECK(text.find("\"The App\"") != std::string::npos);

    SECTION("the user does what it says")
    {
        fs::rename(aside, place);
        CHECK(read_file(place / "what.txt") == "old");
    }
    SECTION("the exchange goes on, and the text goes")
    {
        CHECK(swap_folders(place, fresh, error, 0., PLAIN));
        CHECK(read_file(place / "what.txt") == "new");
        CHECK_FALSE(fs::exists(note));
    }
    SECTION("the old app comes back, and the text goes")
    {
        fs::remove_all(fresh);
        CHECK_FALSE(swap_folders(place, fresh, error, 0., PLAIN)); // nothing to exchange it with
        CHECK(read_file(place / "what.txt") == "old");
        CHECK_FALSE(fs::exists(note));
    }
}

TEST_CASE("Writing the text says whether it is on the disk", "[update][swap]")
{
    TempFolder     temp;
    const fs::path app = temp.path / path_from_utf8("My \xC3\xBC App"), before = temp.path / "before";
    CHECK(write_note(app, before, "Your version from before"));
    const std::string text = read_file(temp.path / path_from_utf8("My \xC3\xBC App - where is it.txt"));
    INFO(text);
    CHECK(has_line(text, path_to_utf8(before)));
    CHECK(text.find("Your version from before is this folder:") != std::string::npos);
    CHECK(text.back() == '\n');
    CHECK_FALSE(write_note(temp.path / "no such folder" / "App", before, "Your version from before"));
}

#ifndef _WIN32
TEST_CASE("A text that cannot be written leaves the one that is there", "[update][swap]")
{
    // While it lives, a file cannot get longer than a few bytes, as on a full disk.
    struct FullDisk
    {
        rlimit before{};
        void (*handler)(int);
        FullDisk() : handler(std::signal(SIGXFSZ, SIG_IGN))
        {
            getrlimit(RLIMIT_FSIZE, &before);
            rlimit small   = before;
            small.rlim_cur = 16;
            setrlimit(RLIMIT_FSIZE, &small);
        }
        ~FullDisk()
        {
            setrlimit(RLIMIT_FSIZE, &before);
            std::signal(SIGXFSZ, handler);
        }
    };
    TempFolder     temp;
    const fs::path app = temp.path / "App", note = temp.path / "App - where is it.txt";
    REQUIRE(write_note(app, temp.path / "before", "Your version from before"));
    const std::string text = read_file(note);
    bool              written;
    {
        FullDisk full;
        written = write_note(app, temp.path / "newer", "The newer version");
    }
    CHECK_FALSE(written);
    CHECK(read_file(note) == text);
    CHECK(files_in(temp.path) == 1);
    CHECK(write_note(app, temp.path / "newer", "The newer version"));
    CHECK(has_line(read_file(note), path_to_utf8(temp.path / "newer")));
    CHECK(files_in(temp.path) == 1);
}
#endif

TEST_CASE("A text that was left half written goes when the app is there", "[update][swap]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App";
    write_file(temp.path / "App - where is it.txt.new", "An upd");
    drop_note(app);
    CHECK(files_in(temp.path) == 1);
    fs::create_directories(app);
    drop_note(app);
    CHECK(files_in(temp.path) == 1);
    CHECK(fs::exists(app));
}

TEST_CASE("While the version from before is put back, the text names that one", "[update][swap]")
{
    struct Killed {};
    Apps        apps("");
    std::string error;
    REQUIRE(swap_folders(apps.app, apps.fresh, error, 0., PLAIN));
    REQUIRE(read_file(apps.fresh / "who") == "old");
    int          calls = 0;
    const Rename dies  = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
        if (++calls == 2) throw Killed();
        fs::rename(from, to, ec);
    };
    CHECK_THROWS_AS(swap_folders(apps.app, apps.fresh, error, 0., dies, Exchange::Back), Killed);
    REQUIRE_FALSE(fs::exists(apps.app));
    const std::string text = read_file(apps.note);
    INFO(text);
    CHECK(has_line(text, path_to_utf8(apps.fresh)));
    CHECK(text.find(path_to_utf8(apps.aside)) == std::string::npos);
    fs::rename(apps.fresh, apps.app); // as it says
    CHECK(apps.installed() == "old");
}

TEST_CASE("The old app is locked right after the exchange, and the new one does not work", "[update][swap][locked]")
{
    Apps         apps("exit|3\n");
    LockedRename rename{ 3, 4., { apps.aside } };
    apps.plan.rename = std::ref(rename);
    apps.plan.pid    = apps.quitting("0.1");
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(rename.refused > 0);
    CHECK(apps.installed() == "old");
    CHECK(apps.starts("new argument\nold argument\n") == "new argument\nold argument\n");
    CHECK(apps.told.empty());
}

TEST_CASE("Both versions are locked in the middle of the exchange", "[update][swap][locked]")
{
    Apps apps(""); // never up, so in the end the old version is there
    apps.plan.pid = apps.quitting("0.1");
    SECTION("until after the last try to exchange them")
    {
        LockedRename rename{ 2, 1.5, { apps.aside, apps.fresh } };
        apps.plan.rename       = std::ref(rename);
        apps.plan.lock_timeout = 1.;
        CHECK_FALSE(run_swap(apps.plan));
        CHECK(rename.refused > 0);
        CHECK(apps.installed() == "old");
        CHECK_FALSE(fs::exists(apps.note));
        CHECK(apps.starts("old argument\n").find("old argument\n") != std::string::npos);
        CHECK(apps.told.empty());
    }
    SECTION("for good: the user hears where the old version is")
    {
        LockedRename rename{ 2, 1000., { apps.aside, apps.fresh } };
        apps.plan.rename       = std::ref(rename);
        apps.plan.lock_timeout = 0.5;
        CHECK_FALSE(run_swap(apps.plan));
        CHECK_FALSE(fs::exists(apps.app));
        CHECK(read_file(apps.note).find(path_to_utf8(apps.aside)) != std::string::npos);
        REQUIRE(apps.told.size() == 1);
        CHECK(apps.told[0].find(path_to_utf8(apps.aside)) != std::string::npos);
        CHECK(apps.told[0].find(path_to_utf8(apps.app)) != std::string::npos);
        CHECK(read_file(apps.aside / "who") == "old");
        CHECK(read_file(apps.fresh / "who") == "new");
        CHECK(apps.starts("").empty());
    }
    SECTION("until the user has closed the message")
    {
        LockedRename rename{ 2, 1000., { apps.aside, apps.fresh } };
        apps.plan.rename       = std::ref(rename);
        apps.plan.lock_timeout = 0.5;
        apps.plan.tell         = [&](const std::string &) { rename.locks.clear(); return true; };
        CHECK_FALSE(run_swap(apps.plan));
        CHECK(apps.installed() == "old");
        CHECK_FALSE(fs::exists(apps.note));
        CHECK(apps.starts("old argument\n") == "old argument\n");
    }
}

TEST_CASE("Both versions are locked while the version from before is put back: message and text name that one", "[update][swap][locked]")
{
    Apps         apps("exit|3\n");
    LockedRename rename{ 5, 1000., { apps.aside, apps.fresh } }; // two renames after the three of the update
    SECTION("because the new one does not come up") {}
    SECTION("because the user wants to go back")
    {
        rename.from_call    = 2;
        apps.plan.way_back = true;
        write_file(apps.app / "who", "new");
        write_file(apps.fresh / "who", "old");
    }
    apps.plan.rename       = std::ref(rename);
    apps.plan.lock_timeout = 0.5;
    apps.plan.pid          = apps.quitting("0.1");
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(rename.refused > 0);
    CHECK_FALSE(fs::exists(apps.app));
    CHECK(read_file(apps.fresh / "who") == "old");
    REQUIRE(apps.told.size() == 1);
    for (const std::string &text : { apps.told[0], read_file(apps.note) }) {
        INFO(text);
        CHECK(has_line(text, path_to_utf8(apps.fresh)));
        CHECK(text.find(path_to_utf8(apps.aside)) == std::string::npos);
    }
    if (apps.plan.way_back) CHECK(apps.told[0].find("Changing to the other version did not work, and there is no app in its place now.") == 0);
}

TEST_CASE("The text beside the app cannot be written: the update goes on, and the log has one line about it", "[update][swap]")
{
    Apps apps("");
    apps.make(apps.fresh, "new", apps.up(2));
    write_file(apps.note / "a folder in its place", "");
    int          calls  = 0;
    const Rename rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) { // the first two tries do not work
        if (++calls <= 2) ec = std::make_error_code(std::errc::permission_denied);
        else fs::rename(from, to, ec);
    };
    apps.plan.rename = rename;
    apps.plan.pid    = apps.quitting("0.1");
    CHECK(run_swap(apps.plan));
    CHECK(apps.installed() == "new");
    const std::string log = read_file(apps.state / LOG_FILE), line = "the text beside the app could not be written";
    INFO(log);
    REQUIRE(log.find(line) != std::string::npos);
    CHECK(log.find(line, log.find(line) + 1) == std::string::npos);
}

TEST_CASE("The text beside the app is written at the second try: nothing about it in the log", "[update][swap]")
{
    Apps apps("");
    apps.make(apps.fresh, "new", apps.up(2));
    fs::create_directories(apps.note);
    int  calls       = 0;
    apps.plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
        if (++calls == 1) { // the app is locked, and then the place of the text gets free
            fs::remove(apps.note);
            ec = std::make_error_code(std::errc::permission_denied);
        } else {
            if (calls == 2) CHECK(fs::is_regular_file(apps.note));
            fs::rename(from, to, ec);
        }
    };
    apps.plan.pid = apps.quitting("0.1");
    CHECK(run_swap(apps.plan));
    CHECK(calls == 4);
    CHECK(apps.installed() == "new");
    const std::string log = read_file(apps.state / LOG_FILE);
    INFO(log);
    CHECK(log.find("the text beside the app") == std::string::npos);
}

TEST_CASE("After a step back that does not work, message and text name the newer version", "[update][swap][locked]")
{
    Apps         apps("exit|3\n");
    LockedRename rename{ 5, 1000., { apps.aside, apps.fresh } }; // in the exchange back to the newer one
    write_file(apps.app / "who", "new");
    write_file(apps.fresh / "who", "old");
    apps.plan.way_back     = true;
    apps.plan.rename       = std::ref(rename);
    apps.plan.lock_timeout = 0.5;
    apps.plan.pid          = apps.quitting("0.1");
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(rename.refused > 0);
    CHECK_FALSE(fs::exists(apps.app));
    CHECK(read_file(apps.fresh / "who") == "new");
    REQUIRE(apps.told.size() == 1);
    for (const std::string &text : { apps.told[0], read_file(apps.note) }) {
        INFO(text);
        CHECK(has_line(text, path_to_utf8(apps.fresh)));
        CHECK(text.find("The newer version is ") != std::string::npos);
        CHECK(text.find("our version from before") == std::string::npos);
    }
    CHECK(apps.told[0].find("The version from before does not start, and the newer one could not be put back.") == 0);
    CHECK(apps.result().find("the version from before ended with code 3") != std::string::npos);
    CHECK(apps.result().find("the newer version could not be put back") != std::string::npos);
}

TEST_CASE("The old version cannot be put back: the user hears where it is", "[update][swap][locked]")
{
    Apps         apps("exit|3\n");
    LockedRename rename{ 3, 1000., { apps.aside } };
    apps.plan.rename       = std::ref(rename);
    apps.plan.lock_timeout = 0.5;
    apps.plan.pid          = apps.quitting("0.1");
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(rename.refused > 0);
    CHECK(apps.installed() == "new");
    REQUIRE(apps.told.size() == 1);
    CHECK(apps.told[0].find(path_to_utf8(apps.aside)) != std::string::npos);
    CHECK(read_file(apps.aside / "who") == "old");

    // The new one is still in the place. The user opens it again, and now it comes up.
    const std::string failed = report_started(apps.app, 2);
    CHECK(failed.find("the old version could not be put back") != std::string::npos);
    CHECK(failure_message(2, failed) == "Changing to the other version did not work as planned. This is build 2.\n" + failed);
}

TEST_CASE("Arguments of the helper", "[update][swap]")
{
    TempFolder temp;
    SwapPlan   plan, back;
    plan.pid         = 1234;
    plan.build       = 7;
    plan.installed   = temp.path / path_from_utf8("My \"App\" \xC3\xBC.app");
    plan.fresh       = temp.path / "b";
    plan.state       = temp.path / "c";
    plan.program     = "/usr/bin/old";
    plan.launch      = { "/usr/bin/open", "a b" };
    for (const bool way_back : { true, false }) {
        plan.way_back = way_back;
        REQUIRE(from_arguments(to_arguments("helper", plan), back));
        CHECK(back.way_back == way_back);
    }
    CHECK(back.pid == plan.pid);
    CHECK(back.build == plan.build);
    CHECK(back.installed == plan.installed);
    CHECK(back.fresh == plan.fresh);
    CHECK(back.state == plan.state);
    CHECK(back.program == plan.program);
    CHECK(back.launch == plan.launch);
    const std::string a = path_to_utf8(plan.fresh);
    CHECK_FALSE(from_arguments({ "helper" }, back));
    CHECK_FALSE(from_arguments({ "helper", "12x", "1", "update", a, a, a, "/o", "/l" }, back));
    CHECK_FALSE(from_arguments({ "helper", "0", "1", "update", a, a, a, "/o", "/l" }, back));
    CHECK_FALSE(from_arguments({ "helper", "12", "0", "update", a, a, a, "/o", "/l" }, back));
    CHECK_FALSE(from_arguments({ "helper", "12", "1", "update", "a", a, a, "/o", "/l" }, back));
    CHECK_FALSE(from_arguments({ "helper", "12", "1", "update", a, a, a, "/o" }, back));
    CHECK_FALSE(from_arguments({ "helper", "12", "1", "other", a, a, a, "/o", "/l" }, back));
    CHECK(from_arguments({ "helper", "12", "1", "back", a, a, a, "/o", "/l" }, back));
}

TEST_CASE("The new version comes up and stays", "[update][swap][helper]")
{
    Apps apps("");
    apps.make(apps.fresh, "new", apps.up(2) + "sleep|2\n");
    apps.plan.pid = apps.quitting("1");
    CHECK(apps.run() == 0);
    CHECK_FALSE(process_is_running(apps.plan.pid));
    CHECK(apps.installed() == "new");
    CHECK(apps.starts("new argument\n") == "new argument\n");
    CHECK(apps.result() == "updated\n");
}

TEST_CASE("A new version that does not come up is taken back", "[update][swap][helper]")
{
    Apps apps("exit|3\n");
    apps.plan.pid = apps.quitting("0.2");
    CHECK(apps.run() == 1);
    CHECK(apps.installed() == "old");
    CHECK(apps.starts("new argument\nold argument\n") == "new argument\nold argument\n");
    CHECK(apps.result().rfind("failed: ", 0) == 0);
}

TEST_CASE("The old version was opened again and says that it is up: the new one still has to", "[update][swap][helper]")
{
    Apps apps("sleep|0.5\nexit|3\n");
    apps.plan.pid = apps.quitting("1");
    // What the old version does when somebody opens it now, and once more while the new one starts.
    Helper      helper;
    std::string error;
    REQUIRE(helper.start(to_arguments(ONSLICER_HELPER, apps.plan), error, path_to_utf8(apps.state)));
    sleep_seconds(0.4);
    report_started(apps.app, 1);
    CHECK(fs::exists(apps.state / STARTED_FILE));
    for (int i = 0; i < 100 && apps.installed() != "new"; ++i) sleep_seconds(0.05);
    report_started(apps.app, 1);
    CHECK(helper.wait(30.) == 1);
    CHECK(apps.installed() == "old");
    CHECK(apps.result().rfind("failed: ", 0) == 0);
}

TEST_CASE("Nothing is exchanged while another window is open", "[update][swap][helper]")
{
    Apps         apps("");
    ChildProcess window;
    std::string  error;
    apps.make(apps.fresh, "new", apps.up(2));
    REQUIRE(window.start({ path_to_utf8(apps.app / RUN), "--sleep", "20" }, error));
    apps.plan.pid          = apps.quitting("0.1");
    apps.plan.lock_timeout = 1.;
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(apps.installed() == "old");
    CHECK(apps.starts("").empty());
    CHECK(report_started(apps.app, 1) == "another window of the app was open");
    REQUIRE(wait_until_running(apps.temp.path));
    window.kill();
    CHECK(window.wait(5.));
}

TEST_CASE("A program that the app left running does not get exchanged, and the app opens again", "[update][swap][helper]")
{
    Apps         apps("");
    ChildProcess left;
    std::string  error;
    fs::copy_file(apps.app / RUN, apps.app / OTHER_NAME);
    REQUIRE(left.start({ path_to_utf8(apps.app / OTHER_NAME), "--sleep", "20" }, error));
    apps.plan.pid          = apps.quitting("0.1");
    apps.plan.lock_timeout = 1.;
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(apps.installed() == "old");
    CHECK(apps.starts("old argument\n") == "old argument\n");
    CHECK(report_started(apps.app, 1).find("still running") != std::string::npos);
    REQUIRE(wait_until_running(apps.temp.path));
    left.kill();
    CHECK(left.wait(5.));
}

TEST_CASE("Files that came into the app's folder after the click stop the exchange", "[update][swap][helper]")
{
    Apps apps("");
    apps.make(apps.fresh, "new", apps.up(2));
    write_file(apps.app / "deep" / "below" / "my own.dll", "x");
    apps.plan.pid = apps.quitting("0.1");
    CHECK(apps.run() == 1);
    CHECK(apps.installed() == "old");
    CHECK(read_file(apps.app / "deep" / "below" / "my own.dll") == "x");
    CHECK(apps.result().find("deep/below/my own.dll") != std::string::npos);
    CHECK(apps.starts("old argument\n") == "old argument\n");
}

TEST_CASE("The program has another name in the new version", "[update][swap][helper]")
{
    Apps       apps("");
    const bool works = GENERATE(true, false);
    apps.make(apps.fresh, "new", works ? apps.up(2) : "exit|3\n", OTHER_NAME);
    apps.plan.launch.front() = path_to_utf8(apps.app / OTHER_NAME);
    apps.plan.pid            = apps.quitting("0.1");
    CHECK(apps.run() == (works ? 0 : 1));
    CHECK(apps.installed() == (works ? "new" : "old"));
    const std::string expected = works ? "new argument\n" : "new argument\nold argument\n";
    CHECK(apps.starts(expected) == expected);
}

TEST_CASE("A slow new version is left alone while it runs", "[update][swap][helper]")
{
    Apps apps("sleep|3\n");
    apps.plan.pid = apps.quitting("0.1");
    Helper      helper;
    std::string error;
    REQUIRE(helper.start(to_arguments(ONSLICER_HELPER, apps.plan), error, path_to_utf8(apps.state)));
    CHECK(apps.starts("new argument\n") == "new argument\n");
    sleep_seconds(1.);
    CHECK(apps.installed() == "new"); // running, and has not said that it is up
    CHECK_FALSE(fs::exists(apps.state / RESULT_FILE));
    CHECK(helper.wait(30.) == 1); // it ended without a word
    CHECK(apps.installed() == "old");
}

TEST_CASE("A new version that cannot be started at all is taken back", "[update][swap][helper]")
{
    Apps apps("");
    fs::remove(apps.fresh / RUN);
    apps.plan.pid = apps.quitting("0.2");
    CHECK(apps.run() == 1);
    CHECK(apps.installed() == "old");
    CHECK(apps.starts("old argument\n") == "old argument\n");
}

TEST_CASE("Nothing happens while the app is still open", "[update][swap][helper]")
{
    Apps apps("");
    apps.plan.pid          = apps.quitting("3");
    apps.plan.quit_timeout = 0.5;
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(apps.installed() == "old");
    CHECK(apps.starts("").empty());
}

TEST_CASE("A new version that is gone leaves the old one", "[update][swap][helper]")
{
    Apps apps("");
    fs::remove_all(apps.fresh);
    apps.plan.pid          = apps.quitting("0.1");
    apps.plan.lock_timeout = 0.5;
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(apps.installed() == "old");
    CHECK(apps.starts("old argument\n") == "old argument\n");
}

namespace {

struct Unexpected {}; // no std::exception

// Something unexpected happens at step number `at`, and with `on` at every step after it, also while the helper cleans up.
struct Trouble
{
    int  at;
    bool on;
    int  steps{ 0 }, renames_after{ 0 };
    bool app_was_there{ true }, stuck{ false };
    double until{ now() + 60. };

    bool happened() const { return steps >= at; }
    void step(const Apps &apps)
    {
        ++steps;
        // run_swap() waits for the new version as long as it runs. One that never got going would hold the test forever.
        if (now() > until && !stuck) {
            stuck = true;
            end_programs_in(apps.temp.path);
        }
        if (steps < at || (steps > at && !on)) return;
        // What comes next can move the folder of a program that was just started.
        if (!wait_until_running(apps.temp.path)) stuck = true;
        if (steps == at) app_was_there = fs::exists(apps.app);
        if (at % 2 == 0) throw std::runtime_error("trouble");
        throw Unexpected();
    }
};

// Every file of its list, and no other one.
std::string complete_app(const fs::path &folder)
{
    std::vector<std::string> extra, missing;
    std::string              error;
    if (!compare_with_list(folder, extra, missing, error) || !extra.empty() || !missing.empty()) return {};
    return read_file(folder / "who");
}

// What has to be true after it, whatever the step was.
void check_after_trouble(Apps &apps, const Trouble &trouble)
{
    const std::string note = read_file(apps.note), result = apps.result();
    INFO("step " << trouble.at << (trouble.on ? " and all after it" : "") << "\nresult: " << result << "\nnote: " << note << "\nlog:\n" << read_file(apps.state / LOG_FILE));
    // Nothing got lost: there are still two complete apps.
    std::vector<std::string> found;
    for (const fs::path &folder : { apps.app, apps.fresh, apps.aside })
        if (fs::exists(folder)) found.push_back(complete_app(folder));
    std::sort(found.begin(), found.end());
    CHECK(found == std::vector<std::string>{ "new", "old" });
    CHECK(result.rfind("failed: ", 0) == 0);
    if (fs::exists(apps.app)) {
        CHECK_FALSE(fs::exists(apps.note));
        // A new version that does not start cannot tell anything itself. The message says where the other one is.
        if (complete_app(apps.app) == "new" && read_file(apps.state / LOG_FILE).find("before it was up") != std::string::npos) {
            REQUIRE(apps.told.size() == 1);
            const fs::path other = fs::exists(apps.fresh) ? apps.fresh : apps.aside;
            CHECK(complete_app(other) == "old");
            CHECK(apps.told[0].find(path_to_utf8(other) + "\n") != std::string::npos);
        }
        if (complete_app(apps.app) == "old") CHECK(apps.told.empty());
    } else {
        // The user does what the text says.
        const fs::path named = fs::exists(apps.aside) && note.find(path_to_utf8(apps.aside) + "\n") != std::string::npos ? apps.aside : apps.fresh;
        CHECK(note.find(path_to_utf8(named) + "\n") != std::string::npos);
        CHECK(note.find(complete_app(named) == (apps.plan.way_back ? "new" : "old") ? "Your version from before" : "The newer version") != std::string::npos);
        CHECK(note.find("rename it to \"App\"") != std::string::npos);
        REQUIRE(fs::exists(named));
        fs::rename(named, apps.app);
        CHECK_FALSE(complete_app(apps.app).empty());
        CHECK(apps.told.size() == 1);
    }
}

} // namespace

TEST_CASE("Something unexpected at any step of the exchange leaves an app in its place, or the text beside it", "[update][swap][trouble]")
{
    const bool plain    = GENERATE(false, true); // three renames also on macOS
    const bool on       = GENERATE(false, true);
    const bool way_back = GENERATE(false, true);
    const bool comes_up = GENERATE(true, false);
    const bool locked   = GENERATE(false, true); // after the first of the three renames nothing can be moved
    if (locked && !plain) return;
    CAPTURE(plain, on, way_back, comes_up, locked);
    // Of a process that has ended.
    long ended = 0;
    int  at    = 1;
    for (;; ++at) {
        Apps apps("");
        // With `way_back` "new" is the version from before, and "old" the newer one.
        if (comes_up) apps.make(apps.fresh, "new", apps.up(2));
        if (!ended) {
            ended = apps.quitting("0");
            for (int i = 0; i < 200 && process_is_running(ended); ++i) sleep_seconds(0.05);
            REQUIRE_FALSE(process_is_running(ended));
        }
        Trouble trouble{ at, on };
        apps.plan.pid          = ended;
        apps.plan.way_back     = way_back;
        apps.plan.lock_timeout = 0.;
        apps.plan.step         = [&] { trouble.step(apps); };
        if (plain)
            apps.plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
                if (trouble.happened()) ++trouble.renames_after;
                trouble.step(apps);
                if (locked && !fs::exists(apps.app)) ec = std::make_error_code(std::errc::permission_denied);
                else fs::rename(from, to, ec);
                trouble.step(apps);
            };
        bool done = false;
        try {
            done = run_swap(apps.plan);
        } catch (...) {
            FAIL("it left the exchange at step " << at << ", app " << (fs::exists(apps.app) ? "there" : "not there") << ", result \"" << apps.result() << "\"");
        }
        CHECK_FALSE(trouble.stuck);
        if (!trouble.happened()) {
            CHECK(done == (comes_up && !locked));
            break;
        }
        // Not in the last rename, which only gives the other version its usual name: the exchange is done by then and goes on.
        if (read_file(apps.state / LOG_FILE).find("unexpected error") == std::string::npos) {
            CHECK(plain);
            CHECK(apps.installed() == (comes_up ? "new" : "old"));
            CHECK(done == comes_up);
            continue;
        }
        if (apps.result() == "updated\n") { // it was up by then
            CHECK(comes_up);
            CHECK(done);
            CHECK(apps.installed() == "new");
            CHECK_FALSE(fs::exists(apps.note));
            CHECK(apps.told.empty());
            continue;
        }
        CHECK_FALSE(done);
        CHECK((fs::exists(apps.app) || on || locked)); // else it can be put back
        check_after_trouble(apps, trouble);
        // Not another exchange: at most the one move that puts an app back.
        if (plain && !on && !locked) CHECK(trouble.renames_after <= (trouble.app_was_there ? 0 : 1));
    }
    CHECK(at >= 8); // all steps were tried
}

TEST_CASE("Something unexpected after the new version came up is no failed update", "[update][swap][trouble]")
{
    Apps apps("");
    apps.plan.pid  = apps.quitting("0.1");
    int after      = 0; // steps after the exchange. The first one is right before the look whether the new version is up.
    apps.plan.step = [&] {
        if (read_file(apps.state / LOG_FILE).find("swapped") == std::string::npos) return;
        if (++after == 1) write_file(apps.state / STARTED_FILE, "2\n");
        if (after == 2) throw std::runtime_error("trouble");
    };
    CHECK(run_swap(apps.plan));
    CHECK(after >= 2);
    CHECK(apps.installed() == "new");
    CHECK(apps.result() == "updated\n");
    CHECK(read_file(apps.state / LOG_FILE).find("an unexpected error: trouble") != std::string::npos);
    CHECK(apps.told.empty());
    CHECK_FALSE(fs::exists(apps.note));
}

TEST_CASE("The new version does not come up, and the old one is still in the folder where it was put aside", "[update][swap][trouble]")
{
    Apps apps("exit|3\n");
    int  calls = 0, throws_in = 0;
    bool thrown = false;
    apps.plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
        // The third one gives the old version its usual name. Then come the three of the way back.
        if (++calls == 3) ec = std::make_error_code(std::errc::permission_denied);
        else fs::rename(from, to, ec);
        if (calls == throws_in) throw std::runtime_error("trouble");
    };
    apps.plan.lock_timeout = 0.;
    apps.plan.pid          = apps.quitting("0.1");
    SECTION("something unexpected happens before the way back: the user hears where the old one is")
    {
        apps.plan.step = [&] {
            if (thrown || read_file(apps.state / LOG_FILE).find("before it was up") == std::string::npos) return;
            thrown = true;
            throw std::runtime_error("trouble");
        };
        CHECK_FALSE(run_swap(apps.plan));
        CHECK(thrown);
        CHECK(calls == 3);
        CHECK(apps.installed() == "new");
        CHECK(read_file(apps.aside / "who") == "old");
        CHECK_FALSE(fs::exists(apps.fresh));
        REQUIRE(apps.told.size() == 1);
        CHECK(has_line(apps.told[0], path_to_utf8(apps.aside)));
        CHECK(apps.told[0].find("The new version does not start, and the old one could not be put back.") == 0);
    }
    SECTION("something unexpected happens when it is back: there is nothing to tell")
    {
        throws_in = 6;
        CHECK_FALSE(run_swap(apps.plan));
        CHECK(calls == 6);
        CHECK(apps.installed() == "old");
        CHECK(read_file(apps.aside / "who") == "new");
        CHECK_FALSE(fs::exists(apps.fresh));
        CHECK(apps.told.empty());
    }
}

TEST_CASE("A message that was not shown is not taken for one that was", "[update][swap][trouble]")
{
    const bool there  = GENERATE(true, false); // is there an app in its place?
    const bool throws = GENERATE(true, false); // else it says that it was not shown, and something unexpected happens after it
    CAPTURE(there, throws);
    Apps apps("exit|3\n");
    int  calls = 0, tries = 0;
    apps.plan.rename = [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
        // Nothing can be moved, from the way back on or from the middle of the first exchange on.
        if (++calls > (there ? 3 : 1)) ec = std::make_error_code(std::errc::permission_denied);
        else fs::rename(from, to, ec);
    };
    apps.plan.lock_timeout = 0.;
    apps.plan.pid          = apps.quitting("0.1");
    bool trouble = false;
    apps.plan.step = [&] {
        if (!trouble) return;
        trouble = false;
        throw std::runtime_error("trouble");
    };
    apps.plan.tell = [&](const std::string &text) {
        if (++tries == 1) {
            if (throws) throw std::bad_alloc();
            trouble = true;
            return false;
        }
        apps.told.push_back(text);
        return true;
    };
    CHECK_FALSE(run_swap(apps.plan));
    CHECK(fs::exists(apps.app) == there);
    CHECK(tries == 2);
    REQUIRE(apps.told.size() == 1);
    CHECK(has_line(apps.told[0], path_to_utf8(there ? apps.fresh : apps.aside)));
    CHECK(read_file((there ? apps.fresh : apps.aside) / "who") == "old");
}

// helper.cpp as it is, with trouble in run_swap(): see test_helper.cpp.
TEST_CASE("The helper ends with its code when something unexpected happens", "[update][swap][helper][trouble]")
{
    const std::string where = GENERATE(as<std::string>{}, "1", "2", "9", "outside");
    CAPTURE(where);
    Apps apps("exit|3\n");
    apps.plan.pid = apps.quitting("0");
    write_file(apps.state / "trouble", where);
    CHECK(apps.run(ONSLICER_TEST_HELPER) == 1);
    CHECK_FALSE(complete_app(apps.app).empty());
    if (where != "outside") CHECK(apps.result().rfind("failed: ", 0) == 0);
}

TEST_CASE("Other processes of a program are found", "[update][swap]")
{
    Apps         apps("");
    ChildProcess sleeper;
    std::string  error;
    const std::string program = path_to_utf8(apps.app / RUN);
    REQUIRE(sleeper.start({ program, "--sleep", "10" }, error));
    CHECK(other_processes_of(program) == std::vector<long>{ sleeper.pid() });
    CHECK(processes_in(path_to_utf8(apps.app)) == std::vector<long>{ sleeper.pid() });
    CHECK(processes_in(path_to_utf8(apps.temp.path / "Ap")).empty());
    REQUIRE(wait_until_running(apps.temp.path));
    sleeper.kill();
    CHECK(sleeper.wait(5.));
    CHECK(other_processes_of(program).empty());
    CHECK(processes_in(path_to_utf8(apps.app)).empty());
    CHECK_FALSE(sleeper.start({ path_to_utf8(apps.app / "missing") }, error));
    for (const std::string &argument : this_arguments()) CHECK(argument != this_program());
}
