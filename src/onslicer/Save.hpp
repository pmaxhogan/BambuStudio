#ifndef ONSLICER_SAVE_HPP
#define ONSLICER_SAVE_HPP

#include "Policy.hpp"

#include <functional>
#include <string>
#include <vector>

namespace Onslicer {

struct SaveTarget
{
    std::string              project;       // that was read
    std::string              output;        // empty = in place
    std::string              sha256;        // of the project when it was read
    std::string              backup_folder; // empty = .onslicer/backups beside the project
    int                      keep_backups = 5;
    std::vector<std::string> temp_folders;  // where running apps keep their open projects
    std::function<void()>    before_replace; // for tests

    void check_paths() const; // see Files.hpp
};

// Lets `make` write and check the finished file under a name beside the target, and puts it in place when nothing was
// thrown. In place, the old project is kept as a backup. Adds output, sha256_after, backup and status to `out`.
void save_project(const SaveTarget &target, const std::function<void(const std::string &finished)> &make, Json &out);

} // namespace Onslicer

#endif
