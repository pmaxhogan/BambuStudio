// What happens before and after the exchange: the folder for updates, the package, the list of files, and how long the old
// version is kept.
#include <catch2/catch.hpp>

#include "test_utils.hpp"

#include "onslicer/update/FileList.hpp"

#include <boost/asio.hpp>

#include <cctype>
#include <cstdio>

#ifdef _WIN32
#include <windows.h>
#endif
#ifdef __APPLE__
#include <sys/xattr.h>
#endif

using namespace Slic3r::Onslicer;
namespace fs = std::filesystem;

namespace {

std::string error;

#ifdef _WIN32
const char HELPER[] = "onslicer-updater.exe", PROGRAMS[] = "", PROGRAM[] = "bambu-studio.exe", RENAMED[] = "onslicer.exe";
#elif defined(__APPLE__)
const char HELPER[] = "onslicer-updater", PROGRAMS[] = "Contents/MacOS", PROGRAM[] = "BambuStudio", RENAMED[] = "Onslicer";
#else
const char HELPER[] = "onslicer-updater", PROGRAMS[] = "", PROGRAM[] = "bambu-studio", RENAMED[] = "onslicer";
#endif

// Enough of an app for the code that looks into it.
void make_app(const fs::path &app, const char *program = PROGRAM)
{
    fs::create_directories(app / PROGRAMS);
    fs::create_directories(file_list_in(app).parent_path());
    fs::copy_file(path_from_utf8(ONSLICER_HELPER), app / PROGRAMS / HELPER);
    write_file(app / PROGRAMS / program, "program");
    write_file(app / "resources" / "a.json", "{}");
    REQUIRE(write_file_list(app, error));
}

bool link_folder(const fs::path &target, const fs::path &link)
{
    std::error_code ec;
    fs::create_directory_symlink(target, link, ec);
#ifdef _WIN32
    // Links need a right that not every account has. A junction does not.
    if (ec) {
        ChildProcess cmd;
        wchar_t      system[MAX_PATH] = L"";
        GetSystemDirectoryW(system, MAX_PATH);
        return cmd.start({ path_to_utf8(fs::path(system) / "cmd.exe"), "/c", "mklink", "/J", path_to_utf8(link), path_to_utf8(target) }, error, {}, true) && cmd.wait(20.) == 0;
    }
#endif
    return !ec;
}

} // namespace

TEST_CASE("The folder for updates is only touched when it is ours", "[update][install]")
{
    TempFolder     temp;
    const fs::path state = state_folder(temp.path / "App");
    CHECK(state.parent_path() == temp.path);
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "x", "1");
    REQUIRE(prepare_state_folder(state, error));
    CHECK_FALSE(fs::exists(state / "new"));
    CHECK(files_in(state) == 1);
    remove_state_folder(state);
    CHECK_FALSE(fs::exists(state));

    write_file(state / "someone's", "data");
    CHECK_FALSE(prepare_state_folder(state, error));
    remove_state_folder(state);
    CHECK(read_file(state / "someone's") == "data");
}

