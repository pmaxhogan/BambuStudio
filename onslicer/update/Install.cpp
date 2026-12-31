#include "Update.hpp"
#include "../process/Guard.hpp"

#include "../process/Process.hpp"
#include "FileList.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace Slic3r { namespace Onslicer {

namespace fs = std::filesystem;

namespace {

// In a folder made by prepare_state_folder(). Nothing without it is ever deleted.
const char OWNER_FILE[] = "onslicer-update.txt";
// Which app next to it uses the folder. One line, the name of the app's folder.
const char APP_FILE[] = "app.txt";

#ifdef _WIN32
const char HELPER[] = "onslicer-updater.exe";
#else
const char HELPER[] = "onslicer-updater";
#endif

fs::path helper_in(const fs::path &app)
{
#ifdef __APPLE__
    return app / "Contents" / "MacOS" / HELPER;
#else
    return app / HELPER;
#endif
}

// The program in the app folder: same name as the running one, else the only candidate. Release and test builds have
// different names.
fs::path program_in(const fs::path &app)
{
    const fs::path  own = path_from_utf8(this_program()).filename();
    std::error_code ec;
#ifdef __APPLE__
    const fs::path folder = app / "Contents" / "MacOS";
#else
    const fs::path folder = app;
#endif
    if (fs::is_regular_file(folder / own, ec))
        return folder / own;
    std::vector<fs::path> found;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (path_to_utf8(it->path().filename()).rfind("onslicer-", 0) == 0 || !it->is_regular_file(ec)) continue; // the helper and the command line tool
#ifdef _WIN32
        if (it->path().filename() != "onslicer.exe" && it->path().filename() != "bambu-studio.exe") continue;
#endif
        found.push_back(it->path());
    }
    return found.size() == 1 ? found.front() : fs::path();
}

// Programs started meanwhile inherit this: when a library is missing they end with an error code. Otherwise Windows shows a
// window and waits for a click.
struct NoErrorWindows
{
#ifdef _WIN32
    UINT before = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    ~NoErrorWindows() { SetErrorMode(before); }
#else
    NoErrorWindows() {}
#endif
};

// Does a link in the app lead out of it?
bool leads_out(const fs::path &app)
{
    std::error_code ec;
    for (fs::recursive_directory_iterator it(app, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_symlink(ec)) continue;
        const fs::path to       = fs::read_symlink(it->path(), ec);
        const fs::path relative = (it->path().parent_path() / to).lexically_normal().lexically_relative(app.lexically_normal());
        if (ec || to.is_absolute() || relative.empty() || *relative.begin() == "..") return true;
    }
    return bool(ec);
}

// The user stopped the update. A No stays a No.
bool is_stopped(const GoesOn &goes_on) { return goes_on && !goes_on(); }

bool ignored(const fs::path &name) { return name == "__MACOSX" || name == ".DS_Store" || name == "Thumbs.db" || name == "desktop.ini"; }

} // namespace

std::string platform_key()
{
#if defined(__APPLE__)
    std::string key = "macos-";
#elif defined(_WIN32)
    std::string key = "windows-";
#else
    std::string key = "linux-";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    return key + "arm64";
#else
    return key + "x64";
#endif
}

std::string os_version()
{
#if defined(__APPLE__)
    char   text[64] = "";
    size_t size     = sizeof(text) - 1;
    return sysctlbyname("kern.osproductversion", text, &size, nullptr, 0) == 0 ? std::string(text) : std::string();
#elif defined(_WIN32)
    // GetVersionEx() tells programs without a matching manifest an older version.
    using Function = LONG(WINAPI *)(OSVERSIONINFOW *);
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    const auto function = reinterpret_cast<Function>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    if (!function || function(&info) != 0) return {};
    return std::to_string(info.dwMajorVersion) + "." + std::to_string(info.dwMinorVersion) + "." + std::to_string(info.dwBuildNumber);
#else
    return {};
#endif
}

fs::path installed_app(const std::string &program)
{
    const fs::path path = path_from_utf8(program);
#ifdef __APPLE__
    const fs::path app = path.parent_path().parent_path().parent_path();
    return path.parent_path().filename() == "MacOS" && app.extension() == ".app" ? app : fs::path();
#else
    return path.parent_path();
#endif
}

