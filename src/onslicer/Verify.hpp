#ifndef ONSLICER_VERIFY_HPP
#define ONSLICER_VERIFY_HPP

#include "Files.hpp"
#include "Project.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <string_view>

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
constexpr size_t MaxNameBytes   = 1024; // of a name that is said again for each part or copy
constexpr size_t MaxDataEntries = 1000;
constexpr size_t MaxDataBytes   = 64 * 1024 * 1024;
// The largest real model has 83 MB.
constexpr unsigned long long MaxModelBytes = 2ull << 30, MaxAllModelBytes = 4ull << 30;

// Throws when it is longer than MaxNameBytes. `what` is for the message: "the name of a part".
void check_name(const std::string &name, const std::string &what);

// A line of the brim ears, for the check and for an update: the text up to the first bar, with the bar when there is one, and
// the values behind it, with one space between two of them. A "\r" at the end of the line belongs to neither.
struct BrimEarLine
{
    std::string_view start, values;
};
BrimEarLine brim_ear_line(std::string_view line);

// Throws when data of the project in XML or JSON has more than 64 levels or is not in valid UTF-8, when an entry with data
// is longer than 16 MB, or when there is more than the numbers above. Entries with data are those below Metadata/ and each
// .rels, but no pictures and no G-code. Models have the same limits, but others for their length. What is below Auxiliaries/
// belongs to the user, but for Auxiliaries/Onshape/: LinkDataEntry has its limits where it is read, and so have the mesh files
// that the project keeps, see Project::read_kept().
void check_limits(const ZipReader &project);
// What the directory of the archive says, before anything is unpacked: the number of entries and the length of the models.
void check_directory(const ZipReader &project);
// Reads an entry of the project and throws when it is not within the limits.
std::string read_checked(const ZipReader &project, const std::string &entry, bool model = false);
// The same for an entry whose text gets its other checks where it is used. Empty when there is none.
std::string read_data(const ZipReader &project, const std::string &entry);
// What is wrong with the length of this entry, for a message, or empty.
std::string length_problem(const ZipReader &project, const std::string &entry);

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
