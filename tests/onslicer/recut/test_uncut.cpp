// A part that was not cut: when does an update ask whether it moved, and by how much?
#include "equal_parts.hpp"

#include <functional>
#include <map>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

namespace {

// Everything beyond a share of the size along an axis goes further out.
indexed_triangle_set grown(indexed_triangle_set its, int axis, double share, double by)
{
    const BoundingBoxf3 bb    = CR::used_bounding_box(its);
    const double        level = bb.min[axis] + share * bb.size()[axis];
    for (stl_vertex &v : its.vertices)
        if (v[axis] > level)
            v[axis] += float(by);
    return its;
}

CR::CutCall cut_at(const ModelObject &object, const Vec3d &point, const Vec3d &normal)
{
    CR::CutCall call;
    call.C          = plane_at(point - Vec3d(object.instances.front()->get_offset().x(), object.instances.front()->get_offset().y(), 0.), rotation_to(normal));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    return call;
}

// A base from `from` to `to` along x with nine towers on it, that went by `by`. In one body, as a CAD file has it.
struct Towers { double side, thick, first, pitch, width, height; };
constexpr Towers Large { 90., 6., 8., 30., 14., 25. }, Close { 40., 5., 2., 13., 10., 20. }, Narrow { 40., 6., 4., 13., 6., 10. };
indexed_triangle_set towers(const Towers &t, double by, double from, double to, double more = 0.)
{
    indexed_triangle_set out = box({ from, 0., 0. }, { to, t.side, t.thick + more });
    for (int k = 0; k < 9; ++k) {
        const Vec3d low(by + t.first + t.pitch * (k % 3), t.first + t.pitch * (k / 3), t.thick + more - 1.);
        out = out + box(low, low + Vec3d(t.width, t.width, t.height + 1.));
    }
    return out;
}

indexed_triangle_set wedge(double at)
{
    indexed_triangle_set w;
    for (const float x : { 0.f, 40.f })
        for (const float z : x == 0.f ? std::vector<float> { 0.f } : std::vector<float> { -15.f, 15.f })
            for (const float y : { 0.f, 30.f })
                w.vertices.emplace_back(float(at) + x, y, z);
    w.indices = { { 0, 2, 4 }, { 1, 5, 3 }, { 2, 3, 5 }, { 2, 5, 4 }, { 0, 1, 3 }, { 0, 3, 2 }, { 0, 4, 5 }, { 0, 5, 1 } };
    return w;
}

struct Row
{
    std::string          name;
    indexed_triangle_set old, now;
};

std::vector<Row> rows()
{
    std::vector<Row> out;
    auto             add = [&out](const std::string &name, const indexed_triangle_set &old, const indexed_triangle_set &now) { out.push_back({ name, old, now }); };
    // Towers that moved, and the base longer or shorter at one end.
    for (const Towers &t : { Large, Close }) {
        const std::string          kind = t.side > 50. ? "large" : "close";
        const indexed_triangle_set old  = towers(t, 0., 0., t.side);
        const auto                 near_end = [&](double by, double more) { add(kind + " towers " + std::to_string(int(by)) + ", near end longer by " + std::to_string(more).substr(0, 4), old, towers(t, by, by - more, by + t.side)); };
        const auto                 far_end  = [&](double by, double more) { add(kind + " towers " + std::to_string(int(by)) + ", far end longer by " + std::to_string(more).substr(0, 4), old, towers(t, by, by, by + t.side + more)); };
        for (const auto &[by, more] : { std::pair(2., 1.1), std::pair(4., 1.), std::pair(4., 2.2), std::pair(4., 8.), std::pair(7., 3.8), std::pair(10., 5.4), std::pair(13., 6.), std::pair(13., 7.), std::pair(20., 10.8), std::pair(50., 26.), std::pair(50., 27.) })
            near_end(by, more);
        for (const auto &[by, more] : { std::pair(2., -1.1), std::pair(4., 4.), std::pair(7., -3.8), std::pair(13., 7.), std::pair(13., -7.) })
            far_end(by, more);
        for (const double by : { 2., 4., 7., 10. })
            near_end(by, by);
        // Grown on both sides or at one end. In some of them the inside went along, and then it can also be a move.
        add(kind + " base longer on both sides", old, towers(t, 0., -1., t.side + 1.));
        add(kind + " base longer on both sides, towers go along", old, towers(t, 1., -1., t.side + 1.));
        add(kind + " base longer at the near end", old, towers(t, 0., -2., t.side));
        add(kind + " base longer at the far end, towers go along", old, towers(t, 2., 0., t.side + 2.));
        add(kind + " base thicker", old, towers(t, 0., 0., t.side, 1.));
        add(kind + " base thicker and moved", old, towers(t, 4., 4., t.side + 4., 1.));
        add(kind + " base shorter at one end and longer at the other", old, towers(t, 0., 10., t.side + 10.));
    }
    const indexed_triangle_set base = towers(Large, 0., 0., 90.), gone = towers(Large, 13., 13., 103.);
    add("large towers 13, a lug of 50 at the near end", base, gone + box({ -3., 20., 0. }, { 14., 70., 6. }));
    add("large towers 13, a lug of 40 at the near end", base, gone + box({ -3., 25., 0. }, { 14., 65., 6. }));
    const auto peg = [](const Vec3d &by, double from, double more = 0.) { return box(by - Vec3d(0., more, 0.), by + Vec3d(60., 40., 20.)) + box({ from, by.y() + 17., 7. }, { by.x() + 1., by.y() + 23., 13. }); };
    add("a block with a peg 13, the peg longer by 7", peg({ 0., 0., 0. }, -10.), peg({ 13., 0., 0. }, -4.));
    add("a block with a peg 13, the peg longer by 25", peg({ 0., 0., 0. }, -10.), peg({ 13., 0., 0. }, -22.));
    add("a block with a peg on two axes, longer by 7 on the second", peg({ 0., 0., 0. }, -10.), peg({ 13., 13., 0. }, 3., 7.));
    add("a block with a peg, all but its tip goes 5", peg({ 0., 0., 0. }, -10.), peg({ 5., 0., 0. }, -10.));
    add("a wedge 13, a body around its old tip", wedge(0.), wedge(13.) + box({ -10., -5., -10. }, { 5., 35., 10. }));
    // A plain block has nothing inside that can tell.
    const auto plain = [](double from, double to) { return box({ from, 0., 0. }, { to, 30., 20. }); };
    for (const auto &[from, to] : { std::pair(13., 53.), std::pair(8., 53.), std::pair(6., 53.), std::pair(0., 53.), std::pair(8., 60.), std::pair(5., 48.), std::pair(3., 48.), std::pair(8., 45.), std::pair(-1., 41.), std::pair(-5., 45.), std::pair(0., 42.) })
        add("a block of 40 is from " + std::to_string(int(from)) + " to " + std::to_string(int(to)), plain(0., 40.), plain(from, to));
    add("a smaller block at another place", box({ 0., 0., 0. }, { 40., 30., 20. }), box({ 25., 20., 0. }, { 50., 38., 12. }));
    // Kinds of change on another axis than that of the move.
    const std::vector<std::pair<std::string, indexed_triangle_set>> parts { { "block", box({ 0., 0., 0. }, { 40., 30., 20. }) }, { "towers", towers(Large, 0., 0., 90.) },
        { "ring", moved(its_make_cylinder(30., 6., PI / 24.), Vec3d(30., 30., 0.)) - moved(its_make_cylinder(15., 20., PI / 24.), Vec3d(30., 30., -5.)) } };
    for (const auto &[name, part] : parts)
        for (const double x : { 4., 13. }) {
            const double               mid     = CR::used_bounding_box(part).center().y();
            const indexed_triangle_set thicker = grown(part, 2, 0.1, 1.);
            const Vec3d                one(x, 0., 0.), two(x, 8., 0.);
            const std::string          kind    = name + " " + std::to_string(int(x)) + ", ";
            add(kind + "moved", part, moved(part, one));
            add(kind + "thicker", part, moved(thicker, one));
            add(kind + "thinner", thicker, moved(part, one));
            add(kind + "wider at both sides", part, moved(grown(part, 1, 0.5, 4.), one - Vec3d(0., 2., 0.)));
            add(kind + "two axes, longer on the second", part, moved(grown(part, 1, 0.05, 10.), two - Vec3d(0., 10., 0.)));
            add(kind + "two axes, thicker", part, moved(thicker, two));
            add(kind + "a lug at the near end", part, moved(part, one) + box({ -3., mid - 3., 1. }, { x + 1., mid + 3., 4. }));
            add(kind + "a body at the near end", part, moved(part, one) + box({ -9., mid - 5., 0. }, { x - 2., mid + 5., 5. }));
        }
    // Cut off by `low` below, and higher by `high`: no move, whatever goes the same way.
    const auto block = [](double low, double high) { return box({ 0., 0., low }, { 40., 30., 20. + high }); };
    const auto ring  = [](double low, double high) { return moved(its_make_cylinder(30., 20. + high - low, PI / 24.), Vec3d(30., 30., low)) - moved(its_make_cylinder(15., 60., PI / 24.), Vec3d(30., 30., -20.)); };
    const auto tall  = [](double low, double high) {
        indexed_triangle_set its = box({ 0., 0., low }, { 90., 90., 12. });
        for (int k = 0; k < 9; ++k)
            its = its + box({ 8. + 30. * (k % 3), 8. + 30. * (k / 3), 11. }, { 22. + 30. * (k % 3), 22. + 30. * (k / 3), 32. + high });
        return its;
    };
    const std::vector<std::pair<std::string, std::function<indexed_triangle_set(double, double)>>> shapes { { "block", block }, { "towers", tall }, { "ring", ring } };
    for (const auto &[name, shape] : shapes)
        for (const auto &[low, high] : { std::pair(5., 8.), std::pair(3., 8.), std::pair(8., 5.) })
            add(name + " cut off by " + std::to_string(int(low)) + " below, higher by " + std::to_string(int(high)), shape(0., 0.), shape(low, high));
    return out;
}

// The rows that are asked about, with the shift that the question names. The others are not asked about.
const std::map<std::string, Vec3d> Asked {
    { "large towers 2, near end longer by 1.10", { 2., 0., 0. } },
    { "large towers 4, near end longer by 1.00", { 4., 0., 0. } },
    { "large towers 4, near end longer by 2.20", { 4., 0., 0. } },
    { "large towers 4, near end longer by 8.00", { 4., 0., 0. } },
    { "large towers 7, near end longer by 3.80", { 7., 0., 0. } },
    { "large towers 10, near end longer by 5.40", { 10., 0., 0. } },
    { "large towers 13, near end longer by 6.00", { 13., 0., 0. } },
    { "large towers 13, near end longer by 7.00", { 13., 0., 0. } },
    { "large towers 20, near end longer by 10.8", { 20., 0., 0. } },
    { "large towers 50, near end longer by 26.0", { 50., 0., 0. } },
    { "large towers 50, near end longer by 27.0", { 50., 0., 0. } },
    { "large towers 2, far end longer by -1.1", { 2., 0., 0. } },
    { "large towers 4, far end longer by 4.00", { 4., 0., 0. } },
    { "large towers 7, far end longer by -3.8", { 7., 0., 0. } },
    { "large towers 13, far end longer by 7.00", { 13., 0., 0. } },
    { "large towers 13, far end longer by -7.0", { 13., 0., 0. } },
    { "large base longer on both sides, towers go along", { 1., 0., 0. } }, // it only grew: asks, as before
    { "large base thicker and moved", { 4., 0., 1. } },
    { "close towers 2, near end longer by 1.10", { 2., 0., 0. } },
    { "close towers 4, near end longer by 1.00", { 4., 0., 0. } },
    { "close towers 4, near end longer by 2.20", { 4., 0., 0. } },
    { "close towers 4, near end longer by 8.00", { 4., 0., 0. } },
    { "close towers 7, near end longer by 3.80", { 7., 0., 0. } },
    { "close towers 10, near end longer by 5.40", { 10., 0., 0. } },
    { "close towers 13, near end longer by 6.00", { 13., 0., 0. } },
    { "close towers 20, near end longer by 10.8", { 20., 0., 0. } },
    { "close towers 50, near end longer by 26.0", { 50., 0., 0. } },
    { "close towers 50, near end longer by 27.0", { 50., 0., 0. } },
    { "close towers 2, far end longer by -1.1", { 2., 0., 0. } },
    { "close towers 4, far end longer by 4.00", { 4., 0., 0. } },
    { "close towers 7, far end longer by -3.8", { 7., 0., 0. } },
    { "close towers 13, far end longer by 7.00", { 13., 0., 0. } },
    { "close towers 13, far end longer by -7.0", { 13., 0., 0. } },
    { "close base longer on both sides, towers go along", { 1., 0., 0. } }, // it only grew: asks, as before
    { "close base thicker and moved", { 4., 0., 1. } },
    { "large towers 13, a lug of 50 at the near end", { 13., 0., 0. } },
    { "large towers 13, a lug of 40 at the near end", { 13., 0., 0. } },
    { "a block with a peg 13, the peg longer by 7", { 13., 0., 0. } },
    { "a block with a peg 13, the peg longer by 25", { 13., 0., 0. } },
    { "a block with a peg on two axes, longer by 7 on the second", { 13., 13., 0. } },
    { "a wedge 13, a body around its old tip", { 13., 0., 0. } },
    { "a block of 40 is from 13 to 53", { 13., 0., 0. } },
    { "block 4, moved", { 4., 0., 0. } },
    { "block 4, thicker", { 4., 0., 1. } },
    { "block 4, thinner", { 4., 0., -1. } },
    { "block 4, wider at both sides", { 4., -2., 0. } },
    { "block 4, two axes, longer on the second", { 4., -2., 0. } },
    { "block 4, two axes, thicker", { 4., 8., 1. } },
    { "block 4, a lug at the near end", { 4., 0., 0. } },
    { "block 4, a body at the near end", { 4., 0., 0. } },
    { "block 13, moved", { 13., 0., 0. } },
    { "block 13, thicker", { 13., 0., 1. } },
    { "block 13, thinner", { 13., 0., -1. } },
    { "block 13, wider at both sides", { 13., -2., 0. } },
    { "block 13, two axes, longer on the second", { 13., -2., 0. } },
    { "block 13, two axes, thicker", { 13., 8., 1. } },
    { "block 13, a lug at the near end", { 13., 0., 0. } },
    { "block 13, a body at the near end", { 13., 0., 0. } },
    { "towers 4, moved", { 4., 0., 0. } },
    { "towers 4, thicker", { 4., 0., 1. } },
    { "towers 4, thinner", { 4., 0., -1. } },
    { "towers 4, wider at both sides", { 4., -2., 0. } },
    { "towers 4, two axes, longer on the second", { 4., 8., 0. } },
    { "towers 4, two axes, thicker", { 4., 8., 1. } },
    { "towers 4, a lug at the near end", { 4., 0., 0. } },
    { "towers 4, a body at the near end", { 4., 0., 0. } },
    { "towers 13, moved", { 13., 0., 0. } },
    { "towers 13, thicker", { 13., 0., 1. } },
    { "towers 13, thinner", { 13., 0., -1. } },
    { "towers 13, wider at both sides", { 13., -2., 0. } },
    { "towers 13, two axes, longer on the second", { 13., 8., 0. } },
    { "towers 13, two axes, thicker", { 13., 8., 1. } },
    { "towers 13, a lug at the near end", { 13., 0., 0. } },
    { "towers 13, a body at the near end", { 13., 0., 0. } },
    { "ring 4, moved", { 4., 0., 0. } },
    { "ring 4, thicker", { 4., 0., 0. } },
    { "ring 4, thinner", { 4., 0., -1. } },
    { "ring 4, wider at both sides", { 4., -2., 0. } },
    { "ring 4, two axes, longer on the second", { 4., 8., 0. } },
    { "ring 4, two axes, thicker", { 4., 8., 0. } },
    { "ring 4, a lug at the near end", { 4., 0., 0. } },
    { "ring 4, a body at the near end", { 4., 0., 0. } },
    { "ring 13, moved", { 13., 0., 0. } },
    { "ring 13, thicker", { 13., 0., 0. } },
    { "ring 13, thinner", { 13., 0., -1. } },
    { "ring 13, wider at both sides", { 13., -2., 0. } },
    { "ring 13, two axes, longer on the second", { 13., 8., 0. } },
    { "ring 13, two axes, thicker", { 13., 8., 0. } },
    { "ring 13, a lug at the near end", { 13., 0., 0. } },
    { "ring 13, a body at the near end", { 13., 0., 0. } },
};

} // namespace

