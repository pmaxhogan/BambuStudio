#ifndef ONSLICER_SAME_NAME_HPP
#define ONSLICER_SAME_NAME_HPP

#include "LinkData.hpp"
#include "MeshLooks.hpp"
#include "Project.hpp"

namespace Onslicer {

struct SameName
{
    size_t object, part;
    int    link;
    bool   undecided; // nobody but a person can tell whether it is the linked part
    bool   compared;  // it has another shape; else nothing is left in the project to compare it with
    bool   bound;     // a part that does belong to the link is there as well
};

// A copy of a linked part that was made in the app has another guid, and only its name says that it belongs to the link.
// "Reload from disk" in the app gives a new guid, too. But names repeat: an unrelated part can have the same one. This looks
// at the parts in one piece that only have the name of a link and finds those that do not belong to it, or may not:
//
// 1a  a part that the link knows, by guid or as a recorded piece, is in the project, and this one has a guid of its own: it
//     belongs to the link when it has the same mesh as such a part or as the mesh file of the link; else it is another part
// 1b  the same, but this one has no guid: with another mesh it is undecided
// 2   the link knows no part here, and this one has the mesh of its mesh file: it belongs to the link, and is a known part for 1
// 3   there is no mesh file to compare with: undecided when the link has known a part before, else 6
// 4   another mesh, and the link has known a part before: undecided
// 5   another mesh, and the link never knew one: 6
// 6   it goes by the name when it is the only one left for the link, or all of them have the same mesh. With different meshes
//     all of them are undecided: the name does not say which one it is
//
// Those that it returns are left out of the links, and all others that it looks at are assigned to theirs, also a part that
// was renamed and is known by its source file. Pieces of cuts without a record still go by name. The app has the same
// rule, see find_entry() in RecutLinks.cpp.
std::vector<SameName> leave_out_others(const Project &project, LinkData &links, MeshLooks &looks);

} // namespace Onslicer

#endif
