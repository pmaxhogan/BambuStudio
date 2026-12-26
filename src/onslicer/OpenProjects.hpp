#ifndef ONSLICER_OPEN_PROJECTS_HPP
#define ONSLICER_OPEN_PROJECTS_HPP

#include <ctime>
#include <optional>
#include <string>
#include <vector>

namespace Onslicer {

struct OpenProject
{
    long        pid = 0;
    std::string path;
};

// Folders in which a running Bambu Studio of this user keeps its open projects.
std::vector<std::string> bambu_temp_folders();

// Bambu Studio does not lock a project file, but every open project has a folder with the process id in lock.txt
// and the path of the project in origin.txt. This only sees processes on this computer. While the app is still reading
// a project it has not written origin.txt yet.
std::vector<OpenProject> open_projects(const std::vector<std::string> &temp_folders);

// What is known about the process whose number is in a lock.txt.
struct LockProcess
{
    bool        running = false;
    bool        may_ask = true;  // false: the system does not let us
    std::time_t started = 0;     // in seconds since 1970, 0 when nobody says
    std::string name;            // of the program, only when we may not ask
};
// After a crash the folder stays, and another process can get the number. `written`: when lock.txt was, `uptime`: seconds since
// the computer was started.
bool wrote_lock(const LockProcess &process, const std::optional<std::time_t> &written, std::time_t now, std::time_t uptime);
#ifdef _WIN32
std::string program_name(long pid); // also of a process that may not be opened; empty when there is none
#endif

// Processes that have this file open as their project.
std::vector<long> open_in(const std::string &project, const std::vector<std::string> &temp_folders);

} // namespace Onslicer

#endif
