#ifndef ONSLICER_STRIP_HPP
#define ONSLICER_STRIP_HPP

#include "Policy.hpp"

#include <functional>
#include <string>
#include <vector>

namespace Onslicer {

struct StripOptions
{
    std::string              output;        // empty = in place
    std::string              backup_folder; // empty = .onslicer/backups beside the project
    bool                     dry_run = false;
    std::vector<std::string> temp_folders;
    std::function<void()>    before_replace; // for tests
};

// Removes what Onslicer wrote into a project: the links, the mesh files and the record of the cuts. The parts stay as they
// are. Does not read any of it, so it also works when that is damaged or from a newer version.
Json strip(const std::string &path, const StripOptions &options);

} // namespace Onslicer

#endif
