#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/nowide/cstdlib.hpp>

#include <fstream>
#include <regex>
#include <sstream>

#include "onslicer/process/Guard.hpp"
#include "onslicer/shell/PlainLog.hpp"

using namespace Onslicer;
namespace fs = boost::filesystem;

static std::string read(const fs::path &file)
{
    std::ifstream     stream(file.string(), std::ios::binary);
    std::stringstream text;
    text << stream.rdbuf();
    return text.str();
}

TEST_CASE("The plain log has the time of each line and does not grow without end", "[log]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-log-%%%%%%%%");
    const fs::path file = folder / "log" / "onslicer-app.log", old = folder / "log" / "onslicer-app.old.log";
    open_plain_log(folder / "log");
    plain_log("first");
    open_plain_log(folder / "log"); // the next start
    plain_log("second");
    const std::string time = "\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d\\.\\d{3} \\[\\d+\\] ";
    CHECK(std::regex_match(read(file), std::regex(time + "first\n" + time + "second\n")));

    plain_log(std::string(600 * 1024, 'x'));
    CHECK_FALSE(fs::exists(old));
    open_plain_log(folder / "log");
    plain_log("third");
    CHECK(std::regex_match(read(file), std::regex(time + "third\n")));
    CHECK(fs::file_size(old) > 600 * 1024);

    // Why the app ended while a window was open, see window_loop().
    REQUIRE(Slic3r::Onslicer::last_words.load() != nullptr);
    Slic3r::Onslicer::last_words.load()("no memory");
    CHECK(std::regex_match(read(file), std::regex(time + "third\n" + time + "something failed while a window was open: no memory\\. The app ends\\.\n")));

    // Somewhere else, so that this folder can go on Windows too.
    open_plain_log(fs::temp_directory_path() / "onslicer-log-end");
    boost::system::error_code ec;
    fs::remove_all(folder, ec);
    CHECK_FALSE(ec);
}

TEST_CASE("The plain log has neither the user's own folder nor the number of an account", "[log]")
{
#ifdef _WIN32
    const char *home = boost::nowide::getenv("USERPROFILE");
#else
    const char *home = boost::nowide::getenv("HOME");
#endif
    REQUIRE(home != nullptr);
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-log-%%%%%%%%");
    open_plain_log(folder);
    // A real error of a file, as it is caught in the app.
    std::string why;
    try {
        fs::file_size(fs::path(home) / "onslicer-is-not-here" / "user" / "1234567890" / "a.json");
    } catch (const std::exception &problem) {
        why = problem.what();
    }
    REQUIRE(why.find(home) != std::string::npos);
    REQUIRE(why.find("1234567890") != std::string::npos);
    plain_log("sharing with the stock app: " + why);
    const std::string text = read(folder / "onslicer-app.log");
    CHECK(text.find(home) == std::string::npos);
    CHECK(text.find("1234567890") == std::string::npos);
    CHECK(text.find("onslicer-is-not-here") != std::string::npos); // the rest still says what is wrong

    open_plain_log(fs::temp_directory_path() / "onslicer-log-end");
    boost::system::error_code ec;
    fs::remove_all(folder, ec);
    CHECK_FALSE(ec);
}

TEST_CASE("Only whole folder names are taken out of a line of the log", "[log]")
{
    CHECK(without_names("copy: \"/Users/bob/a.3mf\", \"/Users/bob/b.3mf\"", "/Users/bob") == "copy: \"~/a.3mf\", \"~/b.3mf\"");
    CHECK(without_names("/Users/bob", "/Users/bob/") == "~");
    CHECK(without_names("/Users/bobby/a.3mf /Users/bob/b.3mf", "/Users/bob") == "/Users/bobby/a.3mf ~/b.3mf");
    CHECK(without_names("/x/user/12/filament and /x/user/default", "/Users/bob") == "/x/user/*/filament and /x/user/default");
    CHECK(without_names("C:\\x\\user\\12", "C:\\Users\\bob") == "C:\\x\\user\\*");
    CHECK(without_names("nothing to take out", "") == "nothing to take out");
    CHECK(without_names("/a/b", "/") == "/a/b");
#ifdef _WIN32
    CHECK(without_names("c:/users/BOB/a.3mf", "C:\\Users\\bob") == "~/a.3mf");
#endif
}