InstallProblem install_problem(const fs::path &installed)
{
    std::error_code ec;
    if (installed.empty() || !fs::is_regular_file(helper_in(installed), ec))
        return InstallProblem::NotPackaged;
#ifdef __APPLE__
    // macOS runs a downloaded app that was never moved from a read-only copy somewhere else.
    if (path_to_utf8(installed).find("/AppTranslocation/") != std::string::npos)
        return InstallProblem::Translocated;
#endif
#ifdef _WIN32
    // access() says nothing about permissions there. Try it.
    const fs::path probe = installed.parent_path() / (".onslicer-write-test-" + std::to_string(this_process()));
    const bool     ok    = fs::create_directory(probe, ec) && !ec;
    fs::remove(probe, ec);
    return ok && installed.has_relative_path() ? InstallProblem::None : InstallProblem::ReadOnly;
#else
    return access(installed.parent_path().c_str(), W_OK) == 0 && access(installed.c_str(), W_OK) == 0 ? InstallProblem::None : InstallProblem::ReadOnly;
#endif
}

fs::path state_folder(const fs::path &installed) { return installed.parent_path() / ".onslicer-update"; }

// Made here, or empty: a removal that was stopped at the very end leaves that. Not a link to such a folder.
static bool is_ours(const fs::path &state)
{
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(state, ec)) && (fs::is_regular_file(state / OWNER_FILE, ec) || fs::is_empty(state, ec));
}

// use_update() moves the version from before to "old". This is a copy of its count, and in the second line the build that is
// to be installed: when another one runs, what is in "new" may not be the version that the count names.
static const char OLD_COUNT[] = "old.txt";

// All but the owner file, so that what an interrupted removal leaves can still be recognized.
static bool empty_state_folder(const fs::path &state)
{
    std::error_code ec;
    // First: they say that the versions are whole. A removal can be stopped.
    for (const char *file : { OLD_COUNT, PREVIOUS_FILE })
        if (fs::remove(state / file, ec); ec) return false;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(state, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename() != OWNER_FILE) entries.push_back(it->path());
    bool all = !ec;
    for (const fs::path &entry : entries) {
        fs::remove_all(entry, ec);
        all = all && !ec;
    }
    return all;
}

void remove_state_folder(const fs::path &state)
{
    std::error_code ec;
    if (is_ours(state) && empty_state_folder(state)) fs::remove_all(state, ec);
}

// Nobody else may change the new version between the check and the exchange.
static void only_for_owner(const fs::path &state)
{
#ifdef _WIN32
    SetFileAttributesW(state.c_str(), FILE_ATTRIBUTE_HIDDEN);
#else
    std::error_code ec;
    fs::permissions(state, fs::perms::owner_all, ec);
#endif
}

bool prepare_state_folder(const fs::path &state, std::string &error)
{
    std::error_code ec;
    // An existing folder is used again. Windows may refuse to make one right after one with the same name was removed.
    if (is_ours(state)) {
        if (!empty_state_folder(state)) {
            error = path_to_utf8(state) + " cannot be emptied";
            return false;
        }
    } else if (fs::exists(fs::symlink_status(state, ec))) {
        error = path_to_utf8(state) + " is in the way";
        return false;
    } else if (!fs::create_directory(state, ec)) {
        error = "the folder of the app cannot be written";
        return false;
    }
    if (!(std::ofstream(state / OWNER_FILE, std::ios::binary) << "Made by the app's updater. Removed after the update.\n")) {
        error = "the folder of the app cannot be written";
        return false;
    }
    only_for_owner(state);
    return true;
}

static bool write_line(const fs::path &file, const std::string &line)
{
    std::ofstream out(file, std::ios::binary);
    out << line << "\n";
    out.close();
    return bool(out);
}

static std::string first_line(const fs::path &file)
{
    std::string   line;
    std::ifstream in(file, std::ios::binary);
    std::getline(in, line);
    return line;
}

