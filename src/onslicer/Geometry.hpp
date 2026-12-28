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

// How much there was to look at: vertices, triangles, and pairs of points that are near each other. Throws `text` above the limit.
struct Work
{
    size_t      limit = 0;
    const char *text  = "";
    size_t      done  = 0;
    void        add(size_t more)
    {
        if ((done += more) > limit)
            throw Error(text);
    }
};

// b = a + shift, triangle by triangle, in any order. Vertices at the same place count as one.
bool same_mesh(const indexed_triangle_set &a, const indexed_triangle_set &b, const Slic3r::Vec3d &shift, double tolerance, Work *work = nullptr);

// Displacements that put vertices of a on vertices of b, best first. The share counts vertices of a, weighted by
// the surface around them, so that a finely divided hole does not outvote the rest of the part.
struct Displacement
{
    Slic3r::Vec3d by = Slic3r::Vec3d::Zero();
    double        share = 0;
};
std::vector<Displacement> displacements(const indexed_triangle_set &a, const indexed_triangle_set &b, const std::vector<Slic3r::Vec3d> &guesses, double tolerance);

} // namespace Onslicer

#endif
