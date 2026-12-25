#include <catch2/catch.hpp>

#include "onslicer/shell/FreePlace.hpp"

using namespace Onslicer;

static const Box2 PLATE{ 0, 0, 200, 100 };

static Box2 box_at(const Point2 &at, double width, double depth) { return { at.x - width / 2, at.y - depth / 2, at.x + width / 2, at.y + depth / 2 }; }
static bool apart(const Box2 &a, const Box2 &b, double gap) { return a.max_x + gap <= b.min_x || b.max_x + gap <= a.min_x || a.max_y + gap <= b.min_y || b.max_y + gap <= a.min_y; }

TEST_CASE("New parts find a free place on the plate", "[place]")
{
    const Point2 first = find_free_place(PLATE, {}, 20, 20);
    CHECK((first.x == 100 && first.y == 50));
    // As large as the plate, but alone.
    const Point2 whole = find_free_place(PLATE, {}, 200, 100);
    CHECK((whole.x == 100 && whole.y == 50));

    // Small and large parts, until nothing fits any more.
    std::vector<Box2> taken;
    int               inside = 0;
    for (int i = 0; i < 40; ++i) {
        const double width = i % 3 == 0 ? 60 : 12, depth = i % 3 == 1 ? 30 : 12;
        const Box2   box = box_at(find_free_place(PLATE, taken, width, depth), width, depth);
        for (const Box2 &other : taken)
            REQUIRE(apart(box, other, 5));
        const bool on_plate = box.min_x >= 5 && box.min_y >= 5 && box.max_x <= 195 && box.max_y <= 95;
        CHECK((on_plate || box.min_x >= 205));
        inside += on_plate;
        taken.push_back(box);
    }
    CHECK(inside >= 8);
    CHECK(inside < 40);

    // Larger than the plate.
    CHECK(find_free_place(PLATE, {}, 300, 20).x == 355);
}
