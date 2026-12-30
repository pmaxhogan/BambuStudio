// Cases in which a part could get the shape of another one, or a cut could end up at another place, without a word.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/Random.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"

#include <nlohmann/json.hpp>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::Level;
using CR::Reason;

namespace {

indexed_triangle_set all_of(const std::vector<indexed_triangle_set> &bodies)
{
    indexed_triangle_set out;
    for (const indexed_triangle_set &b : bodies)
        its_merge(out, b);
    return out;
}
indexed_triangle_set turned(indexed_triangle_set its, double degrees, const Vec3d &axis = Vec3d::UnitZ())
{
    Transform3d t = Transform3d::Identity();
    t.linear()    = Eigen::AngleAxisd(degrees * PI / 180., axis).toRotationMatrix();
    its_transform(its, t);
    return its;
}
// Without the slivers that a difference of two cylinders has.
indexed_triangle_set tube(double outer, double inner, double z0, double z1)
{
    constexpr int        N = 24;
    indexed_triangle_set out;
    for (int i = 0; i < N; ++i)
        for (const auto &[r, z] : { std::pair(outer, z0), std::pair(outer, z1), std::pair(inner, z0), std::pair(inner, z1) })
            out.vertices.emplace_back(Vec3d(r * std::cos(2. * PI * i / N), r * std::sin(2. * PI * i / N), z).cast<float>());
    auto quad = [&out](int a, int b, int c, int d) {
        out.indices.emplace_back(a, b, c);
        out.indices.emplace_back(a, c, d);
    };
    for (int i = 0; i < N; ++i) {
        const int a = 4 * i, b = 4 * ((i + 1) % N);
        quad(a, b, b + 1, a + 1);             // outside
        quad(b + 2, a + 2, a + 3, b + 3);     // bore
        quad(a + 1, b + 1, b + 3, a + 3);     // top
        quad(b, a, a + 2, b + 2);             // bottom
    }
    return out;
}
// Where a volume is in the world, seen from the file: free of all centering.
indexed_triangle_set in_world(const ModelVolume &v)
{
    indexed_triangle_set its = v.mesh().its;
    its_transform(its, v.get_object()->instances.front()->get_matrix() * v.get_matrix());
    return its;
}
bool same(const indexed_triangle_set &a, const indexed_triangle_set &b) { return CR::compare(a, b).within(5e-3, 1e-3); }

CR::CutCall cut_at(const ModelObject &object, const Vec3d &point, const Vec3d &normal)
{
    CR::CutCall call;
    call.C          = plane_at(point - Vec3d(object.instances.front()->get_offset().x(), object.instances.front()->get_offset().y(), 0.), rotation_to(normal));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    return call;
}
void forget(Project &project)
{
    project.recipe = CR::Recipe();
    for (ModelObject *o : project.model.objects)
        for (ModelVolume *v : o->volumes)
            v->set_part_guid("");
}
std::string reasons(const CR::RefreshPlan &plan)
{
    std::string out = "level " + std::to_string(int(plan.level));
    for (const CR::Finding &f : plan.findings)
        out += std::string(", ") + CR::to_string(f.reason) + " " + std::to_string(int(f.level));
    return out;
}

} // namespace

// ---- A move in the file --------------------------------------------------------------------

TEST_CASE("A flat part that slid in its own plane has moved", "[recut][moved][flat]")
{
    struct Case { Vec3d size; double by; };
    for (const Case &c : { Case { { 200., 200., 2. }, 5. }, Case { { 200., 200., 2. }, 0.5 }, Case { { 150., 100., 4. }, 2. }, Case { { 100., 60., 3. }, 1. }, Case { { 200., 150., 10. }, 1. } }) {
        INFO(c.size.transpose() << " by " << c.by);
        const auto plate = box(Vec3d::Zero(), c.size);
        const auto shift = CR::frame_shift(plate, moved(plate, { c.by, 0., 0. }));
        REQUIRE(shift);
        CHECK((*shift - Vec3d(c.by, 0., 0.)).norm() < 0.03);
    }
}

TEST_CASE("A move of one of two solids from one file name is asked about", "[recut][moved][files]")
{
    // The same path twice: cut, exported again with the part 5 mm further, imported and cut again.
    const auto   first = box({ 0., 0., 0. }, { 60., 40., 20. }) - box({ 5., 5., 10. }, { 15., 12., 30. }), second = moved(first, { 5., 0., 0. });
    Project      project;
    int          op = -1;
    ModelObject *a  = project.import("part", { first });
    project.cut(a, cut_at(*a, { 30., 20., 10. }, Vec3d::UnitZ()), op);
    REQUIRE(project.recorded.can_refresh);
    ModelObject *b = project.import("part", { second });
    project.cut(b, cut_at(*b, { 35., 20., 10. }, Vec3d::UnitZ()), op);
    REQUIRE(project.recorded.can_refresh);
    REQUIRE(project.recipe.journal.solids.size() == 2);
    REQUIRE(project.recipe.journal.solids[0].file == project.recipe.journal.solids[1].file);
    auto moves = [&](const indexed_triangle_set &now) {
        const CR::RefreshPlan   plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } });
        std::map<int, double> out;
        for (const CR::Finding &f : plan.findings)
            if (f.reason == Reason::PartMoved)
                out[f.solid] = f.value;
        UNSCOPED_INFO(reasons(plan));
        return out;
    };
    const auto one = moves(second);
    REQUIRE(one.count(0) == 1);
    CHECK(one.at(0) == Approx(5.).margin(0.03));
    CHECK(one.count(1) == 0);
    // A third version: each solid has its own way to it.
    const auto both = moves(moved(first, { 12., 0., 0. }));
    REQUIRE(both.size() == 2);
    CHECK(both.at(0) == Approx(12.).margin(0.03));
    CHECK(both.at(1) == Approx(7.).margin(0.03));
}

TEST_CASE("Some bodies of a file that all moved are asked about", "[recut][moved][files]")
{
    // The parts of one file as volumes of their own, as from a STEP file: none is the whole file.
    const auto first = box({ 0., 0., 0. }, { 100., 40., 20. }), second = box({ 0., 50., 0. }, { 100., 80., 20. });
    const auto file  = [&](double x) { return all_of({ moved(first, { x, 0., 0. }), moved(second, { x, 0., 0. }) }); };
    Project    project;
    int        op  = -1;
    const auto add = [&](double x) {
        ModelObject *object = project.import("part", { moved(first, { x, 0., 0. }), moved(second, { x, 0., 0. }) });
        for (ModelVolume *v : object->volumes)
            v->name = v->source.input_file = "part#0.stl";
        project.files = { { "part#0.stl", file(x) } };
        project.cut(object, cut_at(*object, { 50. + x, 40., 10. }, Vec3d::UnitX()), op);
        REQUIRE(project.recorded.can_refresh);
    };
    const auto moves = [&](const indexed_triangle_set &now) {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } });
        UNSCOPED_INFO(reasons(plan));
        std::map<int, double> out;
        for (const CR::Finding &f : plan.findings)
            if (f.reason == Reason::PartMoved && f.level == Level::Ask)
                out[f.solid] = f.value;
        return out;
    };
    add(0.);
    REQUIRE(project.recipe.journal.solids.size() == 2);
    REQUIRE_FALSE(project.recipe.journal.solids[0].whole_file);
    CHECK(moves(file(5.)).size() == 2);

    // The new version is in the project, too.
    add(5.);
    REQUIRE(project.recipe.journal.solids.size() == 4);
    const auto old = moves(file(5.));
    CHECK(old.size() == 2);
    for (int solid : { 0, 1 }) {
        REQUIRE(old.count(solid) == 1);
        CHECK(old.at(solid) == Approx(5.).margin(0.03));
    }
    const auto all = moves(file(12.));
    REQUIRE(all.size() == 4);
    CHECK(all.at(0) == Approx(12.).margin(0.03));
    CHECK(all.at(3) == Approx(7.).margin(0.03));
}

TEST_CASE("A flat body that moved is asked about next to a body that is not in the project", "[recut][moved][files][flat]")
{
    const auto plate = box({ 0., 0., 0. }, { 200., 200., 2. }), clip = box({ -30., 0., 0. }, { -20., 20., 2. });
    Project    project;
    ModelObject *object = project.import("part", { plate });
    object->volumes.front()->name = "part#0.stl";
    project.files = { { "part#0.stl", all_of({ plate, clip }) } };
    int op = -1;
    project.cut(object, cut_at(*object, { 100., 100., 1. }, Vec3d::UnitX()), op);
    REQUIRE(project.recorded.can_refresh);
    REQUIRE_FALSE(project.recipe.journal.solids[0].whole_file);
    const auto plan_with = [&](const indexed_triangle_set &now) { return CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }); };
    const CR::RefreshPlan plan = plan_with(moved(all_of({ plate, clip }), { 5., 0., 0. }));
    INFO(reasons(plan));
    CHECK(plan.level == Level::Ask);
    CHECK(plan.has(Reason::PartMoved));
    // Only the clip moved, or the plate got longer: the plate stayed.
    CHECK_FALSE(plan_with(all_of({ plate, moved(clip, { -5., 0., 0. }) })).has(Reason::PartMoved));
    CHECK_FALSE(plan_with(all_of({ box({ 0., 0., 0. }, { 210., 200., 2. }), clip })).has(Reason::PartMoved));
}