// In one step: without a name the folder would belong to everybody.
bool claim_state_folder(const fs::path &installed)
{
    const fs::path    file = state_folder(installed) / APP_FILE, next = state_folder(installed) / "app.new";
    const std::string name = path_to_utf8(installed.filename());
    std::error_code   ec;
    if (first_line(file) == name) return true;
    if (!write_line(next, name)) return false;
    fs::rename(next, file, ec);
    return !ec;
}

// Stopped between the two renames of swap_folders(): the app is not in its place, and both of its versions are here.
static bool half_swapped(const fs::path &state)
{
    std::error_code ec;
    for (fs::directory_iterator it(state / "new", ec), end; !ec && it != end; it.increment(ec)) {
        fs::path aside = it->path();
        aside += ".old";
        std::error_code none;
        if (fs::exists(fs::symlink_status(aside, none))) return true;
    }
    return false;
}

std::string other_owner(const fs::path &installed)
{
    const fs::path state = state_folder(installed);
    std::string    name;
    std::ifstream  in(state / APP_FILE, std::ios::binary);
    std::getline(in, name);
    const fs::path owner = path_from_utf8(name);
    // Without a name it is from a version that did not write one.
    if (name.empty() || owner != owner.filename() || owner == installed.filename()) return {};
    std::error_code ec;
    const fs::path  place = installed.parent_path() / owner;
    // The same folder with another spelling, or an app that was renamed or deleted since.
    if (fs::exists(place, ec) ? fs::equivalent(place, installed, ec) : !half_swapped(state)) return {};
    return name;
}

// Like wait(), but nothing also when the user does not want to go on. It looks for that at once and then every 0.2 seconds.
// Whoever calls it ends the program then.
static std::optional<int> wait_while(ChildProcess &program, double seconds, const GoesOn &goes_on)
{
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);;) {
        if (is_stopped(goes_on)) return std::nullopt;
        if (const std::optional<int> code = program.wait(std::min(seconds, 0.2))) return code;
        if (std::chrono::steady_clock::now() >= end) return std::nullopt;
    }
}

std::optional<fs::path> unpack(const fs::path &package, const fs::path &state, std::string &error, const GoesOn &goes_on)
{
    std::error_code ec;
    const fs::path  into = state / "new";
    fs::remove_all(into, ec);
    if (!fs::create_directory(into, ec)) {
        error = "the disk cannot be written";
        return std::nullopt;
    }
    ChildProcess tool;
#if defined(__APPLE__)
    // Keeps links, permissions and the signature.
    const bool started = tool.start({ "/usr/bin/ditto", "-x", "-k", path_to_utf8(package), path_to_utf8(into) }, error);
#elif defined(_WIN32)
    wchar_t        system[MAX_PATH] = L"";
    GetSystemDirectoryW(system, MAX_PATH);
    const bool started = tool.start({ path_to_utf8(fs::path(system) / "tar.exe"), "-xf", path_to_utf8(package), "-C", path_to_utf8(into) }, error, {}, true);
#else
    const bool started = tool.start({ "/usr/bin/unzip", "-q", path_to_utf8(package), "-d", path_to_utf8(into) }, error);
#endif
    if (!started)
        return std::nullopt;
    const std::optional<int> code = wait_while(tool, 600., goes_on);
    if (code.value_or(-1) != 0) {
        tool.kill();
        tool.wait(2.); // it writes into the folder that is removed next
        error = !code && is_stopped(goes_on) ? "" : "the package could not be unpacked";
        return std::nullopt;
    }
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(into, ec), end; !ec && it != end; it.increment(ec))
        if (!ignored(it->path().filename())) entries.push_back(it->path());
    if (entries.size() != 1 || !fs::is_directory(fs::symlink_status(entries.front(), ec)) || !fs::is_regular_file(helper_in(entries.front()), ec)) {
        error = "the package does not contain the app";
        return std::nullopt;
    }
    if (leads_out(entries.front())) {
        error = "the package has a link that leads out of the app";
        return std::nullopt;
    }
    return entries.front();
}

