#ifndef onslicer_update_Update_hpp_
#define onslicer_update_Update_hpp_

// The fork updates itself from its own GitHub releases: read a small manifest, download the package for this computer,
// check it, unpack it next to the app, try whether it starts, and leave the exchange to onslicer-updater (Swap.hpp).
// This part knows no GUI. Nothing here runs without a click except check().

#include "Swap.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>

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
// Asked every 0.2 seconds while another program works. False ends that program: the user stopped the update, and `error`
// stays empty.
using GoesOn = std::function<bool()>;

CheckResult read_manifest(const std::string &json, const Feed &feed, int current_build, const std::string &platform, const std::string &os);

CheckResult check(const Feed &feed, int current_build, const Progress &progress = {});
// For a thread: what goes wrong in `work` becomes the error of the result.
CheckResult guarded_check(const std::function<CheckResult()> &work);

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
// Empties and creates it. Refuses a link and a folder that was not made here, except an empty one.
bool prepare_state_folder(const std::filesystem::path &state, std::string &error);
void remove_state_folder(const std::filesystem::path &state);
// Another copy of the app next to this one has the same folder for updates. Its name in the folder is written down, and all
// others leave the folder alone. False when that did not work: then the name is what it was.
bool claim_state_folder(const std::filesystem::path &installed);
// The name of the other copy that uses the folder. Empty when this copy may use it.
std::string other_owner(const std::filesystem::path &installed);

// Unpacks the package into "new" in this folder and returns the app folder in it.
std::optional<std::filesystem::path> unpack(const std::filesystem::path &package, const std::filesystem::path &state, std::string &error, const GoesOn &goes_on = {});

// Runs the unpacked app with --help: it is complete and this system lets it start.
bool starts(const std::filesystem::path &app, std::string &error, const GoesOn &goes_on = {});
// This system lets its helper start, too, and the helper says that it is this build. The new version needs it for its own next
// update and for the way back.
bool helper_starts(const std::filesystem::path &app, int build, std::string &error, const GoesOn &goes_on = {});

// The file of its helper names this build; nothing is started. An installed version cannot be repaired by a later release,
// so a package with another build inside than the manifest says is refused.
bool has_build(const std::filesystem::path &app, int build, std::string &error);

// Copies the helper out of the app. Only the bytes: a copy with all attributes would keep the mark of a browser download,
// and macOS could refuse to run it on its own.
bool copy_helper(const std::filesystem::path &from, const std::filesystem::path &to, std::string &error);

// For the way back: true only when the file of the kept version's helper names another build than the plan. The text there is
// the one that the helper itself answers with, and a release is checked for it. Nothing is started. `reason`, for the log,
// says why there was no clear yes: when the file does not say it, the way back goes on, and the helper brings the running
// version back when the kept one does not start.
bool is_another_build(const SwapPlan &kept, std::string &reason);

// Everything between the click and the end of the app. The version from before is still there after it: use_update()
// comes before start_helper().
std::optional<SwapPlan> prepare_update(const Feed &feed, const Release &release, const std::filesystem::path &installed, const Progress &progress, std::string &error);

// For an update that is not used after all. The version from before stays, when there is one. When a program of the update
// was started, its files stay, too, until a clean-up or the next update, see was_just_tried().
void drop_update(const std::filesystem::path &installed, const std::filesystem::path &state);
// The prepared version takes the place of the one from before, which cannot be offered any more. When that does not work,
// everything is as it was. For a way back it moves nothing, and only marks that the build that runs has just run, see
// was_just_tried(): the exchange puts it into this folder, and the next update would remove it at once.
bool use_update(SwapPlan &plan, std::string &error);

// Marks the update as tried, then calls `app` and `helper`: the programs of the new version start. When both say yes, so does this.
// Before each of them it asks whether the user wants to go on; a No leaves `error` empty.
bool try_version(const std::filesystem::path &state, const GoesOn &goes_on, const std::function<bool()> &app, const std::function<bool()> &helper, std::string &error);
// A program from the folder runs, or it is less than a minute since the last one of an update that was tried has ended: the
// system may still look at its file. The clean-up of each session and the next update ask this before they remove it. When
// nobody has seen the end, the minute begins with the first question.
bool was_just_tried(const std::filesystem::path &state);
// Only what an update that was not used, or that is installed, left beside the version from before. False when something stays.
bool clear_next(const std::filesystem::path &state);
// use_update() was stopped, or its update was not installed: what is in "new" may not be the version that the count names.
bool is_half_used(const std::filesystem::path &state, int own_build);
// When use_update() was stopped, or the helper did not install the update: the version from before gets its place and its
// count back. Not while a helper runs. False when that did not work: try again, and remove nothing until then. One try for each
// rename, because the app calls this in the thread of its window. Tests pass a `rename`.
bool settle_update(const std::filesystem::path &installed, int own_build, const Rename &rename = {});