TEST_CASE("A folder for updates that somebody holds is emptied, used again, and removed later", "[update][install][leftover]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    make_app(app);
    // Empty: what an interrupted removal leaves.
    fs::create_directories(state);
    REQUIRE(prepare_state_folder(state, error));
    write_file(state / "new" / "App" / "old.txt", "old version");
    write_file(state / "previous.txt", "1 0 2 2");
#ifdef _WIN32
    // Somebody has it as working folder. It holds the folder before its own first line, which writes the file.
    struct Holder : ChildProcess
    {
        ~Holder() { kill(); wait(5.); } // also after a check that failed: else the folder could not be removed
    } holder;
    const fs::path runs = temp.path / "runs";
    REQUIRE(holder.start({ ONSLICER_TEST_APP, "--runs", path_to_utf8(runs) }, error, path_to_utf8(state)));
    REQUIRE(comes_true([&] { return fs::exists(runs); }));
#else
    fs::permissions(temp.path, fs::perms::owner_read | fs::perms::owner_exec);
#endif
    // What may stay, and nothing else: on Windows the mark, one text file. The updater removes everything but the mark
    // first, so that the rest is still known as its own. Then it asks for the folder with the mark. Windows says that the
    // folder is in use (error 32), before the mark is touched. Elsewhere the mark goes and the empty folder stays.
    auto check_leftover = [&] {
        REQUIRE(fs::exists(state)); // it really is held
#ifdef _WIN32
        CHECK(files_in(state) == 1);
        CHECK(read_file(state / "onslicer-update.txt") == "Made by the app's updater. Removed after the update.\n");
#else
        CHECK(files_in(state) == 0);
#endif
    };
    remove_state_folder(state);
    check_leftover();
    // The next starts of the app do not take it for an update: no question, no message, and it does not grow.
    for (int start = 0; start < 3; ++start) {
        CHECK(session_started(app, 2) == 0);
        CHECK_FALSE(plan_to_go_back(app, 2));
        CHECK(report_started(app, 2) == "");
        CHECK(files_in(state) <= 2); // the mark, and the build number that every start writes to `started`
        CHECK(session_lasted(app, 2)); // so the app removes it, again in vain
        remove_state_folder(state);
        check_leftover();
    }
    // The next update uses it.
    const bool prepared = prepare_state_folder(state, error);
    INFO(error);
    CHECK(prepared);
    CHECK(files_in(state) == 1);
#ifdef _WIN32
    holder.kill();
    CHECK(holder.wait(5.));
#else
    fs::permissions(temp.path, fs::perms::owner_all);
#endif
    remove_state_folder(state);
    CHECK_FALSE(fs::exists(state));
    CHECK(why_not_replaceable(app) == "");
}

