#include "Update.hpp"

#include "../process/Process.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>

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
        if (it->path().filename() == HELPER || !it->is_regular_file(ec)) continue;
#ifdef _WIN32
        if (it->path().filename() != "onslicer.exe" && it->path().filename() != "bambu-studio.exe") continue;
#endif
        found.push_back(it->path());
    }
    return found.size() == 1 ? found.front() : fs::path();
}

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

void remove_state_folder(const fs::path &state)
{
    std::error_code ec;
    if (!fs::is_regular_file(state / OWNER_FILE, ec))
        return;
    // The owner file last: what an interrupted removal leaves can still be recognized.
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(state, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename() != OWNER_FILE) entries.push_back(it->path());
    bool all = !ec;
    for (const fs::path &entry : entries) {
        fs::remove_all(entry, ec);
        all = all && !ec;
    }
    if (all) fs::remove_all(state, ec);
}

bool prepare_state_folder(const fs::path &state, std::string &error)
{
    std::error_code ec;
    remove_state_folder(state);
    if (fs::exists(fs::symlink_status(state, ec))) {
        error = path_to_utf8(state) + " is in the way";
        return false;
    }
    if (!fs::create_directory(state, ec) || !(std::ofstream(state / OWNER_FILE) << "Made by the app's updater. Removed after the update.\n")) {
        error = "the folder of the app cannot be written";
        return false;
    }
#ifdef _WIN32
    SetFileAttributesW(state.c_str(), FILE_ATTRIBUTE_HIDDEN);
#else
    // Nobody else may change the new version between the check and the exchange.
    fs::permissions(state, fs::perms::owner_all, ec);
#endif
    return true;
}

std::optional<fs::path> unpack(const fs::path &package, const fs::path &state, std::string &error)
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
    const std::optional<int> code = tool.wait(600.);
    if (code.value_or(-1) != 0) {
        tool.kill();
        error = "the package could not be unpacked";
        return std::nullopt;
    }
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(into, ec), end; !ec && it != end; it.increment(ec))
        if (!ignored(it->path().filename())) entries.push_back(it->path());
    if (entries.size() != 1 || !fs::is_directory(fs::symlink_status(entries.front(), ec)) || !fs::is_regular_file(helper_in(entries.front()), ec)) {
        error = "the package does not contain the app";
        return std::nullopt;
    }
    return entries.front();
}

bool starts(const fs::path &app, std::string &error)
{
#ifdef __APPLE__
    ChildProcess verify;
    if (!verify.start({ "/usr/bin/codesign", "--verify", "--deep", path_to_utf8(app) }, error))
        return false;
    if (verify.wait(300.).value_or(-1) != 0) {
        verify.kill();
        error = "the new version is damaged";
        return false;
    }
#endif
    const fs::path program = program_in(app);
    if (program.empty()) {
        error = "the package does not contain the app";
        return false;
    }
    ChildProcess trial;
#ifdef _WIN32
    // The trial inherits this: when a library is missing it then ends with an error code. Otherwise Windows shows a window
    // and waits for a click.
    const UINT before = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#endif
    const bool started = trial.start({ path_to_utf8(program), "--help" }, error, path_to_utf8(app.parent_path()), true);
#ifdef _WIN32
    SetErrorMode(before);
#endif
    if (!started)
        return false;
    const std::optional<int> code = trial.wait(180.);
    if (code.value_or(-1) == 0)
        return true;
    trial.kill();
    error = "the new version does not start on this computer" + (code ? " (code " + std::to_string(*code) + ")" : std::string());
    return false;
}

std::string foreign_files(const fs::path &installed, const fs::path &fresh)
{
#ifdef __APPLE__
    (void) installed, (void) fresh; // An app folder has nothing else in it.
    return {};
#else
    std::string     out;
    std::error_code ec, ignored_error;
    for (fs::directory_iterator it(installed, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path name = it->path().filename();
        // A library or program that the new version no longer has is ours.
        std::string extension = path_to_utf8(name.extension());
        std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) { return char(std::tolower((unsigned char) c)); });
        if (ignored(name) || fs::exists(fresh / name, ignored_error) || extension == ".dll" || extension == ".exe") continue;
        out += (out.empty() ? "" : ", ") + path_to_utf8(name);
    }
    return out;
#endif
}

bool copy_helper(const fs::path &from, const fs::path &to, std::string &error)
{
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    out << in.rdbuf();
    out.close();
    std::error_code ec;
    if (in && out) fs::permissions(to, fs::perms::owner_all, ec);
    if (in && out && !ec) return true;
    error = "the update helper could not be copied";
    return false;
}

std::optional<SwapPlan> prepare_update(const Feed &feed, const Release &release, const fs::path &installed, const Progress &progress, std::string &error)
{
    std::error_code ec;
    const fs::path  state = state_folder(installed);
    if (install_problem(installed) != InstallProblem::None) {
        error = "the app cannot be replaced where it is";
        return std::nullopt;
    }
    if (!prepare_state_folder(state, error))
        return std::nullopt;
    const auto result = [&]() -> std::optional<SwapPlan> {
        const fs::space_info space = fs::space(state, ec);
        if (!ec && space.available < release.size * 5) { // the package, and the app unpacked
            error = "there is not enough space on the disk";
            return std::nullopt;
        }
        const fs::path package = state / "package.zip";
        if (!download(feed, release, package, progress, error))
            return std::nullopt;
        const std::optional<fs::path> fresh = unpack(package, state, error);
        fs::remove(package, ec);
        if (!fresh || !starts(*fresh, error))
            return std::nullopt;
        if (const std::string names = foreign_files(installed, *fresh); !names.empty()) {
            error = "the app's folder also has other files in it (" + names + "). Move them somewhere else first.";
            return std::nullopt;
        }
        // Its own copy, outside both apps. From the running version, which is known to work.
        if (!copy_helper(helper_in(installed), state / HELPER, error))
            return std::nullopt;
        SwapPlan plan;
        plan.installed = installed;
        plan.fresh     = *fresh;
        plan.state     = state;
        return plan;
    }();
    if (!result)
        remove_state_folder(state);
    return result;
}

bool start_helper(SwapPlan plan, const std::vector<std::string> &app_arguments, std::string &error)
{
    plan.pid = this_process();
#ifdef __APPLE__
    // -n: without it the system may find the app that just quit and open nothing.
    plan.launch = { "/usr/bin/open", "-n", "-W", path_to_utf8(plan.installed) };
    if (!app_arguments.empty()) plan.launch.push_back("--args");
#else
    plan.launch = { path_to_utf8(plan.installed / program_in(plan.installed).filename()) };
#endif
    plan.launch.insert(plan.launch.end(), app_arguments.begin(), app_arguments.end());
    return ChildProcess().start(to_arguments(path_to_utf8(plan.state / HELPER), plan), error, path_to_utf8(plan.state), true);
}

std::string report_started(const fs::path &installed)
{
    const fs::path  state = state_folder(installed);
    std::error_code ec;
    if (installed.empty() || !fs::is_regular_file(state / OWNER_FILE, ec))
        return {};
    std::string   result;
    std::ifstream in(state / RESULT_FILE);
    std::getline(in, result);
    in.close();
    if (result.empty()) { // the helper is waiting
        std::ofstream(state / STARTED_FILE) << "\n";
        return {};
    }
    const std::string failed = "failed: ";
    // Taken, so that it is told once.
    fs::remove(state / RESULT_FILE, ec);
    return result.rfind(failed, 0) == 0 ? result.substr(failed.size()) : std::string();
}

}} // namespace Slic3r::Onslicer
