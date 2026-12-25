#ifndef onslicer_update_Update_hpp_
#define onslicer_update_Update_hpp_

// The fork updates itself from its own GitHub releases: read a small manifest, download the package for this computer,
// check it, unpack it next to the app, try whether it starts, and leave the exchange to onslicer-updater (Swap.hpp).
// This part knows no GUI. Nothing here runs without a click except check().

#include "Swap.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace Slic3r { namespace Onslicer {

// The number CI gives a release build. 0 in every other build, and then no update is offered.
int build_number();

struct Feed
{
    std::string manifest_url;
    std::string package_prefix;     // a package must come from below this address
    bool        allow_http{false};  // only for a test server on this computer
};
// The releases of the fork. A build with ONSLICER_TEST_FEED (never a release) asks a server on this computer.
Feed release_feed();

struct Release
{
    int         build{0};
    std::string version;
    std::string tag;
    std::string published_at;
    std::string notes; // Markdown, at most 8 KB
    std::string notes_url;
    std::string package_url;
    uint64_t    size{0};
    std::string sha256; // lower case
};

// "macos-arm64", "windows-x64", ... : the key in the manifest
std::string platform_key();
std::string os_version();

struct CheckResult
{
    std::optional<Release> release; // newer than this build, and made for this computer
    std::string            error;   // the check itself failed. Empty when there is just nothing newer.
};
// False stops the transfer.
using Progress = std::function<bool(uint64_t done, uint64_t total)>;

CheckResult read_manifest(const std::string &json, const Feed &feed, int current_build, const std::string &platform, const std::string &os);

CheckResult check(const Feed &feed, int current_build, const Progress &progress = {});

// Up to `limit` bytes.
bool fetch_text(const Feed &feed, const std::string &url, size_t limit, std::string &out, std::string &error, const Progress &progress = {}, long *http_status = nullptr);
// The file has the right size and checksum, or it is not there.
bool download(const Feed &feed, const Release &release, const std::filesystem::path &file, const Progress &progress, std::string &error);

// Where this app is installed: the .app folder on macOS, the folder of the .exe on Windows. Empty when `program` is not
// in such a place.
std::filesystem::path installed_app(const std::string &program);

enum class InstallProblem { None, NotPackaged, Translocated, ReadOnly };
// Can the app at this place be replaced?
InstallProblem install_problem(const std::filesystem::path &installed);

// <folder of the app>/.onslicer-update. On the same disk as the app, because the exchange is a rename. Holds everything
// an update needs, and the old app until the new one has come up.
std::filesystem::path state_folder(const std::filesystem::path &installed);
// Empties and creates it. Refuses a folder that was not made here.
bool prepare_state_folder(const std::filesystem::path &state, std::string &error);
void remove_state_folder(const std::filesystem::path &state);

// Unpacks the package into state/new and returns the app folder in it.
std::optional<std::filesystem::path> unpack(const std::filesystem::path &package, const std::filesystem::path &state, std::string &error);

// Runs the unpacked app with --help: it is complete and this system lets it start.
bool starts(const std::filesystem::path &app, std::string &error);

// Windows: what the user keeps in the app's folder would leave with the old app. Names of such files, else empty.
std::string foreign_files(const std::filesystem::path &installed, const std::filesystem::path &fresh);

// Copies the helper out of the app. Only the bytes: a copy with all attributes would keep the mark of a browser download,
// and macOS could refuse to run it on its own.
bool copy_helper(const std::filesystem::path &from, const std::filesystem::path &to, std::string &error);

// Everything between the click and the restart. The plan is ready for start_helper().
std::optional<SwapPlan> prepare_update(const Feed &feed, const Release &release, const std::filesystem::path &installed, const Progress &progress, std::string &error);

// Last action before the app quits. `app_arguments` are for the new app.
bool start_helper(SwapPlan plan, const std::vector<std::string> &app_arguments, std::string &error);

// At start: tells a waiting helper that this version is up. Returns the reason when the last update failed. Leaves the
// folder, because the helper may still run: remove_state_folder() a while later.
std::string report_started(const std::filesystem::path &installed);

}} // namespace Slic3r::Onslicer

#endif // onslicer_update_Update_hpp_
