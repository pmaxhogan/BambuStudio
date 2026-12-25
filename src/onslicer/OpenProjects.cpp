#include "OpenProjects.hpp"

#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <cstdlib>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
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
                if (!origin.empty() && alive(pid))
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
    return out;
}

} // namespace Onslicer
