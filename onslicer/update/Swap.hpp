#ifndef onslicer_update_Swap_hpp_
#define onslicer_update_Swap_hpp_

// The part of an update that runs after the app has quit, in the small program onslicer-updater. It works on a copy of
// itself outside the app, because the app's own folder gets replaced.

#include <filesystem>
#include <string>
#include <vector>

namespace Slic3r { namespace Onslicer {

// Exchanges two folders on the same disk. macOS does it in one step, so there is no moment without an app. Windows
// needs two renames; when the second fails, the first is undone. On failure both folders are as they were.
bool swap_folders(const std::filesystem::path &installed, const std::filesystem::path &fresh, std::string &error);

struct SwapPlan
{
    long                     pid{0};     // the app that is quitting
    std::filesystem::path    installed;  // what gets replaced
    std::filesystem::path    fresh;      // what replaces it. Holds the old app afterwards.
    std::filesystem::path    state;      // folder for the three files below
    std::vector<std::string> launch;     // starts the installed app, and ends when that app ends
    double                   quit_timeout{600.};
    double                   lock_timeout{60.}; // Windows: other programs keep files open for a moment
};

// Written by the new app when it is up. Until then the update counts as not finished.
extern const char STARTED_FILE[]; // "started"
// One line: "updated", or "failed: <why>". In every failure the old app is in place and started again.
extern const char RESULT_FILE[]; // "result.txt"
extern const char LOG_FILE[];    // "log.txt"

// Waits for the app to quit, swaps, starts the new app. When that ends without having come up, swaps back and starts
// the old one. True when the update went through.
bool run_swap(const SwapPlan &plan);

// onslicer-updater <pid> <installed> <fresh> <state> <launch...>
std::vector<std::string> to_arguments(const std::string &helper, const SwapPlan &plan);
bool                     from_arguments(const std::vector<std::string> &argv, SwapPlan &plan);

// UTF-8 on every system.
std::string           path_to_utf8(const std::filesystem::path &path);
std::filesystem::path path_from_utf8(const std::string &text);

}} // namespace Slic3r::Onslicer

#endif // onslicer_update_Swap_hpp_
