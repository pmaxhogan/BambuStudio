#include <catch2/catch.hpp>

#include <cstdlib>
#include <string>

#include <boost/nowide/cstdlib.hpp>

#include "libslic3r/Utils.hpp"

using Slic3r::PathSanitizer;

// For a build with BBL_RELEASE_TO_PUBLIC=1, as all builds of the fork are. Upstream has other folder names without it.
TEST_CASE("The log masks the user id in the fork's folder and in the stock app's", "[userid]")
{
#ifdef _WIN32
    const char       *home   = boost::nowide::getenv("USERPROFILE");
    const std::string parent = "\\AppData\\Roaming\\", user = "\\user\\", sep = "\\";
#elif defined(__APPLE__)
    const char       *home   = boost::nowide::getenv("HOME");
    const std::string parent = "/Library/Application Support/", user = "/user/", sep = "/";
#else
    const char       *home   = boost::nowide::getenv("HOME");
    const std::string parent = "/.config/", user = "/user/", sep = "/";
#endif
    REQUIRE(home != nullptr);
    const std::string app    = GENERATE("Onslicer", "onslicer", "BambuStudio");
    const std::string folder = home + parent + app + user;
    CAPTURE(app);

    CHECK(PathSanitizer::sanitize(folder + "1234567890") == "**********");
    CHECK(PathSanitizer::sanitize(folder + "12") == "**");
    CHECK(PathSanitizer::sanitize(folder + "1234567890" + sep + "filament" + sep + "PLA.json") == "PLA.json");
    CHECK(PathSanitizer::sanitize(folder + "default") == "default");
#ifdef _WIN32
    CHECK(PathSanitizer::sanitize(home + parent + app + "/user/1234567890") == "**********"); // as the app puts it together
#endif
    CHECK(PathSanitizer::sanitize(home + parent + app) == app);
}
