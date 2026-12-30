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

// The bodies of a mesh file, in the order of their first triangles, and then those that share edges as one, because a program can
// have taken them for one body.
struct FileParts
{
    struct Part
    {
        SourceMesh       mesh; // in the place of the file
        std::vector<int> bodies; // counted from 1
    };
    std::vector<Part> bodies, joined;
};
// Throws above the limit of the work, and when more pairs of triangles meet at edges with more than two than the re-cut code takes for one
// mesh, see Recut::MaxEdgePairs. In real files there are a few.
FileParts parts_of_file(const SourceMesh &file, Work &work);

// Which bodies of the file the stored mesh is, counted from 1. Several when bodies are alike, or when it is all of those that share
// edges. None when the file has only one body, or when it is the whole file.
struct SplitBodies
{
    std::vector<int>             bodies;
    int                          count = 0; // of the file
    std::optional<Slic3r::Vec3d> center;    // as in center_in_file. None when the mesh can be one of several.
};

} // namespace Onslicer

#endif