TEST_CASE("A part of a file that moved is asked about whatever else is in the file", "[recut][moved][files]")
{
    struct Case { std::string name; std::vector<indexed_triangle_set> parts, others; Vec3d at; double by; };
    const auto        hole  = [](double x, double r) { return moved(its_make_cylinder(r, 5., PI / 24.), Vec3d(x, 30., -1.)); };
    const auto        tile  = [](double x) { return box({ x, 0., 0. }, { x + 60., 60., 3. }); };
    const auto        plate = box({ 0., 0., 0. }, { 100., 100., 5. }) - box({ 40., 10., 1. }, { 60., 30., 6. });
    const auto        block = box({ 0., 0., 0. }, { 200., 40., 20. });
    auto              slots = box({ 0., 0., 0. }, { 160., 40., 6. }) - box({ 110., 10., 2. }, { 130., 30., 7. });
    for (int i = 1; i <= 9; ++i)
        slots = slots - box({ 10. * i - 2., 5., -1. }, { 10. * i + 2., 35., 7. });
    const Case        one   = GENERATE_COPY(
        Case { "a plate with an inlay", { plate }, { box({ 40.02, 10.02, 1. }, { 59.98, 29.98, 5. }) }, { 50., 50., 2. }, 8. },
        Case { "a plate with an inlay, a little further", { plate }, { box({ 40.02, 10.02, 1. }, { 59.98, 29.98, 5. }) }, { 50., 50., 2. }, 10. },
        Case { "the second of two tiles", { tile(62.) - hole(72., 2.) - hole(112., 2.) }, { tile(0.) - hole(15., 4.) }, { 92., 30., 1. }, 55. },
        Case { "a block with a magnet in it", { block - box({ 20., 15., 15. }, { 30.04, 25.04, 21. }) }, { box({ 20.02, 15.02, 15. }, { 30.02, 25.02, 20. }) }, { 100., 20., 5. }, 5. },
        Case { "a plate with a row of slots and an inlay, by the pitch of the slots", { slots }, { box({ 110.02, 10.02, 2. }, { 129.98, 29.98, 6. }) }, { 55., 20., 3. }, 10. },
        Case { "the same by two of them", { slots }, { box({ 110.02, 10.02, 2. }, { 129.98, 29.98, 6. }) }, { 55., 20., 3. }, 20. },
        Case { "a block and a cube, both in the project", { block, box({ 0., 50., 0. }, { 10., 60., 10. }) }, {}, { 100., 20., 5. }, 5. });
    INFO(one.name);
    std::vector<indexed_triangle_set> all = one.parts;
    all.insert(all.end(), one.others.begin(), one.others.end());
    Project      project;
    ModelObject *object = project.import("part", one.parts);
    for (ModelVolume *v : object->volumes)
        v->name = "part#0.stl";
    project.files = { { "part#0.stl", all_of(all) } };
    int op = -1;
    project.cut(object, cut_at(*object, one.at, Vec3d::UnitX()), op);
    REQUIRE(project.recorded.can_refresh);
    REQUIRE_FALSE(project.recipe.journal.solids[0].whole_file);
    const auto finding = [&](const indexed_triangle_set &now, const CR::Options &options = {}) -> std::optional<double> {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }, options);
        UNSCOPED_INFO(reasons(plan));
        for (const CR::Finding &f : plan.findings)
            if (f.reason == Reason::PartMoved && f.solid == 0 && f.level == Level::Ask)
                return f.value;
        return {};
    };
    const std::optional<double> by = finding(moved(all_of(all), { one.by, 0., 0. }));
    REQUIRE(by);
    CHECK(*by == Approx(one.by).margin(0.03));
    CHECK_FALSE(finding(all_of(all)));
}

TEST_CASE("A file of several bodies that moved is never taken without a question", "[recut][moved][files][random]")
{
    CR::Random rng(7);
    const auto between = [&rng](double a, double b) { return a + (b - a) * rng.unit(); };
    int        asked   = 0;
    for (int n = 0; n < 60; ++n) {
        // Bodies in a row, or in a pocket of the first one, some of them flat. Only the first one is in the project.
        const double         x = between(40., 200.), y = between(30., 100.);
        const double         z = between(3., 30.);
        indexed_triangle_set part = box({ 0., 0., 0. }, { x, y, z });
        const double         hole_at = between(0.55, 0.9) * x, radius = between(1.5, 5.);
        part = part - moved(its_make_cylinder(radius, z + 2., PI / 24.), Vec3d(hole_at, y / 2., -1.));
        std::vector<indexed_triangle_set> all;
        const double                      px = between(3., 0.4 * x), py = between(3., 0.5 * y);
        const double                      depth = between(0.3, 0.7) * z;
        if (rng.unit() < 0.5) {
            part = part - box({ 2., 2., z - depth }, { 2. + px, 2. + py, z + 1. });
            all.push_back(box({ 2.02, 2.02, z - depth }, { 1.98 + px, 1.98 + py, z }));
        }
        double     at    = x + between(1., 10.);
        const int  count = int(between(1., 4.));
        for (int i = 0; i < count; ++i) {
            const double w = between(5., 100.), d = between(5., 100.);
            const double h = between(2., 30.);
            all.push_back(box({ at, 0., 0. }, { at + w, d, h }));
            at += w + between(1., 10.);
        }
        all.insert(all.begin(), part);
        const double by = between(1., 60.) * (rng.unit() < 0.5 ? -1. : 1.);
        INFO("case " << n << ", " << all.size() << " bodies, by " << by);
        Project      project;
        ModelObject *object = project.import("part", { part });
        object->volumes.front()->name = "part#0.stl";
        project.files = { { "part#0.stl", all_of(all) } };
        int op = -1;
        project.cut(object, cut_at(*object, { x / 2. + 0.123, y / 2., z / 2. }, Vec3d::UnitX()), op);
        REQUIRE(project.recorded.can_refresh);
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", moved(all_of(all), { by, 0., 0. }) } });
        INFO(reasons(plan));
        CHECK(plan.level >= Level::Ask);
        asked += plan.has(Reason::PartMoved);
        // Nothing moved.
        CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of(all) } }).level < Level::Ask);
    }
    INFO("asked about the move " << asked);
    CHECK(asked >= 55);
}

TEST_CASE("One of several equal bodies did not move to the place of the next", "[recut][moved][files]")
{
    const auto post = [](double x, double height) { return box({ x, 0., 0. }, { x + 20., 20., height }); };
    const auto row  = [&](double height) { return all_of({ post(0., height), post(50., height), post(100., height) }); };
    Project    project;
    ModelObject *object = project.import("part", { post(0., 40.) });
    object->volumes.front()->name = "part#0.stl";
    project.files = { { "part#0.stl", row(40.) } };
    int op = -1;
    project.cut(object, cut_at(*object, { 10., 10., 15. }, Vec3d::UnitZ()), op);
    REQUIRE(project.recorded.can_refresh);
    for (const double height : { 40., 46., 60. }) {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", row(height) } });
        INFO(height << " " << reasons(plan));
        CHECK_FALSE(plan.has(Reason::PartMoved));
    }
}

TEST_CASE("A flat part that moved and got longer is asked about", "[recut][moved][flat]")
{
    const auto plate = [](double from, double to, double holes) {
        indexed_triangle_set out = box({ from, 0., 0. }, { to, 200., 2. });
        for (const Vec3d &at : { Vec3d(20., 20., -1.), Vec3d(180., 20., -1.), Vec3d(20., 180., -1.), Vec3d(180., 180., -1.) })
            out = out - moved(its_make_cylinder(5., 4., PI / 18.), Vec3d(at.x() + holes, at.y(), at.z()));
        return out;
    };
    // The user is asked, unless the caller wants to take it as grown.
    std::optional<Vec3d>       grew;
    const std::optional<Vec3d> by = CR::frame_shift(plate(0., 200., 0.), plate(5., 215., 5.), {}, &grew);
    REQUIRE(by);
    CHECK((*by - Vec3d(5., 0., 0.)).norm() < 0.03);
    CHECK_FALSE(grew);
    CR::Options as_grown;
    as_grown.moved_clear_landed = 0.8;
    CHECK_FALSE(CR::frame_shift(plate(0., 200., 0.), plate(5., 215., 5.), as_grown, &grew));
    REQUIRE(grew);
    CHECK((*grew - Vec3d(5., 0., 0.)).norm() < 0.03);
    // Only longer at one end: nothing to ask or to say.
    for (const CR::Options &options : { CR::Options(), as_grown })
        for (const auto &now : { plate(0., 210., 0.), plate(-10., 200., 0.) }) {
            grew.reset();
            CHECK_FALSE(CR::frame_shift(plate(0., 200., 0.), now, options, &grew));
            CHECK_FALSE(grew);
        }
}

TEST_CASE("A flat part that got thicker on both sides is asked about and not taken for another one", "[recut][moved][flat]")
{
    // Known by its file only, so that another part is refused.
    for (const Vec3d &size : { Vec3d(40., 40., 6.5), Vec3d(60., 40., 5.), Vec3d(40., 30., 20.) }) {
        INFO(size.transpose());
        const auto   plate  = [&size](double more) { return box({ 0., 0., -more }, { size.x(), size.y(), size.z() + more }); };
        Project      project;
        ModelObject *object = project.import("part", { plate(0.) });
        int          op = -1;
        project.cut(object, cut_at(*object, { size.x() / 2., 0., 0. }, Vec3d::UnitX()), op);
        REQUIRE(project.recorded.can_refresh);
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", plate(1.) } });
        INFO(reasons(plan));
        CHECK(plan.has(Reason::PartMoved));
        CHECK(plan.level == Level::Ask);
        CHECK_FALSE(plan.has(Reason::AnotherPart));
    }
}

TEST_CASE("A plane that follows the part is exactly where it was in the part", "[recut][moved][exact]")
{
    // The plane lies on a step. Beside it, one of the pieces would get a skin.
    const auto   part = box({ 0., 0., 0. }, { 60., 40., 10. }) + box({ 0., 0., 5. }, { 30., 40., 20. });
    const double by   = GENERATE(3.175, 0.777, -12.345);
    INFO("by " << by);
    Project      project;
    ModelObject *object = project.import("part", { part });
    int          op     = -1;
    project.cut(object, cut_at(*object, { 30., 20., 10. }, Vec3d::UnitZ()), op);
    REQUIRE(project.recorded.can_refresh);
    CR::Options follow;
    follow.moved_part          = CR::MovedPart::FollowPart;
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", moved(part, { 0., 0., by }) } }, follow);
    INFO(reasons(plan));
    REQUIRE(plan.solids.size() == 1);
    REQUIRE(plan.solids[0].moved);
    CHECK(std::abs(plan.solids[0].moved->z() - by) < 1e-4);
    std::vector<double> volumes, facets;
    for (const CR::PiecePlan &p : plan.pieces)
        volumes.push_back(CR::mesh_volume(p.mesh));
    std::sort(volumes.begin(), volumes.end());
    REQUIRE(volumes.size() == 2);
    CHECK(std::abs(volumes[0] - 30. * 40. * 10.) < 0.5);
    CHECK(std::abs(volumes[1] - 60. * 40. * 10.) < 0.5);
}