// Starts one of the programs of the new version and returns the code with which it ends. Nothing with a reason in `error`: it
// was not started. Nothing without one: it was killed after that time, or because the user stopped the update. This waits up
// to 2 seconds for its end, and runs_in() looks for it after that.
static std::vector<ChildProcess> &not_ended();
static std::optional<int> try_program(const std::vector<std::string> &command, const fs::path &folder, double seconds, std::string &error, const GoesOn &goes_on)
{
    const NoErrorWindows quiet;
    ChildProcess         trial;
    error.clear();
    if (!trial.start(command, error, path_to_utf8(folder), true)) {
        if (error.empty()) error = "no reason is known";
        return std::nullopt;
    }
    const std::optional<int> code = wait_while(trial, seconds, goes_on);
    if (!code) {
        trial.kill();
        if (!trial.wait(2.)) not_ended().push_back(std::move(trial));
    }
    return code;
}

// Three words for three cases: it ended with a code, the system did not start it, it did not end in time.
static std::string why_not(const std::string &program, const std::optional<int> &code, const std::string &reason, const std::string &time)
{
    if (code) return program + " does not work on this computer (code " + std::to_string(*code) + ")";
    if (!reason.empty()) return program + " does not start on this computer (" + reason + ")";
    return program + " did not answer within " + time;
}

bool starts(const fs::path &app, std::string &error, const GoesOn &goes_on)
{
#ifdef __APPLE__
    ChildProcess verify;
    if (!verify.start({ "/usr/bin/codesign", "--verify", "--deep", path_to_utf8(app) }, error)) {
        error = "the new version could not be checked (" + error + ")";
        return false;
    }
    const std::optional<int> checked = wait_while(verify, 300., goes_on);
    if (!checked) {
        verify.kill();
        verify.wait(2.);
    }
    if (!checked && is_stopped(goes_on)) {
        error.clear();
        return false;
    }
    if (checked.value_or(-1) != 0) { // 1: the check failed, see "man codesign". Also without a signature.
        error = !checked ? "the new version could not be checked within five minutes" : *checked == 1 ? "the new version did not pass the signature check of macOS" : "the new version could not be checked (code " + std::to_string(*checked) + ")";
        return false;
    }
#endif
    const fs::path program = program_in(app);
    if (program.empty()) {
        error = "the package does not contain the app";
        return false;
    }
    const std::optional<int> code = try_program({ path_to_utf8(program), "--help" }, app.parent_path(), 180., error, goes_on);
    if (code.value_or(-1) == 0) return true;
    if (!code && error.empty() && is_stopped(goes_on)) return false;
    error = why_not("the new version", code, error, "three minutes");
    return false;
}

bool helper_starts(const fs::path &app, int build, std::string &error, const GoesOn &goes_on)
{
    const std::optional<int> code = try_program({ path_to_utf8(helper_in(app)), "--is-build", std::to_string(build) }, app.parent_path(), 60., error, goes_on);
    if (code.value_or(-1) == 0) return true;
    if (!code && error.empty() && is_stopped(goes_on)) return false;
    // Also for 1, "another build" in helper.cpp: has_build() has just found this build in its file.
    error = why_not("the update helper of the new version", code, error, "a minute");
    return false;
}

// The build in the file of a helper: "onslicer-updater <version> build <number>" and the end of the line, see helper.cpp.
// Nothing when the file does not say it, or says two different ones. onslicer/ci/check-package.py holds the same rule.
static std::optional<int> build_in_file(const fs::path &helper)
{
    const std::string name = "onslicer-updater ", word = " build ";
    std::error_code   ec;
    if (!fs::is_regular_file(helper, ec) || fs::file_size(helper, ec) > (64 << 20) || ec) return std::nullopt; // not the helper
    std::ifstream     in(helper, std::ios::binary);
    std::stringstream all;
    all << in.rdbuf();
    const std::string  bytes = all.str();
    std::optional<int> found;
    for (size_t at = bytes.find(name); at != std::string::npos; at = bytes.find(name, at + 1)) {
        const std::string text = bytes.substr(at + name.size(), 100), line = text.substr(0, text.find('\n'));
        const size_t      from = line.find(word);
        if (line.size() == text.size() || from == std::string::npos) continue; // no end of the line
        const std::string number = line.substr(from + word.size());
        if (number.empty() || number.size() > 9 || number.find_first_not_of("0123456789") != std::string::npos) continue;
        const int build = std::atoi(number.c_str());
        if (found && *found != build) return std::nullopt;
        found = build;
    }
    return found;
}

