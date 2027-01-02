#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/nowide/cstdlib.hpp>

#include <chrono>
#include <fstream>
#include <regex>
#include <sstream>
#include <utility>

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

// Handlers, threads and destructors write into it.
static_assert(noexcept(plain_log(std::declval<const std::string &>())), "a line in the log may not end the app");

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
    const std::string bob = "/data/bob";
    CHECK(without_names("copy: \"/data/bob/a.3mf\", \"/data/bob/b.3mf\"", bob) == "copy: \"~/a.3mf\", \"~/b.3mf\"");
    CHECK(without_names("/data/bob", "/data/bob/") == "~");
    CHECK(without_names("/data/bobby/a.3mf /data/bob/b.3mf", bob) == "/data/bobby/a.3mf ~/b.3mf");
    CHECK(without_names("/data/bob.smith/a.3mf", bob) == "/data/bob.smith/a.3mf");
    CHECK(without_names("nothing to take out", "") == "nothing to take out");
    CHECK(without_names("", bob).empty());
    CHECK(without_names("/a/b", "/") == "/a/b");
    CHECK(without_names("D:/people/BOB/a.3mf", "D:\\people\\bob") == "~/a.3mf");
    // Whatever ends the name.
    for (const char *end : { ". The app ends.", ".", "\n", "\t", "<", ">", "|", "&", " x", "'" })
        CHECK(without_names(bob + end, bob) == std::string("~") + end);
}

TEST_CASE("A home folder that is spelled in another way is taken out of the log", "[log]")
{
    CHECK(without_names("C:\\Users\\LONGNA~1\\AppData\\Local\\Temp\\x", "C:\\Users\\longname.person") == "C:\\Users\\*\\AppData\\Local\\Temp\\x");
    CHECK(without_names("C:\\\\Users\\\\bob\\\\a", "C:\\Users\\bob") == "C:\\\\Users\\\\*\\\\a");
    CHECK(without_names("/users/Bob/a", "/data/x") == "/users/*/a");
    CHECK(without_names("\"/home/b o b\": it is not there", "") == "\"/home/*\": it is not there");
    CHECK(without_names("file:///Users/b%20o%20b/a", "") == "file:///Users/*/a");
    CHECK(without_names("/Users/bob.smith/a and /Users/bob/b", "/Users/bob") == "/Users/*/a and ~/b");
    CHECK(without_names("/x/Users", "") == "/x/Users");
    CHECK(without_names("/x/allusers/a /x/homes/a", "") == "/x/allusers/a /x/homes/a");
}

TEST_CASE("What looks like a mail address is taken out of the log", "[log]")
{
    CHECK(without_names("/data/bob/Library/CloudStorage/GoogleDrive-b.o+b@example.com/My Drive/a.3mf", "/data/bob") == "~/Library/CloudStorage/*/My Drive/a.3mf");
    CHECK(without_names("signed in as bob@mail.example.com. The app ends.", "") == "signed in as *. The app ends.");
    CHECK(without_names("\"b\xC3\xB6" "b@example.com\", <a@example.com>", "") == "\"*\", <*>");
    CHECK(without_names("/Users/bob@example.com/a", "") == "/Users/*/a");
    CHECK(without_names("a @ b.c, a@b, @example.com, a@.com, a@", "") == "a @ b.c, a@b, @example.com, a@.com, a@");
    CHECK(without_names("/x/bob@example.com.3mf", "") == "/x/*");
    // Usual names of files for a printer.
    for (const char *file : { "/x/bracket@0.2mm.3mf", "/x/part@v2.3mf", "/x/part@v2.3mf.", "/x/part@1.c" })
        CHECK(without_names(file, "") == file);
    CHECK(without_names("/x/icon@2x.png", "") == "/x/*"); // nothing tells it from an address
}

TEST_CASE("The user's name in the place of a drive on Linux is taken out of the log", "[log]")
{
    CHECK(without_names("/media/bob/disk/a", "") == "/media/*/disk/a");
    CHECK(without_names("/run/media/bob/disk/a", "") == "/run/media/*/disk/a");
    CHECK(without_names("/x/multimedia/bob", "") == "/x/multimedia/bob");
    // A file in a folder that the user calls so.
    for (const char *file : { "D:\\Media\\part.3mf", "\"/x/Media/my part.3mf\", \"/x/y\"", "/x/Media/part.3mf to /x/y" })
        CHECK(without_names(file, "") == file);
}

TEST_CASE("The number of an account is taken out of the log", "[log]")
{
    CHECK(without_names("/x/user/12/filament and /x/user/default", "") == "/x/user/*/filament and /x/user/default");
    CHECK(without_names("C:\\x\\user\\12", "") == "C:\\x\\user\\*");
    CHECK(without_names("C:\\x/user\\12", "") == "C:\\x/user\\*");
    CHECK(without_names("C:\\x\\user/12", "") == "C:\\x\\user/*");
    CHECK(without_names("/x/user/user/12", "") == "/x/user/user/*");
    CHECK(without_names("/x/superuser/12", "") == "/x/superuser/12");
}

TEST_CASE("A long line of the log takes no longer for each name in it", "[log]")
{
    std::string text, wanted;
    for (int i = 0; i < 1000000; ++i) {
        text += "/user/12";
        wanted += "/user/*";
    }
    const auto start = std::chrono::steady_clock::now();
    CHECK((without_names(text, "/data/bob") == wanted)); // in brackets: a failure does not print it
    CHECK((without_names(std::string(4000000, '@'), "") == std::string(4000000, '@')));
    CHECK((without_names(std::string(4000000, 'a') + "@example.com", "") == "*"));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20)); // it takes far less than a second
}
