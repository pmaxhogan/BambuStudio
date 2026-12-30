// Files with several bodies, some of which share an edge.
#include "failing_memory.hpp"
#include "recut_utils.hpp"

#include <array>
#include <map>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

namespace {
// Boxes with squares of 0.5 mm on each side, all in one mesh that has each point once. Boxes that touch share their points.
struct Boxes
{
    indexed_triangle_set              its;
    std::map<std::array<int, 3>, int> points; // in half millimetres

    int point(const std::array<int, 3> &p)
    {
        const auto [it, added] = points.try_emplace(p, int(its.vertices.size()));
        if (added)
            its.vertices.emplace_back(0.5f * float(p[0]), 0.5f * float(p[1]), 0.5f * float(p[2]));
        return it->second;
    }
    void add(const std::array<int, 3> &at, const std::array<int, 3> &size)
    {
        for (int axis = 0; axis < 3; ++axis)
            for (int side = 0; side < 2; ++side)
                for (int i = 0; i < size[(axis + 1) % 3]; ++i)
                    for (int j = 0; j < size[(axis + 2) % 3]; ++j) {
                        const auto corner = [&](int u, int v) {
                            std::array<int, 3> p = at;
                            p[axis] += side * size[axis];
                            p[(axis + 1) % 3] += i + u;
                            p[(axis + 2) % 3] += j + v;
                            return point(p);
                        };
                        const int a = corner(0, 0), b = corner(1, 0), c = corner(1, 1), d = corner(0, 1);
                        if (side == 1) {
                            its.indices.emplace_back(a, b, c);
                            its.indices.emplace_back(a, c, d);
                        } else {
                            its.indices.emplace_back(a, c, b);
                            its.indices.emplace_back(a, d, c);
                        }
                    }
    }
    // The triangles of all bodies so far in turn, as in a file that is sorted by place.
    void mix()
    {
        const size_t                             n = its.indices.size();
        std::vector<stl_triangle_vertex_indices> mixed;
        for (size_t i = 0; i < n; ++i)
            mixed.push_back(its.indices[i * 7919 % n]); // a prime number, so each one comes once
        its.indices = std::move(mixed);
    }
};
// Two boxes, and two equal ones after them. The first two share an edge when `gap` is 0.
constexpr double FirstEqual = 54., SecondEqual = 84.; // x of the middle
indexed_triangle_set two_and_two(int gap, bool mixed, int height = 20)
{
    Boxes out;
    out.add({ 0, 0, 0 }, { 20, 20, height });
    out.add({ 20 + gap, 20, 0 }, { 20, 20, height });
    REQUIRE(out.its.indices.size() % 7919 != 0);
    if (mixed)
        out.mix();
    out.add({ 100, 0, 0 }, { 16, 16, 24 });
    out.add({ 160, 0, 0 }, { 16, 16, 24 });
    return std::move(out.its);
}
// The file in a project, split to parts by the program, without a record.
struct SplitBefore
{
    Project                    project;
    std::vector<ModelVolume *> parts;
    CR::Recipe                 recipe; // knows nothing

    explicit SplitBefore(const indexed_triangle_set &file)
    {
        ModelObject *object = project.import("part", { file });
        object->volumes.front()->name = "part.stl";
        parts = project.split(object);
        for (ModelVolume *v : parts) {
            v->set_part_guid("");
            v->source = ModelVolume::Source();
        }
    }
    // Only the last ones are still there, each in an object of its own and moved.
    void keep(size_t count)
    {
        std::vector<ModelVolume *> left;
        for (size_t i = parts.size() - count; i < parts.size(); ++i) {
            ModelObject *object = project.model.add_object();
            object->name        = parts[i]->name;
            object->add_instance()->set_offset(Vec3d(13. * double(i), 7. * double(i * i), 0.));
            left.push_back(object->add_volume(*parts[i]));
        }
        project.model.delete_object(project.model.objects.front());
        parts = std::move(left);
    }
    std::vector<double> bodies() const
    {
        std::vector<double> out;
        for (const CR::Op &op : recipe.journal.ops)
            for (const CR::Output &o : op.outputs)
                out.push_back(o.gens.front().bodies.front().center.x());
        return out;
    }
};
} // namespace

