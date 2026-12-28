#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>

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
