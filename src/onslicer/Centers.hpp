#ifndef ONSLICER_CENTERS_HPP
#define ONSLICER_CENTERS_HPP

#include "Geometry.hpp"
#include "LinkData.hpp"

#include <optional>

namespace Onslicer {

class MeshLooks;

// Copies of the mesh files inside of the project. A part with a link has its own under the id of the link, the others
// go by the name of the mesh file.
extern const std::string SourcesFolder;

// The center of a part: position in its file = position in the stored mesh + center.

// What the project says. A reload inside the app replaces the mesh but not this, so it needs a check.
std::optional<Slic3r::Vec3d> stored_center(const Part &part);

// By the name of the part, which the app also goes by, or else by the file name that the project remembers.
bool is_source_of(const std::string &file_name, const Part &part);

struct EmbeddedSource
{
    std::string       entry;
    const SourceMesh &mesh; // stays as long as the project
};
std::optional<EmbeddedSource> embedded_source_file(const Project &project, const LinkData &links, const std::string &file_name);
std::string                   embedded_entry_of_file(const Project &project, const LinkData &links, const std::string &file_name); // empty for none
// Every mesh file in the project that the part can be from, the one of its link first. That one is not always the present
// shape: a part that was updated before it had a link has its file under its own name.
std::vector<std::string> kept_entries(const Project &project, const LinkData &links, const Part &part);

// Computed from the mesh file. Nothing when the file has another mesh than the project.
std::optional<Slic3r::Vec3d> center_in_file(const indexed_triangle_set &stored, const SourceMesh &file, const std::optional<Slic3r::Vec3d> &hint, double tolerance, Work *work = nullptr);

// The same with the first one of kept_entries() that has the mesh.
struct KeptCenter
{
    std::string   entry;
    Slic3r::Vec3d center;
};
std::optional<KeptCenter> center_in_project(const Project &project, const LinkData &links, const Part &part, const indexed_triangle_set &stored, const std::optional<Slic3r::Vec3d> &hint, MeshLooks &looks);

} // namespace Onslicer

#endif
