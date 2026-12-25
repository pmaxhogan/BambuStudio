#ifndef ONSLICER_SAME_NAME_HPP
#define ONSLICER_SAME_NAME_HPP

#include "LinkData.hpp"
#include "Project.hpp"

namespace Onslicer {

struct SameName
{
    size_t object, part;
    int    link;
};

// A copy of a linked part that was made in the app has another guid, and only its name says that it belongs to the link.
// But names repeat: an unrelated part can have the same one. While a part that the link knows by guid is in the project,
// another one with its name only belongs to the link when it has the same mesh as such a part or as the mesh file of the
// link. This finds the others and leaves them out of the links. Parts without a guid and pieces of cuts still go by name.
std::vector<SameName> leave_out_others(const Project &project, LinkData &links, double tolerance);

} // namespace Onslicer

#endif