TEST_CASE("The number of a part does not tell which body it is when bodies of the file share an edge", "[recut][split][bodies]")
{
    const bool mixed = GENERATE(true, false); // the triangles of the two that share an edge
    INFO("mixed " << mixed);
    const indexed_triangle_set file = two_and_two(0, mixed);
    SplitBefore                s(file);
    s.keep(1);
    INFO("the last part is " << s.parts.front()->name);
    const CR::SplitParts r = CR::adopt_split(s.recipe, s.parts, file, "part.stl");
    CHECK(r.found.empty());
    CHECK(r.unsure == s.parts);
    CHECK(s.bodies().empty());
}

// The controls: what does tell.
TEST_CASE("The number of a part tells which of several equal bodies it is", "[recut][split][bodies]")
{
    const indexed_triangle_set file = two_and_two(4, GENERATE(true, false));
    SplitBefore                s(file);
    REQUIRE(s.parts.size() == 4);
    s.keep(1);
    CHECK(s.parts.front()->name == "part.stl_4");
    const CR::SplitParts r = CR::adopt_split(s.recipe, s.parts, file, "part.stl");
    CHECK(r.found == s.parts);
    CHECK(r.by == std::vector<CR::MatchedBy> { CR::MatchedBy::Number });
    CHECK_THAT(s.bodies(), Catch::Approx(std::vector<double> { SecondEqual }));
}

TEST_CASE("Shape and place tell which body a part is, also when bodies of the file share an edge", "[recut][split][bodies]")
{
    SECTION("the places in one object")
    {
        const indexed_triangle_set file = two_and_two(0, GENERATE(true, false));
        SplitBefore                s(file);
        const CR::SplitParts       r = CR::adopt_split(s.recipe, s.parts, file, "part.stl");
        CHECK(r.found == s.parts);
        CHECK(r.unsure.empty());
        const std::vector<double> x = s.bodies();
        REQUIRE(x.size() >= 3);
        CHECK(x[x.size() - 2] == Approx(FirstEqual));
        CHECK(x.back() == Approx(SecondEqual));
    }
    SECTION("a shape that only one body has")
    {
        Boxes boxes;
        boxes.its = two_and_two(0, false);
        boxes.add({ 220, 0, 0 }, { 10, 12, 14 });
        SplitBefore s(boxes.its);
        s.keep(1);
        const CR::SplitParts r = CR::adopt_split(s.recipe, s.parts, boxes.its, "part.stl");
        CHECK(r.found == s.parts);
        CHECK(r.by == std::vector<CR::MatchedBy> { CR::MatchedBy::Shape });
    }
}

// Two bodies that share an edge can be one part in the project.
TEST_CASE("A part made of two bodies that share an edge follows the file", "[recut][split][bodies]")
{
    const bool        mixed = GENERATE(true, false);
    const std::string name  = GENERATE("part.stl_1", "clip");
    INFO("mixed " << mixed << ", " << name);
    const indexed_triangle_set file = two_and_two(0, mixed);
    CR::FileBodies             in_file = CR::bodies_of(file);
    REQUIRE(in_file.bodies.size() == 4);
    indexed_triangle_set both = in_file.bodies[0];
    its_merge(both, in_file.bodies[1]);
    Project      project;
    ModelVolume *part = project.import("part", { both })->volumes.front();
    part->name        = name;
    part->source      = ModelVolume::Source();
    part->set_part_guid("");

    const CR::SplitParts r = CR::adopt_split(project.recipe, { part }, file, "part.stl");
    REQUIRE(r.found == std::vector<ModelVolume *> { part });
    CHECK(project.recipe.journal.ops.front().outputs.front().gens.front().bodies.size() == 2);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, CR::SourceFiles { { "part.stl", two_and_two(0, mixed, 24) } });
    REQUIRE(plan.can_apply());
    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    CHECK(part->mesh().bounding_box().size().z() == Approx(12.));
    CHECK(CR::mesh_volume(part->mesh().its) == Approx(2. * 10. * 10. * 12.));
}

