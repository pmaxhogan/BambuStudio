#ifndef ONSLICER_OPEN_PROJECTS_HPP
#define ONSLICER_OPEN_PROJECTS_HPP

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

// Processes that have this file open as their project.
std::vector<long> open_in(const std::string &project, const std::vector<std::string> &temp_folders);

} // namespace Onslicer

#endif