TEST_CASE("What a locked file leaves in the folder for updates is removed by the next session", "[update][install][leftover]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), locked = state / "new" / "App" / "old.txt";
    make_app(app);
    REQUIRE(prepare_state_folder(state, error));
    write_file(locked, "old version");
    write_file(state / "previous.txt", "1 0 2 2");
#ifdef _WIN32
    HANDLE file = CreateFileW(locked.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(file != INVALID_HANDLE_VALUE);
#else
    fs::permissions(locked.parent_path(), fs::perms::owner_read | fs::perms::owner_exec);
#endif
    remove_state_folder(state);
    CHECK(fs::exists(locked));
    CHECK(fs::exists(state / "onslicer-update.txt")); // so it is still known as ours
    CHECK_FALSE(prepare_state_folder(state, error));  // no update into a folder that is half full
#ifdef _WIN32
    CloseHandle(file);
#else
    fs::permissions(locked.parent_path(), fs::perms::owner_all);
#endif
    CHECK(session_lasted(app, 2)); // the app removes the folder then
    remove_state_folder(state);
    CHECK_FALSE(fs::exists(state));
    CHECK(why_not_replaceable(app) == "");
}

TEST_CASE("A link in the place of the folder for updates is not followed", "[update][install]")
{
    TempFolder     temp;
    const fs::path target = temp.path / "target", state = state_folder(temp.path / "App");
    REQUIRE(prepare_state_folder(target, error)); // has the mark of the updater
    write_file(target / "data", "data");
    REQUIRE(link_folder(target, state));
    remove_state_folder(state);
    CHECK(read_file(target / "data") == "data");
    CHECK_FALSE(prepare_state_folder(state, error));
    CHECK(read_file(target / "data") == "data");
}

TEST_CASE("A build that is not installed is not replaced", "[update][install]")
{
    CHECK(install_problem(installed_app(this_program())) == InstallProblem::NotPackaged);
    CHECK(install_problem({}) == InstallProblem::NotPackaged);
}

TEST_CASE("What is not on the list of files belongs to the user", "[update][install][files]")
{
    TempFolder               temp;
    const fs::path           app = temp.path / path_from_utf8("App \xC3\xBC");
    std::vector<std::string> extra, missing;
    make_app(app);
    CHECK(read_file(file_list_in(app)).find("resources/a.json\n") != std::string::npos);
    CHECK(read_file(file_list_in(app)).find("onslicer-files.txt") == std::string::npos);
    REQUIRE(compare_with_list(app, extra, missing, error));
    CHECK(extra.empty());
    CHECK(missing.empty());
    CHECK(why_not_replaceable(app).empty());

    // From the system or the signing, and empty folders.
    for (const char *name : { ".DS_Store", "resources/desktop.ini", "_CodeSignature/CodeResources", "resources/x/_CodeSignature/y" }) write_file(app / name, "x");
    fs::create_directories(app / "empty" / "folders");
    CHECK(why_not_replaceable(app).empty());

    for (const char *name : { "SomeInstaller.exe", "driver.DLL", "resources/profiles/MyOwnPreset.json" }) {
        write_file(app / name, "mine");
        CHECK(why_not_replaceable(app).find(name) != std::string::npos);
        fs::remove(app / name);
        CHECK(why_not_replaceable(app).empty());
    }
    // A link counts itself, not what it leads to.
    write_file(temp.path / "elsewhere" / "data", "data");
    REQUIRE(link_folder(temp.path / "elsewhere", app / "link"));
    REQUIRE(compare_with_list(app, extra, missing, error));
    CHECK(extra == std::vector<std::string>{ "link" });
    fs::remove(app / "link");

    // Portable mode has its own words.
    write_file(app / "configuration" / "BambuStudio.conf", "x");
    CHECK(why_not_replaceable(app).find("portable mode") != std::string::npos);
    fs::remove_all(app / "configuration");

    // An update brings a missing file back. The packaging must notice it.
    fs::remove(app / "resources" / "a.json");
    CHECK(why_not_replaceable(app).empty());
    extra.clear();
    REQUIRE(compare_with_list(app, extra, missing, error));
    CHECK(missing == std::vector<std::string>{ "resources/a.json" });

    fs::remove(file_list_in(app));
    CHECK_FALSE(why_not_replaceable(app).empty());
}

TEST_CASE("The commands of the helper", "[update][install][helper]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App";
    make_app(app);
    const auto call = [](const std::vector<std::string> &arguments) {
        std::vector<std::string> argv{ ONSLICER_HELPER };
        argv.insert(argv.end(), arguments.begin(), arguments.end());
        ChildProcess helper;
        REQUIRE(helper.start(argv, error));
        return helper.wait(20.).value_or(-1);
    };
    fs::remove(file_list_in(app));
    CHECK(call({ "--check-file-list", path_to_utf8(app) }) == 1);
    CHECK(call({ "--write-file-list", path_to_utf8(app) }) == 0);
    CHECK(call({ "--check-file-list", path_to_utf8(app) }) == 0);
    write_file(app / "resources" / "more", "x");
    CHECK(call({ "--check-file-list", path_to_utf8(app) }) == 1);
    fs::remove(app / "resources" / "more");
    fs::remove(app / "resources" / "a.json");
    CHECK(call({ "--check-file-list", path_to_utf8(app) }) == 1);
    CHECK(call({ "--version" }) == 0);
    // Anything that is not a command or a whole plan does nothing.
    CHECK(call({ "--help" }) == 2);
    CHECK(call({}) == 2);

    // Exactly the build that it was made with.
    int own = -1;
    for (int build = 0; build < 3; ++build)
        if (call({ "--is-build", std::to_string(build) }) == 0) own = build;
#if ONSLICER_TEST_HELPER_BUILD < 3
    CHECK(own == ONSLICER_TEST_HELPER_BUILD);
#endif
    CHECK(has_build(app, ONSLICER_TEST_HELPER_BUILD, error));
    CHECK_FALSE(has_build(app, ONSLICER_TEST_HELPER_BUILD + 1, error));
    CHECK(error.find(std::to_string(ONSLICER_TEST_HELPER_BUILD + 1)) != std::string::npos);
}

TEST_CASE("The version and the build stand in the helper's file, and its commands say the same", "[update][install][helper]")
{
    // onslicer/ci/check-package.py reads the file, because the release is made on a system that cannot start it.
    const std::string bytes = read_file(path_from_utf8(ONSLICER_HELPER)), text = std::string(ONSLICER_TEST_HELPER_VERSION) + " build ";
    std::vector<std::string> numbers;
    for (size_t at = bytes.find(text); at != std::string::npos; at = bytes.find(text, at + 1)) {
        CHECK_FALSE((at > 0 && isdigit((unsigned char) bytes[at - 1])));
        const size_t from = at + text.size(), to = bytes.find_first_not_of("0123456789", from);
        numbers.push_back(bytes.substr(from, to - from));
    }
    REQUIRE(numbers.size() == 1);
    CHECK(numbers[0] == std::to_string(ONSLICER_TEST_HELPER_BUILD));

    std::string output;
#ifdef _WIN32
    FILE *pipe = _popen((std::string("\"\"") + ONSLICER_HELPER + "\" --version\"").c_str(), "rb");
#else
    FILE *pipe = popen((std::string("'") + ONSLICER_HELPER + "' --version").c_str(), "r");
#endif
    REQUIRE(pipe != nullptr);
    for (int c; (c = fgetc(pipe)) != EOF;) output += char(c);
#ifdef _WIN32
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    CHECK(output == "onslicer-updater " + text + numbers[0] + "\n");

    const auto is_build = [](const std::string &number) {
        ChildProcess helper;
        REQUIRE(helper.start({ ONSLICER_HELPER, "--is-build", number }, error));
        return helper.wait(20.).value_or(-1);
    };
    CHECK(is_build(numbers[0]) == 0);
    for (const std::string &other : { numbers[0] + "0", "1" + numbers[0], "0" + numbers[0], std::string(), std::string("x") }) CHECK(is_build(other) == 1);
}

TEST_CASE("The new version is started under its own name, the old one under its old name", "[update][install]")
{
    TempFolder temp;
    SwapPlan   plan;
    plan.installed = temp.path / "App";
    plan.fresh     = temp.path / "new" / "App";
    make_app(plan.installed);
    make_app(plan.fresh, RENAMED);
    write_file(plan.fresh / PROGRAMS / "onslicer-cli.exe", "not the app");
    set_launch(plan, { "--datadir", "x" });
#ifdef __APPLE__
    CHECK(plan.launch == std::vector<std::string>{ "/usr/bin/open", "-n", "-W", path_to_utf8(plan.installed), "--args", "--datadir", "x" });
#else
    CHECK(plan.launch == std::vector<std::string>{ path_to_utf8(plan.installed / RENAMED), "--datadir", "x" });
#endif
    CHECK(plan.program == path_to_utf8(plan.installed / PROGRAMS / PROGRAM));
}

TEST_CASE("The app tells the helper which build is up, and hears about a failure once", "[update][install]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app);
    REQUIRE(prepare_state_folder(state, error));
    CHECK(report_started(app, 7).empty());
    CHECK(read_file(state / STARTED_FILE) == "7\n");
    SwapPlan plan;
    plan.state = state;
    give_up(plan, "a reason");
    CHECK(report_started(app, 7) == "a reason");
    CHECK(report_started(app, 7).empty());
    write_file(state / RESULT_FILE, "updated\n");
    CHECK(report_started(app, 7).empty());
    CHECK(report_started(temp.path / "elsewhere" / "App", 7).empty());
}

TEST_CASE("A text that says where the app is goes when the app is there", "[update][install]")
{
    struct Killed {};
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), fresh = state / "new" / "App", note = temp.path / "App - where is it.txt", others = temp.path / "App2 - where is it.txt";
    REQUIRE(prepare_state_folder(state, error));
    make_app(app);
    make_app(fresh);
    write_file(others, "of another copy");
    int       last  = 0;
    const int after = GENERATE(1, 3); // no rename yet, or only the last one is missing
    const auto exchange = [&] { return swap_folders(app, fresh, error, 0., [&](const fs::path &from, const fs::path &to, std::error_code &ec) {
        if (++last == after) throw Killed();
        rename_when_free(from, to, ec);
    }); };
    if (after == 1) CHECK_THROWS_AS(exchange(), Killed);
    else {
        CHECK(exchange()); // both are in their places by then, only a name is missing
        CHECK(fs::exists(fresh.parent_path() / "App.old"));
        CHECK_FALSE(fs::exists(fresh));
    }
    REQUIRE(fs::exists(app));
    write_file(note, "An update of App was interrupted"); // a real stop leaves it; here the end of swap_folders() removed it
    SECTION("the folder for updates is there") {}
    SECTION("the user removed it") { fs::remove_all(state); }
    report_started(app, 7);
    CHECK_FALSE(fs::exists(note));
    CHECK(fs::exists(others));
}