bool has_build(const fs::path &app, int build, std::string &error)
{
    const std::optional<int> found = build_in_file(helper_in(app));
    if (found == build) return true;
    error = found ? "the package does not contain build " + std::to_string(build) : std::string("the build of the new version cannot be read from its file");
    return false;
}

bool copy_helper(const fs::path &from, const fs::path &to, std::string &error)
{
    std::error_code ec;
    fs::remove(to, ec); // a new file, not another program in the old one
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    out << in.rdbuf();
    out.close();
    if (in && out) fs::permissions(to, fs::perms::owner_all, ec);
    if (in && out && !ec) return true;
    error = "the update helper could not be copied";
    return false;
}

bool is_another_build(const SwapPlan &kept, std::string &reason)
{
    std::optional<int> build;
    guarded("reading the build of the kept version", [&] { build = build_in_file(helper_in(kept.fresh)); });
    reason = !build ? "it cannot be read from its file" : *build != kept.build ? "it is build " + std::to_string(*build) : std::string();
    return build && *build != kept.build;
}

// In "next" from the moment when a program in it is started.
static const char TRIED[] = "tried.txt";

// Where the next version is made ready, so that the version from before stays in "new" until it is replaced.
static fs::path next_in(const fs::path &state) { return state / "next"; }

// The mark: "begun <time>" before the first start, "ended <time>" when all these programs were seen to end. The time is in
// seconds and in the text, because a disk can have another clock.
static long long now_in_seconds() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
static bool write_mark(const fs::path &state, const char *word) { return write_line(next_in(state) / TRIED, word + (" " + std::to_string(now_in_seconds()))); }

// A tried program that did not end in time. The list of processes may not name it any more while the system still ends it.
static std::vector<ChildProcess> &not_ended()
{
    static std::vector<ChildProcess> programs;
    return programs;
}

// Where the disk takes no mark: when this app first saw that nothing runs any more.
static std::optional<std::chrono::steady_clock::time_point> own_minute;

static bool runs_in(const fs::path &state)
{
    std::vector<ChildProcess> &tried = not_ended();
    tried.erase(std::remove_if(tried.begin(), tried.end(), [](ChildProcess &program) { return program.poll().has_value(); }), tried.end());
    if (tried.empty() && processes_in(path_to_utf8(state)).empty()) return false;
    own_minute.reset();
    // It was started again after the trial, so nobody knows its end yet.
    if (first_line(next_in(state) / TRIED).rfind("ended ", 0) == 0) write_mark(state, "begun");
    return true;
}

bool was_just_tried(const fs::path &state)
{
    if (runs_in(state)) return true;
    std::error_code ec;
    const fs::path  tried = next_in(state) / TRIED;
    if (!fs::exists(tried, ec) && !ec) return false; // no program was started
    std::ifstream   file(tried, std::ios::binary);
    std::string     line, word;
    const bool      whole = std::getline(file, line) && !file.eof(); // else its number may be cut off
    long long       time  = 0;
    const long long now   = now_in_seconds();
    file.close();
    std::istringstream in(line);
    if (whole && in >> word >> time && word == "ended" && time >= 0 && time <= now) return now - time <= 60; // too early when the clock is set forward
    // Nobody has seen the end: the app was ended during the trial, or the clock was set back. A minute from now.
    if (write_mark(state, "ended")) {
        own_minute.reset();
        return true;
    }
    // The disk may be full, and only a removal helps. So it does not wait for the mark.
    const auto time_now = std::chrono::steady_clock::now();
    if (!own_minute) own_minute = time_now;
    if (time_now - *own_minute <= std::chrono::seconds(60)) return true;
    own_minute.reset();
    return false;
}

bool try_version(const fs::path &state, const GoesOn &goes_on, const std::function<bool()> &app, const std::function<bool()> &helper, std::string &error)
{
    if (!goes_on()) return false; // before the mark: nothing was started
    if (!write_mark(state, "begun")) { // it would not hold the clean-up
        std::error_code ec;
        fs::remove(next_in(state) / TRIED, ec);
        error = "the disk cannot be written";
        return false;
    }
    own_minute.reset();
    const bool good = app() && goes_on() && helper();
    // Else, and after an exception, the minute begins when somebody sees that nothing runs any more.
    if (!runs_in(state)) write_mark(state, "ended");
    return good;
}

