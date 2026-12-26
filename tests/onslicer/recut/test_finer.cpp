// A finer rule for parts that were not cut: a shift without the axes on which the part only grew. It is not in use. These
// cases say what it has to give, and do not run by default: onslicer_recut_tests "[finer]". What is in use: test_uncut.cpp.
#include "recut_utils.hpp"

#include <cstdio>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

namespace {

// Everything beyond a share of the size along an axis goes further out: a thicker base, a longer arm.
indexed_triangle_set grown(indexed_triangle_set its, int axis, double share, double by)
{
    const BoundingBoxf3 bb    = CR::used_bounding_box(its);
    const double        level = bb.min[axis] + share * bb.size()[axis];
    for (stl_vertex &v : its.vertices)
        if (v[axis] > level)
            v[axis] += float(by);
    return its;
}

} // namespace

TEST_CASE("A whole part that moved and changed in another direction has moved", "[.finer][recut][moved][across]")
{
    CR::Options linked;
    linked.same_part = true;
    // What a linked part in one piece is asked about. `by`: the true move.
    auto asked = [&](const std::string &what, const indexed_triangle_set &old, const indexed_triangle_set &now, const Vec3d &by) {
        const CR::SourceChange change = CR::compare_source(old, now, linked);
        INFO(what << ", by " << by.transpose() << ", found " << change.moved.value_or(Vec3d(Vec3d::Zero())).transpose());
        CHECK(change.moved);
        if (change.moved)
            CHECK((*change.moved - by).norm() < 0.03);
    };
    const auto block = [](const Vec3d &from, const Vec3d &to) { return box(from, to); };
    // Towers on a base. With a thicker base they go up, but the part did not.
    const auto towers = [&](double thick, const Vec3d &at) {
        indexed_triangle_set out = block(at, at + Vec3d(40., 40., thick));
        for (int x = 0; x < 3; ++x)
            for (int y = 0; y < 3; ++y) {
                const Vec3d low = at + Vec3d(2. + 13. * x, 2. + 13. * y, thick);
                its_merge(out, block(low, low + Vec3d(10., 10., 20.)));
            }
        return out;
    };
    const Vec3d at(3., 5., 7.);
    for (const Vec3d &by : { Vec3d(13., 0., 0.), Vec3d(4., 0., 0.), Vec3d(-4., 0., 0.), Vec3d(50., 0., 0.), Vec3d(13., 13., 0.), Vec3d(4., 7., 0.), Vec3d(13., 8., 0.) })
        for (const double thick : { 4., 5., 6., 7. })
            asked("base " + std::to_string(thick), towers(5., at), towers(thick, at + by), by);
    for (const double thick : { 4., 6. })
        CHECK_FALSE(CR::compare_source(towers(5., at), towers(thick, at), linked).moved);

    // A plain block, wider at both sides or at one.
    const Vec3d size(40., 30., 20.);
    for (const double by : { 4., 5., 13., 50. }) {
        const Vec3d x(by, 0., 0.);
        for (const double more : { 1., 2. }) {
            const Vec3d y(0., more, 0.);
            asked("wider at both sides", block(Vec3d::Zero(), size), block(x - y, x + size + y), x);
            asked("wider at the far side", block(Vec3d::Zero(), size), block(x, x + size + y), x);
            asked("wider at the near side", block(Vec3d::Zero(), size), block(x - y, x + size), x);
            asked("narrower at both sides", block(-y, size + y), block(x, x + size), x);
        }
        // A new lug at the end where it came from, that reaches back over it.
        asked("with a lug", block(Vec3d::Zero(), size), block(x, x + size) + block({ -3., 10., 5. }, { by + 1., 16., 11. }), x);
    }
    // Along two axes, and longer on one of them by more than the move there.
    indexed_triangle_set longer = block({ 13., -2., 0. }, { 103., 98., 6. }), whole = block(Vec3d::Zero(), { 90., 90., 6. });
    for (int k = 0; k < 9; ++k) {
        const Vec3d low(5. + 30. * (k % 3), 5. + 30. * (k / 3), 6.);
        its_merge(whole, block(low, low + Vec3d(14., 14., 25.)));
        its_merge(longer, block(low + Vec3d(13., 8., 0.), low + Vec3d(27., 22., 25.)));
    }
    asked("longer on the second axis", whole, longer, Vec3d(13., 8., 0.));
}

