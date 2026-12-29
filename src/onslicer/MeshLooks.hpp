#ifndef ONSLICER_MESH_LOOKS_HPP
#define ONSLICER_MESH_LOOKS_HPP

#include "Geometry.hpp"
#include "Project.hpp"

#include <map>
#include <set>

namespace Onslicer {

// Questions about the meshes of parts. Many parts can have the same mesh, so a mesh is read once and there is one answer for it.
// Nothing is kept for a pair of meshes, because those can be millions. Two that cannot be the same by their size or their number
// of triangles are not compared.
// A project that was made for it can still have many that are alike, so there is a limit for the work.
class MeshLooks
{
public:
    // 1000 for each comparison, and the vertices, triangles and pairs of near points in it, see same_mesh().
    // Each mesh adds to the limit, enough for a comparison with its file and one with another part.
    static constexpr size_t MaxWork = 1000000000, WorkForEachRow = 4;
    static constexpr const char *TooMuch = "the parts with the name of a link are too many or too large to compare";

    // The project has to stay as long as this, and so do the mesh files. Throws above the limit.
    MeshLooks(const Project &project, double tolerance, size_t max_work = MaxWork) : m_project(project), m_tolerance(tolerance), m_work{ max_work, TooMuch } {}

    bool is_in_file(const MeshKey &mesh, const SourceMesh &file); // see center_in_file()
    bool is_body_of(const MeshKey &mesh, const SourceMesh &file); // see find_bodies()
    // Whether two mesh files have the same shape, also at another place.
    bool is_same_shape(const SourceMesh &a, const SourceMesh &b);
    // Whether one of the others has the same shape. There is one answer for a link, so they have to be the same ones each time.
    bool is_like_one_of(int link, const MeshKey &mesh, const std::set<MeshKey> &others);

    Slic3r::Vec3d size_of(const MeshKey &mesh);
    Slic3r::Vec3d size_of(const SourceMesh &file);

    // Frees the meshes when there are no more questions. The answers stay.
    void release() { m_meshes.clear(); }

    // For tests: how many meshes were read, how many comparisons were made, and how many answers are there.
    struct Counts
    {
        size_t reads = 0, comparisons = 0, kept = 0, work = 0, limit = 0;
    };
    Counts counts() const;

private:
    // What is worked out once for each mesh. A real triangle has three corners at different places.
    struct Look
    {
        Slic3r::Vec3d size = Slic3r::Vec3d::Zero(), real_size = Slic3r::Vec3d::Zero(); // of all vertices, and of those that real triangles use
        size_t        real = 0;
    };
    Look        look_at(const indexed_triangle_set &its); // once for each mesh
    const Look &look_of(const SourceMesh &file);
    const Look                 &look_of(const MeshKey &mesh);
    const indexed_triangle_set &read(const MeshKey &mesh);
    bool                        can_be_same(const Look &a, const Look &b) const; // else same_mesh(a, b) is false for each shift

    const Project &m_project;
    const double   m_tolerance;
    size_t         m_reads = 0, m_comparisons = 0;
    Work           m_work;
    std::map<std::pair<MeshKey, const SourceMesh *>, bool> m_in_file, m_is_body;
    std::map<std::pair<const SourceMesh *, const SourceMesh *>, bool> m_same_shape;
    std::map<std::pair<int, MeshKey>, bool>                m_like_others;
    std::map<MeshKey, indexed_triangle_set>                m_meshes; // not more than the archive has
    std::map<MeshKey, Look>                                m_looks;
    std::map<const SourceMesh *, Look>                     m_file_looks;
};

} // namespace Onslicer

#endif