bool clear_next(const fs::path &state)
{
    if (!is_ours(state)) return false;
    std::error_code ec, old;
    fs::remove(state / OLD_COUNT, ec); // first: it says that what is in "old" is whole
    if (ec) return false;
    fs::remove_all(next_in(state), ec);
    fs::remove_all(state / "old", old);
    return !ec && !old;
}

// The build in a count, or 0. The numbers after it change with every start.
static int counted_build(const fs::path &file) { return std::atoi(first_line(file).c_str()); }

bool is_half_used(const fs::path &state, int own_build)
{
    std::error_code ec;
    std::string     kept, next;
    std::ifstream   in(state / OLD_COUNT, std::ios::binary);
    std::getline(in, kept);
    std::getline(in, next);
    return std::atoi(kept.c_str()) > 0 && std::atoi(next.c_str()) != own_build && fs::is_directory(state / "old", ec);
}

bool settle_update(const fs::path &installed, int own_build, const Rename &rename)
{
    const fs::path  state = state_folder(installed), place = state / "new", next = next_in(state), written = state / "previous.new";
    const Rename    move = rename ? rename : Rename([](const fs::path &from, const fs::path &to, std::error_code &failed) { fs::rename(from, to, failed); });
    std::error_code ec, none;
    if (installed.empty() || !is_ours(state) || !other_owner(installed).empty() || !is_half_used(state, own_build)) return true;
    // In this order, so that it can be done again after a stop at any place.
    if (fs::exists(fs::symlink_status(place, none))) {
        fs::remove_all(next, ec);
        if (!ec) move(place, next, ec);
        if (ec) return false;
    }
    if (counted_build(state / PREVIOUS_FILE) != counted_build(state / OLD_COUNT)) {
        if (!write_line(written, first_line(state / OLD_COUNT))) return false;
        move(written, state / PREVIOUS_FILE, ec);
        if (ec) return false;
    }
    move(state / "old", place, ec);
    return !ec;
}

void drop_update(const fs::path &installed, const fs::path &state)
{
    if (is_half_used(state, build_number())) return; // the version from before is in there. settle_update() comes later.
    const bool      kept = bool(plan_to_go_back(installed, build_number()));
    std::error_code ec;
    if (is_ours(state) && fs::exists(next_in(state) / TRIED, ec)) {
        if (!kept) fs::remove(state / APP_FILE, ec); // nothing is kept, so another copy of the app may use the folder
    } else if (kept)
        clear_next(state);
    else
        remove_state_folder(state);
}

// Another program can hold a file of a new folder for a moment, for example a virus scanner. The app is quitting, so not long.
static bool move_folder(const SwapPlan &plan, const fs::path &from, const fs::path &to, std::string &error)
{
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);; sleep_seconds(0.1)) {
        std::error_code ec;
        if (plan.rename) plan.rename(from, to, ec);
        else fs::rename(from, to, ec);
        if (!ec) return true;
        if (std::chrono::steady_clock::now() >= end) {
            error += "; " + ec.message();
            return false;
        }
    }
}

bool use_update(SwapPlan &plan, std::string &error)
{
    std::error_code ec, none;
    if (plan.way_back) {
        // The build that runs has not ended yet, and will be in the folder then. So its files stay for the minute, too. Without
        // the mark, for example on a full disk, the way back goes on all the same.
        fs::create_directory(next_in(plan.state), ec);
        write_mark(plan.state, "begun");
        return true;
    }
    const fs::path next = next_in(plan.state) / "new", place = plan.state / "new", old = plan.state / "old";
    error = "the prepared version could not be put in its place";
    fs::remove(plan.state / OLD_COUNT, ec); // first: it says that what is in "old" is whole
    if (!ec) fs::remove_all(old, ec);
    if (ec || !fs::is_directory(next, none)) return false;
    const bool kept = fs::exists(fs::symlink_status(place, none));
    if (kept && !(write_line(plan.state / OLD_COUNT, first_line(plan.state / PREVIOUS_FILE) + "\n" + std::to_string(plan.build)) && move_folder(plan, place, old, error))) return false;
    if (move_folder(plan, next, place, error)) {
        if (remember_previous(plan.installed, build_number())) {
            plan.fresh = place / plan.fresh.filename();
            error.clear();
            return true; // "old" stays until settle_update() knows whether the update was installed
        }
        error += "; the build that runs could not be written down";
        move_folder(plan, place, next, error);
    }
    if (kept) move_folder(plan, old, place, error);
    return false;
}