// ---- Bodies that look like each other -------------------------------------------------------

namespace {
// Two halves of a cross-lap joint. The boxes have the same center and the bodies have the same surface area.
indexed_triangle_set lap_x(double up = 0.) { return moved(box({ -50., -5., 0. }, { 50., 5., 10. }) - box({ -5., -6., 5. }, { 5., 6., 11. }), { 0., 0., up }); }
indexed_triangle_set lap_y(double up = 0.) { return moved(box({ -5., -50., 0. }, { 5., 50., 10. }) - box({ -6., -5., -1. }, { 6., 5., 5. }), { 0., 0., up }); }
}

TEST_CASE("Two different bodies with the same middle and the same area stay apart", "[recut][split][marks]")
{
    REQUIRE((CR::mark_of(lap_x()).center - CR::mark_of(lap_y()).center).norm() < 1e-6);
    REQUIRE(CR::mark_of(lap_x()).area == Approx(CR::mark_of(lap_y()).area).epsilon(1e-6));
    const bool   recorded = GENERATE(true, false), objects = GENERATE(false, true), older = GENERATE(false, true);
    INFO("recorded " << recorded << ", to objects " << objects << ", by an older build " << older);
    Project      project;
    ModelObject *object = project.import("part", { all_of({ lap_x(), lap_y() }) });
    std::vector<ModelVolume *> parts = project.split(object);
    REQUIRE(parts.size() == 2);
    if (objects) {
        parts.clear();
        for (ModelObject *o : project.split_to_objects(object))
            parts.push_back(o->volumes.front());
    }
    std::string name = "part#0.stl";
    if (!recorded) {
        forget(project);
        name = "part.stl";
        REQUIRE(CR::adopt_split(project.recipe, parts, all_of({ lap_x(), lap_y() }), name).found.size() == 2);
    }
    if (older)
        for (CR::Op &op : project.recipe.journal.ops)
            for (CR::Output &out : op.outputs)
                for (CR::BodyMark &m : out.gens.front().bodies)
                    m.form.reset();
    // Twice, as the second one reads what the first one wrote.
    for (double up : { 2., 3. }) {
        // Taller, so that it is no mere move.
        auto taller = [up](indexed_triangle_set its) { for (stl_vertex &v : its.vertices) if (v.z() > 9.f) v.z() += float(up); return its; };
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { name, all_of({ taller(lap_x()), taller(lap_y()) }) } });
        INFO(reasons(plan));
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
        CHECK(same(in_world(*parts[0]), taller(lap_x())));
        CHECK(same(in_world(*parts[1]), taller(lap_y())));
        const auto read = CR::from_json(CR::to_json(project.recipe.journal));
        REQUIRE(read);
        project.recipe.journal = *read;
    }
}

TEST_CASE("A body and its mirror image around the same middle stay apart", "[recut][split][marks]")
{
    // Two bars across each other, one left out in the middle. Size, volume, middle and moments are the same.
    const auto bar = box({ -40., -4., 0. }, { 40., 4., 10. });
    const auto one = turned(bar, 45.), other = turned(bar, -45.);
    const CR::BodyMark a = CR::mark_of(one), b = CR::mark_of(other);
    CHECK((a.center - b.center).norm() < 1e-4);
    CHECK(a.area == Approx(b.area));
    CHECK_FALSE(CR::same_mark(a, b));
    CHECK(CR::same_mark(a, CR::mark_of(turned(bar, 45.))));
    const auto read = CR::same_mark(a, { a.center, a.area, {} });
    CHECK(read); // an older record does not know
}

// Optional: RECUT_STLS as above, RECUT_PAIRS as in test_pairs.cpp. How much of their boxes two bodies share: different
// bodies of one file, and one body in two versions of a file. Only counts and shares, no names.
TEST_CASE("Boxes of the bodies of given files", "[recut][split][overlap_files]")
{
    const char *root = std::getenv("RECUT_STLS"), *pairs = std::getenv("RECUT_PAIRS");
    if (!root || !*root || !pairs || !*pairs) {
        std::printf("skipped: RECUT_STLS or RECUT_PAIRS is not set\n");
        return;
    }
    auto shells_of = [](const boost::filesystem::path &path) {
        TriangleMesh mesh;
        return mesh.ReadSTLFile(path.string().c_str()) ? CR::split_shells(CR::normalized(mesh.its)) : std::vector<indexed_triangle_set>();
    };
    auto share = [](const indexed_triangle_set &a, const indexed_triangle_set &b) { return CR::box_overlap(CR::used_bounding_box(a), CR::used_bounding_box(b)); };
    auto alike = [](const indexed_triangle_set &a, const indexed_triangle_set &b) { return CR::stretched_fit(a, b, CR::Options().fit_distance) >= 0.9; };
    std::set<std::string> seen;
    size_t                all = 0, close = 0;
    for (const auto &entry : boost::filesystem::recursive_directory_iterator(root)) {
        if (const std::string ext = entry.path().extension().string(); ext != ".stl" && ext != ".STL")
            continue;
        const auto shells = shells_of(entry.path());
        if (shells.size() < 2 || shells.size() > 200)
            continue;
        std::string id;
        for (const auto &s : shells)
            id += CR::content_id(s);
        if (!seen.insert(id).second)
            continue;
        for (size_t i = 0; i < shells.size(); ++i)
            for (size_t k = i + 1; k < shells.size(); ++k)
                if (CR::mesh_volume(shells[i]) > 0.01 && CR::mesh_volume(shells[k]) > 0.01) {
                    ++all;
                    if (const double o = share(shells[i], shells[k]); o > 0.05) {
                        ++close;
                        std::printf("neighbours file %zu bodies %zu %zu of %zu share %.3f alike %d\n", seen.size(), i, k, shells.size(), o, int(alike(shells[i], shells[k]) || alike(shells[k], shells[i])));
                    }
                }
    }
    std::printf("files with several bodies %zu, pairs of their bodies %zu, share more than 0.05: %zu\n", seen.size(), all, close);
    size_t file = 0;
    for (const auto &entry : boost::filesystem::directory_iterator(pairs)) {
        const auto old = shells_of(entry.path() / "old.stl"), now = shells_of(entry.path() / "new.stl");
        const CR::ShellLinks links = CR::link_shells(old, now);
        ++file;
        for (size_t i = 0; i < old.size(); ++i)
            if (CR::mesh_volume(old[i]) > 0.01) {
                std::printf("versions %zu body %zu of %zu (%zu) links %zu", file, i, old.size(), now.size(), links.now[i].size());
                if (links.now[i].size() == 1) {
                    const auto &is = now[size_t(links.now[i].front())];
                    std::printf(" share %.3f alike %d sure %d guess %d moved %.2f", share(old[i], is), int(alike(old[i], is)), int(links.sure[i]), int(links.guess[i]), links.moved[i].norm());
                } else if (old.size() == 1 && now.size() == 1)
                    std::printf(" share %.3f alike %d not linked", share(old[0], now[0]), int(alike(old[0], now[0])));
                std::printf("\n");
            }
    }
}

// Optional: RECUT_STLS as in test_moved.cpp. The numbers behind the limits for telling bodies apart, without names.
TEST_CASE("Marks and shapes of the bodies of given files", "[recut][split][marks_files]")
{
    const char *root = std::getenv("RECUT_STLS");
    if (!root || !*root) {
        std::printf("skipped: RECUT_STLS is not set\n");
        return;
    }
    int    bodies = 0, twins = 0, pairs = 0, mirrored = 0, alike = 0;
    double noise = 0., flipped = 1e9, resized = 1., other = 0.;
    for (const auto &entry : boost::filesystem::recursive_directory_iterator(root)) {
        TriangleMesh mesh;
        if (const std::string ext = entry.path().extension().string(); (ext != ".stl" && ext != ".STL") || !mesh.ReadSTLFile(entry.path().string().c_str()) || mesh.its.indices.size() > 60000)
            continue;
        std::vector<indexed_triangle_set> shells = CR::split_shells(CR::normalized(mesh.its));
        if (shells.size() > 40)
            shells.resize(40);
        for (const indexed_triangle_set &s : shells) {
            const Vec3d size = CR::used_bounding_box(s).size();
            if (size.minCoeff() < 0.5)
                continue;
            ++bodies;
            const double form = *CR::mark_of(s).form;
            // Centered and put back, in floats.
            for (const Vec3d &by : { Vec3d(-CR::used_bounding_box(s).center()), Vec3d(123.456, -78.9, 1000.) })
                noise = std::max(noise, std::abs(*CR::mark_of(moved(moved(s, by), -by)).form - form));
            for (int axis = 0; axis < 3; ++axis) {
                indexed_triangle_set flip = s;
                const double         mid  = CR::used_bounding_box(s).center()[axis];
                for (stl_vertex &v : flip.vertices)
                    v[axis] = float(2. * mid - v[axis]);
                its_flip_triangles(flip);
                // Only where the mirrored one is another shape.
                if (CR::compare(s, flip).max_dev > 0.5) {
                    ++mirrored;
                    const double d = std::abs(*CR::mark_of(flip).form - form);
                    flipped        = std::min(flipped, d);
                    twins += d < 0.001;
                }
            }
            Vec3d scale(1.4, 0.7, 1.2);
            indexed_triangle_set now = s;
            for (stl_vertex &v : now.vertices)
                v = v.cast<double>().cwiseProduct(scale).cast<float>();
            resized = std::min(resized, CR::stretched_fit(s, now, CR::Options().fit_distance));
        }
        for (size_t i = 0; i < shells.size(); ++i)
            for (size_t k = 0; k < shells.size(); ++k)
                if (i != k && CR::used_bounding_box(shells[i]).size().minCoeff() > 0.5 && CR::used_bounding_box(shells[k]).size().minCoeff() > 0.5 && !CR::same_shape(CR::fingerprint(moved(shells[i], -CR::used_bounding_box(shells[i]).center())), CR::fingerprint(moved(shells[k], -CR::used_bounding_box(shells[k]).center())))) {
                    ++pairs;
                    const double fit = CR::stretched_fit(shells[i], shells[k], CR::Options().fit_distance);
                    alike += fit >= 0.9;
                    if (fit < 0.9)
                        other = std::max(other, fit);
                }
    }
    std::printf("bodies %d: the form changes by %.6f at most from rounding, limit 0.001\n", bodies, noise);
    std::printf("mirrored %d: smallest change of the form %.6f, %d below the limit\n", mirrored, flipped, twins);
    std::printf("the same body in another size fits by %.3f at least, limit 0.9; of %d pairs of different bodies %d are above, the next one has %.3f\n", resized, pairs, alike, other);
}