TEST_CASE("A part that was not cut, by kind of move and change", "[recut][moved][uncut]")
{
    CR::Options linked;
    linked.same_part = true;
    size_t asked = 0;
    for (const Row &row : rows()) {
        const CR::SourceChange change = CR::compare_source(row.old, row.now, linked);
        const auto             want   = Asked.find(row.name);
        INFO(row.name << ", found " << change.moved.value_or(Vec3d(Vec3d::Zero())).transpose());
        CHECK(bool(change.moved) == (want != Asked.end()));
        if (change.moved && want != Asked.end()) {
            Vec3d off = *change.moved - want->second;
            // The top and the bottom of a flat ring that got thicker or thinner have the same weight. The triangles decide
            // which of them the shift is taken from.
            if (row.name.find("ring") == 0 && row.name.find("thi") != std::string::npos && std::abs(std::abs(off.z()) - 1.) < 0.03)
                off.z() = 0.;
            CHECK(off.norm() < 0.03);
        }
        asked += want != Asked.end();
    }
    CHECK(asked == Asked.size());
}

TEST_CASE("A split part beside a cut one of its file goes the same way", "[recut][moved][uncut][split]")
{
    // Thicker on both sides: only the cut part is asked about, and a split one alone would stay.
    const auto tile = [](double x, double more) { return box({ x, 0., -more }, { x + 60., 60., 3. + more }); };
    const auto file = [&](double more) {
        indexed_triangle_set out;
        for (const double x : { 0., 70., 140. })
            its_merge(out, tile(x, more));
        return out;
    };
    Project              project;
    ModelObject *        single = project.import("part", { tile(0., 0.) });
    indexed_triangle_set pair   = tile(70., 0.);
    its_merge(pair, tile(140., 0.));
    ModelObject *two = project.import("part", { pair });
    two->volumes.front()->name = single->volumes.front()->name = "part#0.stl";
    project.files = { { "part#0.stl", file(0.) } };
    REQUIRE(project.split(two).size() == 2);
    REQUIRE(project.recorded.can_refresh);
    const auto shifts = [&](const CR::Options &options) {
        std::vector<double> out;
        for (const CR::SolidPlan &s : CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", file(1.) } }, options).solids)
            out.push_back(s.follow.norm());
        return out;
    };
    CR::Options follow;
    follow.moved_part = CR::MovedPart::FollowPart;
    CHECK(shifts(follow) == std::vector<double> { 0. });
    int op = -1;
    project.cut(single, cut_at(*single, { 30., 30., 1. }, Vec3d::UnitX()), op);
    REQUIRE(project.recorded.can_refresh);
    const std::vector<double> both = shifts(follow);
    REQUIRE(both.size() == 2);
    CHECK(both[0] == Approx(1.).margin(0.03));
    CHECK(both[1] == Approx(both[0]).margin(1e-9));
}

TEST_CASE("A split part is compared where it went and not where it was", "[recut][moved][uncut][split]")
{
    // The towers went by 4 and the base is 90 longer: a little more of it is near the old place than near the new one.
    const auto two = [](double by, double more) {
        indexed_triangle_set out = towers(Large, by, by - more, by + 90.);
        its_merge(out, moved(out, { 900., 0., 0. }));
        return out;
    };
    const indexed_triangle_set old = two(0., 0.), now = two(4., 90.);
    Project                    project;
    REQUIRE(project.split(project.import("part", { old })).size() == 2);
    REQUIRE(project.recorded.can_refresh);
    const CR::Options     options;
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }, options);
    REQUIRE(plan.solids.size() == 1);
    REQUIRE(plan.solids[0].moved);
    CHECK((*plan.solids[0].moved - Vec3d(4., 0., 0.)).norm() < 0.03);
    const double there = CR::source_fit(moved(old, { 4., 0., 0. }), now, options.fit_distance);
    CHECK(CR::source_fit(old, now, options.fit_distance) > there + 0.01);
    CHECK(plan.solids[0].fit == Approx(there).margin(1e-3));
}