// prepare_update() on a thread of its own, for a window that shows the progress. Always waits for the end of the thread.
class BackgroundUpdate
{
public:
    using Prepare = std::function<std::optional<SwapPlan>(const Progress &progress, std::string &error)>;
    explicit BackgroundUpdate(Prepare prepare);
    // Stops the work, and removes what it made when nobody took it.
    ~BackgroundUpdate();
    BackgroundUpdate(const BackgroundUpdate &) = delete;
    BackgroundUpdate &operator=(const BackgroundUpdate &) = delete;

    uint64_t bytes() const { return m_bytes; }
    bool     done() const { return m_done; }
    void     stop() { m_stopped = true; }
    bool     stopped() const { return m_stopped; }
    // Waits for the end. Nothing after stop(), or with a reason in `error`.
    std::optional<SwapPlan> take(std::string &error);

private:
    std::atomic<uint64_t>   m_bytes{0};
    std::atomic<bool>       m_stopped{false}, m_done{false};
    std::optional<SwapPlan> m_plan;
    std::string             m_error;
    std::thread             m_thread;
};

// How the new and the old app are started. They may have different names.
void set_launch(SwapPlan &plan, const std::vector<std::string> &app_arguments);

// Last action before the app quits. `app_arguments` are for the new app.
bool start_helper(SwapPlan plan, const std::vector<std::string> &app_arguments, std::string &error);

// The update is not done after all. report_started() of the next start returns the reason. False when it was not written.
bool give_up(const SwapPlan &plan, const std::string &reason);

// When the app quits for an update. start() starts the helper and returns nothing, or a reason why it did not. That reason,
// or UPDATE_NOT_STARTED when something unexpected happens, is told at the next start. True when the helper runs.
extern const char *const UPDATE_NOT_STARTED;
bool leave_to_helper(const SwapPlan &plan, const std::function<std::string()> &start);

// Tells a waiting helper that this build is up. False when it could not be told. Removes the text beside the app that says
// where its versions are. Leaves the reason of a failed update for report_started().
bool tell_helper(const std::filesystem::path &installed, int own_build);
// At start: does the same, and returns the reason when the last update failed, once. Leaves the folder, because the helper
// may still run and the old version may still be needed. `said` is what tell_helper() returns: when it is false, the helper
// would take this version back, so try again.
std::string report_started(const std::filesystem::path &installed, int own_build, bool *said = nullptr);
// Does the folder show that there was an update? Not when one was only prepared.
bool was_updated(const std::filesystem::path &installed, int own_build);

extern const char PREVIOUS_FILE[]; // "previous.txt"
// After an update the version before it is kept until the new one has lasted (90 seconds) in two sessions. False when that
// was not written. Then the last count is still there. Each build has a count of its own: another one begins at 0.
bool remember_previous(const std::filesystem::path &installed, int build);
// At start. The number of the build before, when it is time to offer the way back: two starts ended before they had
// lasted. Else 0.
int  session_started(const std::filesystem::path &installed, int own_build);
// The user quit before the session had lasted, or wants to keep this version: that start does not count.
void session_ended(const std::filesystem::path &installed, int own_build);
// True when the folder with the old version can go. `counted` becomes false when the session could not be counted: try again.
bool session_lasted(const std::filesystem::path &installed, int own_build, bool *counted = nullptr);
// Nothing when there is no version to go back to. The helper has to be copied, see prepare_way_back().
std::optional<SwapPlan> plan_to_go_back(const std::filesystem::path &installed, int own_build);
std::optional<SwapPlan> prepare_way_back(const std::filesystem::path &installed, int own_build, std::string &error);

}} // namespace Slic3r::Onslicer

#endif // onslicer_update_Update_hpp_