// A helper that is still there works with these folders, and copy_helper() would remove its file.
static bool is_in_use(const fs::path &state, std::string &error)
{
    if (!runs_in(state)) return false;
    error = "a program still runs from the folder for updates. If it does not end by itself, restart the computer.";
    return true;
}

std::optional<SwapPlan> prepare_update(const Feed &feed, const Release &release, const fs::path &installed, const Progress &progress, std::string &error)
{
    std::error_code ec;
    const fs::path  state = state_folder(installed);
    if (install_problem(installed) != InstallProblem::None) {
        error = "the app cannot be replaced where it is";
        return std::nullopt;
    }
    // Asked before the download, and by the helper again right before the exchange.
    if (error = why_not_replaceable(installed); !error.empty())
        return std::nullopt;
    if (const std::string other = other_owner(installed); !other.empty()) {
        if (half_swapped(state))
            error = "an update of \"" + other + "\" in the same folder was interrupted. Both of its versions are in " + path_to_utf8(state / "new") + ". Move one of them back first, or move this copy to another folder.";
        else
            error = "another copy of the app in the same folder, \"" + other + "\", still keeps its version from before the last update. Use that copy two times for two minutes, or move this copy to another folder.";
        return std::nullopt;
    }
    if (is_in_use(state, error)) return std::nullopt;
    for (; was_just_tried(state); sleep_seconds(0.2)) // what follows removes it
        if (progress && !progress(0, release.size)) return std::nullopt;
    if (!settle_update(installed, build_number())) {
        error = "the folder of the app cannot be written";
        return std::nullopt;
    }
    if (is_ours(state) && plan_to_go_back(installed, build_number())) {
        if (!clear_next(state)) {
            error = path_to_utf8(state) + " cannot be emptied";
            return std::nullopt;
        }
        only_for_owner(state);
    } else if (!prepare_state_folder(state, error))
        return std::nullopt;
    // On every way out without a plan, also by an exception.
    struct Folder
    {
        const fs::path &installed, &state;
        bool            used{false};
        ~Folder() { if (!used) guarded("removing an update that did not get ready", [this] { drop_update(installed, state); }); }
    } folder{ installed, state };
    if (!claim_state_folder(installed)) {
        error = "the folder of the app cannot be written";
        return std::nullopt;
    }
    std::optional<SwapPlan> result = [&]() -> std::optional<SwapPlan> {
        const fs::space_info space = fs::space(state, ec);
        if (!ec && space.available < release.size * 5) { // the package, and the app unpacked
            error = "there is not enough space on the disk";
            return std::nullopt;
        }
        const fs::path next = next_in(state), package = next / "package.zip";
        if (!fs::create_directory(next, ec)) {
            error = "the disk cannot be written";
            return std::nullopt;
        }
        if (!download(feed, release, package, progress, error))
            return std::nullopt;
        const auto goes_on = [&] { return !progress || progress(release.size, release.size); };
        const std::optional<fs::path> fresh = unpack(package, next, error, goes_on);
        fs::remove(package, ec);
        if (!fresh || !has_build(*fresh, release.build, error))
            return std::nullopt;
        if (!try_version(state, goes_on, [&] { return starts(*fresh, error, goes_on); }, [&] { return helper_starts(*fresh, release.build, error, goes_on); }, error))
            return std::nullopt;
        // With a wrong list it could never be updated again.
        if (error = why_not_replaceable(*fresh); !error.empty()) {
            error = "the package is not complete: " + error;
            return std::nullopt;
        }
        // Its own copy, outside both apps. From the running version, which is known to work.
        if (!copy_helper(helper_in(installed), state / HELPER, error))
            return std::nullopt;
        SwapPlan plan;
        plan.build     = release.build;
        plan.installed = installed;
        plan.fresh     = *fresh;
        plan.state     = state;
        return plan;
    }();
    folder.used = result.has_value();
    return result;
}

