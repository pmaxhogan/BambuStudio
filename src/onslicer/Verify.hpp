#ifndef ONSLICER_VERIFY_HPP
#define ONSLICER_VERIFY_HPP

#include "Files.hpp"
#include "Project.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Onslicer {

// Boxes in world coordinates: object, instance, part.
using WorldBoxes = std::vector<std::vector<std::vector<Slic3r::BoundingBoxf3>>>;

struct Expected
{
    WorldBoxes                       boxes;
    std::vector<std::vector<size_t>> triangles; // object, part
};
Expected describe(const Project &project);

// A project as the loader of the app sees it, unpacked into a folder of its own and not into the one where a running
// app keeps its open projects. Several at a time are fine if the last one goes first.
class LoadedProject
{
    TempFolder  m_folder; // first, so that it goes last
    std::string m_temporary_dir_before;

public:
    explicit LoadedProject(const std::string &path); // throws when the loader does not accept it
    ~LoadedProject();

    Slic3r::Model              model;
    Slic3r::DynamicPrintConfig config;
};

// Loads the file with the loader of the app and compares what comes out. Throws when anything differs.
void verify_with_loader(const std::string &path, const Expected &expected);

} // namespace Onslicer

#endif
