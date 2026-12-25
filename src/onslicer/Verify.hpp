#ifndef ONSLICER_VERIFY_HPP
#define ONSLICER_VERIFY_HPP

#include "Project.hpp"

namespace Onslicer {

// Boxes in world coordinates: object, instance, part.
using WorldBoxes = std::vector<std::vector<std::vector<Slic3r::BoundingBoxf3>>>;

struct Expected
{
    WorldBoxes                       boxes;
    std::vector<std::vector<size_t>> triangles; // object, part
};
Expected describe(const Project &project);

// Loads the file with the loader of the app and compares what comes out. Throws when anything differs.
void verify_with_loader(const std::string &path, const Expected &expected);

} // namespace Onslicer

#endif
