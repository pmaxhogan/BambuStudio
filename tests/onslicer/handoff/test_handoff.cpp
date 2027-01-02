#include <catch2/catch.hpp>

#include "log_text.hpp"

#include "onslicer/handoff/ForkSettings.hpp"
#include "onslicer/handoff/Handoff.hpp"
#include "onslicer/handoff/NoPrint.hpp"
#include "onslicer/update/AskAgain.hpp"
#include "onslicer/process/DiskFile.hpp"

#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace Slic3r::Onslicer;
namespace fs = boost::filesystem;

namespace {

struct TempFolder
{
    fs::path path = fs::temp_directory_path() / fs::unique_path("onslicer-test-%%%%%%%%");
    TempFolder() { fs::create_directories(path); }
    ~TempFolder() { boost::system::error_code ec; fs::remove_all(path, ec); }
};

System fake_system(Platform platform, std::vector<StudioCandidate> studios, std::optional<std::string> connect, std::vector<Command> *ran)
{
    System s;
    s.platform          = platform;
    s.own_path          = "/Applications/Fork.app";
    s.studio_candidates = [studios] { return studios; };
    s.connect_app       = [connect] { return connect; };
    s.exists            = [](const std::string &p) { return p.find("missing") == std::string::npos; };
    s.run               = [ran](const Command &c, const LateFailure &, std::string &) { ran->push_back(c); return true; };
    return s;
}

} // namespace

TEST_CASE("The target setting survives a round trip", "[handoff]")
{
    for (Target t : { Target::Ask, Target::Studio, Target::Connect, Target::Here })
        CHECK(target_from_string(to_string(t)) == t);
    CHECK(target_from_string("") == Target::Ask);
    CHECK(target_from_string("something else") == Target::Ask);
    CHECK(target_from_string("here") == Target::Here);
}

TEST_CASE("The Bambu Connect URL is the one on the vendor's page", "[handoff]")
{
    CHECK(connect_import_url("/tmp/cube.gcode.3mf", "Cube") == "bambu-connect://import-file?path=%2Ftmp%2Fcube.gcode.3mf&name=Cube&version=1.0.0");
    CHECK(connect_import_url("C:\\Temp\\a b.gcode.3mf", "a&b=c?#") ==
          "bambu-connect://import-file?path=C%3A%5CTemp%5Ca%20b.gcode.3mf&name=a%26b%3Dc%3F%23&version=1.0.0");
}

TEST_CASE("Text is encoded like encodeURIComponent()", "[handoff]")
{
    CHECK(encode_uri_component("AZaz09-_.!~*'()") == "AZaz09-_.!~*'()");
    CHECK(encode_uri_component(" +/%&=;,:@$\"") == "%20%2B%2F%25%26%3D%3B%2C%3A%40%24%22");
    CHECK(encode_uri_component("\xC3\xBC\xE2\x82\xAC") == "%C3%BC%E2%82%AC");
}

TEST_CASE("Only the official app is chosen", "[handoff]")
{
    const std::string own = "/Applications/Fork.app";
    CHECK_FALSE(pick_studio({}, own));
    // A local build has the same bundle id, and this app might too.
    CHECK_FALSE(pick_studio({ { "/work/build/BambuStudio.app", false }, { own, true }, { own + "/", true } }, own));
    CHECK(pick_studio({ { "/work/build/BambuStudio.app", false }, { "/Applications/BambuStudio.app", true } }, own) == "/Applications/BambuStudio.app");
    // Not from a disk image or the trash.
    CHECK_FALSE(pick_studio({ { "/Volumes/Bambu Studio/BambuStudio.app", true }, { "/Users/me/.Trash/BambuStudio.app", true } }, own));
    CHECK(pick_studio({ { "/Users/me/Downloads/BambuStudio.app", true }, { "/Users/me/Applications/BambuStudio.app", true } }, own) == "/Users/me/Applications/BambuStudio.app");
    CHECK(pick_studio({ { "/Users/me/Downloads/BambuStudio.app", true } }, own) == "/Users/me/Downloads/BambuStudio.app");
    // Windows paths do not care about case or the kind of slash.
    CHECK_FALSE(pick_studio({ { "c:/Tools/Fork/bambu-studio.exe", true } }, "C:\\tools\\fork\\Bambu-Studio.exe"));
}

TEST_CASE("The command names the app and passes the file as one argument", "[handoff]")
{
    const std::string file = "/tmp/it's a \"part\"; rm -rf.gcode.3mf";
    Command c = open_command(Platform::MacOS, Target::Studio, "/Applications/BambuStudio.app", file, "n");
    CHECK(c.program == "/usr/bin/open");
    CHECK(c.arguments == std::vector<std::string>{ "-a", "/Applications/BambuStudio.app", file });

    c = open_command(Platform::MacOS, Target::Connect, "/Applications/Bambu Connect.app", "/tmp/cube.gcode.3mf", "Cube");
    CHECK(c.program == "/usr/bin/open");
    CHECK(c.arguments == std::vector<std::string>{ "-a", "/Applications/Bambu Connect.app", connect_import_url("/tmp/cube.gcode.3mf", "Cube") });

    c = open_command(Platform::Windows, Target::Studio, "C:\\Program Files\\Bambu Studio\\bambu-studio.exe", "C:\\t\\a.gcode.3mf", "a");
    CHECK(c.program == "C:\\Program Files\\Bambu Studio\\bambu-studio.exe");
    CHECK(c.arguments == std::vector<std::string>{ "C:\\t\\a.gcode.3mf" });

    c = open_command(Platform::Windows, Target::Connect, "bambu-connect", "C:\\t\\a.gcode.3mf", "a");
    CHECK(c.program.empty());
    CHECK(c.arguments == std::vector<std::string>{ connect_import_url("C:\\t\\a.gcode.3mf", "a") });
}

