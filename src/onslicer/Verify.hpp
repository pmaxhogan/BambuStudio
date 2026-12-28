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

// Real projects have up to 41 entries, 13 of them with data, and up to 122 KB of data.
constexpr size_t MaxEntries     = 10000;
constexpr size_t MaxDataEntries = 1000;
constexpr size_t MaxDataBytes   = 64 * 1024 * 1024;

// Throws when data of the project in XML or JSON has more than 64 levels or is not in valid UTF-8, when an entry with data
// is longer than 16 MB, or when there is more than the numbers above. Entries with data are those below Metadata/ and each
// .rels, but no pictures and no G-code. Models have the limits of XML, but none for their length.
void check_limits(const ZipReader &project);
// Only this entry, if there is one. Project does it before it reads an entry.
void check_limits(const ZipReader &project, const std::string &entry, bool model = false);
void check_entry_count(const ZipReader &project);

// A project as the loader of the app sees it, unpacked into a folder of its own and not into the one where a running
// app keeps its open projects. Several at a time are fine if the last one goes first.
class LoadedProject
{
    TempFolder m_folder; // first, so that it goes last

public:
    explicit LoadedProject(const std::string &path); // throws when the loader does not accept it

    Slic3r::Model              model;
    Slic3r::DynamicPrintConfig config;

private:
    struct Leave
    {
        Slic3r::Model    &model;
        const std::string temporary_dir_before;
        ~Leave();
    };
    Leave m_leave; // last, so that it goes first, also when the constructor throws
};

// Loads the file with the loader of the app and compares what comes out. Throws when anything differs.
void verify_with_loader(const std::string &path, const Expected &expected);

} // namespace Onslicer

#endif