namespace {
// No symmetry at all.
indexed_triangle_set hook(double x, double h = 30.) { return moved(box({ 0., 0., 0. }, { 20., 12., 6. }) + box({ 0., 0., 3. }, { 5., 8., h }) + box({ 3., 0., 20. }, { 9., 4., 24. }), { x, 0., 0. }); }
indexed_triangle_set hooks(double last = 30.) { return all_of({ box({ 0., 40., 0. }, { 120., 80., 5. }), hook(0.), hook(40.), hook(80., last) }); }
}

TEST_CASE("Which of several equal bodies a cut piece comes from is not guessed", "[recut][infer][equal]")
{
    // "Split to parts", then one cut through the whole object, in a program that recorded neither.
    Project      project;
    ModelObject *object = project.import("part", { hooks() });
    project.split(object);
    int        op   = -1;
    const auto live = project.cut(object, cut_at(*object, { 60., 40., 12. }, Vec3d::UnitZ()), op);
    forget(project);
    std::vector<ModelVolume *> upper;
    for (ModelObject *o : live)
        for (ModelVolume *v : o->volumes)
            if (v->mesh().bounding_box().size().z() == Approx(18.))
                upper.push_back(v);
    REQUIRE(upper.size() == 3);
    const auto inferred = CR::infer_view(upper[2]->mesh().its, hooks());
    REQUIRE(inferred);
    CHECK(inferred->reproduced);
    INFO("readings " << inferred->readings.size() << " poses " << inferred->poses);
    INFO("solid at " << CR::used_bounding_box(inferred->solid).min.transpose());
    CHECK(inferred->equal_bodies == 2);
    {
        CR::Recipe             recipe;
        const CR::RecordResult r = CR::adopt_piece(recipe, *upper[2], *inferred, "part.stl");
        CHECK_FALSE(r.can_refresh);
        CHECK(r.reasons == std::vector<Reason> { Reason::BodyAmbiguous });
        CHECK(recipe.journal.ops.empty());
    }

    std::vector<const ModelVolume *> selected { upper[2] };
    for (ModelVolume *v : upper)
        v->source.input_file = "old.3mf";
    for (ModelObject *o : live)
        for (ModelVolume *v : o->volumes)
            v->source.input_file = "old.3mf";
    const CR::OldPieces found = CR::adopt_old_pieces(project.model, project.recipe, selected, "/x/part.stl", hooks(), {});
    INFO("found " << found.found.size() << " equal " << found.equal.size() << " missing " << found.missing.size());
    CHECK(found.found.empty());
    CHECK(found.equal.size() == 1); // without the selected one there is nothing to do, so no other is looked at
    const std::string text = CR::describe(found);
    INFO(text);
    CHECK(text == selected.front()->name + " is equal to several parts of part.stl, and nothing tells which. So it was left as before. To use a new version of the file, import it and cut or split it again.");
    CHECK(project.recipe.journal.ops.empty());
    // The base is there only once.
    ModelVolume *base = nullptr;
    for (ModelObject *o : live)
        for (ModelVolume *v : o->volumes)
            if (v->mesh().bounding_box().size().x() == Approx(120.))
                base = v;
    REQUIRE(base);
    const CR::OldPieces other = CR::adopt_old_pieces(project.model, project.recipe, { base }, "/x/part.stl", hooks(), {});
    CHECK(other.found == std::vector<ModelVolume *> { base });
    CHECK(other.equal.size() == 6);
}

TEST_CASE("A body of another shape is never taken without a question, however much of the box it shares", "[recut][split][overlap]")
{
    const auto plate = box({ -100., -100., -5. }, { 100., 100., 0. }), post = box({ -10., -10., 10. }, { 10., 10., 30. });
    // Shares 0.49, 0.51 and 0.86 of the box, and nothing of the surface.
    for (const double end : { 1.4, 1.9, 9.5 }) {
        const auto            now  = box({ -9.5, -9.5, 10.5 }, { end, 9.5, 29.5 }) - moved(its_make_cylinder(4., 40., PI / 24.), Vec3d(-5., 0., 0.));
        const CR::ShellLinks  links = CR::link_shells({ post }, { now });
        Project               project;
        const auto            parts = project.split(project.import("part", { all_of({ plate, post }) }));
        REQUIRE(parts.size() == 2);
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, now }) } });
        INFO("share " << CR::box_overlap(CR::used_bounding_box(post), CR::used_bounding_box(now)) << " " << reasons(plan));
        CHECK_FALSE(bool(links.sure[0]));
        CHECK(plan.level == Level::Ask);
        CHECK(plan.has(Reason::BodyReplaced));
    }
}

TEST_CASE("A part whose body was deleted earlier does not take a new one at its place", "[recut][split][overlap]")
{
    const auto plate = box({ -100., -100., -5. }, { 100., 100., 0. }), post = box({ -10., -10., 10. }, { 10., 10., 30. });
    // Shares 0.27 of the box, and nothing of the surface.
    const auto other = box({ -4., -7., 11. }, { 12., 4., 24. }) + box({ -4., -7., 11. }, { 3., 12., 16. });
    Project    project;
    const std::vector<ModelVolume *> parts = project.split(project.import("part", { all_of({ plate, post }) }));
    REQUIRE(parts.size() == 2);
    const CR::RefreshPlan gone = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", plate } });
    REQUIRE(gone.has(Reason::BodyGone));
    REQUIRE(CR::apply_refresh(project.model, project.recipe, gone).ok);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, other }) } });
    INFO(reasons(plan));
    for (const CR::PiecePlan &p : plan.pieces)
        CHECK((p.volume_id != parts[1]->id() || plan.level >= Level::Ask));
    // The old one still comes back, also in another size.
    for (const auto &back : { post, box({ -11., -11., 10. }, { 11., 11., 34. }) }) {
        const CR::RefreshPlan again = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, back }) } });
        INFO(reasons(again));
        CHECK(std::any_of(again.pieces.begin(), again.pieces.end(), [&](const CR::PiecePlan &p) { return p.volume_id == parts[1]->id(); }));
    }
}

TEST_CASE("Of two parts whose bodies were deleted earlier, none takes a new body that suits both", "[recut][split][overlap][back]")
{
    const auto plate = box({ -100., -100., -5. }, { 100., 100., 0. });
    Project    project;
    const auto parts = project.split(project.import("part", { all_of({ plate, box({ 0., 0., 0. }, { 20., 20., 20. }), box({ 21., 0., 0. }, { 41., 20., 20. }) }) }));
    REQUIRE(parts.size() == 3);
    const CR::RefreshPlan gone = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", plate } });
    REQUIRE(CR::apply_refresh(project.model, project.recipe, gone).ok);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, box({ 8., 1., 1. }, { 36., 19., 17. }) }) } });
    INFO(reasons(plan));
    for (const CR::PiecePlan &p : plan.pieces)
        CHECK(p.volume_id == parts[0]->id());
    CHECK(plan.has(Reason::BodyAdded));
    // One that lies on both by half.
    const CR::RefreshPlan bar = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, box({ 0., 0., 0. }, { 41., 20., 20. }) }) } });
    INFO(reasons(bar));
    for (const CR::PiecePlan &p : bar.pieces)
        CHECK(p.volume_id == parts[0]->id());
    CHECK(bar.has(Reason::BodyAdded));
    // Both come back as they were.
    const CR::RefreshPlan back = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, box({ 0., 0., 0. }, { 20., 20., 20. }), box({ 21., 0., 0. }, { 41., 20., 20. }) }) } });
    INFO(reasons(back));
    for (size_t i : { 1, 2 })
        CHECK(std::any_of(back.pieces.begin(), back.pieces.end(), [&](const CR::PiecePlan &p) { return p.volume_id == parts[i]->id(); }));
}