// A linked part in one piece that went along x by `by` and got longer by `more` at the near end. Is there a question?
static void moved_and_longer(const std::string &kind, double by, double more)
{
    const auto part = [&kind](double at, double from, double to) {
        return kind == "narrow" ? towers(Narrow, at, from, to) : kind == "close" ? towers(Close, at, from, to) : kind == "large" ? towers(Large, at, from, to) : box({ from, 0., 0. }, { to, 20., 5. });
    };
    const double         size = kind == "large" ? 90. : kind == "box" ? 30. : 40.;
    Parts                p({ "1" }, part(0., 0., size), part(0., 0., size));
    const BoundingBoxf3  was = p.place('1');
    const CR::LinkResult r   = p.update('1', part(by, by - more, by + size));
    const BoundingBoxf3  is  = p.place('1');
    INFO(kind << " " << by << " / " << more << ", status " << int(r.status) << " " << r.decision << " " << r.message << ", the near end from " << was.min.x() << " to " << is.min.x());
    CHECK(r.status == LinkStatus::NeedsDecision);
    CHECK(r.decision == "moved");
    CHECK((is.min - was.min).norm() < 1e-3); // nothing is done before the answer
}

// Not yet: waits for the rule that tells a move from growth for parts in one piece, too.
TEST_CASE("A linked part that moved and got longer at the near end is asked about", "[recut][links][moved][uncut][longer][!shouldfail]")
{
    const std::string kind = GENERATE(as<std::string>(), "narrow", "box");
    const auto        size = GENERATE(std::pair(4., 2.2), std::pair(7., 3.8), std::pair(10., 5.4));
    moved_and_longer(kind, size.first, size.second);
}

TEST_CASE("A linked part with much of its surface inside is asked about when it moved and got longer", "[recut][links][moved][uncut][longer]")
{
    const std::string kind = GENERATE(as<std::string>(), "close", "large");
    const auto        size = GENERATE(std::pair(4., 2.2), std::pair(7., 3.8), std::pair(10., 5.4));
    moved_and_longer(kind, size.first, size.second);
}

TEST_CASE("A linked part that only moved is asked about", "[recut][links][moved][uncut][longer]") { moved_and_longer(GENERATE(as<std::string>(), "narrow", "box", "close", "large"), 7., 0.); }