TEST_CASE("The old version stays until the new one has lasted twice", "[update][install][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", state = state_folder(app), kept = state / "new" / "App";
    // No update before: nothing to keep, nothing to offer.
    CHECK(session_started(app, 2) == 0);
    CHECK(session_lasted(app, 2));

    make_app(app);
    REQUIRE(prepare_state_folder(state, error));
    make_app(kept);
    remember_previous(app, 1);

    SECTION("it lasts")
    {
        CHECK(session_started(app, 2) == 0);
        CHECK_FALSE(session_lasted(app, 2));
        CHECK(session_started(app, 2) == 0);
        CHECK(session_lasted(app, 2));
    }
    SECTION("two starts in a row that ended early")
    {
        CHECK(session_started(app, 2) == 0);
        CHECK(session_started(app, 2) == 0);
        CHECK(session_started(app, 2) == 1);
        const std::optional<SwapPlan> back = prepare_way_back(app, 2, error);
        REQUIRE(back);
        CHECK(back->build == 1);
        CHECK(back->way_back);
        CHECK(back->installed == app);
        CHECK(back->fresh == kept);
        CHECK(fs::exists(state / HELPER));
        // After the way back the other folder holds the version that did not work.
        CHECK(session_started(app, 1) == 0);
        CHECK_FALSE(plan_to_go_back(app, 1));
        CHECK(session_lasted(app, 1));
    }
    SECTION("quitting in good order is not a sign of trouble, and one good session starts the count again")
    {
        for (int i = 0; i < 5; ++i) {
            CHECK(session_started(app, 2) == 0);
            session_ended(app, 2);
        }
        CHECK(session_started(app, 2) == 0);
        CHECK(session_started(app, 2) == 0);
        CHECK_FALSE(session_lasted(app, 2));
        CHECK(session_started(app, 2) == 0);
        CHECK(session_started(app, 2) == 0);
    }
    SECTION("nothing to go back to")
    {
        fs::remove_all(kept);
        for (int i = 0; i < 4; ++i) CHECK(session_started(app, 2) == 0);
        CHECK_FALSE(prepare_way_back(app, 2, error));
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("Two copies of the app in one folder leave each other's versions alone", "[update][install][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", other = temp.path / "App2", state = state_folder(app), kept = state / "new" / "App";
    make_app(app);
    make_app(other);
    REQUIRE(prepare_state_folder(state, error));
    claim_state_folder(app);
    make_app(kept);
    remember_previous(app, 10);

    // The other copy ends early again and again: it has no version before it, and says nothing about this one.
    for (int i = 0; i < 4; ++i) CHECK(session_started(other, 11) == 0);
    CHECK_FALSE(plan_to_go_back(other, 11));
    CHECK_FALSE(prepare_way_back(other, 11, error));
    // It lasts: that does not make the version of the first copy superfluous.
    CHECK_FALSE(session_lasted(other, 11));
    CHECK_FALSE(session_lasted(other, 11));
    // It does not tell the helper of the first copy that the new version is up, nor take its result away.
    CHECK(report_started(other, 12).empty());
    CHECK_FALSE(fs::exists(state / "started"));
    write_file(state / "result.txt", "failed: x\n");
    CHECK(report_started(other, 11).empty());
    CHECK(report_started(app, 12) == "x");
    // And no update of the other copy may empty the folder.
    const Feed    feed{ "http://127.0.0.1:1/m.json", "http://127.0.0.1:1/", true };
    const Release release{ 12, "1", "t", "", "", "", "http://127.0.0.1:1/p.zip", 1, "" };
    error.clear();
    CHECK_FALSE(prepare_update(feed, release, other, {}, error));
    INFO(error);
    CHECK(error.find("App") != std::string::npos);
    CHECK(fs::exists(kept));
    // The first copy still has its way back.
    CHECK(session_started(app, 12) == 0);
    CHECK(session_started(app, 12) == 0);
    CHECK(session_started(app, 12) == 10);
}

TEST_CASE("After another copy took the version that a renamed copy kept, the renamed one is offered nothing", "[update][install][sessions]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", renamed = temp.path / "App3", other = temp.path / "App2", state = state_folder(app), kept = state / "new" / "App";
    make_app(app);
    make_app(other);
    write_file(other / "who", "the other copy");
    REQUIRE(prepare_state_folder(state, error));
    claim_state_folder(app);
    make_app(kept);
    REQUIRE(write_file_list(other, error));
    remember_previous(app, 10);
    rename_when_free(app, renamed);

    CHECK(session_started(other, 11) == 0);
    CHECK(session_started(other, 11) == 0);
    CHECK(session_started(other, 11) == 10);
    SECTION("the user of the other copy declines: the renamed one can still go back") { CHECK(plan_to_go_back(renamed, 12)); }
    SECTION("the user of the other copy accepts")
    {
        const std::optional<SwapPlan> back = prepare_way_back(other, 11, error);
        INFO(error);
        REQUIRE(back);
        const bool done = swap_when_free(other, back->fresh, error);
        INFO(error);
        REQUIRE(done);
        REQUIRE(read_file(kept / "who") == "the other copy"); // no longer build 10
        for (int i = 0; i < 4; ++i) CHECK(session_started(renamed, 12) == 0);
        CHECK_FALSE(plan_to_go_back(renamed, 12));
        CHECK_FALSE(session_lasted(renamed, 12)); // what is kept is not the renamed one's to remove
        CHECK(session_started(other, 10) == 0);
        CHECK(session_lasted(other, 10));
    }
}

TEST_CASE("Who may use the folder for updates", "[update][install]")
{
    TempFolder     temp;
    const fs::path app = temp.path / "App", other = temp.path / "App2", state = state_folder(app);
    fs::create_directories(app);
    fs::create_directories(other);
    CHECK(other_owner(app).empty());
    REQUIRE(prepare_state_folder(state, error));
    CHECK(other_owner(app).empty()); // made by a version that wrote no name
    claim_state_folder(app);
    CHECK(other_owner(app).empty());
    CHECK(other_owner(other) == "App");
    std::error_code ec;
    if (fs::exists(temp.path / "aPP", ec)) CHECK(other_owner(temp.path / "aPP").empty()); // the same folder on this disk

    SECTION("the app was renamed or deleted")
    {
        rename_when_free(app, temp.path / "App3");
        CHECK(other_owner(temp.path / "App3").empty());
        CHECK(other_owner(other).empty());
        CHECK(session_lasted(temp.path / "App3", 1));
    }
    SECTION("stopped between the two renames, both versions are in the folder")
    {
        make_app(other);
        fs::create_directories(state / "new" / "App");
        rename_when_free(app, state / "new" / "App.old");
        CHECK(other_owner(other) == "App");
        CHECK_FALSE(session_lasted(other, 1));
        CHECK_FALSE(prepare_update({ "http://127.0.0.1:1/m.json", "http://127.0.0.1:1/", true }, { 12, "1", "t", "", "", "", "http://127.0.0.1:1/p.zip", 1, "" }, other, {}, error));
        CHECK(error.find("interrupted") != std::string::npos);
        CHECK(fs::exists(state / "new" / "App.old"));
        CHECK(fs::exists(state / "new" / "App"));
    }
    SECTION("a name that leads somewhere else")
    {
        write_file(state / "app.txt", "../App\n");
        CHECK(other_owner(other).empty());
    }
    SECTION("an update of the copy that uses it writes the name first")
    {
        make_app(app);
        remove_state_folder(state);
        // Takes the connection and never answers, so that the download is still running when it is asked.
        boost::asio::io_context        io;
        boost::asio::ip::tcp::acceptor silent(io, { boost::asio::ip::address_v4::loopback(), 0 });
        const std::string              address = "http://127.0.0.1:" + std::to_string(silent.local_endpoint().port()) + "/";
        std::string                    while_loading;
        CHECK_FALSE(prepare_update({ address + "m.json", address, true }, { 12, "1", "t", "", "", "", address + "p.zip", 1, "" }, app,
                                   [&](uint64_t, uint64_t) { while_loading = other_owner(other); return false; }, error));
        CHECK(while_loading == "App");
        CHECK_FALSE(fs::exists(state));
    }
}

TEST_CASE("A package is unpacked, and refused when a link leads out of it", "[update][install]")
{
    TempFolder     temp;
    const fs::path state = temp.path / "state", source = temp.path / "source", app = source / "App", package = temp.path / "package.zip";
    REQUIRE(prepare_state_folder(state, error));
    make_app(app);
    const auto pack = [&] {
        ChildProcess tool;
#ifdef __APPLE__
        REQUIRE(tool.start({ "/usr/bin/ditto", "-c", "-k", "--keepParent", app.string(), package.string() }, error));
#elif defined(_WIN32)
        wchar_t system[MAX_PATH] = L"";
        GetSystemDirectoryW(system, MAX_PATH);
        REQUIRE(tool.start({ path_to_utf8(fs::path(system) / "tar.exe"), "-a", "-cf", path_to_utf8(package), "-C", path_to_utf8(source), "App" }, error, {}, true));
#else
        REQUIRE(tool.start({ "/usr/bin/zip", "-qry", package.string(), "App" }, error, source.string()));
#endif
        REQUIRE(tool.wait(60.) == 0);
    };
    pack();
    const std::optional<fs::path> fresh = unpack(package, state, error);
    REQUIRE(fresh);
    CHECK(why_not_replaceable(*fresh).empty());
    CHECK(has_build(*fresh, ONSLICER_TEST_HELPER_BUILD, error)); // starts nothing
    // It starts the helper of the package and asks it, as the installed versions from before the one that reads the file do,
    // too. It has run and has ended when it answers. Else the folder stays (stand_ins.hpp), and the test ends here.
    const bool ran = helper_starts(*fresh, ONSLICER_TEST_HELPER_BUILD, error);
    if (!ran) temp.stays = true;
    REQUIRE(ran); // so the next package can take its place
#ifndef _WIN32
    fs::create_symlink("resources/a.json", app / "inside");
    fs::remove(package);
    pack();
    CHECK(unpack(package, state, error));
    for (const std::string &target : { std::string("../../outside"), std::string("/etc"), std::string("x/../../../App.old") }) {
        fs::create_symlink(target, app / "resources" / "link");
        fs::remove(package);
        pack();
        CHECK_FALSE(unpack(package, state, error));
        CHECK(error.find("link") != std::string::npos);
        fs::remove(app / "resources" / "link");
    }
#endif
}

TEST_CASE("The helper of a new version has to answer before the version is used", "[update][install]")
{
    const std::string helper_of = "the update helper of the new version ";
    // The program of test_app.cpp in the place of the helper. The rule of stand_ins.hpp: its file goes only when it has run its
    // first line and has ended.
    const auto ask = [](const std::string &steps) {
        TempFolder     temp;
        const fs::path app = temp.path / "App", programs = app / PROGRAMS, marks = marks_in(temp.path), asked = temp.path / "asked";
        fs::create_directories(programs);
        fs::create_directories(marks);
        fs::copy_file(path_from_utf8(ONSLICER_TEST_APP), programs / HELPER);
        write_file(programs / "what.txt", "ran|" + path_to_utf8(marks) + "\nadd|" + path_to_utf8(asked) + "|asked with\n" + steps);
        error      = "from before";
        temp.stays = true; // until it is known that the program ran and has ended
        const bool      answered = helper_starts(app, 12, error);
        std::error_code ec;
        const bool      ran = !fs::is_empty(marks, ec) && !ec, ended = processes_in(path_to_utf8(temp.path)).empty();
        if (ran && ended) {
            temp.stays = false;
            temp.begin = std::chrono::steady_clock::now(); // the time that it took does not count then
        }
        CHECK(ran);
        CHECK(ended);
        CHECK(read_file(asked) == "asked with --is-build\n");
        return answered;
    };
    SECTION("yes")
    {
        CHECK(ask("exit|0\n"));
        CHECK(error.empty());
    }
    SECTION("another code")
    {
        for (const std::string code : { "1", "3" }) {
            CHECK_FALSE(ask("exit|" + code + "\n"));
            CHECK(error == helper_of + "does not work on this computer (code " + code + ")");
        }
    }
    SECTION("no answer") // takes a minute
    {
        CHECK_FALSE(ask("sleep|90\n"));
        CHECK(error == helper_of + "did not answer within a minute");
    }
    SECTION("a file that the system does not start")
    {
        TempFolder temp;
        temp.stays = true; // nothing runs in it
        const fs::path    app = temp.path / "App", helper = app / PROGRAMS / HELPER;
        const std::string begin = helper_of + "does not start on this computer (";
        write_file(helper, "no program");
        fs::permissions(helper, fs::perms::owner_read | fs::perms::owner_write);
        error.clear();
        CHECK_FALSE(helper_starts(app, 12, error));
        INFO(error);
        CHECK(error.rfind(begin, 0) == 0);
        CHECK(error.size() > begin.size() + 1);
        CHECK(error.back() == ')');
    }
}

TEST_CASE("The copy of the helper has only the bytes", "[update][install]")
{
    TempFolder temp;
    write_file(temp.path / "a", "x");
#ifdef __APPLE__
    const std::string mark = "0083;00000000;Browser;";
    REQUIRE(setxattr((temp.path / "a").c_str(), "com.apple.quarantine", mark.data(), mark.size(), 0, 0) == 0);
#endif
    REQUIRE(copy_helper(temp.path / "a", temp.path / "b", error));
    CHECK(read_file(temp.path / "b") == "x");
    CHECK((fs::status(temp.path / "b").permissions() & fs::perms::owner_exec) != fs::perms::none);
    CHECK_FALSE(copy_helper(temp.path / "missing", temp.path / "c", error));
#ifdef __APPLE__
    CHECK(getxattr((temp.path / "a").c_str(), "com.apple.quarantine", nullptr, 0, 0, 0) > 0);
    CHECK(getxattr((temp.path / "b").c_str(), "com.apple.quarantine", nullptr, 0, 0, 0) < 0);
#endif
}

#ifdef __APPLE__
TEST_CASE("A new version is only accepted when its start check ends with 0", "[update][install]")
{
    const auto try_app = [](const std::string &body, bool can_run = true) {
        TempFolder     temp;
        temp.stays           = !can_run;
        const fs::path app = temp.path / "New.app", program = app / "Contents" / "MacOS" / "New";
        write_file(app / "Contents" / "Info.plist", "<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>New</string><key>CFBundleIdentifier</key><string>test.new</string></dict></plist>");
        write_file(program, body);
        fs::permissions(program, fs::perms::owner_all);
        ChildProcess sign;
        REQUIRE(sign.start({ "/usr/bin/codesign", "--force", "-s", "-", app.string() }, error));
        REQUIRE(sign.wait(30.) == 0);
        error.clear();
        const bool ok = starts(app, error);
        if (!ok && error.find("(code 3)") == std::string::npos) temp.stays = true; // it did not get to its last line
        CHECK(ok == error.empty());
        return ok;
    };
    CHECK(try_app("#!/bin/sh\nexit 0\n"));
    CHECK_FALSE(try_app("#!/bin/sh\nexit 3\n"));
    CHECK_FALSE(try_app("#!/no/such/interpreter\n", false)); // cannot be started at all
}
#endif