std::optional<SwapPlan> prepare_way_back(const fs::path &installed, int own_build, std::string &error)
{
    std::optional<SwapPlan> plan = plan_to_go_back(installed, own_build);
    if (!plan)
        error = "the version from before is not there any more";
    else if (is_in_use(plan->state, error))
        plan.reset();
    // The helper that is there belongs to the version before and may want other arguments.
    else if (error = why_not_replaceable(installed); !error.empty() || !copy_helper(helper_in(installed), plan->state / HELPER, error))
        plan.reset();
    else if (!claim_state_folder(installed)) { // it may be the folder of a copy that was renamed. What is kept from now on is not.
        error = "the folder of the app cannot be written";
        plan.reset();
    }
    return plan;
}

void set_launch(SwapPlan &plan, const std::vector<std::string> &app_arguments)
{
#ifdef __APPLE__
    // -n: without it the system may find the app that just quit and open nothing.
    plan.launch = { "/usr/bin/open", "-n", "-W", path_to_utf8(plan.installed) };
    if (!app_arguments.empty()) plan.launch.push_back("--args");
#else
    plan.launch = { path_to_utf8(plan.installed / program_in(plan.fresh).filename()) };
#endif
    plan.program = path_to_utf8(program_in(plan.installed));
    plan.launch.insert(plan.launch.end(), app_arguments.begin(), app_arguments.end());
}

bool start_helper(SwapPlan plan, const std::vector<std::string> &app_arguments, std::string &error)
{
    plan.pid = this_process();
    set_launch(plan, app_arguments);
    return ChildProcess().start(to_arguments(path_to_utf8(plan.state / HELPER), plan), error, path_to_utf8(plan.state), true);
}

bool give_up(const SwapPlan &plan, const std::string &reason) { return write_line(plan.state / RESULT_FILE, "failed: " + reason); }

const char *const UPDATE_NOT_STARTED = "The update could not be started when the app quit.";

bool leave_to_helper(const SwapPlan &plan, const std::function<std::string()> &start)
{
    std::string reason = UPDATE_NOT_STARTED;
    guarded("starting the update helper", [&] { reason = start(); });
    if (reason.empty()) return true;
    guarded("the note for the next start", [&] {
        if (!give_up(plan, reason)) throw std::runtime_error("the file cannot be written");
    });
    return false;
}

bool tell_helper(const fs::path &installed, int own_build)
{
    if (installed.empty()) return false; // where it is waiting is not known
    drop_note(installed);
    const fs::path  state = state_folder(installed);
    std::error_code ec;
    if (!fs::is_regular_file(state / OWNER_FILE, ec) || !other_owner(installed).empty() || !first_line(state / RESULT_FILE).empty())
        return true; // nobody waits
    return write_line(state / STARTED_FILE, std::to_string(own_build));
}

std::string report_started(const fs::path &installed, int own_build, bool *said)
{
    if (said) *said = false;
    const fs::path  state = state_folder(installed);
    std::error_code ec;
    const bool told = tell_helper(installed, own_build);
    if (said) *said = told;
    if (installed.empty() || !fs::is_regular_file(state / OWNER_FILE, ec) || !other_owner(installed).empty())
        return {};
    const std::string result = first_line(state / RESULT_FILE);
    if (result.empty())
        return {};
    const std::string word   = "failed: ";
    const bool        failed = result.rfind(word, 0) == 0;
    // The helper ran a moment ago, and perhaps the new version, which it took back. So their files stay for the minute, too.
    if (result != "updated") write_mark(state, runs_in(state) ? "begun" : "ended");
    // Taken, so that it is told once.
    fs::remove(state / RESULT_FILE, ec);
    return failed ? result.substr(word.size()) : std::string();
}

}} // namespace Slic3r::Onslicer