TEST_CASE("A cavity does not tell which body a part has", "[recut][split][overlap][cavity]")
{
    const auto plate = box({ -100., -100., -5. }, { 100., 100., 0. }), post = box({ -10., -10., 10. }, { 10., 10., 30. });
    const auto pocket = [](double x) { return box({ x - 4., -4., 16. }, { x + 4., 4., 24. }); };
    const auto other = box({ -9.5, -9.5, 10.5 }, { 9.5, 9.5, 29.5 }) - moved(its_make_cylinder(3., 40., PI / 24.), Vec3d(-6., 6., 0.));
    Project    project;
    const auto parts = project.split(project.import("part", { all_of({ plate, post }) }));
    REQUIRE(parts.size() == 2);
    const CR::RefreshPlan with = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, post - pocket(0.) }) } });
    INFO(reasons(with));
    REQUIRE(CR::apply_refresh(project.model, project.recipe, with).ok);
    REQUIRE(CR::mesh_volume(parts[1]->mesh().its) == Approx(8000. - 512.));

    SECTION("another body with a pocket at the same place")
    {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, other - pocket(1.) }) } });
        INFO(reasons(plan));
        CHECK(plan.level == Level::Ask);
        CHECK(plan.has(Reason::BodyReplaced));
        // It comes with its pocket when the user says that it is the same part.
        CR::Options yes;
        yes.levels[Reason::BodyReplaced] = Level::Warn;
        REQUIRE(CR::apply_refresh(project.model, project.recipe, CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, other - pocket(1.) }) } }, yes)).ok);
        CHECK(CR::mesh_volume(parts[1]->mesh().its) == Approx(CR::mesh_volume(other) - 512.));
        CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, other - pocket(1.) }) } }).level == Level::Silent);
    }
    SECTION("a new body has its pocket")
    {
        const auto            far_off = moved(other - pocket(1.), Vec3d(60., 0., 0.));
        const CR::RefreshPlan plan    = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, post - pocket(0.), far_off }) } });
        INFO(reasons(plan));
        REQUIRE(plan.new_bodies.size() == 1);
        CHECK(CR::mesh_volume(plan.new_bodies[0].mesh) == Approx(CR::mesh_volume(other) - 512.));
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
        CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, post - pocket(0.), far_off }) } }).level == Level::Silent);
        CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, post - pocket(0.), far_off }) } }).pieces.empty());
    }
    SECTION("a much larger body around the same pocket")
    {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, box({ -30., -30., 10. }, { 30., 30., 30. }) - pocket(0.) }) } });
        INFO(reasons(plan));
        CHECK(plan.level >= Level::Ask);
        for (const CR::PiecePlan &p : plan.pieces)
            CHECK(CR::mesh_volume(p.mesh) > 1000.); // not the pocket alone
    }
    SECTION("the same after the body was gone")
    {
        REQUIRE(CR::apply_refresh(project.model, project.recipe, CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", plate } })).ok);
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, other - pocket(1.) }) } });
        INFO(reasons(plan));
        for (const CR::PiecePlan &p : plan.pieces)
            CHECK(p.volume_id != parts[1]->id());
        const CR::RefreshPlan back = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, post - pocket(0.) }) } });
        INFO(reasons(back));
        REQUIRE(std::any_of(back.pieces.begin(), back.pieces.end(), [&](const CR::PiecePlan &p) { return p.volume_id == parts[1]->id() && std::abs(CR::mesh_volume(p.mesh) - (8000. - 512.)) < 1.; }));
    }
}

TEST_CASE("A part whose body was deleted does not take the body of its neighbour", "[recut][split][overlap]")
{
    const auto plate  = box({ -100., -100., -5. }, { 100., 100., 0. });
    const auto sleeve = tube(10., 5., 10., 30.), pin = moved(its_make_cylinder(4.5, 20., PI / 24.), Vec3d(0., 0., 10.)), thick = moved(its_make_cylinder(7., 20., PI / 24.), Vec3d(0., 0., 10.));
    const CR::ShellLinks links = CR::link_shells({ plate, sleeve, pin }, { plate, thick });
    INFO("sleeve " << links.now[1].size() << " pin " << links.now[2].size());
    CHECK(links.now[1].empty());
    CHECK(links.now[2] == std::vector<int> { 1 });

    Project                          project;
    ModelObject *                    object = project.import("part", { all_of({ plate, sleeve, pin }) });
    const std::vector<ModelVolume *> parts  = project.split(object);
    REQUIRE(parts.size() == 3);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, thick }) } });
    INFO(reasons(plan));
    for (const CR::PiecePlan &p : plan.pieces)
        if (p.volume_id == parts[1]->id())
            CHECK((plan.level >= Level::Ask || same(p.mesh, parts[1]->mesh().its)));

    // Something else in the place of the sleeve, or of both: nobody can know, so it is a question.
    const auto wedge = box({ -9., -3., 10. }, { 4., 12., 24. }) + box({ -9., -3., 10. }, { 12., 2., 14. });
    for (const auto &now : { all_of({ plate, wedge, pin }), all_of({ plate, wedge }) }) {
        const CR::RefreshPlan other = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } });
        INFO(reasons(other));
        CHECK(other.level == Level::Ask);
        CHECK(other.has(Reason::BodyReplaced));
        CR::Options both;
        both.pair_bodies = false;
        const CR::RefreshPlan kept = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }, both);
        for (const CR::PiecePlan &p : kept.pieces)
            CHECK(p.volume_id != parts[1]->id());
    }
}

TEST_CASE("Flat parts in one layer that change places are not taken for each other", "[recut][split][overlap]")
{
    // Top and bottom alone are more than half of the surface, and they lie on whatever is there now.
    const auto frame = [](double x) { return box({ x, 0., 0. }, { x + 60., 60., 3. }) - box({ x + 15., 15., -1. }, { x + 45., 45., 4. }); };
    const auto angle = [](double x) { return box({ x, 0., 0. }, { x + 60., 60., 3. }) - box({ x + 25., 25., -1. }, { x + 61., 61., 4. }); };
    const auto base  = box({ 0., 0., -10. }, { 120., 80., -5. });
    CR::ShellLinks links = CR::link_shells({ frame(0.), angle(70.) }, { angle(0.), frame(70.) });
    CHECK(links.now[0] == std::vector<int> { 1 });
    CHECK(links.now[1] == std::vector<int> { 0 });
    CHECK(links.moved[0].isApprox(Vec3d(70., 0., 0.), 1e-3));
    // The same next to a body that stays.
    links = CR::link_shells({ base, frame(0.), angle(70.) }, { base, angle(0.), frame(70.) });
    CHECK(links.now[0] == std::vector<int> { 0 });
    CHECK(links.now[1] == std::vector<int> { 2 });
    CHECK(links.now[2] == std::vector<int> { 1 });
    // An edit in place stays what it was, also next to a copy of the old shape.
    links = CR::link_shells({ frame(0.) }, { frame(0.) - box({ 2., 2., -1. }, { 6., 6., 4. }), frame(70.) });
    CHECK(links.now[0] == std::vector<int> { 0 });
    CHECK(bool(links.sure[0]));
}

namespace {
// Flat parts of 60 x 60 x 3 in one layer.
indexed_triangle_set flat_frame(double x) { return box({ x, 0., 0. }, { x + 60., 60., 3. }) - box({ x + 15., 15., -1. }, { x + 45., 45., 4. }); }
indexed_triangle_set flat_angle(double x) { return box({ x, 0., 0. }, { x + 60., 60., 3. }) - box({ x + 25., 25., -1. }, { x + 61., 61., 4. }); }
}

TEST_CASE("A flat part that took the place of a deleted one is still itself", "[recut][split][overlap][places]")
{
    const CR::ShellLinks links = CR::link_shells({ flat_frame(0.), flat_angle(70.) }, { flat_angle(0.) });
    CHECK(links.now[0].empty());
    CHECK(links.now[1] == std::vector<int> { 0 });
    CHECK(links.moved[1].isApprox(Vec3d(-70., 0., 0.), 1e-3));

    Project    project;
    const auto base  = box({ 0., 0., -10. }, { 120., 80., -5. });
    const auto parts = project.split(project.import("part", { all_of({ base, flat_frame(0.), flat_angle(70.) }) }));
    REQUIRE(parts.size() == 3);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ base, flat_angle(0.) }) } });
    INFO(reasons(plan));
    CHECK(plan.has(Reason::BodyGone));
    CHECK(plan.has(Reason::BodyMoved));
    for (const CR::PiecePlan &p : plan.pieces)
        CHECK(p.volume_id != parts[1]->id());
}

TEST_CASE("Flat parts that change places are told apart next to other edits and equal parts", "[recut][split][overlap][places]")
{
    const auto post = [](double height) { return box({ 0., 100., 0. }, { 20., 120., height }); };
    CR::ShellLinks links = CR::link_shells({ flat_frame(0.), flat_angle(70.), post(20.) }, { flat_angle(0.), flat_frame(70.), post(25.) });
    CHECK(links.now[0] == std::vector<int> { 1 });
    CHECK(links.now[1] == std::vector<int> { 0 });
    CHECK(links.now[2] == std::vector<int> { 2 });
    // Two of them are equal, and one of these slid a little.
    links = CR::link_shells({ flat_frame(0.), flat_frame(140.), flat_angle(70.) }, { flat_angle(0.), flat_frame(70.), flat_frame(141.) });
    CHECK(links.now[0] == std::vector<int> { 1 });
    CHECK(links.now[1] == std::vector<int> { 2 });
    CHECK(links.now[2] == std::vector<int> { 0 });
}

TEST_CASE("Two flat parts change places and one of them was edited, too", "[recut][split][overlap][places]")
{
    const auto frame = [](double x, double hole) { return box({ x, 0., 0. }, { x + 60., 60., 3. }) - box({ x + 30. - hole / 2., 30. - hole / 2., -1. }, { x + 30. + hole / 2., 30. + hole / 2., 4. }); };
    const auto links = [&](const std::vector<indexed_triangle_set> &now) { return CR::link_shells({ frame(0., 30.), flat_angle(70.) }, now); };
    // The one that was not edited is known by its shape. The other one is not taken for it.
    for (const auto &now : { std::vector<indexed_triangle_set> { flat_angle(0.), frame(70., 32.) }, std::vector<indexed_triangle_set> { flat_angle(0.), frame(70., 20.) } }) {
        const CR::ShellLinks out = links(now);
        CHECK(out.now[1] == std::vector<int> { 0 });
        CHECK((out.now[0].empty() || out.guess[0]));
    }
    // A copy of the old shape at a free place says nothing.
    CHECK(links({ frame(0., 30.), flat_angle(70.) - box({ 72., 2., -1. }, { 76., 6., 4. }), flat_angle(140.) }).now[1] == std::vector<int> { 1 });
}

