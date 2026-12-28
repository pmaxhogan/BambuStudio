#ifndef onslicer_update_Swap_hpp_
#define onslicer_update_Swap_hpp_

// The part of an update that runs after the app has quit, in the small program onslicer-updater. It works on a copy of
// itself outside the app, because the app's own folder gets replaced.

#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace Slic3r { namespace Onslicer {

using Rename = std::function<void(const std::filesystem::path &from, const std::filesystem::path &to, std::error_code &ec)>;

// As long as there may be no app in its place, or one that does not start and cannot be replaced, a text beside it says
// where the version is that the user should take. Which one that is depends on the exchange.
enum class Exchange
{
    Update, // the version from before, which is the installed one
    Back,   // the version from before, which is in `fresh`
    Undo,   // the newer version, which is in `fresh`: the one from before was put back and does not come up
};

struct ExchangeFacts
{
    bool noted{true};  // false: the text may not be on the disk, also not after the last try
    bool moved{false}; // the installed version was moved away, or that was tried. Not set when macOS does it in one step.
    std::string still_aside; // why the other version did not get its usual name back after the exchange. Empty when it did.
};

// Exchanges two folders on the same disk. macOS does it in one step, so there is no moment without an app. Windows needs
// three renames, over <fresh>.old. When the second one fails, it and the way back are tried in turns for `patience`
// seconds. A call that finds an exchange half done goes on with it.
// Tests pass a `rename`; then macOS takes three steps too. `facts` are also there when it is left by an exception.
bool swap_folders(const std::filesystem::path &installed, const std::filesystem::path &fresh, std::string &error, double patience = 10., const Rename &rename = {}, Exchange kind = Exchange::Update, ExchangeFacts *facts = nullptr);

// That text: `which`, for example "Your version from before", is in `folder`. True when it is on the disk, as far as this
// disk can, not only in the system's memory: the computer may stop right after it. When it cannot be written, an older
// text stays as it was. The exchange goes on without it.
bool write_note(const std::filesystem::path &installed, const std::filesystem::path &folder, const std::string &which);
// Removes it when an app is there. Not removed before the next start: when a computer stopped at the wrong moment, and when
// the version in the place does not start, because its user still needs the path.
void drop_note(const std::filesystem::path &installed);

struct SwapPlan
{
    long                     pid{0};       // the app that is quitting
    int                      build{0};     // of `fresh`: what it writes into STARTED_FILE
    bool                     way_back{false}; // `fresh` is the version from before the last update
    std::filesystem::path    installed;    // what gets replaced
    std::filesystem::path    fresh;        // what replaces it. Holds the old app afterwards.
    std::filesystem::path    state;        // folder for the three files below
    std::string              program;      // the app's program before the exchange. The old app is started with it, except through `open`.
    std::vector<std::string> launch;       // starts the new app, and ends when that app ends

    // Not passed on the command line.
    double                                   quit_timeout{600.};
    double                                   lock_timeout{60.}; // other programs keep files open for a moment
    Rename                                   rename;            // for tests
    std::function<void()>                    step;              // for tests: called before and after every step, and may throw
    std::function<bool(const std::string &)> tell;              // shows a message when the user has to put something right. True: the window was up and was closed.
};

// Written by the new app when it is up: its build number. Until then the update counts as not finished. An app of
// another build that is opened in between does not count. Installed versions read and write this, so it has to stay.
extern const char STARTED_FILE[]; // "started"
// One line: "updated", or "failed: <why>". When something goes wrong, the version that was in the place before the exchange
// comes back. Where that does not work, the helper tries to write a text file and to show a message.
extern const char RESULT_FILE[]; // "result.txt"
extern const char LOG_FILE[];    // "log.txt"

// Waits for the app to quit, swaps, starts the new app. When that ends without having come up, swaps back and starts
// the old one. True when the update went through. When something unexpected happens it tries to have an app in the
// place, else to write the text beside it and to show a message; then it returns false like after every other failure. When
// the new version was up by then, the update went through all the same.
bool run_swap(const SwapPlan &plan);

// Only between an app and the helper that it copied out of itself, so this may change.
// onslicer-updater <pid> <build> <update|back> <installed> <fresh> <state> <program> <launch...>
std::vector<std::string> to_arguments(const std::string &helper, const SwapPlan &plan);
bool                     from_arguments(const std::vector<std::string> &argv, SwapPlan &plan);

// UTF-8 on every system.
std::string           path_to_utf8(const std::filesystem::path &path);
std::filesystem::path path_from_utf8(const std::string &text);

}} // namespace Slic3r::Onslicer

#endif // onslicer_update_Swap_hpp_
