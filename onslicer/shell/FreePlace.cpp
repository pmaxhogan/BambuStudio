#include "FreePlace.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Onslicer {

static const double STEP = 2;

Point2 find_free_place(const Box2 &plate, const std::vector<Box2> &taken, double width, double depth, double gap)
{
    const Point2 middle{ (plate.min_x + plate.max_x) / 2, (plate.min_y + plate.max_y) / 2 };
    const double room_x = (plate.max_x - plate.min_x - width) / 2, room_y = (plate.max_y - plate.min_y - depth) / 2;

    const auto is_free = [&](const Point2 &at) {
        return std::none_of(taken.begin(), taken.end(), [&](const Box2 &box) {
            return at.x + width / 2 + gap > box.min_x && at.x - width / 2 - gap < box.max_x && at.y + depth / 2 + gap > box.min_y && at.y - depth / 2 - gap < box.max_y;
        });
    };
    // In the middle a part may use the whole plate; elsewhere it keeps the gap to the edge.
    if (room_x >= 0 && room_y >= 0 && is_free(middle))
        return middle;

    Point2       best{ 0, 0 };
    double       best_distance = std::numeric_limits<double>::max();
    const int    steps_x = int(std::floor((room_x - gap) / STEP)), steps_y = int(std::floor((room_y - gap) / STEP));
    for (int i = -steps_x; i <= steps_x; ++i)
        for (int k = -steps_y; k <= steps_y; ++k) {
            const Point2 at{ middle.x + i * STEP, middle.y + k * STEP };
            const double distance = std::hypot(at.x - middle.x, at.y - middle.y);
            if (distance < best_distance && is_free(at)) {
                best          = at;
                best_distance = distance;
            }
        }
    if (best_distance < std::numeric_limits<double>::max())
        return best;

    double right = plate.max_x;
    for (const Box2 &box : taken)
        right = std::max(right, box.max_x);
    return { right + gap + width / 2, middle.y };
}

} // namespace Onslicer