TEST_CASE("A target is found, configured or missing", "[handoff]")
{
    std::vector<Command> ran;
    const System none = fake_system(Platform::MacOS, {}, std::nullopt, &ran);
    CHECK_FALSE(find_target(none, Target::Studio));
    CHECK_FALSE(find_target(none, Target::Connect));
    CHECK_FALSE(find_target(none, Target::Ask));
    for (const char *path : { "", "/opt/stub.app" }) CHECK_FALSE(find_target(none, Target::Here, path)); // no other app
    CHECK(find_target(none, Target::Studio, "/opt/stub.app") == "/opt/stub.app");
    CHECK_FALSE(find_target(none, Target::Studio, "/opt/missing.app"));

    const System both = fake_system(Platform::MacOS, { { "/Applications/BambuStudio.app", true } }, "/Applications/Bambu Connect.app", &ran);
    CHECK(find_target(both, Target::Studio) == "/Applications/BambuStudio.app");
    CHECK(find_target(both, Target::Connect) == "/Applications/Bambu Connect.app");
    CHECK_FALSE(find_target(both, Target::Studio, "/opt/missing.app"));
    CHECK_FALSE(find_target(both, Target::Connect, "/opt/missing.app"));
    CHECK(find_target(both, Target::Studio, "/opt/stub.app/") == "/opt/stub.app");
    // Only an app, not a script or a folder.
    for (const char *path : { "/opt/run.sh", "/opt", "/opt/stub.app.command", "C:\\stub.exe" }) CHECK_FALSE(find_target(both, Target::Studio, path));
    const System windows = fake_system(Platform::Windows, {}, std::nullopt, &ran);
    CHECK(find_target(windows, Target::Studio, "C:\\stub.EXE") == "C:\\stub.EXE");
    for (const char *path : { "C:\\stub.cmd", "C:\\stub.bat", "C:\\stub", "C:\\stub.exe.cmd" }) CHECK_FALSE(find_target(windows, Target::Studio, path));
    // The fork itself is never the target, not even when the settings say so.
    CHECK_FALSE(find_target(both, Target::Studio, "/Applications/Fork.app"));
    CHECK(ran.empty());
}

