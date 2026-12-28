#ifndef ONSLICER_SPLITS_HPP
#define ONSLICER_SPLITS_HPP

#include "Centers.hpp"

#include <map>
#include <string_view>
#include <vector>

namespace Onslicer {

// "Split to parts" and "split to objects" in the app make a part of each separate body of a mesh. They remove the name
// of the source file and call the parts "x.stl_1", "x.stl_2" and so on. The project keeps no other trace.

// Whether the part names a source file. The project itself does not count: the app puts its name there when it opens a
// project with parts that have none.
bool has_source_file(const Part &part);

// The name of the mesh file, when the name of the part looks like that. A trailing number alone is not enough.
class SplitParents
{
public:
    // Looks at the names of all parts once. The project has to stay as long as this.
    explicit SplitParents(const Project &project);
    std::string of(const Part &part) const;

private:
    struct Names
    {
        std::string_view first;
        bool             several = false;
    };
    std::map<std::string_view, Names> m_brothers; // by the name without its number
};

// Which bodies of the file the stored mesh is, counted from 1 in the order of the app. Several when bodies are alike,
// none when the file has only one body.
struct SplitBodies
{
    std::vector<int>             bodies;
    int                          count = 0; // of the file
    std::optional<Slic3r::Vec3d> center;    // as in center_in_file
};
SplitBodies find_bodies(const indexed_triangle_set &stored, const SourceMesh &file, double tolerance);

} // namespace Onslicer

#endif
