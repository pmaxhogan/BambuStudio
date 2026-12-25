#ifndef slic3r_onslicer_MeshFingerprint_hpp_
#define slic3r_onslicer_MeshFingerprint_hpp_

// The fingerprint "tri-set/1" of a mesh file, links[].applied.fp in link.json. Bambu Studio and onslicer-cli use the same
// code. tests/onslicer/project/tri_set has files with their fingerprints, for other implementations of "cad".

#include <nlohmann/json.hpp>

#include <string>

struct indexed_triangle_set;

namespace Slic3r { namespace Recut {

// 32 hex digits that do not depend on the order of the triangles, or on the corner that each begins with.
std::string            triangle_set_hash(const indexed_triangle_set &its);
// Two hashes and some measures. "cad" is about the triangles in the file as they are. "local" is about the mesh that a
// project gets from it, which is centered, and in which the import turned over triangles that faced the wrong way.
// Null when the file cannot be read as STL.
nlohmann::ordered_json mesh_fingerprint(const std::string &stl_file);

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_MeshFingerprint_hpp_