TEST_CASE("An inlay that became one with its plate is refused", "[recut][split][overlap][places]")
{
    Project    project;
    const auto plate = box({ 0., 0., 0. }, { 100., 100., 3. }), inlay = box({ 30., 30., 0. }, { 70., 70., 3. });
    const auto parts = project.split(project.import("part", { all_of({ plate - box({ 30., 30., -1. }, { 70., 70., 4. }), inlay }) }));
    REQUIRE(parts.size() == 2);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", plate } });
    INFO(reasons(plan));
    CHECK(plan.level == Level::Refuse);
    CHECK(plan.has(Reason::BodiesMerged));
}

TEST_CASE("The outline of a flat part counts also when the new one has many slots", "[recut][split][overlap][places]")
{
    indexed_triangle_set vent = box({ -5., -3., 0. }, { 65., 63., 6. });
    for (int i = 0; i < 12; ++i)
        vent = vent - box({ 2., 3. + 4.5 * i, -1. }, { 58., 4. + 4.5 * i, 7. });
    const CR::ShellLinks links = CR::link_shells({ box({ 0., 0., 0. }, { 60., 60., 6. }) }, { vent });
    CHECK((links.now[0].empty() || links.guess[0]));
    // Slots alone are an edit.
    indexed_triangle_set same_plate = box({ 0., 0., 0. }, { 60., 60., 6. });
    for (int i = 0; i < 12; ++i)
        same_plate = same_plate - box({ 2., 3. + 4.5 * i, -1. }, { 58., 4. + 4.5 * i, 7. });
    const CR::ShellLinks edited = CR::link_shells({ box({ 0., 0., 0. }, { 60., 60., 6. }) }, { same_plate });
    CHECK(edited.now[0] == std::vector<int> { 0 });
    CHECK_FALSE(edited.guess[0]);
}

TEST_CASE("Another flat part in the place of a deleted one is a question", "[recut][split][overlap][places]")
{
    // It lies in the same layer, but no part of its outline is where the old one was.
    const auto base  = box({ 0., 0., -10. }, { 120., 80., -5. });
    const auto other = box({ 4., 3., 0. }, { 55., 57., 3. }) - box({ 30., 30., -1. }, { 61., 61., 4. });
    Project    project;
    const auto parts = project.split(project.import("part", { all_of({ base, flat_frame(0.) }) }));
    REQUIRE(parts.size() == 2);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ base, other }) } });
    INFO(reasons(plan));
    CHECK(plan.level == Level::Ask);
    CHECK(plan.has(Reason::BodyReplaced));
    // An edit leaves some of the outline: another hole, a longer end, a corner that is cut off.
    for (const auto &now : { box({ 0., 0., 0. }, { 60., 60., 3. }) - box({ 20., 10., -1. }, { 50., 50., 4. }), box({ 0., 0., 0. }, { 75., 60., 3. }) - box({ 15., 15., -1. }, { 45., 45., 4. }),
                             flat_frame(0.) - box({ 50., 50., -1. }, { 61., 61., 4. }) }) {
        const CR::RefreshPlan edit = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ base, now }) } });
        INFO(reasons(edit));
        CHECK(edit.level < Level::Ask);
        CHECK(edit.pieces.size() == 2);
    }
}

TEST_CASE("A part that got the old size of its neighbour is still itself", "[recut][split][overlap]")
{
    const auto in_place = [](const std::vector<indexed_triangle_set> &old, const std::vector<indexed_triangle_set> &now) {
        const CR::ShellLinks links = CR::link_shells(old, now);
        for (size_t i = 0; i < old.size(); ++i) {
            INFO(i);
            CHECK(links.now[i] == std::vector<int> { int(i) });
            CHECK(bool(links.sure[i]));
            CHECK_FALSE(bool(links.guess[i]));
        }
    };
    const auto post = [](double x, double height) { return box({ x, 0., 0. }, { x + 20., 20., height }); };
    in_place({ post(0., 20.), post(40., 25.) }, { post(0., 25.), post(40., 30.) });
    in_place({ post(0., 20.), post(40., 25.), post(80., 30.) }, { post(0., 25.), post(40., 30.), post(80., 35.) });
    const auto frame = [](double x, double hole) { return box({ x, 0., 0. }, { x + 60., 60., 3. }) - box({ x + 30. - hole / 2., 30. - hole / 2., -1. }, { x + 30. + hole / 2., 30. + hole / 2., 4. }); };
    in_place({ frame(0., 30.), frame(70., 20.) }, { frame(0., 20.), frame(70., 10.) });
    // Also when a new part has the size that is free now.
    const CR::ShellLinks links = CR::link_shells({ post(0., 20.), post(40., 25.) }, { post(0., 25.), post(40., 30.), post(80., 20.) });
    CHECK(links.now[0] == std::vector<int> { 0 });
    CHECK(links.now[1] == std::vector<int> { 1 });
}

TEST_CASE("A body in another size is a question when a body of another shape is there, too", "[recut][split][overlap]")
{
    // The block became a housing, and a battery lies in it now.
    const auto plate = box({ -60., -60., -10. }, { 60., 60., -5. }), block = box({ -20., -20., 1. }, { 20., 20., 21. }), battery = box({ -18., -17., 3. }, { 18., 17., 19. });
    const auto housing = box({ -21., -21., 0. }, { 21., 21., 22. }) - box({ -19., -19., 2. }, { 19., 19., 23. });
    const CR::ShellLinks links = CR::link_shells({ block }, { housing, battery });
    CHECK(bool(links.guess[0]));

    Project    project;
    const auto parts = project.split(project.import("part", { all_of({ plate, block }) }));
    REQUIRE(parts.size() == 2);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ plate, housing, battery }) } });
    INFO(reasons(plan));
    CHECK(plan.level == Level::Ask);
    CHECK(plan.has(Reason::BodyReplaced));
}

TEST_CASE("An old cut piece whose body is gone does not take a similar body elsewhere without a question", "[recut][infer][elsewhere]")
{
    const auto profile = [](double x, double side, double wall) { return box({ x, 0., 0. }, { x + side, side, 30. }) - box({ x + wall, wall, -1. }, { x + side + 1., side + 1., 31. }); };
    const auto base    = box({ 0., 40., 0. }, { 120., 80., 5. });
    const auto file    = all_of({ base, profile(0., 20., 4.), profile(40., 24., 5.) });
    Project      project;
    ModelObject *object = project.import("part", { file });
    const auto   parts  = project.split(object);
    REQUIRE(parts.size() == 3);
    int        op   = -1;
    const auto live = project.cut(object, cut_at(*object, { 60., 40., 10. }, Vec3d::UnitZ()), op);
    forget(project);
    for (ModelObject *o : live)
        for (ModelVolume *v : o->volumes) {
            const Vec3d size = v->mesh().bounding_box().size();
            if (std::abs(size.x() - 20.) > 0.01)
                continue;
            const auto inferred = CR::infer_view(v->mesh().its, file);
            REQUIRE(inferred);
            REQUIRE(CR::adopt_piece(project.recipe, *v, *inferred, "part.stl").can_refresh);
        }
    REQUIRE_FALSE(project.recipe.journal.ops.empty());
    CR::Options linked;
    linked.same_part = true;
    const auto plan_with = [&](const indexed_triangle_set &now) { return CR::plan_refresh(project.model, project.recipe, { { "part.stl", now } }, linked); };
    for (const auto &now : { all_of({ base, profile(40., 24., 5.) }), profile(40., 24., 5.) }) {
        const CR::RefreshPlan plan = plan_with(now);
        INFO(reasons(plan));
        CHECK(plan.level >= Level::Ask);
    }
    // In its place it may change its size without one.
    const CR::RefreshPlan plan = plan_with(all_of({ base, profile(0., 22., 4.4), profile(40., 24., 5.) }));
    INFO(reasons(plan));
    CHECK(plan.level < Level::Ask);
    CHECK(plan.pieces.size() == 2);
}

TEST_CASE("Where the parts of a file touch, no reading of an old cut is lost", "[recut][infer][readings]")
{
    // Equal ends. One of them stands against a block, and the corners of that face are on both bodies.
    const auto   bar   = box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. });
    const auto   block = [](double x) { return box({ x, -10., -10. }, { x + 40., 30., 30. }); };
    for (const double turn : { 0., PI }) {
        Project      project;
        ModelObject *object = project.import("bar", { bar });
        object->instances[0]->set_rotation(Vec3d(0., 0., turn));
        CR::CutCall call;
        call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(20., 0., 0.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int        op   = -1;
        const auto live = project.cut(object, call, op);
        REQUIRE(live.size() == 2);
        for (const ModelObject *o : live) {
            const auto &piece = o->volumes[0]->mesh().its;
            const auto  alone = CR::infer_view(piece, bar);
            REQUIRE(alone);
            CHECK(alone->readings.size() == 2);
            for (const auto &file : { all_of({ block(30.), bar }), all_of({ bar, block(30.) }), all_of({ block(-70.), bar }), all_of({ bar, block(-70.) }) }) {
                const auto next_to = CR::infer_view(piece, file);
                REQUIRE(next_to);
                INFO("turn " << turn << " size " << o->volumes[0]->mesh().bounding_box().size().x() << " equal " << next_to->equal_bodies << " poses " << next_to->poses);
                CHECK(next_to->readings.size() == alone->readings.size());
                CHECK(next_to->equal_bodies == 0);
            }
        }
    }
}

