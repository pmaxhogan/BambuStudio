#ifndef ONSLICER_FREE_PLACE_HPP
#define ONSLICER_FREE_PLACE_HPP

// Where a new object fits on a plate, seen from above. Boxes only, no shapes. All in mm.

#include <vector>

namespace Onslicer {

struct Box2
{
    double min_x, min_y, max_x, max_y;
};
struct Point2
{
    double x, y;
};

// The center for a box of this size, as near to the middle of the plate as possible, with a gap to the taken boxes and to the
// edge. When there is no room: beside everything, right of the plate.
Point2 find_free_place(const Box2 &plate, const std::vector<Box2> &taken, double width, double depth, double gap = 5);

} // namespace Onslicer

#endif