// Wedges around the z axis, each a body with two faces at it.
static indexed_triangle_set wedges(int count)
{
    indexed_triangle_set file;
    file.vertices = { Vec3f(0.f, 0.f, 0.f), Vec3f(0.f, 0.f, 10.f) };
    for (int i = 0; i < count; ++i) {
        const double from = 2. * PI * i / count, to = from + PI / count;
        const int    p = int(file.vertices.size()), q = p + 1;
        for (const double at : { from, to })
            file.vertices.emplace_back(Vec3d(1000. * std::cos(at), 1000. * std::sin(at), 5. + (i % 7)).cast<float>());
        for (const Vec3i &f : { Vec3i(0, q, p), Vec3i(0, p, 1), Vec3i(1, p, q), Vec3i(0, 1, q) })
            file.indices.push_back(f);
    }
    return file;
}

TEST_CASE("Very many triangles at one edge are refused before their pairs take memory", "[recut][bodies][work][untrusted]")
{
    // Three bodies at one edge as before, also with the most pairs that one mesh can have.
    CHECK(CR::bodies_of(wedges(3)).bodies.size() == 3);
    CHECK(CR::bodies_of(wedges(100)).bodies.size() == 100);
    const int most = int(std::sqrt(CR::MaxEdgePairs)); // each wedge has one triangle for each direction
    CHECK_NOTHROW(CR::bodies_of(wedges(most)));

    const indexed_triangle_set file = wedges(6000); // 36 million pairs, 864 MB
    bool                       refused = false;
    std::string                why;
    Memory::start();
    try {
        CR::bodies_of(file);
    } catch (const CR::TooMuchWork &e) {
        refused = true;
        why     = e.what();
    }
    const size_t largest = Memory::largest();
    Memory::stop();
    INFO("the largest request was " << largest / 1000000. << " MB");
    CHECK(refused);
    CHECK(why == "The file has too many triangles at one edge to be taken apart.");
    CHECK(largest < 10000000);
}

