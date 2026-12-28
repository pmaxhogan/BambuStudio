// How deep the paint of a part may split its triangles.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/PaintLimits.hpp"

#include <functional>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

static std::string repeated(const std::string &text, int times)
{
    std::string out;
    for (int i = 0; i < times; ++i)
        out += text;
    return out;
}

TEST_CASE("Paint is split into 64 levels at most", "[untrusted][paint]")
{
    // The digits of a triangle are in reverse order: 1 to 3 is a triangle split at so many sides, 0, 4, 8 and C are none.
    const auto within = [](const std::vector<std::string> &triangles, int layer = 0) {
        Model        model;
        ModelVolume *v = model.add_object()->add_volume(TriangleMesh(its_make_cube(10., 10., 10.)), false);
        FacetsAnnotation *const layers[] = { &v->supported_facets, &v->seam_facets, &v->mmu_segmentation_facets, &v->fuzzy_skin_facets };
        for (size_t i = 0; i < triangles.size(); ++i)
            layers[layer]->set_triangle_from_string(int(i), triangles[i]);
        return CR::is_paint_within_limits(*v);
    };
    const auto first = [](int depth) { return std::string(size_t(depth) + 1, '4') + std::string(size_t(depth), '1'); }; // the first half is split again
    const auto last  = [](int depth) { return "4" + repeated("41", depth); };                                           // the last one
    const int  layer = GENERATE(0, 1, 2, 3);
    CHECK(within({}, layer));
    CHECK(within({ "4", "8", "0" }, layer));
    for (const auto &chain : { std::function<std::string(int)>(first), std::function<std::string(int)>(last) }) {
        CHECK(within({ chain(1), chain(64) }, layer));
        CHECK_FALSE(within({ chain(65) }, layer));
        CHECK_FALSE(within({ "4", chain(64), chain(65) }, layer)); // not only the first triangle
        CHECK_FALSE(within({ chain(100000) }, layer));
    }
    // Many parts, but not deep: four of each triangle, and four of each of those.
    CHECK(within({ repeated("44443", 4) + "3" }, layer));
    CHECK(within(std::vector<std::string>(12, first(64)), layer));
    // A state of 3 and more takes several digits. These are no splits.
    CHECK(within({ "1" + std::string(1000, 'F') + "C" }, layer));
    // Without an end.
    CHECK(within({ std::string(64, '1') }, layer));
    CHECK_FALSE(within({ std::string(65, '1') }, layer));
    CHECK(within({ std::string(1000, 'F') + "C" }, layer));
}