TEST_CASE("Opening runs one command, and none for a file that is not there", "[handoff]")
{
    std::vector<Command> ran;
    std::string          error;
    const System system = fake_system(Platform::MacOS, {}, std::nullopt, &ran);
    CHECK(open_in_target(system, Target::Studio, "/Applications/BambuStudio.app", "/tmp/a.gcode.3mf", "a", error));
    REQUIRE(ran.size() == 1);
    CHECK(ran[0].arguments.back() == "/tmp/a.gcode.3mf");
    CHECK_FALSE(open_in_target(system, Target::Studio, "/Applications/BambuStudio.app", "/tmp/missing.gcode.3mf", "a", error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(open_in_target(system, Target::Ask, "/Applications/BambuStudio.app", "/tmp/a.gcode.3mf", "a", error));
    CHECK_FALSE(open_in_target(system, Target::Here, "/Applications/BambuStudio.app", "/tmp/a.gcode.3mf", "a", error));
    CHECK(ran.size() == 1);
}

#ifdef __APPLE__
// /bin/sh in the place of /usr/bin/open. The thread that waits for the program has a copy of what the test gives it, and with
// it an owner of `news`, until it ends. So nothing that it uses goes away before, and the test knows when all of them ended.
template<class News> bool threads_have_ended(const std::shared_ptr<News> &news)
{
    for (int i = 0; i < 600 && news.use_count() > 1; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return news.use_count() == 1;
}

TEST_CASE("Nobody waits for the other app, and a failure is still told", "[handoff]")
{
    struct News
    {
        std::mutex               mutex;
        std::vector<std::string> told;
    };
    const System     mac  = this_computer();
    const auto       news = std::make_shared<News>();
    const TempFolder temp;
    // The program ends with its code when the test has written the file, and that is after run(). If run() waited for the
    // program, the file would not come, and the program would give up with code 4.
    const auto run = [&](const std::string &code) {
        const fs::path    file   = temp.path / code;
        const std::string script = "n=0; until [ -e \"$0\" ]; do n=$((n+1)); [ $n -gt 300 ] && exit 4; sleep 0.1; done; exit " + code;
        std::string       error;
        CHECK(mac.run({ "/bin/sh", { "-c", script, file.string() } }, [news](const std::string &why) {
            std::lock_guard<std::mutex> lock(news->mutex);
            news->told.push_back(why);
        }, error));
        CHECK(error.empty());
        fs::ofstream(file) << "go on";
        INFO("30 seconds for the end of the program with code " << code);
        REQUIRE(threads_have_ended(news));
        std::lock_guard<std::mutex> lock(news->mutex);
        return news->told;
    };
    CHECK(run("0").empty());
    CHECK(run("3") == std::vector<std::string>{ "open failed with code 3" });
    // What cannot be started at all is told at once.
    std::string error;
    CHECK_FALSE(mac.run({ "/no/such/program", {} }, [news](const std::string &why) { news->told.push_back(why); }, error));
    CHECK_FALSE(error.empty());
    CHECK(news.use_count() == 1); // nobody waits for it
}

TEST_CASE("News about the other app that cannot be told is logged", "[handoff]")
{
    const System mac   = this_computer();
    const auto   asked = std::make_shared<std::atomic<int>>(0);
    LogText      log;
    std::string  error;
    CHECK(mac.run({ "/bin/sh", { "-c", "exit 3" } }, [asked](const std::string &) { ++*asked; throw std::runtime_error("no window"); }, error));
    CHECK(mac.run({ "/bin/sh", { "-c", "exit 3" } }, [asked](const std::string &) { ++*asked; throw 1; }, error));
    CHECK(error.empty());
    INFO("30 seconds for the end of both threads");
    REQUIRE(threads_have_ended(asked)); // a thread lets go of it after it has written its line
    CHECK(*asked == 2);
    INFO(log.text());
    CHECK(log.has("waiting for open failed: no window"));
    CHECK(log.has("waiting for open failed: unknown error"));
}
#endif

TEST_CASE("After a failure it is known whether the other app was started", "[handoff]")
{
    std::vector<Command> ran;
    System               mac = fake_system(Platform::MacOS, {}, {}, &ran);
    std::vector<bool>    told;
    const auto           tell = [&](bool started) { told.push_back(started); };
    std::string          error;
    const auto           open = [&](bool &started, const char *file) { return open_in_target(mac, Target::Studio, "/Applications/BambuStudio.app", file, "", error, {}, &started); };

    SECTION("before the start")
    {
        CHECK_FALSE(guarded_handoff([&](bool &) { throw std::runtime_error("bad path"); }, tell));
        CHECK_FALSE(guarded_handoff([&](bool &) { throw 1; }, tell));
        CHECK(ran.empty());
        CHECK(told == std::vector<bool>{ false, false });
    }
    SECTION("the start itself")
    {
        mac.run = [](const Command &, const LateFailure &, std::string &) -> bool { throw std::runtime_error("no memory"); };
        CHECK_FALSE(guarded_handoff([&](bool &started) { open(started, "/tmp/a.3mf"); }, tell));
        CHECK(told == std::vector<bool>{ false });
    }
    SECTION("it was not started, and then something else fails")
    {
        mac.run = [](const Command &, const LateFailure &, std::string &why) { why = "no such program"; return false; };
        CHECK_FALSE(guarded_handoff([&](bool &started) { if (!open(started, "/tmp/a.3mf")) throw std::runtime_error("no window"); }, tell));
        CHECK_FALSE(guarded_handoff([&](bool &started) { if (!open(started, "/tmp/missing.3mf")) throw std::runtime_error("no window"); }, tell));
        CHECK(told == std::vector<bool>{ false, false });
    }
    SECTION("after the start")
    {
        CHECK_FALSE(guarded_handoff([&](bool &started) { if (open(started, "/tmp/a.3mf")) throw std::runtime_error("no window"); }, tell));
        CHECK_FALSE(guarded_handoff([&](bool &started) { if (open(started, "/tmp/a.3mf")) throw 1; }, tell));
        CHECK(ran.size() == 2);
        CHECK(told == std::vector<bool>{ true, true });
    }
    SECTION("nothing fails")
    {
        CHECK(guarded_handoff([&](bool &started) { CHECK(open(started, "/tmp/a.3mf")); CHECK(started); }, tell));
        CHECK(told.empty());
    }
}

TEST_CASE("Saving the project is the app's own step between two guarded ones", "[handoff]")
{
    struct FromTheApp {};
    std::vector<std::string> steps;
    std::vector<bool>        told;
    const auto               tell = [&](bool started) { told.push_back(started); };
    const auto               look = [&](bool &) { steps.push_back("look"); return true; };
    const auto               open = [&](bool &started) { steps.push_back("open"); started = true; };
    using Steps = std::vector<std::string>;

    SECTION("saved, then opened")
    {
        guarded_handoff_around(look, [&] { steps.push_back("save"); return true; }, open, tell);
        CHECK(steps == Steps{ "look", "save", "open" });
        CHECK(told.empty());
    }
    SECTION("the user cancels: nothing is opened")
    {
        guarded_handoff_around(look, [&] { steps.push_back("save"); return false; }, open, tell);
        CHECK(steps == Steps{ "look", "save" });
        CHECK(told.empty());
    }
    SECTION("nothing to save, or no app to open it")
    {
        guarded_handoff_around([&](bool &) { return false; }, [&] { steps.push_back("save"); return true; }, open, tell);
        CHECK(steps.empty());
        CHECK(told.empty());
    }
    SECTION("what goes wrong while the app saves is for the app")
    {
        CHECK_THROWS_AS(guarded_handoff_around(look, [&]() -> bool { throw FromTheApp(); }, open, tell), FromTheApp);
        CHECK(steps == Steps{ "look" });
        CHECK(told.empty());
    }
    SECTION("our step before it fails: nothing is saved or opened")
    {
        guarded_handoff_around([&](bool &) -> bool { throw std::runtime_error("bad path"); }, [&] { steps.push_back("save"); return true; }, open, tell);
        CHECK(steps.empty());
        CHECK(told == std::vector<bool>{ false });
    }
    SECTION("our step after it fails")
    {
        const auto save = [] { return true; };
        guarded_handoff_around(look, save, [&](bool &) { throw std::runtime_error("bad path"); }, tell);
        guarded_handoff_around(look, save, [&](bool &started) { started = true; throw 1; }, tell);
        CHECK(told == std::vector<bool>{ false, true });
    }
}

TEST_CASE("Project names become file names", "[handoff]")
{
    CHECK(file_name_for("Bracket", ".gcode.3mf") == "Bracket.gcode.3mf");
    CHECK(file_name_for("a/b\\c:d*e?f\"g<h>i|j\nk", ".3mf") == "a_b_c_d_e_f_g_h_i_j_k.3mf");
    CHECK(file_name_for("", ".3mf") == "project.3mf");
    CHECK(file_name_for(" .. ", ".3mf") == "project.3mf");
    CHECK(file_name_for("name. ", ".3mf") == "name.3mf");
    CHECK(file_name_for("CON", ".3mf") == "_CON.3mf");
    CHECK(file_name_for("nul.txt", ".3mf") == "_nul.txt.3mf");
    for (const std::string name : { "con .txt", "conin$", "CONOUT$", "COM1", "lpt9 .x", "COM\xC2\xB9", "lpt\xC2\xB3.a" }) CHECK(file_name_for(name, ".3mf") == "_" + name + ".3mf");
    for (const std::string name : { "console", "com", "com12", "comb", "context$" }) CHECK(file_name_for(name, ".3mf") == name + ".3mf");
    // Marks that change the direction of the text.
    CHECK(file_name_for("a\xE2\x80\xAE" "fm3.b\xE2\x81\xA6\xE2\x80\x8F\xD8\x9C", ".3mf") == "afm3.b.3mf");
    CHECK(file_name_for("a\xE2\x80\x93" "b\xE2\x81\xB0", ".3mf") == "a\xE2\x80\x93" "b\xE2\x81\xB0.3mf");
    CHECK(file_name_for("\xE2\x80", "") == "\xE2\x80");
    CHECK(file_name_for("Bracket.gcode.3mf", ".gcode.3mf") == "Bracket.gcode.3mf");
    // Cut to a length every file system takes, without half a character at the end.
    std::string umlauts;
    for (int i = 0; i < 200; ++i) umlauts += "\xC3\xBC";
    const std::string cut = file_name_for(umlauts, ".3mf");
    CHECK(cut.size() <= 160);
    CHECK((unsigned char) cut[cut.size() - 5] == 0xBC);
}

TEST_CASE("Old hand-off folders go, new ones and foreign ones stay", "[handoff]")
{
    TempFolder        temp;
    const std::time_t now = 1'800'000'000, day = 24 * 60 * 60;
    const fs::path    old = make_handoff_folder(temp.path, now - 30 * day), recent = make_handoff_folder(temp.path, now - day);
    CHECK(old != recent);
    CHECK(make_handoff_folder(temp.path, now) != make_handoff_folder(temp.path, now));
    std::vector<fs::path> foreign;
    for (const char *name : { "notes", "2023-photos", "2023-1", "1500000000-photos", "1500000000-", "15000000000-1", "1500000000" }) {
        foreign.push_back(old.parent_path() / name);
        fs::create_directories(foreign.back());
    }
    prune_handoff_folders(temp.path, now);
    CHECK_FALSE(fs::exists(old));
    CHECK(fs::is_directory(recent));
    for (const fs::path &folder : foreign) CHECK(fs::is_directory(folder));
    prune_handoff_folders(temp.path / "nothing here", now);
}

#ifndef _WIN32
TEST_CASE("A link in the place of the hand-off folder is not used", "[handoff]")
{
    TempFolder        temp;
    const std::time_t now    = 1'800'000'000;
    const fs::path    target = temp.path / "target" / "1500000000-1";
    fs::create_directories(target);
    fs::create_directory_symlink(target.parent_path(), temp.path / "onslicer-handoff");
    prune_handoff_folders(temp.path, now);
    CHECK(fs::is_directory(target));
    CHECK_THROWS(make_handoff_folder(temp.path, now));
}
#endif

TEST_CASE("A very long project name is cut in the URL too", "[handoff]")
{
    std::string name;
    for (int i = 0; i < 3000; ++i) name += "\xE6\xBC\xA2";
    const Command c = open_command(Platform::Windows, Target::Connect, "bambu-connect", "C:\\t\\a.gcode.3mf", name);
    CHECK(c.arguments.front().size() < 1000);
}

TEST_CASE("Fork settings keep what others wrote", "[handoff][settings]")
{
    TempFolder         temp;
    const ForkSettings settings(temp.path);
    CHECK(settings.get("handoff").empty());
    CHECK(settings.get("handoff", "target", "ask") == "ask");

    CHECK(settings.set("handoff", "target", "studio"));
    CHECK(settings.set("onshape", "port", 1234));
    CHECK(settings.set("handoff", "target", "connect"));
    CHECK(ForkSettings(temp.path).get("handoff", "target", "ask") == "connect");
    CHECK(settings.get("onshape")["port"] == 1234);
    CHECK(settings.get("onshape", "port", "x") == "x"); // not a string
    CHECK(settings.flag("update", "check", true));
    CHECK(settings.set("update", "check", false));
    CHECK_FALSE(settings.flag("update", "check", true));
    CHECK(settings.set("update", "check", "no"));
    CHECK(settings.flag("update", "check", true)); // not true or false

    { fs::ofstream(settings.file()) << "{ not json"; }
    CHECK(settings.get("handoff").empty());
    CHECK(settings.set("handoff", "target", "studio"));
    CHECK(settings.get("handoff", "target", "ask") == "studio");
    CHECK(fs::exists(settings.file().string() + ".broken"));
}

TEST_CASE("A settings file that is too deep or too long or damaged is left alone when it is read", "[handoff][settings]")
{
    const auto        nested = [](size_t levels) { return "{\"handoff\": {\"target\": \"studio\", \"new\": " + std::string(levels, '[') + std::string(levels, ']') + "}}"; };
    const std::string text   = GENERATE_COPY(nested(200000), nested(100), "{\"handoff\": {\"target\": \"studio\"}}" + std::string(17 * 1024 * 1024, ' '),
                                             std::string("{\"handoff\": {\"target\": \"stu"), std::string("not JSON at all"), std::string("[1, 2]"), std::string());
    INFO(text.substr(0, 60) << " (" << text.size() << " bytes)");
    TempFolder         temp;
    const ForkSettings settings(temp.path);
    fs::create_directories(settings.file().parent_path());
    { fs::ofstream(settings.file(), std::ios::binary) << text; }
    const auto on_disk = [](const fs::path &file) { fs::ifstream in(file, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };

    // The defaults, and one line in the log however often it is read.
    LogText log;
    for (int i = 0; i < 3; ++i) {
        CHECK(settings.get("handoff").empty());
        CHECK(ForkSettings(temp.path).get("handoff", "target", "ask") == "ask");
        CHECK(settings.flag("update", "check", true));
    }
    const std::string logged = log.text();
    CHECK(std::count(logged.begin(), logged.end(), '\n') == 1);
    CHECK(logged.find("settings.json") != std::string::npos);
    CHECK((on_disk(settings.file()) == text));

    // Changing a setting starts a new file and keeps this one beside it.
    const fs::path aside = settings.file().string() + ".broken";
    SECTION("a setting is changed")
    {
        CHECK(settings.set("handoff", "target", "connect"));
        CHECK(settings.get("handoff", "target", "ask") == "connect");
        CHECK((on_disk(aside) == text));
    }
    SECTION("it cannot be put aside: it stays, and nothing is saved")
    {
        fs::create_directories(aside / "in the way");
        LogText why;
        CHECK_FALSE(settings.set("handoff", "target", "connect"));
        CHECK(why.has("the setting handoff.target was not saved: the damaged settings.json cannot be renamed"));
        CHECK((on_disk(settings.file()) == text));
    }
}

TEST_CASE("A settings file that cannot be opened is not taken for a damaged one", "[handoff][settings]")
{
    TempFolder         temp;
    const ForkSettings settings(temp.path);
    REQUIRE(settings.set("handoff", "target", "studio"));
#ifdef _WIN32
    const HANDLE held = CreateFileW(settings.file().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); // shared with nobody
    REQUIRE(held != INVALID_HANDLE_VALUE);
#else
    fs::permissions(settings.file(), fs::no_perms);
    if (fs::ifstream(settings.file()).is_open()) {
        WARN("not checked: this user can open every file");
        return;
    }
#endif
    {
        LogText log;
        for (int i = 0; i < 3; ++i) CHECK(settings.get("handoff", "target", "ask") == "ask");
        const std::string logged = log.text();
        CHECK(std::count(logged.begin(), logged.end(), '\n') == 1);
        CHECK(logged.find("settings.json cannot be opened or read") != std::string::npos);
        CHECK(logged.find("no JSON") == std::string::npos);
        CHECK_FALSE(settings.set("handoff", "target", "connect"));
        CHECK(log.has("the setting handoff.target was not saved: settings.json cannot be read"));
    }
    CHECK_FALSE(fs::exists(settings.file().string() + ".broken"));
#ifdef _WIN32
    CloseHandle(held);
#else
    fs::permissions(settings.file(), fs::owner_read | fs::owner_write);
#endif
    CHECK(settings.get("handoff", "target", "ask") == "studio");
    CHECK(std::distance(fs::directory_iterator(settings.file().parent_path()), fs::directory_iterator()) == 1);
}

TEST_CASE("A settings file that cannot be opened for a moment is read again", "[handoff][settings]")
{
    TempFolder         temp;
    const ForkSettings settings(temp.path);
    REQUIRE(settings.set("handoff", "target", "studio"));
#ifdef _WIN32
    HANDLE held = CreateFileW(settings.file().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); // shared with nobody
    REQUIRE(held != INVALID_HANDLE_VALUE);
    const auto release = [&] { if (held != INVALID_HANDLE_VALUE) CloseHandle(held); held = INVALID_HANDLE_VALUE; };
#else
    fs::permissions(settings.file(), fs::no_perms);
    const auto release = [&] { fs::permissions(settings.file(), fs::owner_read | fs::owner_write); };
    if (fs::ifstream(settings.file()).is_open()) {
        WARN("not checked: this user can open every file");
        return;
    }
#endif
    struct Restore
    {
        std::function<void()> wait = before_second_read();
        ~Restore() { before_second_read() = wait; }
    } restore;
    int waited = 0;
    before_second_read() = [&] { ++waited; release(); };
    LogText log;
    CHECK(settings.get("handoff", "target", "ask") == "studio");
    CHECK(waited == 1);
    CHECK_FALSE(log.has("settings.json cannot be opened or read"));
    release();
}

TEST_CASE("Settings are on the disk before they take the place of the old ones", "[handoff][settings]")
{
    TempFolder         temp;
    const ForkSettings settings(temp.path);
    REQUIRE(settings.set("handoff", "target", "studio"));
    const auto        on_disk = [&] { fs::ifstream in(settings.file(), std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
    const std::string before  = on_disk();
    struct Restore
    {
        std::function<bool(int)> flush = disk_flush();
        ~Restore() { disk_flush() = flush; }
    } restore;
    std::vector<std::string> seen; // what the settings file has in it at each flush
    bool                     works = true;
    disk_flush() = [&](int) { seen.push_back(on_disk()); return works; };

    SECTION("the disk takes them")
    {
        CHECK(settings.set("handoff", "target", "connect"));
        REQUIRE_FALSE(seen.empty());
        CHECK(seen[0] == before);
        CHECK(settings.get("handoff", "target", "ask") == "connect");
    }
    SECTION("the disk does not take them: nothing is saved, and the old ones stay")
    {
        works = false;
        LogText log;
        CHECK_FALSE(settings.set("handoff", "target", "connect"));
        CHECK(log.has("the setting handoff.target was not saved: the new file cannot be flushed to the disk"));
        CHECK(seen.size() == 1);
        CHECK(on_disk() == before);
    }
    CHECK(std::distance(fs::directory_iterator(settings.file().parent_path()), fs::directory_iterator()) == 1);
}

TEST_CASE("Every damaged settings file is kept", "[handoff][settings]")
{
    TempFolder         temp;
    const ForkSettings settings(temp.path);
    fs::create_directories(settings.file().parent_path());
    LogText log;
    for (const char *text : { "damaged 1", "damaged 2", "damaged 3" }) {
        { fs::ofstream(settings.file(), std::ios::binary) << text; }
        CHECK(settings.set("handoff", "target", "connect"));
        CHECK(settings.get("handoff", "target", "ask") == "connect");
    }
    const auto on_disk = [&](const std::string &end) { fs::ifstream in(settings.file().string() + end, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
    CHECK(on_disk(".broken") == "damaged 1");
    CHECK(on_disk(".broken-2") == "damaged 2");
    CHECK(on_disk(".broken-3") == "damaged 3");
    for (const char *name : { "settings.json.broken\n", "settings.json.broken-2\n", "settings.json.broken-3\n" }) CHECK(log.has(name));
}

TEST_CASE("Settings of a normal depth are read", "[handoff][settings]")
{
    TempFolder         temp;
    const ForkSettings settings(temp.path);
    LogText            log;
    CHECK(settings.set("handoff", "new", nlohmann::json::parse(std::string(50, '[') + std::string(50, ']'))));
    CHECK(settings.set("handoff", "target", "studio"));
    CHECK(settings.get("handoff").size() == 2);
    CHECK(log.text().empty());
}

namespace {

// A settings folder of its own for the locks.
struct ChosenFolder
{
    TempFolder         temp;
    const ForkSettings settings{ temp.path };
    ChosenFolder() { Slic3r::set_data_dir(temp.path.string()); }
    ~ChosenFolder() { Slic3r::set_data_dir({}); }
    void write(const std::string &text) const
    {
        fs::create_directories(settings.file().parent_path());
        fs::ofstream(settings.file(), std::ios::binary) << text;
    }
};

// What every lock does while nothing but the two old choices, or no good choice, is stored.
void check_locked()
{
    CHECK_FALSE(prints_here());
    CHECK(refuse_print("test"));
    CHECK(refuse_upload("test", "Bracket", true));
    CHECK(refuse_upload("test", "verify_job", true));
    CHECK_FALSE(refuse_upload("test", "verify_job", false));
}

} // namespace

TEST_CASE("Only the third choice, stored as it is written here, lets this app print", "[handoff][noprint]")
{
    LogText            log; // and not the console
    const ChosenFolder folder;
    SECTION("no settings folder yet") { Slic3r::set_data_dir({}); check_locked(); }
    SECTION("no file") { check_locked(); }
    SECTION("no choice in the file") { REQUIRE(folder.settings.set("handoff", "studio_path", "here")); check_locked(); }
    SECTION("the other choices and unknown words")
    {
        for (const char *word : { "ask", "studio", "connect", "", "Here", "HERE", " here", "here ", "here\n", "her", "heres", "this", "true", "1" }) {
            INFO(word);
            REQUIRE(folder.settings.set("handoff", "target", word));
            check_locked();
        }
        REQUIRE(folder.settings.set("handoff", "target", std::string("here\0", 5)));
        check_locked();
    }
    SECTION("a value that is no text")
    {
        for (const char *value : { "true", "1", "null", "[\"here\"]", "{\"here\":true}" }) {
            INFO(value);
            REQUIRE(folder.settings.set("handoff", "target", nlohmann::json::parse(value)));
            check_locked();
        }
    }
    SECTION("the word in another place")
    {
        for (const char *text : { "{\"target\":\"here\"}", "{\"handoff\":\"here\"}", "{\"handoff\":[\"target\",\"here\"]}", "{\"update\":{\"target\":\"here\"}}", "{\"handoff\":{\"Target\":\"here\"}}" }) {
            INFO(text);
            folder.write(text);
            check_locked();
        }
    }
    SECTION("a damaged file")
    {
        for (const char *text : { "", "here", "{\"handoff\":{\"target\":\"here\"}", "{\"handoff\":{\"target\":\"here\"}}}", "[{\"handoff\":{\"target\":\"here\"}}]" }) {
            INFO(text);
            folder.write(text);
            check_locked();
        }
    }
    SECTION("a folder in the place of the file") { fs::create_directories(folder.settings.file()); check_locked(); }
    SECTION("the third choice, and back again")
    {
        REQUIRE(folder.settings.set("handoff", "target", to_string(Target::Here)));
        CHECK(prints_here());
        CHECK_FALSE(refuse_print("test"));
        CHECK_FALSE(refuse_upload("test", "Bracket", true));
        CHECK_FALSE(refuse_upload("test", "Bracket", false));
        CHECK_FALSE(refuse_upload("test", "verify_job", false));
        CHECK(log.text().empty());
        for (const Target other : { Target::Studio, Target::Connect, Target::Ask }) {
            REQUIRE(folder.settings.set("handoff", "target", to_string(other)));
            check_locked(); // asked anew each time
        }
    }
}

TEST_CASE("Nothing is printed or uploaded, a LAN access code can still be checked", "[handoff][noprint]")
{
    CHECK(refuse_print("test"));
    CHECK(refuse_upload("test", "Bracket", true));
    CHECK(refuse_upload("test", "Bracket", false));
    CHECK(refuse_upload("test", "", false));
    CHECK(refuse_upload("test", "verify_job", true)); // a project that happens to have this name
    CHECK_FALSE(refuse_upload("test", "verify_job", false));
}

// Read in the source, because it needs the GUI. The button does what m_print_select says.
TEST_CASE("Another app for sending changes only the text of the button, unless the menu has other actions then", "[handoff][send_label]")
{
    const auto read = [](const std::string &file) {
        fs::ifstream in(fs::path(ONSLICER_SOURCE_DIR) / "src/slic3r/GUI" / file, std::ios::binary);
        std::string  text{ std::istreambuf_iterator<char>(in), {} };
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        INFO(file);
        REQUIRE_FALSE(text.empty());
        return text;
    };
    // The two places where the user chooses the app: "Always use this app" in the question, and the row in the preferences.
    const std::string actions = read("onslicer/HandoffActions.cpp");
    CHECK(actions.find("save_target(parent, target, update_send_label);") != std::string::npos);
    CHECK(read("Preferences.cpp").find("Onslicer::create_target_row(scrolled, Onslicer::update_send_label)") != std::string::npos);

    const size_t begin = actions.find("\nvoid update_send_label()");
    REQUIRE(begin != std::string::npos);
    const std::string body = actions.substr(begin, actions.find("\n}\n", begin) - begin);
    // An action that only the other menu has goes back to the first one. Nothing else changes what the button does.
    CHECK(body.find("sends = selected == MainFrame::ePrintPlate || selected == MainFrame::ePrintAll;") != std::string::npos);
    const size_t other = body.find("    if (here ? sends && !bambu_printer() : !sends && !exports) {\n"), end = body.find("\n    }\n", other);
    REQUIRE(other != std::string::npos);
    CHECK(body.find("return window->set_print_button_to_default(here ? MainFrame::eSendGcode : MainFrame::ePrintPlate);", other) < end);
    CHECK(body.find("    if (!sends) return;\n") > end);
    CHECK(body.find("window->m_print_btn->SetLabel(send_label(window->m_print_select == MainFrame::ePrintAll));") != std::string::npos);
    CHECK(body.find("guarded(") == std::string::npos); // save_target() tells the user what does not work here
    CHECK(body.find("m_print_select = ") == std::string::npos);
    CHECK(body.find("m_print_enable", end) == std::string::npos);
}

TEST_CASE("The windows of the fork name the menu as it is, and keep their borders", "[handoff][update_texts]")
{
    // Without line breaks and what follows them, so that one statement is one line.
    const auto read = [](const fs::path &file) {
        fs::ifstream in(file, std::ios::binary);
        std::string  text, line;
        while (std::getline(in, line)) {
            const size_t begin = line.find_first_not_of(" \t"), end = line.find_last_not_of("\r ");
            if (begin != std::string::npos && line.compare(begin, 2, "//") != 0) text += line.substr(begin, end + 1 - begin);
        }
        INFO(file.string());
        REQUIRE_FALSE(text.empty());
        return text;
    };
    // The menu has its name from the translation, in English, too: "Check for Updates".
    const fs::path    gui = fs::path(ONSLICER_SOURCE_DIR) / "src/slic3r/GUI";
    const std::string item = "_L(\"Check for Update\")", update = read(gui / "onslicer/UpdateActions.cpp");
    CHECK(read(gui / "MainFrame.cpp").find("append_menu_item(helpMenu, wxID_ANY, " + item) != std::string::npos);
    CHECK(update.find("_L(\"%s is running more than once. Close its other windows first, then choose %s > %s. If you see no other window, restart the computer.\"), SLIC3R_APP_FULL_NAME, _L(\"Help\"), " + item + ")") != std::string::npos);
    // The entry of the menu begins an update again, but not the way back. So there the question comes again, with OK and Cancel.
    const std::string back = update.substr(update.find("void offer_way_back(int before)"), update.find("wxString ready() const") - update.find("void offer_way_back(int before)"));
    const size_t      question = back.find("_L(\"%s is running more than once. Close its other windows, then choose OK to go on. If you see no other window, restart the computer.\"), SLIC3R_APP_FULL_NAME)");
    REQUIRE(question != std::string::npos);
    CHECK(question > back.find("if (answer != wxID_YES) {"));
    CHECK(back.find("wxOK | wxCANCEL", question) != std::string::npos);
    CHECK(back.find("return window_loop([&] { return dialog.ShowModal(); }) == wxID_OK;", question) != std::string::npos);
    CHECK(back.find("if (!alone_or_asked(m_busy, ", question) != std::string::npos);
    CHECK(back.find("only_window()") == std::string::npos);
    size_t in_update = 0;
    for (size_t at = update.find("only_window();"); at != std::string::npos; at = update.find("only_window();", at + 1)) ++in_update;
    CHECK(update.find("if (!only_window()) return;") > update.find("void update(const Release &release)"));
    CHECK(in_update == 1); // before the exchange; the one above has no semicolon
    CHECK(update.find("more than one window") == std::string::npos);
    CHECK(update.find("Check for Update.") == std::string::npos);

    // A second Border() of a wxSizerFlags takes the place of the first one, with all its sides.
    for (const fs::directory_entry &entry : fs::directory_iterator(gui / "onslicer")) {
        if (entry.path().extension() != ".cpp") continue;
        const std::string text = read(entry.path());
        for (size_t at = text.find(".Border("); at != std::string::npos; at = text.find(".Border(", at + 1)) {
            const std::string rest = text.substr(at + 1, text.find(';', at) - at - 1);
            INFO(entry.path().filename().string() + ": " + rest);
            CHECK(rest.substr(0, rest.find("wxSizerFlags")).find(".Border(") == std::string::npos);
        }
    }
}

TEST_CASE("The way back asks again while another process of the app runs", "[handoff][ask_again]")
{
    int  others = 0, looks = 0, questions = 0; // how often it finds another process, how often it looked and asked
    bool busy   = false;
    const auto alone = [&] {
        CHECK(busy); // also between the question and the next look
        ++looks;
        return others-- <= 0;
    };
    SECTION("alone: it goes on and asks nothing")
    {
        CHECK(alone_or_asked(busy, alone, [&] { ++questions; return true; }));
        CHECK(looks == 1);
        CHECK(questions == 0);
    }
    SECTION("each OK looks once more")
    {
        others = 2;
        CHECK(alone_or_asked(busy, alone, [&] {
            CHECK(looks == ++questions);
            CHECK(busy); // nothing else of the updater asks or counts the session
            return true;
        }));
        CHECK(questions == 2);
        CHECK(looks == 3);
    }
    SECTION("Cancel ends it, and nothing looks again")
    {
        others = 5;
        CHECK_FALSE(alone_or_asked(busy, alone, [&] { return ++questions < 2; }));
        CHECK(questions == 2);
        CHECK(looks == 2);
    }
    SECTION("a problem goes on to the handler")
    {
        others = 1;
        CHECK_THROWS_AS(alone_or_asked(busy, alone, [&]() -> bool { throw std::runtime_error("no window"); }), std::runtime_error);
    }
    CHECK_FALSE(busy);
}