TEST_CASE("A file with very many triangles at one edge refuses its part and nothing else", "[recut][bodies][work][links][untrusted]")
{
    // Cut and linked. The new file, or the one that the project keeps, is the made-up one.
    Project      project;
    CR::CutCall  call;
    call.C          = plane_at(Vec3d(20., 15., 10.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op   = -1;
    const auto live = project.cut(project.import("part", { box({ 0., 0., 0. }, { 40., 30., 20. }) }), call, op);
    REQUIRE(project.recorded.can_refresh);
    const std::string     before = CR::to_json(project.recipe.journal);
    const CR::RefreshPlan plan   = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", wedges(6000) } });
    CHECK(plan.has(CR::Reason::TooLarge));
    CHECK(plan.level == CR::Level::Refuse);
    CHECK(plan.pieces.empty());
    CHECK_FALSE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    CHECK(CR::to_json(project.recipe.journal) == before);
}

TEST_CASE("The bodies of a file, in the order of their first triangles", "[recut][bodies]")
{
    const bool               mixed = GENERATE(true, false);
    const int                gap   = GENERATE(0, 4);
    const indexed_triangle_set file = two_and_two(gap, mixed);
    INFO("mixed " << mixed << ", gap " << gap);
    const CR::FileBodies is = CR::bodies_of(file);
    REQUIRE(is.bodies.size() == 4);
    CHECK(is.touching == (gap == 0 ? std::vector<int> { 0, 0, 2, 3 } : std::vector<int> { 0, 1, 2, 3 }));
    CHECK(is.any_touch() == (gap == 0));
    CHECK(is.bodies[0].indices.size() == 4800);
    CHECK(is.bodies[1].indices.size() == 4800);
    CHECK(is.bodies[0].vertices.size() == 2402); // each of its points once, those of the other box not
    CHECK(bounding_box(is.bodies[0]).center().x() == Approx(5.));
    CHECK(bounding_box(is.bodies[1]).center().x() == Approx(15. + 0.5 * gap));
    CHECK(bounding_box(is.bodies[2]).center().x() == Approx(FirstEqual));
    CHECK(bounding_box(is.bodies[3]).center().x() == Approx(SecondEqual));

    // Each triangle with points of its own, as an STL file has them.
    indexed_triangle_set loose;
    for (const auto &face : file.indices) {
        for (int c = 0; c < 3; ++c)
            loose.vertices.push_back(file.vertices[face[c]]);
        const int n = int(loose.vertices.size());
        loose.indices.emplace_back(n - 3, n - 2, n - 1);
    }
    const CR::FileBodies same = CR::bodies_of(loose);
    REQUIRE(same.bodies.size() == 4);
    CHECK(same.touching == is.touching);
    for (size_t i = 0; i < 4; ++i)
        CHECK(same.bodies[i].indices.size() == is.bodies[i].indices.size());
}

TEST_CASE("Bodies that touch in a chain, a hollow and a triangle without an area", "[recut][bodies]")
{
    SECTION("three in a chain are one group, although the first and the last do not touch")
    {
        Boxes boxes;
        boxes.add({ 0, 0, 0 }, { 4, 4, 4 });
        boxes.add({ 40, 0, 0 }, { 4, 4, 4 });
        boxes.add({ 8, 8, 0 }, { 4, 4, 4 });
        boxes.add({ 4, 4, 0 }, { 4, 4, 4 }); // between the first and the third
        CHECK(CR::bodies_of(boxes.its).touching == std::vector<int> { 0, 1, 0, 0 });
    }
    SECTION("one point in common is no edge")
    {
        Boxes boxes;
        boxes.add({ 0, 0, 0 }, { 4, 4, 4 });
        boxes.add({ 4, 4, 4 }, { 4, 4, 4 });
        CHECK(CR::bodies_of(boxes.its).touching == std::vector<int> { 0, 1 });
    }
    SECTION("a hollow is a body of its own and touches nothing")
    {
        Boxes boxes;
        boxes.add({ 0, 0, 0 }, { 12, 12, 12 });
        const size_t outer = boxes.its.indices.size();
        boxes.add({ 4, 4, 4 }, { 4, 4, 4 });
        for (size_t i = outer; i < boxes.its.indices.size(); ++i)
            std::swap(boxes.its.indices[i][0], boxes.its.indices[i][1]);
        const CR::FileBodies is = CR::bodies_of(boxes.its);
        REQUIRE(is.bodies.size() == 2);
        CHECK_FALSE(is.any_touch());
        CHECK(its_volume(is.bodies[1]) == Approx(-8.));
    }
    SECTION("no triangle is lost")
    {
        Boxes boxes;
        boxes.add({ 0, 0, 0 }, { 4, 4, 4 });
        boxes.its.indices.emplace_back(0, 1, 1); // without an area
        boxes.add({ 40, 0, 0 }, { 4, 4, 4 });
        size_t count = 0;
        for (const indexed_triangle_set &body : CR::bodies_of(boxes.its).bodies)
            count += body.indices.size();
        CHECK(count == boxes.its.indices.size());
    }
    SECTION("nothing in an empty file")
    {
        CHECK(CR::bodies_of({}).bodies.empty());
        CHECK_FALSE(CR::bodies_of({}).any_touch());
    }
}
