#include "OpenProjects.hpp"

#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/nowide/fstream.hpp>
#include <cstdlib>
#include <ctime>
#include <iterator>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX // or there is no std::max
#endif
#include <windows.h>

#include <tlhelp32.h> // after windows.h
#else
#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <libproc.h>
#endif

namespace fs = boost::filesystem;

namespace Onslicer {

std::vector<std::string> bambu_temp_folders()
{
    std::vector<std::string>  out;
    boost::system::error_code ec;
    if (const fs::path p = fs::temp_directory_path(ec); !ec)
        out.push_back(p.string());
#ifdef __APPLE__
    // TMPDIR may be another folder than the one of the app, for example in a scheduled job.
    char buffer[1024];
    if (const size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, buffer, sizeof(buffer)); n > 0 && n <= sizeof(buffer))
        if (std::none_of(out.begin(), out.end(), [&buffer](const std::string &p) { boost::system::error_code e; return fs::equivalent(p, buffer, e); }))
            out.push_back(buffer);
#endif
    // With little space left there, the app uses its settings folder instead, see Model::get_backup_path().
#ifdef _WIN32
    const char *const home = boost::nowide::getenv("APPDATA"), *const settings = "BambuStudio/tmp";
#elif defined(__APPLE__)
    const char *const home = boost::nowide::getenv("HOME"), *const settings = "Library/Application Support/BambuStudio/tmp";
#else
    const char *const home = boost::nowide::getenv("HOME"), *const settings = ".config/BambuStudio/tmp";
#endif
    if (home)
        out.push_back((fs::path(home) / settings).string());
    return out;
}

static std::string read_text(const fs::path &path)
{
    boost::nowide::ifstream in(path.string(), std::ios::binary);
    std::string             text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    boost::algorithm::trim(text);
    return text;
}

bool wrote_lock(const LockProcess &process, const std::optional<std::time_t> &written, std::time_t now, std::time_t uptime)
{
    if (!process.running)
        return false;
    // A younger process than the file has got the number of another one. Both times are from the same clock, so it does no harm
    // when somebody has set it since then.
    if (process.may_ask)
        return !written || process.started <= *written + 2;
    // Windows answers about all processes of the same account. One that it says nothing about is hardly the app: it is none
    // when the file is older than the start of the computer, or when its program has another name.
    if (written && *written < now - uptime - 60)
        return false;
    const auto has = [&process](const char *word) { return boost::algorithm::icontains(process.name, word); };
    return process.name.empty() || has("bambu") || has("onslicer");
}

#ifdef _WIN32
// The list of processes has the names of all, also of those that may not be opened.
std::string program_name(long pid)
{
    std::string  out;
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE)
        return out;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(all, &entry); more && out.empty(); more = Process32NextW(all, &entry))
        if (entry.th32ProcessID == DWORD(pid))
            out = boost::nowide::narrow(entry.szExeFile);
    CloseHandle(all);
    return out;
}

static LockProcess look_at(long pid, const fs::path &)
{
    LockProcess out;
    if (pid <= 0)
        return out;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!process) {
        out.running = GetLastError() == ERROR_ACCESS_DENIED;
        out.may_ask = false;
        if (out.running)
            out.name = program_name(pid);
        return out;
    }
    DWORD    code = 0;
    FILETIME created, ended, kernel, user;
    out.running = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    if (GetProcessTimes(process, &created, &ended, &kernel, &user))
        out.started = std::time_t(((uint64_t(created.dwHighDateTime) << 32 | created.dwLowDateTime) - 116444736000000000ull) / 10000000ull);
    CloseHandle(process);
    return out;
}

static std::time_t uptime() { return std::time_t(GetTickCount64() / 1000); }
#else
static LockProcess look_at(long pid, const fs::path &lock)
{
    LockProcess out;
    if (pid <= 0)
        return out;
    out.running = ::kill(pid_t(pid), 0) == 0;
    if (!out.running && errno == EPERM) {
        // We may not ask a process of another user, and that one has not written a file of ours.
        struct stat info;
        out.running = ::stat(lock.string().c_str(), &info) != 0 || info.st_uid != ::geteuid();
    }
#ifdef __APPLE__
    proc_bsdinfo info;
    if (out.running && proc_pidinfo(int(pid), PROC_PIDTBSDINFO, 0, &info, sizeof(info)) == int(sizeof(info)))
        out.started = std::time_t(info.pbi_start_tvsec);
#endif
    return out;
}

static std::time_t uptime() { return 0; } // only needed for processes that may not be asked
#endif

static bool wrote(long pid, const fs::path &lock)
{
    boost::system::error_code  ec;
    const std::time_t          at = fs::last_write_time(lock, ec);
    std::optional<std::time_t> written;
    if (!ec)
        written = at;
    return wrote_lock(look_at(pid, lock), written, std::time(nullptr), uptime());
}

std::vector<OpenProject> open_projects(const std::vector<std::string> &temp_folders)
{
    std::vector<OpenProject>  out;
    boost::system::error_code ec;
    for (const std::string &folder : temp_folders)
        for (fs::directory_iterator day(fs::path(folder) / "bamboo_model", ec), end; day != end; day.increment(ec)) {
            if (ec)
                break;
            boost::system::error_code inner;
            for (fs::directory_iterator session(day->path(), inner); session != end; session.increment(inner)) {
                if (inner)
                    break;
                const std::string origin = read_text(session->path() / "origin.txt");
                const long        pid    = std::atol(read_text(session->path() / "lock.txt").c_str());
                if (!origin.empty() && wrote(pid, session->path() / "lock.txt"))
                    out.push_back({ pid, origin });
            }
        }
    return out;
}

std::vector<long> open_in(const std::string &project, const std::vector<std::string> &temp_folders)
{
    std::vector<long> out;
    for (const OpenProject &open : open_projects(temp_folders)) {
        boost::system::error_code ec;
        if (open.path == project || fs::equivalent(open.path, project, ec))
            if (std::find(out.begin(), out.end(), open.pid) == out.end())
                out.push_back(open.pid);
    }
    std::sort(out.begin(), out.end()); // folders come in any order
    return out;
}

} // namespace Onslicer
