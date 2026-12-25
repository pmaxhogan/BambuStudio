#ifndef ONSLICER_GEOMETRY_HPP
#define ONSLICER_GEOMETRY_HPP

#include "Project.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Onslicer {

// A mesh file as the app imports it: in float, moved so that the centre of its bounding box is at zero.
// file = mesh + center.
struct SourceMesh
{
    std::string          name; // file name with extension
    indexed_triangle_set its;
    Slic3r::Vec3d        center = Slic3r::Vec3d::Zero();
    double               volume = 0;
    size_t               open_edges = 0;
};
Slic3r::TriangleMesh load_mesh_file(const std::string &path); // as exported, STL only
SourceMesh           load_source(const std::string &path);
// The bytes of an STL file, for example one that is embedded in a project.
SourceMesh load_source(const std::string &name, const std::string &content);

Slic3r::BoundingBoxf3 box_of(const indexed_triangle_set &its, const Slic3r::Transform3d &transform = Slic3r::Transform3d::Identity());

indexed_triangle_set to_its(const Mesh &mesh);
std::string          mesh_to_xml(const indexed_triangle_set &its); // content of <mesh>

// Describes a mesh well enough to tell whether it is still the same one. Not a hash, because a save may move
// vertices by a rounding error.
struct Fingerprint
{
    size_t        vertices = 0, triangles = 0;
    Slic3r::Vec3d size = Slic3r::Vec3d::Zero(), centroid = Slic3r::Vec3d::Zero();
    double        volume = 0;
};
Fingerprint fingerprint(const indexed_triangle_set &its);
bool        same(const Fingerprint &a, const Fingerprint &b, double tolerance = 1e-3);

// b = a + shift, triangle by triangle, in any order. Vertices at the same place count as one.
bool same_mesh(const indexed_triangle_set &a, const indexed_triangle_set &b, const Slic3r::Vec3d &shift, double tolerance);

// Displacements that put vertices of a on vertices of b, best first. The share counts vertices of a, weighted by
// the surface around them, so that a finely divided hole does not outvote the rest of the part.
struct Displacement
{
    Slic3r::Vec3d by = Slic3r::Vec3d::Zero();
    double        share = 0;
};
std::vector<Displacement> displacements(const indexed_triangle_set &a, const indexed_triangle_set &b, const std::vector<Slic3r::Vec3d> &guesses, double tolerance);

// Share of the surface of one mesh within 2 percent of the part size of the other one; the lower of both directions.
// Low for another part, a turned export or a wrong unit.
double surface_fit(const indexed_triangle_set &a, const indexed_triangle_set &b, const Slic3r::Vec3d &shift);

// a lies at a + shift in b, or most of it at a + shift + move. Tells a part that moved from one that grew on one side:
// the share of the surface across the move that is still at a + shift, facing the same way. Surface along the move
// says nothing, because it slides on itself. Zero when both ends of the part moved: then the surface that is still
// there belongs to a pattern, such as a row of ribs that moved by the distance between two of them.
double stayed_across(const indexed_triangle_set &a, const indexed_triangle_set &b, const Slic3r::Vec3d &shift, const Slic3r::Vec3d &move, double tolerance);

} // namespace Onslicer

#endif