TEST_CASE("Two cuts that cross lose no reading next to another part", "[recut][infer][readings]")
{
    // The second cut makes corners in the middle of the first cut face. They are inside the part and on no surface.
    const auto bar = box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. }) + box({ -34., 8., 1. }, { -29., 12., 4. }) + box({ 29., 8., 1. }, { 34., 12., 4. });
    const auto block = [](double x) { return box({ x, -10., -10. }, { x + 40., 30., 30. }); };
    int        with_two = 0, with_inner = 0;
    for (const double turn : { 0., PI })
        for (const bool along_first : { true, false }) {
            Project      project;
            ModelObject *object = project.import("bar", { bar });
            object->instances[0]->set_rotation(Vec3d(0., 0., turn));
            auto cut = [&project](ModelObject *o, bool along) {
                const BoundingBoxf3 box = o->instance_bounding_box(0, true);
                CR::CutCall         call;
                call.C          = along ? plane_at(Vec3d(box.center().x(), box.center().y(), box.min.z() + 5.), Transform3d::Identity()) : plane_at(box.center() + Vec3d(20., 0., 0.), rotation_to(Vec3d::UnitX()));
                call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
                int op          = -1;
                return project.cut(o, call, op);
            };
            std::vector<indexed_triangle_set> pieces;
            for (ModelObject *half : cut(object, along_first))
                for (const ModelObject *o : cut(half, !along_first))
                    pieces.push_back(o->volumes[0]->mesh().its);
            REQUIRE(pieces.size() == 4);
            for (const indexed_triangle_set &piece : pieces) {
                const auto alone = CR::infer_view(piece, bar);
                REQUIRE(alone);
                with_two += alone->readings.size() == 2;
                const auto tree = CR::build_tree(bar);
                for (const Vec3d &p : CR::points_of(piece))
                    if (CR::distance_to(bar, tree, alone->view.M.inverse() * p) > 1.) {
                        ++with_inner;
                        break;
                    }
                for (const auto &file : { all_of({ block(84.), bar }), all_of({ bar, block(84.) }), all_of({ block(34.), bar }), all_of({ bar, block(34.) }) }) {
                    const auto next_to = CR::infer_view(piece, file);
                    REQUIRE(next_to);
                    INFO("turn " << turn << " along first " << along_first << " size " << CR::used_bounding_box(piece).size().transpose() << " reproduced " << next_to->reproduced << " equal " << next_to->equal_bodies << " poses " << next_to->poses << " alone " << alone->poses);
                    CHECK(next_to->reproduced == alone->reproduced);
                    CHECK(next_to->readings.size() == alone->readings.size());
                    CHECK(next_to->equal_bodies == 0);
                }
            }
        }
    CAPTURE(with_two, with_inner);
    CHECK(with_two > 0);
    CHECK(with_inner > 0);
}

TEST_CASE("A record that gets its id after the plan was made is not another record", "[recut][refresh]")
{
    // onslicer-cli writes no id. The app gives one to the project at the first reload, after the questions.
    Project      project;
    ModelObject *object = project.import("part", { box({ 0., 0., 0. }, { 40., 30., 20. }) });
    int          op     = -1;
    project.cut(object, cut_at(*object, { 20., 15., 10. }, Vec3d::UnitZ()), op);
    REQUIRE(op == 0);
    project.recipe.journal.id.clear();
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", box({ 0., 0., 0. }, { 40., 30., 24. }) } });
    project.recipe.journal.id  = "11111111-2222-3333-4444-555555555555";
    CHECK(CR::apply_refresh(project.model, project.recipe, plan).ok);
    CHECK(project.recipe.journal.id == "11111111-2222-3333-4444-555555555555");
}

TEST_CASE("Half of a tube that equals a spacer in the same file can be both", "[recut][infer][equal]")
{
    const auto   part = all_of({ tube(10., 6., 0., 60.), moved(tube(10., 6., 0., 30.), { 50., 0., 0. }) });
    Project      project;
    ModelObject *object = project.import("part", { tube(10., 6., 0., 60.) });
    int          op     = -1;
    const auto   live   = project.cut(object, cut_at(*object, { 0., 0., 30. }, Vec3d::UnitZ()), op);
    REQUIRE(live.size() == 2);
    for (const ModelObject *o : live) {
        const auto inferred = CR::infer_view(o->volumes[0]->mesh().its, part);
        REQUIRE(inferred);
        INFO(inferred->readings.size());
        CHECK(inferred->reproduced);
        CHECK(inferred->equal_bodies == 1);
        CR::Recipe recipe;
        CHECK_FALSE(CR::adopt_piece(recipe, *o->volumes[0], *inferred, "part.stl").can_refresh);
    }
    // The same with boxes. Alone, half of a box is not worked out at all.
    const auto bar = box({ 0., 0., 0. }, { 10., 20., 60. }), block = box({ 0., 0., 0. }, { 10., 20., 30. });
    CHECK_FALSE(CR::infer_view(block, bar));
    const auto inferred = CR::infer_view(moved(block, { -5., -10., -15. }), all_of({ bar, moved(block, { 50., 0., 0. }) }));
    REQUIRE(inferred);
    CHECK(inferred->equal_bodies == 1);
    // A spacer of another length is no doubt.
    const auto clear = CR::infer_view(moved(block, { -5., -10., -15. }), all_of({ box({ 0., 0., 0. }, { 10., 20., 25. }), moved(block, { 50., 0., 0. }) }));
    REQUIRE(clear);
    CHECK(clear->equal_bodies == 0);
}

TEST_CASE("The other piece of a cut tells which reading is right", "[recut][infer][readings]")
{
    // Equal ends, and a hole off the middle that only the long piece has.
    const auto   part = box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. }) - box({ -12., 1., -1. }, { -6., 5., 14. });
    Project      project;
    ModelObject *object = project.import("bar", { part });
    object->instances[0]->set_rotation(Vec3d(0., 0., PI));
    CR::CutCall call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(20., 0., 0.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op   = -1;
    const auto live = project.cut(object, call, op);
    forget(project);
    for (ModelObject *o : live)
        for (ModelVolume *v : o->volumes)
            v->source.input_file = "old.3mf";
    const CR::OldPieces found = CR::adopt_old_pieces(project.model, project.recipe, { live[0]->volumes[0], live[1]->volumes[0] }, "/x/bar.stl", part, {});
    REQUIRE(found.found.size() == 2);
    // The program does not turn a cut piece back, so both have a turn or neither.
    std::string used;
    std::vector<double> at;
    for (const CR::Op &o : project.recipe.journal.ops) {
        const CR::View v = CR::derive_view(project.recipe.journal, int(&o - project.recipe.journal.ops.data()), 0);
        REQUIRE(v.cells.front().size() == 1);
        at.push_back(v.cells.front()[0].n.x() * v.cells.front()[0].d);
        used += std::to_string(at.back()) + " ";
    }
    INFO(used);
    REQUIRE(at.size() == 2);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { found.source, part + box({ 26., 8., 7. }, { 28., 12., 15. }) } });
    INFO(reasons(plan));
    REQUIRE(at[0] * at[1] == Approx(-400.).epsilon(1e-3)); // the likely reading of the short piece is the wrong one
    CHECK(plan.level == Level::Ask);
    CHECK(CR::question(plan, project.recipe).ask == CR::Ask::Reading);
    const CR::ReadingChoice choice = CR::reading_choice(plan, project.recipe);
    CHECK_FALSE(choice.likely);
    REQUIRE(choice.readings.size() == 2);
    // The other one fits the long piece: no question is left.
    CR::Recipe right = project.recipe;
    REQUIRE(CR::use_reading(right, plan, choice.readings[1].first));
    const CR::RefreshPlan after = CR::plan_refresh(project.model, right, { { found.source, part + box({ 26., 8., 7. }, { 28., 12., 15. }) } });
    INFO(reasons(after));
    CHECK(after.level == Level::Warn);
    CHECK(after.has(Reason::ReadingChosen));
}

TEST_CASE("An equal body around the origin is not taken with the place of another one", "[recut][infer][equal]")
{
    auto       peg  = [](double x) { return moved(its_make_cylinder(4., 10., PI / 24.), { x, 0., -5. }); };
    const auto file = all_of({ peg(-20.), peg(0.), peg(20.) });
    const auto inferred = CR::infer_view(moved(peg(0.), Vec3d::Zero()), file);
    REQUIRE(inferred);
    CHECK(inferred->reproduced);
    CHECK(same(CR::apply_view(inferred->view, inferred->solid), peg(0.)));
}

// ---- Names ---------------------------------------------------------------------------------

namespace {
// Equal pegs without anything else, moved by the user, so that only the numbers tell.
struct Moved
{
    Project                    project;
    std::vector<ModelVolume *> parts;
    explicit Moved(const indexed_triangle_set &file)
    {
        parts = project.split(project.import("part", { file }));
        forget(project);
        for (size_t i = 0; i < parts.size(); ++i)
            parts[i]->set_offset(parts[i]->get_offset() + Vec3d(0., 13. * double(i * i), 0.));
    }
    std::vector<double> bodies() const
    {
        std::vector<double> out;
        for (const CR::Op &op : project.recipe.journal.ops)
            for (const CR::Output &o : op.outputs)
                out.push_back(o.gens.front().bodies.front().center.x());
        return out;
    }
};
indexed_triangle_set peg(double x) { return box({ x, 0., 0. }, { x + 8., 8., 10. }); }
}

TEST_CASE("The number in a name counts only for its own file", "[recut][split][names]")
{
    // Two files that hold the same pegs. One of the second file has a shape of its own that is in both.
    const auto file = all_of({ peg(0.), peg(20.), peg(40.), box({ 60., 0., 0. }, { 75., 30., 4. }) });
    Moved      s(file);
    const auto others = s.project.split(s.project.import("other", { file }));
    forget(s.project);
    std::vector<ModelVolume *> all = s.parts;
    all.insert(all.end(), others.begin(), others.end());
    const std::string stem = GENERATE("other.stl", "other.step", "clip");
    INFO(stem);
    for (size_t i = 0; i < 4; ++i) {
        s.parts[i]->name = "part.stl_" + std::to_string(i + 1);
        others[i]->name  = stem + "_" + std::to_string(i + 1);
        others[i]->set_offset(others[i]->get_offset() + Vec3d(0., 17. * double(i * i), 0.));
    }
    const CR::SplitParts r = CR::adopt_split(s.project.recipe, all, file, "part.stl");
    CHECK(r.found.size() >= 4);
    for (ModelVolume *v : s.parts)
        CHECK(std::count(r.found.begin(), r.found.end(), v) == 1);
    for (size_t i = 0; i < 4; ++i) {
        INFO(others[i]->name);
        // A part that was only renamed can be told by its shape, but not by a number. A file name says that it is from there.
        if (i < 3 || stem != "clip")
            CHECK(std::count(r.found.begin(), r.found.end(), others[i]) == 0);
    }
}

