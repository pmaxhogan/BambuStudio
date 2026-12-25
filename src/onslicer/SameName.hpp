#ifndef ONSLICER_SAME_NAME_HPP
#define ONSLICER_SAME_NAME_HPP

#include "LinkData.hpp"
#include "Project.hpp"

namespace Onslicer {

struct SameName
{
    size_t object, part;
    int    link;
    bool   compared; // it has another shape; else nothing is left in the project to compare it with
};

// A copy of a linked part that was made in the app has another guid, and only its name says that it belongs to the link.
// But names repeat: an unrelated part can have the same one. While a part that the link knows is in the project, by guid or as
// a recorded piece of its mesh file, another one with the name only belongs to the link when it has the same mesh as such a
// part or as the mesh file of the link. This finds the others and leaves them out of the links. Parts without a guid and
// pieces of cuts without a record still go by name. The app has the same rule, see find_entry() in RecutLinks.cpp.
std::vector<SameName> leave_out_others(const Project &project, LinkData &links, double tolerance);

} // namespace Onslicer

#endif