TEST_CASE("Moves with a change, by kind of change and kind of part", "[.finer][recut][moved][kinds]")
{
    // Prints one line for each, to compare versions.
    CR::Options linked;
    linked.same_part = true;
    const auto towers = [] {
        indexed_triangle_set out = box({ 0., 0., 0. }, { 90., 90., 6. });
        for (int k = 0; k < 9; ++k) {
            const Vec3d low(8. + 30. * (k % 3), 8. + 30. * (k / 3), 6.);
            its_merge(out, box(low, low + Vec3d(14., 14., 25.)));
        }
        return out;
    };
    const std::vector<std::pair<std::string, indexed_triangle_set>> parts { { "block", box({ 0., 0., 0. }, { 40., 30., 20. }) }, { "towers", towers() },
        { "ring", moved(its_make_cylinder(30., 6., PI / 24.), Vec3d(30., 30., 0.)) - moved(its_make_cylinder(15., 20., PI / 24.), Vec3d(30., 30., -5.)) } };
    for (const auto &[name, part] : parts)
        for (const double x : { 4., 13. }) {
            const double         mid  = CR::used_bounding_box(part).center().y();
            const auto           at_front = [&](double by, double share) { return moved(grown(part, 1, share, by), { 0., -by, 0. }); };
            const Vec3d          one(x, 0., 0.), two(x, 8., 0.), tiny(x, 0.2, 0.);
            const indexed_triangle_set thicker = grown(part, 2, 0.1, 1.);
            struct Row { const char *kind; indexed_triangle_set old, now; Vec3d by; };
            const std::vector<Row> rows {
                { "A1 thicker", part, moved(thicker, one), one },
                { "A1 thinner", thicker, moved(part, one), one },
                { "A2 wider at both sides", part, moved(moved(grown(part, 1, 0.5, 4.), { 0., -2., 0. }), one), one },
                { "A3 two axes, longer on the second", part, moved(at_front(10., 0.05), two), two },
                { "A4 with a tiny second axis", part, moved(at_front(1., 0.05), tiny), tiny },
                { "A5 two axes, thicker", part, moved(thicker, two), two },
                { "A6 lug at the near end", part, moved(part, one) + box({ -3., mid - 3., 1. }, { x + 1., mid + 3., 4. }), one },
                { "A7 body at the near end", part, moved(part, one) + box({ -9., mid - 5., 0. }, { x - 2., mid + 5., 5. }), one },
            };
            for (const Row &row : rows) {
                const CR::SourceChange change = CR::compare_source(row.old, row.now, linked);
                const Vec3d            by     = change.moved.value_or(Vec3d(Vec3d::Zero()));
                std::printf("kind %-35s %-7s by %4.1f %s found %.2f %.2f %.2f off %.2f\n", row.kind, name.c_str(), x, change.moved ? "asks  " : "SILENT", by.x(), by.y(), by.z(), (by - row.by).norm());
                INFO(row.kind << ", " << name << ", by " << x << ", found " << by.transpose());
                CHECK(change.moved);
            }
        }
}

TEST_CASE("Parts that were only split and moved stay in the object when they also changed on another axis", "[.finer][recut][split][moved][across]")
{
    // Moved by `x`, thicker at the top and wider at both sides.
    const auto two = [](double x, double top, double side) {
        const auto one = [&](double at) { return box({ x + at, -side, 0. }, { x + at + 40., 30. + side, 20. + top }) + box({ x + at + 5., 5., 19. + top }, { x + at + 15., 15., 45. + top }); };
        return std::vector<indexed_triangle_set> { one(0.), one(50.) };
    };
    const auto together = [](const std::vector<indexed_triangle_set> &bodies) {
        indexed_triangle_set out;
        for (const indexed_triangle_set &b : bodies)
            its_merge(out, b);
        return out;
    };
    for (const double x : { 4., 13. })
        for (const auto &[top, side] : { std::pair(1., 0.), std::pair(0., 1.) }) {
            INFO("by " << x << ", top " << top << ", side " << side);
            Project       project;
            ModelObject * object = project.import("part", { together(two(0., 0., 0.)) });
            const auto    parts  = project.split(object);
            REQUIRE(parts.size() == 2);
            const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", together(two(x, top, side)) } });
            REQUIRE_FALSE(plan.solids.empty());
            for (const auto &solid : plan.solids)
                CHECK((solid.follow - Vec3d(x, 0., 0.)).norm() < 0.03);
            CHECK(plan.level < CR::Level::Ask);
        }
}
