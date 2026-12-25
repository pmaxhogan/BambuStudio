// How much a part may change before somebody is asked, when the caller knows that it is the same part.
//
// The tests of the re-cut code and of onslicer-cli read the same table, so that Bambu Studio and the tool answer alike.
// When a limit changes, change the table and let both run.
#ifndef ONSLICER_CHANGED_PART_CASES_HPP
#define ONSLICER_CHANGED_PART_CASES_HPP

#include "recut/recut_utils.hpp"

namespace ChangedPart {

using Slic3r::Vec3d;
using Slic3r::Recut::Level;

struct Case
{
    const char          *name;
    indexed_triangle_set before, after; // as in the mesh files
    Vec3d                cut;           // a point of the plane, which is about across X
    // The level of the whole update, not of one finding.
    Level                uncut;         // of a part that is in one piece: silent, or a warning
    Level                pieces;        // of one that was cut there: ask = apply or skip
};

inline indexed_triangle_set block(double x, double y, double z) { return RecutTest::box({ 10., 5., 0. }, { 10. + x, 5. + y, z }); }

inline indexed_triangle_set scaled(indexed_triangle_set part, double by)
{
    const Vec3d center = Slic3r::Recut::used_bounding_box(part).center();
    for (stl_vertex &v : part.vertices)
        v = (center + by * (v.cast<double>() - center)).cast<float>();
    return part;
}

inline std::vector<Case> cases()
{
    using namespace RecutTest;
    const auto hole = [](double radius, const Vec3d &at) { return moved(its_make_cylinder(radius, 80., PI / 18.), Vec3d(at.x(), at.y(), at.z() - 40.)); };
    const auto cut  = [](double x, double y, double z) { return Vec3d(10. + x / 2., 5. + y / 2., z / 2.); }; // the middle of such a block
    return {
        { "plate from 5 to 5.5 mm", block(30, 20, 5), block(30, 20, 5.5), cut(30, 20, 5), Level::Silent, Level::Silent },
        { "plate from 5 to 6 mm", block(30, 20, 5), block(30, 20, 6), cut(30, 20, 5), Level::Silent, Level::Silent },
        { "plate of twice the thickness", block(30, 20, 5), block(30, 20, 10), cut(30, 20, 5), Level::Warn, Level::Ask },
        { "block from 20 to 35 mm", block(40, 30, 20), block(40, 30, 35), cut(40, 30, 20), Level::Warn, Level::Ask },
        { "cube from 20 to 22 mm", block(20, 20, 20), block(22, 22, 22), cut(20, 20, 20), Level::Silent, Level::Silent },
        { "block with a new hole", block(40, 30, 20), block(40, 30, 20) - hole(4., { 20., 20., 0. }), cut(40, 30, 20), Level::Silent, Level::Silent },
        { "block of twice the size", block(40, 30, 20), block(80, 60, 40), cut(40, 30, 20), Level::Warn, Level::Ask },
        // One body before and one now: there is nothing to recognize, whatever the size. Scaled about its center.
        { "bracket of 1.45 times the size", bracket(), scaled(bracket(), 1.45), { 42., 25., 6. }, Level::Warn, Level::Ask },
        { "bracket of 1.6 times the size", bracket(), scaled(bracket(), 1.6), { 42., 25., 6. }, Level::Warn, Level::Ask },
        { "bracket of twice the size", bracket(), scaled(bracket(), 2.), { 42., 25., 6. }, Level::Warn, Level::Ask },
        { "bracket with a new rib", bracket(), bracket() + box({ 55., 8., 8. }, { 63., 18., 20. }), { 42., 25., 6. }, Level::Silent, Level::Silent },
        { "another part", block(40, 30, 20), bracket(), cut(40, 30, 20), Level::Warn, Level::Ask },
    };
}

} // namespace ChangedPart

#endif