TEST_CASE("Bodies that the program drops are not counted", "[recut][split][names]")
{
    const auto file = all_of({ box({ -20., 0., 0. }, { -19.9, 0.1, 0.1 }), peg(0.), peg(20.), peg(40.) });
    Moved      s(file);
    REQUIRE(s.parts.size() == 3);
    REQUIRE(s.parts[0]->name == "part#0.stl_1");
    for (size_t i = 0; i < s.parts.size(); ++i)
        s.parts[i]->name = "part.stl_" + std::to_string(i + 1);
    const CR::SplitParts r = CR::adopt_split(s.project.recipe, s.parts, file, "part.stl");
    if (!r.found.empty())
        CHECK_THAT(s.bodies(), Catch::Approx(std::vector<double> { 4., 24., 44. }));
}

// ---- What the user is told, and what is kept ------------------------------------------------

TEST_CASE("A body that is gone is told also when nothing else is left", "[recut][split][told]")
{
    const auto   file = all_of({ box({ 0., 0., 0. }, { 20., 30., 20. }), box({ 40., 0., 0. }, { 70., 10., 15. }), box({ 80., 0., 0. }, { 90., 10., 35. }) });
    Project      project;
    ModelObject *object = project.import("part", { file });
    project.split(object);
    object->delete_volume(1);
    object->delete_volume(0);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", all_of({ box({ 0., 0., 0. }, { 20., 30., 20. }), box({ 40., 0., 0. }, { 70., 10., 15. }) }) } });
    INFO(reasons(plan));
    REQUIRE(plan.has(Reason::BodyGone));
    const CR::Question q = CR::question(plan, project.recipe);
    INFO(q.text);
    CHECK(q.ask == CR::Ask::Refuse); // "The parts cannot be reloaded:"
    CHECK(q.text.find("The body of this piece is no longer in the part.") != std::string::npos);
}

TEST_CASE("A support blocker in the hole of a connector stays when the connector is dropped", "[recut][connectors][drop]")
{
    const auto   old_mesh = box({ 0., 0., 0. }, { 60., 40., 20. }), narrow = box({ 0., 0., 0. }, { 60., 30., 20. });
    Project      project;
    ModelObject *object = project.import("part", { old_mesh });
    CR::CutCall  call   = cut_at(*object, { 30., 20., 10. }, Vec3d::UnitX());
    call.attributes = call.attributes | Attr::CreateDowels;
    const Vec3d off = Vec3d(30., 20., 10.) - Vec3d(call.C.translation());
    call.connectors = { connector(CutConnectorType::Dowel, Vec3d(30., 10., 10.) - off, 3., 6., 0.1), connector(CutConnectorType::Dowel, Vec3d(30., 34., 10.) - off, 3., 6., 0.1) };
    CR::add_connector_volumes(*object, call.connectors, call.C);
    int        op   = -1;
    const auto live = project.cut(object, call, op);
    REQUIRE(project.recorded.can_refresh);
    // One that the user made is a bit larger than the hole. A new volume, as a copy would keep the id.
    const ModelVolumeType type = GENERATE(ModelVolumeType::SUPPORT_BLOCKER, ModelVolumeType::SUPPORT_ENFORCER, ModelVolumeType::PARAMETER_MODIFIER, ModelVolumeType::NEGATIVE_VOLUME);
    INFO("type " << int(type));
    std::set<ObjectID>    mine;
    const CR::SourceFiles files { { "part#0.stl", narrow } };
    CR::RefreshPlan       plan = CR::plan_refresh(project.model, project.recipe, files);
    INFO(reasons(plan));
    REQUIRE(plan.dropped.size() == 2);
    const size_t before = plan.dropped.size();
    for (const CR::DroppedConnector &d : plan.dropped) {
        ModelObject &        o    = *project.model.objects[d.object];
        // The matrix of a hole scales it, so go by where it is. It stands along x.
        indexed_triangle_set hole = o.volumes[d.volume]->mesh().its;
        its_transform(hole, o.volumes[d.volume]->get_matrix());
        const BoundingBoxf3  at   = CR::used_bounding_box(hole);
        REQUIRE(at.size().y() == Approx(6.2).margin(0.1));
        ModelVolume *        v    = o.add_volume(TriangleMesh(moved(turned(moved(its_make_cylinder(3.5, 8., PI / 24.), Vec3d(0., 0., -4.)), 90., Vec3d::UnitY()), at.center())), type);
        CHECK(v->mesh().bounding_box().transformed(v->get_matrix()).center().isApprox(at.center(), 1e-3));
        v->name = "mine";
        mine.insert(v->id());
        REQUIRE(v->id() != d.volume_id);
    }
    plan = CR::plan_refresh(project.model, project.recipe, files);
    CHECK(plan.dropped.size() == before);
    for (const CR::DroppedConnector &d : plan.dropped) {
        CHECK(mine.count(d.volume_id) == 0);
    }
    for (const CR::ConnectorPlan &c : plan.connectors)
        CHECK(c.name != "mine");
}

TEST_CASE("A record that the program cannot have written is refused", "[recut][json][untrusted]")
{
    Project      project;
    ModelObject *object = project.import("part", { all_of({ peg(0.), box({ 20., 0., 0. }, { 40., 30., 20. }) }) });
    project.split(object);
    int op = -1;
    project.cut(object, cut_at(*object, { 20., 15., 5. }, Vec3d::UnitZ()), op);
    REQUIRE(project.recipe.journal.ops.size() == 2);
    const nlohmann::json good = nlohmann::json::parse(CR::to_json(project.recipe.journal));
    REQUIRE(CR::from_json(good.dump()));
    for (const char *list : { "inputs", "outputs" })
        for (size_t i : { 0, 1 }) {
            nlohmann::json bad = good;
            REQUIRE(bad["ops"][i].contains(list));
            bad["ops"][i][list] = nlohmann::json::array();
            INFO(list << " of " << i);
            CHECK_FALSE(CR::from_json(bad.dump()));
        }
    {
        nlohmann::json bad       = good;
        bad["ops"]               = nlohmann::json::array({ good["ops"][0] });
        bad["ops"][0]["inputs"]  = nlohmann::json::array();
        bad["ops"][0]["outputs"] = nlohmann::json::array();
        CHECK_FALSE(CR::from_json(bad.dump()));
    }
    // Numbers that point to something inside of the record. The second cut is made from an output of the first one.
    REQUIRE(good["ops"][1]["inputs"][0]["op"] == 0);
    const int made = int(good["ops"][0]["outputs"].size()), used = int(good["ops"][1]["inputs"].size());
    for (const auto &[list, key, number] : { std::make_tuple("inputs", "op", 1), std::make_tuple("inputs", "op", 2), std::make_tuple("inputs", "op", 1000000), std::make_tuple("inputs", "output", made),
                                             std::make_tuple("inputs", "output", -1), std::make_tuple("outputs", "input", used), std::make_tuple("outputs", "input", -1) }) {
        nlohmann::json bad          = good;
        bad["ops"][1][list][0][key] = number;
        INFO(list << " " << key << " " << number);
        CHECK_FALSE(CR::from_json(bad.dump()));
    }
    for (const char *matrix : { "I0", "X" }) {
        nlohmann::json bad = good;
        nlohmann::json &at = std::string(matrix) == "X" ? bad["ops"][1]["inputs"][0] : bad["ops"][1];
        INFO(matrix);
        REQUIRE(at.contains(matrix));
        REQUIRE(at[matrix].size() == 12);
        at[matrix] = std::vector<double>(12, 0.);
        CHECK_FALSE(CR::from_json(bad.dump()));
    }
    // A part can be scaled a lot.
    for (double scale : { 1e-3, 1e3 }) {
        nlohmann::json other = good;
        other["ops"][1]["I0"] = std::vector<double> { scale, 0., 0., 0., 0., scale, 0., 0., 0., 0., scale, 0. };
        CHECK(CR::from_json(other.dump()));
    }
    // Each dovetail cut can make three cells of one.
    for (const auto &[mode, length, fine] : { std::make_tuple("groove", 8, true), std::make_tuple("groove", 9, false), std::make_tuple("groove", 40, false), std::make_tuple("planar", 200, true),
                                              std::make_tuple("planar", 201, false), std::make_tuple("planar", 100000, false) }) {
        nlohmann::json bad = good, cut = good["ops"][1];
        cut["mode"]        = mode;
        cut["inputs"]      = nlohmann::json::array({ good["ops"][1]["inputs"][0] });
        cut["outputs"]     = nlohmann::json::array({ good["ops"][1]["outputs"][0] });
        cut["rotation"]    = std::vector<double> { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0. };
        cut["groove"]      = { { "depth", 5. }, { "width", 10. }, { "flaps_angle", 1. }, { "angle", 0. }, { "depth_tolerance", 0.1 }, { "width_tolerance", 0.1 } };
        bad["ops"]         = nlohmann::json::array();
        for (int i = 0; i < length; ++i) {
            cut["inputs"][0]["solid"]  = i == 0 ? 0 : -1;
            cut["inputs"][0]["op"]     = i - 1;
            cut["inputs"][0]["output"] = i == 0 ? -1 : 0;
            bad["ops"].push_back(cut);
        }
        INFO(mode << " " << length);
        CHECK(CR::from_json(bad.dump()).has_value() == fine);
    }
}
