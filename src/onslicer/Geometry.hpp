#ifndef ONSLICER_GEOMETRY_HPP
#define ONSLICER_GEOMETRY_HPP

#include "Project.hpp"

#include <array>
#include <cstdint>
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
SourceMesh           load_source(const std::string &name, const std::string &content);
indexed_triangle_set load_as_exported(const std::string &content);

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

// How much there was to look at: vertices, triangles, and pairs of points that are near each other. A sort or a search among very
// many counts for more, see steps_to_sort(). Throws `text` above the limit.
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

// What it counts to put this many in order: each one once for 16 comparisons, and at least once. So it is more than their number
// from 65536 on.
size_t steps_to_sort(size_t count);

// Finds the nearest point to a place, within a tolerance in each direction. Of several that are equally near the first one in
// the list. All points can be in one cell, so the cells are a sorted list and no hash table. A point with a coordinate that is
// no number, or infinite, is near nothing.
class VertexGrid
{
public:
    // The points have to stay as long as this. The caller counts the work to put them in order, see steps_to_sort(). find()
    // counts its searches and each point that it looks at: many can be near each other.
    VertexGrid(const std::vector<stl_vertex> &points, double tolerance, Work *work = nullptr);
    int find(const Slic3r::Vec3d &p) const;               // -1 for none
    int first_at(size_t i) const { return m_first[i]; } // the first one in the list at the place of this one

private:
    using Cell = std::array<double, 3>; // whole numbers, which can be too large for an integer
    struct Entry
    {
        Cell                         cell;
        std::array<std::uint32_t, 3> place; // the bits of the coordinates
        int                          index;
    };
    static bool is_finite(const Slic3r::Vec3d &p);
    double      cell(double at) const;

    const std::vector<stl_vertex> &m_points;
    double                         m_tolerance, m_cell;
    Work                          *m_work;
    size_t                         m_search = 1; // what one search in the list counts
    std::vector<Entry>             m_sorted;     // one for each place
    std::vector<int>               m_first;
};

// b = a + shift, triangle by triangle, in any order. Vertices at the same place count as one.
bool same_mesh(const indexed_triangle_set &a, const indexed_triangle_set &b, const Slic3r::Vec3d &shift, double tolerance, Work *work = nullptr);

// Displacements that put vertices of a on vertices of b, best first. The share counts vertices of a, weighted by
// the surface around them, so that a finely divided hole does not outvote the rest of the part.
// `work` counts the look-ups, and the caller the rest, see MeshLooks::count_change().
struct Displacement
{
    Slic3r::Vec3d by = Slic3r::Vec3d::Zero();
    double        share = 0;
};
std::vector<Displacement> displacements(const indexed_triangle_set &a, const indexed_triangle_set &b, const std::vector<Slic3r::Vec3d> &guesses, double tolerance, Work *work = nullptr);

} // namespace Onslicer

#endif
