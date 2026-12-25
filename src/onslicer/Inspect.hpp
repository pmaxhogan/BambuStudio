#ifndef ONSLICER_INSPECT_HPP
#define ONSLICER_INSPECT_HPP

#include "Policy.hpp"

namespace Onslicer {

struct InspectOptions
{
    std::vector<std::string> sources;      // mesh files, to compute where each part was in its file
    std::vector<std::string> temp_folders; // where to look for open projects, see OpenProjects.hpp
    double                   mesh_tolerance = 1e-3;
};

// Everything the caller needs to know about a project, without the settings that nobody changed.
Json inspect(const std::string &path, const InspectOptions &options);

} // namespace Onslicer

#endif
