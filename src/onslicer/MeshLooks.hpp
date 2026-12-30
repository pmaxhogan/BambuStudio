#ifndef ONSLICER_MESH_LOOKS_HPP
#define ONSLICER_MESH_LOOKS_HPP

#include "Geometry.hpp"
#include "Project.hpp"
#include "Splits.hpp"

#include <map>
#include <optional>
#include <set>
#include <vector>

namespace Onslicer {

// Questions about the meshes of parts. Many parts can have the same mesh, so a mesh is read once and there is one answer for it.
// Nothing is kept for a pair of meshes, because those can be millions. Two that cannot be the same by their size or their number
// of triangles are not compared.
// A project that was made for it can still have many that are alike, so there is a limit for the work.
class MeshLooks
{
public:
    // 1000 for each comparison, and the vertices, triangles and pairs of near points in it, see same_mesh() and steps_to_sort().
    // 1 for each pair of meshes that cannot be the same. Each mesh adds to the limit, about what three comparisons take. An update can
    // ask for more than that, with the old and the new file and more than one place to try. MaxWork is there for the rest.
    static constexpr size_t MaxWork = 1000000000, WorkForEachRow = 12;
    // What Recut::compare_source() takes for each row of its two meshes when the triangles are in a tangle.
    static constexpr size_t ChangeForEachRow = 48;
    static constexpr const char *TooMuch = "the parts with the name of a link are too many, too large or too dense to compare",
                                *TooMuchForAll = "the meshes of this project are too many, too large or too dense to compare";

    // The project has to stay as long as this, and so do the mesh files. Throws above the limit.
    MeshLooks(const Project &project, double tolerance, size_t max_work = MaxWork) : m_project(project), m_tolerance(tolerance), m_work{ max_work, TooMuch } {}

    bool is_in_file(const MeshKey &mesh, const SourceMesh &file, const char *too_much = TooMuch); // see center_in_file()
    // center_in_file() for any part, with one answer for a mesh and a file. Only the hint can be another one for each part, see is_at().
    // `its` is the mesh, for a caller that has read it already.
    std::optional<Slic3r::Vec3d> center_of(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file, const std::optional<Slic3r::Vec3d> &hint);
    // same_mesh() at one place. The answer for the last place is kept, because copies of a part mostly have the same one.
    bool is_at(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file, const Slic3r::Vec3d &by);
    // Which bodies of the file it is, with one answer for a mesh and a file. The file is taken apart once.
    const SplitBodies &bodies_in(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file);
    bool is_body_of(const MeshKey &mesh, const SourceMesh &file) { return !bodies_in(mesh, read(mesh), file).bodies.empty(); }
    // Counts the search for the place of a mesh in the new file of an update, see displacements() and Recut::compare_source(). One mesh
    // for each file is in the nature of the call. So the first one only counts for what it has more than the file.
    Work &count_change(const indexed_triangle_set &its, const SourceMesh &file);
    // Whether two mesh files have the same shape, also at another place.
    bool is_same_shape(const SourceMesh &a, const SourceMesh &b);
    // Whether one of the others has the same shape. There is one answer for a link, so they have to be the same ones each time.
    bool is_like_one_of(int link, const MeshKey &mesh, const std::set<MeshKey> &others);

    Slic3r::Vec3d size_of(const MeshKey &mesh);
    Slic3r::Vec3d size_of(const SourceMesh &file);

    // Frees the meshes when there are no more questions. The answers stay.
    void release()
    {
        m_meshes.clear();
        for (const auto &[file, parts] : m_parts)
            for (const std::vector<FileParts::Part> *list : { &parts.bodies, &parts.joined })
                for (const FileParts::Part &part : *list)
                    m_file_looks.erase(&part.mesh); // the place in memory can be another mesh later
        m_parts.clear();
    }

    // For tests: how many meshes were read, how many comparisons were made, and how many answers are there. `all_reads` has those
    // of the project that did not come from here, too.
    struct Counts
    {
        size_t reads = 0, comparisons = 0, kept = 0, work = 0, limit = 0, all_reads = 0;
        size_t old_loads = 0; // of the mesh files that the project keeps, and of old ones to look for a cut; only an update says it
    };
    Counts counts() const;

private:
    // What is worked out once for each mesh. A real triangle has three corners at different places.
    struct Look
    {
        Slic3r::Vec3d size = Slic3r::Vec3d::Zero(), real_size = Slic3r::Vec3d::Zero(); // of all vertices, and of those that real triangles use
        Slic3r::Vec3d center = Slic3r::Vec3d::Zero();                                  // of the box of all vertices
        size_t        triangles = 0, real = 0;
    };
    Look        look_at(const indexed_triangle_set &its); // once for each mesh
    const Look &look_of(const SourceMesh &file);
    const Look                 &look_of(const MeshKey &mesh);
    const Look                 &look_of(const MeshKey &mesh, const indexed_triangle_set &its);
    const std::optional<Slic3r::Vec3d> &in_file(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file);
    const indexed_triangle_set &read(const MeshKey &mesh);
    bool                        can_be_same(const Look &a, const Look &b) const; // else same_mesh(a, b) is false for each shift

    const Project &m_project;
    const double   m_tolerance;
    size_t         m_reads = 0, m_comparisons = 0;
    Work           m_work;
    std::map<std::pair<MeshKey, const SourceMesh *>, std::optional<Slic3r::Vec3d>> m_in_file; // the center, without a hint
    std::map<std::pair<MeshKey, const SourceMesh *>, std::pair<Slic3r::Vec3d, bool>> m_at; // the last place, see is_at()
    std::map<std::pair<MeshKey, const SourceMesh *>, SplitBodies> m_bodies;
    std::map<const SourceMesh *, FileParts>                       m_parts;   // of the files with a question about bodies
    std::set<const SourceMesh *>                                  m_changes; // files that a mesh was changed to, see count_change()
    std::map<std::pair<const SourceMesh *, const SourceMesh *>, bool> m_same_shape;
    std::map<std::pair<int, MeshKey>, bool>                m_like_others;
    std::map<MeshKey, indexed_triangle_set>                m_meshes; // not more than the archive has
    std::map<MeshKey, Look>                                m_looks;
    std::map<const SourceMesh *, Look>                     m_file_looks;
    std::map<int, std::vector<const Look *>>               m_looks_of_others; // by link, in the order of the others; null until needed
};

} // namespace Onslicer

#endif
