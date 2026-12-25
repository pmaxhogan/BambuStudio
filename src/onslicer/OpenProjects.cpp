#include "OpenProjects.hpp"

#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem.hpp>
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

static bool alive(long pid)
{
    if (pid <= 0)
        return false;
#ifdef _WIN32
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD      code = 0;
    const bool out  = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return out;
#else
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
#endif
}

// When the process was started, in seconds since 1970, or 0 when nobody says.
static std::time_t start_time(long pid)
{
#if defined(_WIN32)
    std::time_t  out     = 0;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    FILETIME     created, ended, kernel, user;
    if (process && GetProcessTimes(process, &created, &ended, &kernel, &user))
        out = std::time_t(((uint64_t(created.dwHighDateTime) << 32 | created.dwLowDateTime) - 116444736000000000ull) / 10000000ull);
    if (process)
        CloseHandle(process);
    return out;
#elif defined(__APPLE__)
    proc_bsdinfo info;
    return proc_pidinfo(int(pid), PROC_PIDTBSDINFO, 0, &info, sizeof(info)) == int(sizeof(info)) ? std::time_t(info.pbi_start_tvsec) : 0;
#else
    return 0;
#endif
}

// After a crash the folder stays, and another process can get the number. It is younger than the file.
static bool wrote(long pid, const fs::path &lock)
{
    boost::system::error_code ec;
    const std::time_t         written = fs::last_write_time(lock, ec);
#ifdef _WIN32
    // Nothing that is older than the last start of the computer is still running. That helps with processes that we may not ask.
    if (!ec && written < std::time(nullptr) - std::time_t(GetTickCount64() / 1000) - 60)
        return false;
#else
    // We may not ask a process of another user, and that one has not written a file of ours.
    struct stat info;
    if (pid > 0 && ::kill(pid_t(pid), 0) != 0 && errno == EPERM && ::stat(lock.string().c_str(), &info) == 0 && info.st_uid == ::geteuid())
        return false;
#endif
    return alive(pid) && (ec || start_time(pid) <= written + 2);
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
