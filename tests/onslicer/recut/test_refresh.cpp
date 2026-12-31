// plan_refresh() and apply_refresh(): nothing changes before apply, all pieces or none, and a reason for every refusal.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutReload.hpp"

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::Level;
using CR::Reason;

namespace {

// A 60 x 40 x 20 block with a hole. The cut is at x = 30.
indexed_triangle_set block(double y1 = 40., double z1 = 20., double hole_x = 15.)
{
    return box({ 0., 0., 0. }, { 60., y1, z1 }) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(hole_x, 22., -10.));
}

CR::CutCall cut_at_30(const Transform3d &pose = Transform3d::Identity())
{
    CR::CutCall call;
    call.C          = plane_at(pose * Vec3d(30., 20., 10.), without_offset(pose) * rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    return call;
}

struct Cut30
{
    Project                    project;
    std::vector<ModelObject *> pieces;
    explicit Cut30(const std::vector<indexed_triangle_set> &solids, CR::CutCall call = cut_at_30(), const std::function<void(ModelObject &)> &before = {})
    {
        ModelObject *object = project.import("part", solids);
        if (!call.connectors.empty())
            CR::add_connector_volumes(*object, call.connectors, call.C);
        if (before)
            before(*object);
        int op = -1;
        pieces = project.cut(object, call, op);
    }
    CR::RefreshPlan plan(const indexed_triangle_set &now, const CR::Options &options = {}) const { return CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }, options); }
    CR::ApplyResult apply(const CR::RefreshPlan &plan, const CR::Options &options = {}) { return CR::apply_refresh(project.model, project.recipe, plan, options); }
};

// Everything a refresh may touch.
struct State
{
    struct Volume { ObjectID id; const TriangleMesh *mesh; Transform3d matrix; Vec3d offset; std::string guid, paint; };
    std::vector<Volume>      volumes;
    std::vector<Transform3d> instances;
    std::string              journal;
    size_t                   solids;
    State(const Model &model, const CR::Recipe &recipe) : journal(CR::to_json(recipe.journal)), solids(recipe.solids.size())
    {
        for (const ModelObject *o : model.objects) {
            for (const ModelVolume *v : o->volumes) {
                std::string paint;
                for (size_t f = 0; f < v->mesh().its.indices.size(); ++f)
                    paint += v->supported_facets.get_triangle_as_string(int(f)) + ".";
                volumes.push_back({ v->id(), v->mesh_ptr(), v->get_matrix(), v->source.mesh_offset, v->part_guid(), paint });
            }
            for (const ModelInstance *i : o->instances)
                instances.push_back(i->get_matrix());
        }
    }
    bool operator==(const State &o) const
    {
        if (journal != o.journal || solids != o.solids || volumes.size() != o.volumes.size() || instances.size() != o.instances.size())
            return false;
        for (size_t i = 0; i < volumes.size(); ++i)
            if (volumes[i].id != o.volumes[i].id || volumes[i].mesh != o.volumes[i].mesh || volumes[i].matrix.matrix() != o.volumes[i].matrix.matrix() || volumes[i].offset != o.volumes[i].offset ||
                volumes[i].guid != o.volumes[i].guid || volumes[i].paint != o.volumes[i].paint)
                return false;
        for (size_t i = 0; i < instances.size(); ++i)
            if (instances[i].matrix() != o.instances[i].matrix())
                return false;
        return true;
    }
};

indexed_triangle_set in_out(const ModelVolume &v) { return moved(v.mesh().its, v.source.mesh_offset); }
const ModelVolume &  solid_of(const ModelObject &o)
{
    for (const ModelVolume *v : o.volumes)
        if (is_solid(*v))
            return *v;
    throw std::runtime_error("no solid");
}

} // namespace

TEST_CASE("A plan changes nothing, and a failed apply leaves all pieces alone", "[recut][plan]")
{
    Cut30       c({ block() });
    const State before(c.project.model, c.project.recipe);
    REQUIRE(c.project.recorded.can_refresh);
    for (ModelObject *o : c.pieces)
        for (size_t f = 0; f < o->volumes[0]->mesh().its.indices.size(); ++f)
            o->volumes[0]->supported_facets.set_triangle_from_string(int(f), "4");
    const State painted(c.project.model, c.project.recipe);
    CHECK_FALSE(before == painted); // the comparison sees paint

    const CR::RefreshPlan plan = c.plan(block(44.));
    CHECK(painted == State(c.project.model, c.project.recipe));
    CHECK(plan.level == Level::Silent);
    REQUIRE(plan.pieces.size() == 2);

    // Canceled at the second piece, and in the middle of its paint.
    for (int allowed : { 0, 1, 2, 3, 5 }) {
        int         calls = 0;
        CR::Options options;
        options.cancel = [&] { return ++calls > allowed; };
        const CR::ApplyResult result = c.apply(plan, options);
        INFO("allowed " << allowed << ", calls " << calls);
        CHECK_FALSE(result.ok);
        CHECK(result.error == Reason::Canceled);
        CHECK(painted == State(c.project.model, c.project.recipe));
    }

    // The second piece was edited after the plan was made.
    {
        Cut30                 other({ block() });
        const CR::RefreshPlan old = other.plan(block(44.));
        ModelVolume &         v   = *other.pieces[1]->volumes[0];
        v.set_mesh(v.mesh().its + box({ -3., -3., 0. }, { 3., 3., 25. }));
        const State           edited(other.project.model, other.project.recipe);
        const CR::ApplyResult result = other.apply(old);
        CHECK(result.error == Reason::PlanOutdated);
        CHECK(edited == State(other.project.model, other.project.recipe));
        const CR::RefreshPlan again = other.plan(block(44.));
        CHECK(again.has(Reason::PieceEdited));
        CHECK(again.level == Level::Refuse);
        CHECK(other.apply(again).error == Reason::PlanRefused);
        CHECK(edited == State(other.project.model, other.project.recipe));
    }

    // The second piece got paint of too many levels after the plan was made.
    {
        Cut30                 other({ block() });
        const CR::RefreshPlan old = other.plan(block(44.));
        REQUIRE(old.pieces.size() == 2);
        other.pieces[1]->volumes[0]->supported_facets.set_triangle_from_string(0, std::string(66, '4') + std::string(65, '1'));
        const State           deep(other.project.model, other.project.recipe);
        const CR::ApplyResult result = other.apply(old);
        CHECK_FALSE(result.ok);
        CHECK(std::string(result.error ? CR::to_string(*result.error) : "") == "paint-too-deep");
        CHECK(deep == State(other.project.model, other.project.recipe));
    }

    // Applied, then applied again.
    const CR::ApplyResult result = c.apply(plan);
    REQUIRE(result.ok);
    CHECK(result.changed == std::vector<std::pair<size_t, size_t>> { { 0, 0 }, { 1, 0 } });
    CHECK(c.apply(plan).error == Reason::PlanOutdated);
    CHECK(CR::mesh_volume(c.pieces[0]->volumes[0]->mesh().its) + CR::mesh_volume(c.pieces[1]->volumes[0]->mesh().its) == Approx(CR::mesh_volume(block(44.))).epsilon(1e-5));
    const CR::RefreshPlan same = c.plan(block(44.));
    CHECK(same.has(Reason::Unchanged));
    CHECK(same.level == Level::Silent);
    CHECK(c.apply(same).error == Reason::Unchanged);
    CHECK(c.plan(indexed_triangle_set()).level == Level::Refuse);
    CHECK(CR::plan_refresh(c.project.model, c.project.recipe, { { "other file", block() } }).has(Reason::NothingToRefresh));
}

TEST_CASE("Refresh after refresh gives what a new cut of the last mesh gives", "[recut][plan][repeat]")
{
    Rng               rng(3);
    Transform3d       pose = rng.rotation();
    const auto        pose_it = [&pose](ModelObject &o) { o.instances.front()->set_transformation(Geometry::Transformation(pose)); };
    const CR::CutCall call    = cut_at_30(pose);
    Cut30             c({ block() }, call, pose_it);
    Model             undo = c.project.model;
    for (const indexed_triangle_set &now : { block(42.), block(42., 23.), block(41., 22., 18.), block(42., 21., 18.) }) {
        const CR::RefreshPlan plan = c.plan(now);
        REQUIRE(plan.can_apply());
        REQUIRE(c.apply(plan).ok);
        Cut30 fresh({ now }, call, pose_it);
        for (int i = 0; i < 2; ++i) {
            CHECK(CR::compare(in_out(*c.pieces[i]->volumes[0]), in_out(*fresh.pieces[i]->volumes[0])).within(1e-3, 1e-5));
            CHECK((c.pieces[i]->instances[0]->get_matrix().matrix() - fresh.pieces[i]->instances[0]->get_matrix().matrix()).topLeftCorner<3, 3>().cwiseAbs().maxCoeff() < 1e-9);
        }
    }
    CHECK(c.project.recipe.journal.ops[0].outputs[0].gens.size() == 5);

    // Undo brings back an old piece while the recipe has gone on: the next refresh starts from what is there.
    const CR::RefreshPlan plan = CR::plan_refresh(undo, c.project.recipe, { { "part#0.stl", block(42., 21., 18.) } });
    CHECK(plan.pieces.size() == 2);
    CHECK_FALSE(plan.has(Reason::Unchanged));
    CHECK(CR::apply_refresh(undo, c.project.recipe, plan).ok);
}

TEST_CASE("Copies of a piece are refreshed together", "[recut][plan][copy]")
{
    Cut30        c({ block() });
    ModelObject *copy = c.project.model.add_object(*c.pieces[0]);
    copy->name        = "copy";
    copy->instances.front()->set_offset(Vec3d(200., 10., 0.));
    // An instance that became an object keeps the id. Copy and paste gives a new one, and the program notes what was copied.
    const bool own_id = GENERATE(false, true);
    INFO("the copy has an id of its own: " << own_id);
    if (own_id)
        copied(*c.pieces[0]->volumes[0], *copy->volumes[0]);
    const std::string id = copy->volumes[0]->part_guid();
    REQUIRE((id == c.pieces[0]->volumes[0]->part_guid()) != own_id);
    // Another copy lost its place in the object: turned inside its object.
    const Transform3d turned = Geometry::translation_transform(Vec3d(3., 4., 5.)) * Rng(5).rotation() * copy->volumes[0]->get_matrix();
    copy->volumes[0]->set_transformation(turned);
    const Transform3d to_object = turned * Geometry::translation_transform(-copy->volumes[0]->source.mesh_offset);

    const CR::RefreshPlan plan = c.plan(block(44.));
    REQUIRE(plan.pieces.size() == 3);
    REQUIRE(c.apply(plan).changed.size() == 3);
    CHECK(CR::compare(c.pieces[0]->volumes[0]->mesh().its, copy->volumes[0]->mesh().its).max_dev < 1e-6);
    CHECK(copy->volumes[0]->part_guid() == id);
    CHECK(c.project.recipe.journal.ops[0].outputs[0].gens.size() == 2);
    // Out frame to object frame is as before, so points of the part stay where they were.
    CHECK((copy->volumes[0]->get_matrix().matrix() - (to_object * Geometry::translation_transform(copy->volumes[0]->source.mesh_offset)).matrix()).cwiseAbs().maxCoeff() < 1e-9);
    CHECK(c.plan(block(44.)).has(Reason::Unchanged));

    // One copy is cut again. The original and both halves follow.
    CR::CutCall call;
    call.C          = plane_at(without_offset(copy->instances[0]->get_matrix()) * copy->volumes[0]->get_matrix() * Vec3d(0., 0., 0.), Rng(8).rotation());
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op = -1;
    c.project.cut(copy, call, op);
    REQUIRE(op == 1);
    REQUIRE(c.project.recorded.can_refresh);
    const CR::RefreshPlan next = c.plan(block(42.));
    CHECK(next.pieces.size() == 4);
    CHECK_FALSE(next.has(Reason::PieceMissing));
    CHECK(c.apply(next).ok);
}

TEST_CASE("Missing, unknown and look-alike pieces", "[recut][plan][identity]")
{
    // Both halves of a plain box look the same.
    const indexed_triangle_set old_mesh = box({ 0., 0., 0. }, { 60., 40., 20. }), new_mesh = box({ 0., 0., 0. }, { 60., 42., 20. });
    SECTION("one piece deleted")
    {
        Cut30 c({ old_mesh });
        c.project.model.delete_object(c.pieces[0]);
        const CR::RefreshPlan plan = c.plan(new_mesh);
        CHECK(plan.has(Reason::PieceMissing));
        CHECK(plan.level == Level::Warn);
        CHECK(c.apply(plan).changed.size() == 1);
    }
    SECTION("one guid lost: a piece that only has the shape is left")
    {
        Cut30 c({ old_mesh });
        ModelVolume &v = *c.pieces[0]->volumes[0];
        v.set_part_guid("");
        v.source.mesh_offset = Vec3d::Zero();
        c.pieces[0]->name    = "renamed";
        const TriangleMesh *  mesh = v.mesh_ptr();
        const CR::RefreshPlan plan = c.plan(new_mesh);
        REQUIRE(plan.pieces.size() == 1);
        CHECK(plan.pieces[0].volume_id == c.pieces[1]->volumes[0]->id());
        REQUIRE(c.apply(plan).ok);
        CHECK(v.mesh_ptr() == mesh);
        CHECK(v.part_guid().empty());
    }
    SECTION("both guids lost and nothing else left")
    {
        Cut30 c({ old_mesh });
        for (ModelObject *o : c.pieces) {
            o->volumes[0]->set_part_guid("");
            o->volumes[0]->source.mesh_offset = Vec3d::Zero();
            o->name                           = "renamed";
        }
        const CR::RefreshPlan plan = c.plan(new_mesh);
        CHECK(plan.has(Reason::PieceAmbiguous));
        CHECK(plan.level == Level::Refuse);
    }
    SECTION("an unrelated part of the same shape is left alone")
    {
        Cut30        c({ old_mesh });
        ModelObject *other = c.project.import("other", { box({ 0., 0., 0. }, { 30., 40., 20. }) });
        const TriangleMesh *mesh = other->volumes[0]->mesh_ptr();
        const CR::RefreshPlan plan = c.plan(new_mesh);
        CHECK(plan.level == Level::Silent);
        CHECK(c.apply(plan).changed.size() == 2);
        CHECK(other->volumes[0]->mesh_ptr() == mesh);
    }
}

TEST_CASE("A cut that upstream breaks is recorded, and the refresh repairs it", "[recut][plan][flush]")
{
    // The plane is a hair next to the top face of the block below a boss.
    int broken = 0;
    for (uint64_t seed = 0; seed < 24; ++seed) {
        INFO("seed " << seed);
        Rng          rng(seed);
        const double top = 10. + rng.uniform(0., 1.), off = rng.uniform(-9e-4, 9e-4);
        const auto   part = [&](double boss) { return box({ 0., 0., 0. }, { 40., 30., top }) + box({ 8., 9., 2. }, { 21., 20., top + boss }); };
        CR::CutCall  call;
        call.C          = plane_at(Vec3d(5., 5., top + off), Transform3d::Identity());
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        Cut30 c({ part(7.) }, call);
        REQUIRE(c.project.recorded.can_refresh);
        const bool open = std::any_of(c.pieces.begin(), c.pieces.end(), [](const ModelObject *o) { return its_num_open_edges(o->volumes[0]->mesh().its) > 0; });
        broken += open;
        if (open)
            CHECK(c.project.recorded.reasons == std::vector<Reason> { Reason::StockCutBroken });
        CHECK(c.plan(part(7.)).has(Reason::Unchanged)); // not taken for an edited piece
        const CR::RefreshPlan plan = c.plan(part(8.));
        CHECK(plan.has(Reason::StockCutBroken) == open);
        // By piece: a sound one is not called damaged. And the message at the end names those that were repaired.
        const std::string report = CR::report(plan, c.project.recipe);
        for (const ModelObject *o : c.pieces) {
            const bool damaged = its_num_open_edges(o->volumes[0]->mesh().its) > 0;
            const bool said    = std::any_of(plan.findings.begin(), plan.findings.end(), [&](const CR::Finding &f) { return f.reason == Reason::StockCutBroken && f.object_name == o->name; });
            if (damaged || !open)
                CHECK(said == damaged);
            CHECK((report.find("Repaired, as the cut had left it damaged: ") != std::string::npos && report.find(o->name) != std::string::npos) == said);
        }
        REQUIRE(plan.level != Level::Refuse);
        REQUIRE(c.apply(plan).ok);
        double volume = 0.;
        for (const ModelObject *o : c.pieces) {
            CHECK(its_num_open_edges(o->volumes[0]->mesh().its) == 0);
            volume += CR::mesh_volume(o->volumes[0]->mesh().its);
        }
        CHECK(volume == Approx(40. * 30. * top + 13. * 11. * 8.).epsilon(1e-4));
        // Only once.
        const CR::RefreshPlan next = c.plan(part(9.));
        CHECK_FALSE(next.has(Reason::StockCutBroken));
        CHECK(CR::report(next, c.project.recipe).find("Repaired") == std::string::npos);
    }
    CHECK(broken > 0); // when this fails, upstream has fixed its cut and the case is gone
}

TEST_CASE("A dovetail follows the change, as a new dovetail cut of the new mesh", "[recut][plan][groove]")
{
    Groove groove;
    groove.depth           = 5.f;
    groove.width           = 9.f;
    groove.flaps_angle     = float(PI / 3.);
    groove.angle           = 0.05f;
    groove.depth_tolerance = 0.1f;
    groove.width_tolerance = 0.1f;
    for (uint64_t seed = 0; seed < 8; ++seed) {
        INFO("seed " << seed);
        const Transform3d pose = seed == 0 ? Transform3d(Transform3d::Identity()) : Rng(seed).rotation();
        CR::CutCall       call = cut_at_30(pose);
        call.groove            = &groove;
        call.rotation_m        = without_offset(call.C);
        const auto pose_it     = [&pose](ModelObject &o) { o.instances.front()->set_transformation(Geometry::Transformation(pose)); };
        Cut30      c({ block() }, call, pose_it);
        REQUIRE(c.project.recorded.can_refresh);
        const indexed_triangle_set now  = block(44., 21., 12.);
        const CR::RefreshPlan      plan = c.plan(now);
        REQUIRE(plan.can_apply());
        REQUIRE(c.apply(plan).changed.size() == 2);
        Cut30 fresh({ now }, call, pose_it);
        REQUIRE(fresh.pieces.size() == 2);
        for (int i = 0; i < 2; ++i) {
            CHECK(CR::compare(in_out(*c.pieces[i]->volumes[0]), in_out(*fresh.pieces[i]->volumes[0])).within(2e-3, 1e-4));
            CHECK(its_num_open_edges(c.pieces[i]->volumes[0]->mesh().its) == 0);
        }
    }
}

TEST_CASE("A cut by contour is kept in mind and refused", "[recut][plan][contour]")
{
    // Two towers on a base. The plane cuts both; the user gives one of them to the lower piece.
    const indexed_triangle_set mesh = box({ 0., 0., 0. }, { 60., 20., 10. }) + box({ 2., 2., 5. }, { 14., 18., 30. }) + box({ 40., 2., 5. }, { 52., 18., 30. });
    CR::CutCall call;
    call.C          = plane_at(Vec3d(30., 10., 20.), Transform3d::Identity());
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    call.by_contour = true;
    for (bool moved_part : { true, false }) {
        INFO("part moved to the other side " << moved_part);
        Project      project;
        ModelObject *object = project.import("part", { mesh });
        Cut          first(object, 0, call.C);
        ModelObject *parts = first.perform_with_plane().front();
        for (int i = int(parts->volumes.size()) - 1; i >= 0; --i)
            if (parts->volumes[i]->is_splittable())
                parts->volumes[i]->split(1);
        REQUIRE(parts->volumes.size() == 3);
        std::vector<Cut::Part> sides;
        bool                   given = !moved_part;
        for (const ModelVolume *v : parts->volumes) {
            const bool up = v->is_from_upper();
            sides.push_back({ up && given, false });
            given |= up;
        }
        Cut             cut(parts, 0, call.C, call.attributes);
        ModelObjectPtrs live;
        for (const ModelObject *r : cut.perform_by_contour(sides, 0))
            live.push_back(project.model.add_object(*r));
        REQUIRE(live.size() == 2);
        const CR::RecordResult recorded = CR::record_cut(project.recipe, *object, call, live, project.files);
        project.model.delete_object(object);
        CHECK(recorded.op == 0);
        if (moved_part) {
            CHECK_FALSE(recorded.can_refresh);
            CHECK(recorded.reasons == std::vector<Reason> { Reason::ContourCut });
        }
        // Whatever was recorded survives text and names the reason later.
        const auto journal = CR::from_json(CR::to_json(project.recipe.journal));
        REQUIRE(journal);
        CHECK(CR::to_json(*journal) == CR::to_json(project.recipe.journal));
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, { *journal, project.recipe.solids }, { { "part#0.stl", mesh + box({ 20., 5., 5. }, { 25., 9., 13. }) } });
        CHECK(plan.has(Reason::ContourCut) == !recorded.can_refresh);
        CHECK((plan.level == Level::Refuse) == !recorded.can_refresh);
        if (!moved_part)
            continue;

        // A planar cut of such a piece cannot be refreshed either.
        CR::CutCall next;
        next.C          = plane_at(without_offset(live[1]->instances[0]->get_matrix()) * Vec3d(30., 10., 6.), rotation_to(Vec3d::UnitX()));
        next.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op = -1;
        project.cut(live[1], next, op);
        CHECK(op == 1);
        CHECK(project.recorded.reasons == std::vector<Reason> { Reason::ContourCut });
        CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", box({ 0., 0., 0. }, { 61., 20., 10. }) } }).has(Reason::ContourCut));
    }
}

TEST_CASE("Bodies of a file are given to the right solid", "[recut][plan][bodies]")
{
    const indexed_triangle_set a = block(), b = box({ 0., 50., 0. }, { 60., 70., 8. });
    auto file = [](std::initializer_list<indexed_triangle_set> bodies) {
        indexed_triangle_set out;
        for (const indexed_triangle_set &body : bodies)
            its_merge(out, body);
        return out;
    };
    SECTION("only one body of the file is on the plate")
    {
        // The object holds body a alone; the file has both.
        Project      project;
        ModelObject *object      = project.import("part", { a });
        project.files["part#0.stl"] = file({ b, a });
        int op = -1;
        const auto pieces = project.cut(object, cut_at_30(), op);
        REQUIRE(project.recorded.can_refresh);
        CHECK_FALSE(project.recipe.journal.solids[0].whole_file);
        const indexed_triangle_set taller = block(44.);
        const CR::RefreshPlan      plan   = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", file({ box({ 0., 50., 0. }, { 60., 74., 8. }), taller, box({ 0., 80., 0. }, { 9., 90., 9. }) }) } });
        CHECK(plan.level == Level::Silent); // the others are not news: they were never part of this
        REQUIRE(plan.solids.size() == 1);
        CHECK(CR::compare(plan.solids[0].mesh, taller).max_dev < 1e-6);
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
        CHECK_FALSE(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", file({ b, taller }) } }).has(Reason::BodyMissing));
        // Only the other body is left.
        CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", b } }).level == Level::Refuse);
    }
    SECTION("the whole file was cut")
    {
        Cut30 c({ file({ a, b }) });
        REQUIRE(c.project.recorded.can_refresh);
        const indexed_triangle_set extra = box({ 20., 80., 0. }, { 45., 90., 9. });
        CHECK(c.plan(file({ b, block(44.) })).level == Level::Silent);
        const CR::RefreshPlan more = c.plan(file({ a, b, extra }));
        CHECK(more.has(Reason::NewBodies));
        CHECK(more.level == Level::Warn);
        CHECK(CR::mesh_volume(more.solids[0].mesh) == Approx(CR::mesh_volume(a) + CR::mesh_volume(b) + CR::mesh_volume(extra)));
        CR::Options drop;
        drop.new_bodies            = CR::NewBodyPolicy::Drop;
        const CR::RefreshPlan same = c.plan(file({ a, b, extra }), drop);
        CHECK(same.has(Reason::NewBodies));
        CHECK(same.has(Reason::Unchanged)); // without it the solid is what it was
        CHECK(same.pieces.empty());
        const CR::RefreshPlan less = c.plan(a);
        CHECK(less.has(Reason::BodyMissing));
        CHECK(less.level != Level::Silent);
    }
    SECTION("an edit splits the body")
    {
        Cut30                      c({ a });
        const indexed_triangle_set split = a - box({ -1., 28., -1. }, { 61., 29.5, 21. });
        REQUIRE(its_number_of_patches(split) == 2);
        const CR::RefreshPlan plan = c.plan(split);
        REQUIRE(plan.can_apply());
        CHECK(plan.has(Reason::ShellCount));
        CHECK_FALSE(plan.has(Reason::NewBodies));
        CHECK(CR::mesh_volume(plan.solids[0].mesh) == Approx(CR::mesh_volume(split)));
    }
    SECTION("a huge new body, and the part next to it")
    {
        Cut30                 c({ a });
        const CR::RefreshPlan plan = c.plan(file({ block(44.), box({ 200., 0., 0. }, { 500., 300., 200. }) }));
        CHECK(plan.has(Reason::NewBodies));
        CHECK(plan.level == Level::Warn);
        REQUIRE(plan.solids.size() == 1);
        CHECK(CR::mesh_volume(plan.solids[0].mesh) == Approx(CR::mesh_volume(block(44.))));
    }
    SECTION("a closed void stays in its body")
    {
        const indexed_triangle_set hollow = block() - box({ 40., 5., 5. }, { 50., 15., 15. });
        REQUIRE(its_number_of_patches(hollow) == 2);
        Cut30 c({ hollow });
        REQUIRE(c.project.recorded.can_refresh);
        const CR::RefreshPlan plan = c.plan(file({ block(44.) - box({ 40., 5., 5. }, { 50., 15., 15. }) }));
        CHECK(plan.level == Level::Silent);
        CHECK(CR::mesh_volume(plan.solids[0].mesh) == Approx(CR::mesh_volume(block(44.)) - 1000.).epsilon(1e-5));
    }
    SECTION("two of equal bodies cannot be told apart without a hint")
    {
        const indexed_triangle_set foot = box({ 0., 0., 0. }, { 20., 10., 5. }), feet = file({ foot, moved(foot, Vec3d(50., 0., 0.)) });
        const Vec3d                center(60., 5., 2.5);
        const indexed_triangle_set mesh = moved(foot, Vec3d(50., 0., 0.) - center);
        const auto                 hinted = CR::locate_in_file(mesh, feet, center);
        REQUIRE(hinted);
        CHECK((hinted->shift - center).norm() < 1e-5);
        CHECK_FALSE(CR::locate_in_file(mesh, feet, Vec3d::Zero()));
    }
}

TEST_CASE("Several parts of one object, from files and from the program", "[recut][plan][bodies]")
{
    Project      project;
    ModelObject *object = project.import("part", { block(), box({ 0., 50., 0. }, { 60., 70., 8. }) });
    project.files.erase("part#1.stl"); // made in the program
    int        op     = -1;
    const auto pieces = project.cut(object, cut_at_30(), op);
    REQUIRE(project.recorded.can_refresh);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", block(44.) } });
    REQUIRE(plan.level == Level::Silent);
    CHECK(plan.pieces.size() == 2);
    const CR::ApplyResult result = CR::apply_refresh(project.model, project.recipe, plan);
    CHECK(result.changed == std::vector<std::pair<size_t, size_t>> { { 0, 0 }, { 1, 0 } });
    CHECK(CR::mesh_volume(pieces[0]->volumes[1]->mesh().its) == Approx(30. * 20. * 8.));

    // Two files at once; and one file that two cuts use.
    Project      two;
    ModelObject *both = two.import("part", { block(), box({ 0., 50., 0. }, { 60., 70., 8. }) });
    ModelObject *twin = two.import("part", { block() });
    two.cut(both, cut_at_30(), op);
    two.cut(twin, cut_at_30(), op);
    CHECK(two.recipe.journal.solids.size() == 2);
    const CR::RefreshPlan all = CR::plan_refresh(two.model, two.recipe, { { "part#0.stl", block(44.) }, { "part#1.stl", box({ 0., 50., 0. }, { 60., 71., 8. }) } });
    CHECK(all.pieces.size() == 6);
    CHECK(CR::apply_refresh(two.model, two.recipe, all).ok);
}

TEST_CASE("A plan for some solids does not look at the others of the same file", "[recut][plan][entries]")
{
    // Two bodies of one file, each cut alone. In the new file one of them is somewhere else.
    const indexed_triangle_set first = box({ 0., 0., 0. }, { 60., 20., 30. }), second = box({ 0., 50., 0. }, { 60., 74., 26. }), later = together(moved(first, Vec3d(0., 0., 4.)), second);
    auto make = [&](bool both) {
        Project project;
        int     op = -1;
        for (const indexed_triangle_set &body : both ? std::vector<indexed_triangle_set> { first, second } : std::vector<indexed_triangle_set> { first }) {
            ModelObject *object              = project.import("part", { body });
            project.files["part#0.stl"]      = together(first, second);
            project.cut(object, cut_at_30(), op);
            REQUIRE(project.recorded.can_refresh);
        }
        return project;
    };
    const Project two = make(true), one = make(false);
    REQUIRE(two.recipe.journal.solids.size() == 2);
    REQUIRE_FALSE(two.recipe.journal.solids[0].whole_file);
    auto text = [](const CR::RefreshPlan &plan) {
        std::string out = std::to_string(int(plan.level));
        for (const CR::Finding &f : plan.findings)
            out += "; " + std::string(CR::to_string(f.reason)) + " " + std::to_string(f.solid) + " " + std::to_string(int(f.level)) + " " + std::to_string(f.value);
        for (const CR::PiecePlan &q : plan.pieces)
            out += "; piece " + std::to_string(q.op) + "." + std::to_string(q.output) + " " + CR::content_id(q.mesh);
        return out;
    };
    const CR::RefreshPlan alone = CR::plan_refresh(one.model, one.recipe, { { "part#0.stl", later } });
    CHECK(alone.pieces.size() == 2);
    CHECK(text(CR::plan_refresh(two.model, two.recipe, std::vector<CR::RefreshEntry> { { later, { 0 } } })) == text(alone));
    // By name both are in it, and then the other one counts.
    CHECK(text(CR::plan_refresh(two.model, two.recipe, { { "part#0.stl", later } })) == text(CR::plan_refresh(two.model, two.recipe, std::vector<CR::RefreshEntry> { { later, { 0, 1 } } })));

    // An entry without a piece in the project is named. The others are planned all the same.
    Project gone = make(true);
    for (const LivePiece &l : live_pieces(gone))
        if (l.op == 1)
            gone.model.delete_object(l.object);
    const CR::RefreshPlan rest = CR::plan_refresh(gone.model, gone.recipe, std::vector<CR::RefreshEntry> { { later, { 1 } }, { later, { 0 } } });
    CHECK(rest.without_piece == std::vector<size_t> { 0 });
    CHECK(text(rest) == text(alone));

    for (const std::vector<CR::RefreshEntry> &wrong : { std::vector<CR::RefreshEntry> { { later, { 0 } }, { later, { 0, 1 } } }, std::vector<CR::RefreshEntry> { { later, { 2 } } } }) {
        const CR::RefreshPlan plan = CR::plan_refresh(two.model, two.recipe, wrong);
        CHECK(plan.level == Level::Refuse);
        CHECK(plan.has(Reason::PlanRefused));
        CHECK(plan.pieces.empty());
    }
}

TEST_CASE("Only a piece of the same part speaks about the readings of an old cut", "[recut][infer][entries]")
{
    // The small end fits at both ends of the bar. The long piece has a hole, so it knows where the cut was.
    auto bar = [](double x1) { return box({ -30., 0., 0. }, { x1, 20., 12. }) - box({ -31., 7., 8. }, { x1 + 1., 13., 13. }) - moved(its_make_cylinder(2., 40., PI / 16.), Vec3d(-5., 3.5, -10.)); };
    Project      project;
    ModelObject *object = project.import("bar", { bar(30.) });
    CR::CutCall  call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(18., 0., 0.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op     = -1;
    const auto live   = project.cut(object, call, op);
    project.recipe    = CR::Recipe();
    REQUIRE(live.size() == 2);
    for (ModelObject *o : live) {
        ModelVolume &v     = *o->volumes[0];
        const bool   small_end = CR::mesh_volume(v.mesh().its) < 5000.;
        v.set_part_guid("");
        // The two were cut from files that differ at the small end, so they are two solids of one file.
        const auto inferred = CR::infer_view(v.mesh().its, small_end ? bar(30.) : bar(33.));
        INFO((small_end ? "the small end" : "the long piece"));
        REQUIRE(inferred);
        REQUIRE(CR::adopt_piece(project.recipe, v, *inferred, "bar#0.stl").can_refresh);
        CR::Op &last = project.recipe.journal.ops.back();
        if (!small_end)
            continue;
        REQUIRE(last.readings.size() >= 2);
        // As if it had been turned: the first reading is the wrong one.
        std::swap(last.readings[0], last.readings[1]);
        std::swap(last.readings[0].turn, last.readings[1].turn);
    }
    REQUIRE(project.recipe.journal.solids.size() == 2);
    const int small_end = project.recipe.journal.ops[0].readings.size() >= 2 ? 0 : 1;
    auto      asked = [&](const std::set<int> &solids) {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, std::vector<CR::RefreshEntry> { { bar(30.5), solids } });
        return std::any_of(plan.findings.begin(), plan.findings.end(), [](const CR::Finding &f) { return f.reason == Reason::InferredAmbiguous && f.level == Level::Ask; });
    };
    CHECK(asked({ 0, 1 }));
    CHECK_FALSE(asked({ small_end }));
}

TEST_CASE("Policies decide what the plan does", "[recut][plan][policy]")
{
    SECTION("a part that moved in its file")
    {
        const Vec3d                by(5., -3., 2.);
        Cut30                      c({ block() });
        const indexed_triangle_set old_piece = in_out(*c.pieces[0]->volumes[0]);
        // Undecided by default: both results are there to look at, neither can be applied.
        const CR::RefreshPlan ask = c.plan(moved(block(), by));
        CHECK(ask.level == Level::Ask);
        CHECK(ask.pieces.size() == 2);
        CHECK_FALSE(ask.can_apply());
        const State before(c.project.model, c.project.recipe);
        CHECK(c.apply(ask).error == Reason::PlanRefused);
        CHECK(before == State(c.project.model, c.project.recipe));
        CR::Options quiet; // a level cannot take the decision away
        quiet.levels[Reason::PartMoved] = Level::Silent;
        CHECK(c.plan(moved(block(), by), quiet).level == Level::Ask);
        // A refusal is stronger.
        CHECK(c.plan(moved(box({ 0., 0., 0. }, { 29., 40., 20. }), Vec3d(0., 500., 0.))).level == Level::Refuse);

        CR::Options stay;
        stay.moved_part            = CR::MovedPart::KeepPlane;
        const CR::RefreshPlan keep = c.plan(moved(block(), by), stay);
        CHECK(keep.has(Reason::PartMoved));
        CHECK(keep.level == Level::Warn);
        CHECK(keep.can_apply());
        CHECK(keep.pieces[0].solid == 0);
        REQUIRE(keep.solids.size() == 1);
        REQUIRE(keep.solids[0].moved);
        CHECK((*keep.solids[0].moved - by).norm() < 0.03);
        CHECK(CR::compare(keep.pieces[0].mesh, old_piece).max_dev > 1.);

        CR::Options follow;
        follow.moved_part         = CR::MovedPart::FollowPart;
        const CR::RefreshPlan plan = c.plan(moved(block(), by), follow);
        CHECK(CR::compare(plan.pieces[0].mesh, old_piece).max_dev < 0.03);
        REQUIRE(c.apply(plan, follow).ok);
        // The move is remembered: a change of the shape alone keeps the plane on the part.
        const CR::RefreshPlan next = c.plan(moved(block(44.), by));
        CHECK_FALSE(next.has(Reason::PartMoved));
        CHECK(next.level == Level::Silent);
        CHECK(CR::mesh_volume(next.pieces[0].mesh) == Approx(CR::mesh_volume(old_piece) * 1.1).epsilon(0.02));
        const auto again = CR::from_json(CR::to_json(c.project.recipe.journal));
        CHECK((again->solids[0].versions.back().follow - by).norm() < 0.03);
    }
    SECTION("connectors that no longer fit")
    {
        CR::CutCall call = cut_at_30();
        call.connectors  = { connector(CutConnectorType::Plug, Vec3d(30., 34., 10.), 2.5, 6., 0.1) };
        Cut30 c({ block() }, call);
        REQUIRE(c.project.recorded.can_refresh);
        const indexed_triangle_set narrow = block(35.);
        CR::Options                options;
        const CR::RefreshPlan      drop = c.plan(narrow);
        CHECK(drop.has(Reason::ConnectorSticksOut));
        CHECK(drop.level == Level::Warn);
        CHECK(drop.dropped.size() == 2);
        CHECK(c.plan(block(41.)).level == Level::Silent);
        CHECK(c.plan(block(41.)).dropped.empty());
        const CR::RefreshPlan edge = c.plan(block(38.));
        CHECK(edge.has(Reason::ConnectorNearEdge));
        CHECK(edge.dropped.empty());
        options                         = CR::Options();
        options.min_connector_clearance = 1.;
        CHECK(c.plan(block(38.), options).level == Level::Silent);

        // The piece is cut again. Its first face still has the connector.
        CR::CutCall next;
        next.C          = plane_at(Vec3d(45., 20., 10.), rotation_to(Vec3d::UnitX()));
        next.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op = -1;
        c.project.cut(c.pieces[0], next, op);
        REQUIRE(c.project.recorded.can_refresh);
        const CR::RefreshPlan deep = c.plan(narrow);
        CHECK(std::any_of(deep.findings.begin(), deep.findings.end(), [](const CR::Finding &f) { return f.reason == Reason::ConnectorSticksOut && f.op == 0; }));
        // Upstream keeps a connector only in the halves that it touches, so one volume here and one in the other piece.
        size_t in_model = 0;
        for (const ModelObject *o : c.project.model.objects)
            in_model += size_t(std::count_if(o->volumes.begin(), o->volumes.end(), [](const ModelVolume *v) { return !is_solid(*v); }));
        CHECK(deep.dropped.size() == in_model);
        CHECK(in_model == 2);
    }
    SECTION("anchor")
    {
        for (CR::Anchor anchor : { CR::Anchor::Absolute, CR::Anchor::Ask, CR::Anchor::Proportional }) {
            CR::CutCall call = cut_at_30();
            call.anchor      = anchor;
            Cut30 c({ block() }, call);
            c.project.recipe.journal = *CR::from_json(CR::to_json(c.project.recipe.journal));
            CHECK(c.project.recipe.journal.ops[0].anchor == anchor);
            const CR::RefreshPlan plan = c.plan(block(44.));
            CHECK(plan.level == (anchor == CR::Anchor::Absolute ? Level::Silent : anchor == CR::Anchor::Ask ? Level::Warn : Level::Refuse));
            CHECK(plan.has(Reason::AnchorUndecided) == (anchor == CR::Anchor::Ask));
            CHECK(plan.has(Reason::AnchorNotSupported) == (anchor == CR::Anchor::Proportional));
        }
    }
    SECTION("levels")
    {
        Cut30                      c({ block() });
        const indexed_triangle_set other = bracket();
        const CR::RefreshPlan      plan  = c.plan(other);
        CHECK(plan.has(Reason::AnotherPart));
        CHECK(plan.level == Level::Refuse);
        CHECK(plan.pieces.size() == 2); // for a preview
        CR::Options bold;
        bold.levels[Reason::AnotherPart] = Level::Silent;
        CHECK(c.plan(other, bold).level != Level::Refuse);
        // Nothing can be put in where nothing is left.
        const indexed_triangle_set half = box({ 0., 0., 0. }, { 29., 40., 20. });
        bold.levels[Reason::PieceEmpty] = Level::Silent;
        CHECK(c.plan(half, bold).has(Reason::PieceEmpty));
        CHECK(c.plan(half, bold).level == Level::Refuse);
        for (int r = 0; r <= int(Reason::ConnectorNearEdge); ++r)
            CHECK(std::string(CR::to_string(Reason(r))) != "unknown");
    }
    SECTION("the old solid is lost")
    {
        Cut30 c({ block() });
        c.project.recipe.solids.clear();
        const CR::RefreshPlan plan = c.plan(block(44.));
        CHECK(plan.has(Reason::OldSourceMissing));
        CHECK(plan.level == Level::Warn);
        CHECK(plan.solids.at(0).fit < 1.);
        CHECK(c.plan(bracket()).level == Level::Refuse);
        REQUIRE(c.apply(plan).ok);
        CHECK(c.plan(block(42.)).level == Level::Silent); // there is an old solid again
    }
}

TEST_CASE("An inferred piece can be refreshed, and always says that it was inferred", "[recut][plan][infer]")
{
    // Two bodies in the file; the piece comes from one of them and was cut twice.
    const indexed_triangle_set part = bracket(), other = box({ 0., 60., 0. }, { 40., 70., 6. });
    indexed_triangle_set       file = part;
    its_merge(file, other);
    Project      project;
    ModelObject *object = project.import("part", { part });
    CR::CutCall  call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center(), rotation_to(Vec3d(1., 0.2, 0.1).normalized()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op = -1;
    const auto live = project.cut(object, call, op);
    // As in a project from before: no record, no guid, no shift.
    const CR::Recipe truth = project.recipe;
    project.recipe         = CR::Recipe();
    std::vector<int> outputs;
    for (ModelObject *o : live) {
        ModelVolume &v = *o->volumes[0];
        v.set_part_guid("");
        const auto inferred = CR::infer_view(v.mesh().its, file);
        REQUIRE(inferred);
        CHECK(inferred->reproduced);
        CHECK_FALSE(inferred->whole_file);
        CHECK(CR::compare(inferred->solid, part).max_dev < 1e-6);
        const CR::RecordResult adopted = CR::adopt_piece(project.recipe, v, *inferred, "part#0.stl");
        REQUIRE(adopted.can_refresh);
        CHECK(adopted.reasons.front() == Reason::InferredCut);
        CHECK(CR::adopt_piece(project.recipe, v, *inferred, "part#0.stl").op == adopted.op); // not twice
    }
    CHECK(project.recipe.journal.solids.size() == 1);
    indexed_triangle_set taller = part + box({ 12., 8., 25. }, { 20., 20., 36. }), now = other;
    its_merge(now, taller);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } });
    CHECK(plan.has(Reason::InferredCut));
    CHECK(plan.level == Level::Warn);
    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).changed.size() == 2);
    double volume = 0.;
    for (const ModelObject *o : live)
        volume += CR::mesh_volume(o->volumes[0]->mesh().its);
    CHECK(volume == Approx(CR::mesh_volume(taller)).epsilon(1e-4));

    // Half of a part with a symmetric mesh fits its source in several ways.
    auto rod = [](double radius) {
        indexed_triangle_set mesh = its_make_cylinder(radius, 60., PI / 16.);
        its_transform(mesh, rotation_to(Vec3d::UnitX()));
        return moved(mesh, Vec3d(0., 20., 10.));
    };
    Cut30 c({ rod(8.) });
    c.project.recipe = CR::Recipe();
    ModelVolume &v   = *c.pieces[0]->volumes[0];
    v.set_part_guid("");
    const auto twin = CR::infer_view(v.mesh().its, rod(8.));
    REQUIRE(twin);
    CHECK(twin->poses > 1);
    REQUIRE(twin->reproduced);
    const CR::RecordResult adopted = CR::adopt_piece(c.project.recipe, v, *twin, "part#0.stl");
    CHECK(adopted.reasons == std::vector<Reason> { Reason::InferredCut, Reason::InferredAmbiguous });
    // One of them is without a turn: that one is taken, with a warning.
    CHECK(c.plan(rod(8.3)).level == Level::Warn);
    CR::Options careful;
    careful.levels[Reason::InferredAmbiguous] = Level::Ask;
    CHECK_FALSE(c.plan(rod(8.3), careful).can_apply());
}

TEST_CASE("The readings of an old cut are listed, the most likely one first", "[recut][infer]")
{
    // A bar that can be turned around without a difference, cut off its middle. Around x = 0 it is the same.
    auto bar = [](double y1) { return box({ -30., 0., 0. }, { 30., y1, 12. }) - box({ -31., 0.5 * y1 - 3., 8. }, { 31., 0.5 * y1 + 3., 13. }); };
    Project      project;
    ModelObject *object = project.import("bar", { bar(20.) });
    CR::CutCall  call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(18., 0., 0.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op     = -1;
    const auto live   = project.cut(object, call, op);
    project.recipe    = CR::Recipe();
    REQUIRE(live.size() == 2);
    for (ModelObject *o : live) {
        ModelVolume &v = *o->volumes[0];
        v.set_part_guid("");
        const auto inferred = CR::infer_view(v.mesh().its, bar(20.));
        REQUIRE(inferred);
        REQUIRE(inferred->reproduced);
        REQUIRE(inferred->readings.size() == 2);
        // A cut turns nothing, so the way without a turn comes first, and it is the one that is used.
        CHECK(inferred->readings[0].turn == Approx(0.).margin(1e-3));
        CHECK(inferred->readings[1].turn == Approx(180.).margin(1e-3));
        CHECK(inferred->readings[0].planes[0].n.x() * inferred->readings[0].planes[0].d == Approx(18.).margin(1e-3));
        CHECK(inferred->readings[1].planes[0].n.x() * inferred->readings[1].planes[0].d == Approx(-18.).margin(1e-3));
        CHECK(inferred->view.cells.front()[0].n.x() * inferred->view.cells.front()[0].d == Approx(18.).margin(1e-3));
        REQUIRE(CR::adopt_piece(project.recipe, v, *inferred, "part#0.stl").can_refresh);
    }
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", bar(23.) } });
    // The likely one is taken, and the warning names it.
    CHECK(plan.level == Level::Warn);
    // One list for both pieces: they lie on two sides of the same plane.
    REQUIRE(plan.readings.size() == 2);
    CHECK(plan.readings[0].used);
    CHECK_FALSE(plan.readings[1].used);
    for (const CR::PlanReading &r : plan.readings) {
        CHECK(r.volumes.size() == 2);
        CHECK(r.pieces.size() == 2);
        REQUIRE(r.reading.planes.size() == 1);
    }
    CHECK(plan.readings[0].reading.planes[0].n.x() * plan.readings[0].reading.planes[0].d == Approx(18.).margin(1e-3));
    const auto finding = std::find_if(plan.findings.begin(), plan.findings.end(), [](const CR::Finding &f) { return f.reason == Reason::InferredAmbiguous; });
    REQUIRE(finding != plan.findings.end());
    CHECK(CR::describe(*finding, plan).find("x = 18.00 mm") != std::string::npos);
    CHECK(CR::describe(*finding, plan).find("x = -18.00 mm") != std::string::npos);
    CHECK(CR::describe(*finding, plan).find("Most likely: cut at x = 18.00 mm") != std::string::npos);
    {
        // A program can save the project with the question open.
        CR::Recipe later = project.recipe;
        const auto read  = CR::from_json(CR::to_json(project.recipe.journal));
        REQUIRE(read);
        later.journal                 = *read;
        const CR::RefreshPlan reopened = CR::plan_refresh(project.model, later, { { "part#0.stl", bar(23.) } });
        CHECK(reopened.level == Level::Warn);
        REQUIRE(reopened.readings.size() == 2);
        CHECK(reopened.readings[0].used);
        CHECK(CR::describe(reopened.readings[0].reading) == CR::describe(plan.readings[0].reading));
        CHECK(reopened.readings[1].reading.turn == Approx(180.).margin(1e-3));
        CHECK(reopened.readings[1].reading.ways == plan.readings[1].reading.ways);
    }

    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    std::vector<double> volumes;
    for (const ModelObject *o : live)
        volumes.push_back(CR::mesh_volume(o->volumes[0]->mesh().its));
    std::sort(volumes.begin(), volumes.end());
    CHECK(volumes[0] == Approx(12. * (23. * 12. - 6. * 4.)).epsilon(1e-4));
    CHECK(volumes[1] == Approx(48. * (23. * 12. - 6. * 4.)).epsilon(1e-4));
    // Asked once.
    CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", bar(25.) } }).readings.empty());
}

TEST_CASE("The user picks a reading of an old cut", "[recut][infer][readings]")
{
    // The part was turned around on the plate, so that the likely reading is the wrong one. The knob shows where it went.
    const auto bar   = [](double y1) { return box({ -30., 0., 0. }, { 30., y1, 12. }) - box({ -31., 0.5 * y1 - 3., 8. }, { 31., 0.5 * y1 + 3., 13. }); };
    const auto knob  = bar(20.) + box({ 24., 1., 11. }, { 28., 4., 15. });
    Project      project;
    ModelObject *object = project.import("bar", { bar(20.) });
    CR::CutCall  call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(18., 0., 0.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op   = -1;
    const auto live = project.cut(object, call, op);
    project.recipe  = CR::Recipe();
    for (ModelObject *o : live) {
        ModelVolume &v = *o->volumes[0];
        v.set_part_guid("");
        const auto inferred = CR::infer_view(v.mesh().its, bar(20.));
        REQUIRE(inferred);
        REQUIRE(CR::adopt_piece(project.recipe, v, *inferred, "part#0.stl").can_refresh);
    }
    const CR::SourceFiles files { { "part#0.stl", knob } };
    auto                  knobs = [&](const CR::RefreshPlan &plan) { // the volume that each piece gets, sorted
        std::vector<double> out;
        for (const CR::PiecePlan &p : plan.pieces)
            out.push_back(CR::mesh_volume(p.mesh));
        std::sort(out.begin(), out.end());
        return out;
    };
    const double area = 20. * 12. - 6. * 4., extra = 4. * 3. * 3.;
    const CR::RefreshPlan likely = CR::plan_refresh(project.model, project.recipe, files);
    REQUIRE(likely.readings.size() == 2);
    // The app asks, and has the likely one in front.
    CHECK(CR::question(likely, project.recipe).ask == CR::Ask::Reading);
    const CR::ReadingChoice pick = CR::reading_choice(likely, project.recipe);
    INFO(pick.about);
    CHECK(pick.likely);
    CHECK(pick.about == "part#0.stl: The cut was not recorded, and the pieces fit the file in 2 ways.");
    REQUIRE(pick.readings.size() == 2);
    CHECK(pick.readings[0].first == 0);
    CHECK(pick.readings[1].first == 1);
    CHECK(pick.readings[0].second == "cut at x = 18.00 mm");
    CHECK(pick.readings[1].second == "cut at x = -18.00 mm, part turned by 180 degrees");
    CHECK(knobs(likely)[0] == Approx(12. * area + extra).epsilon(1e-4));

    CR::Recipe chosen = project.recipe;
    CHECK_FALSE(CR::use_reading(chosen, likely, 2));
    CHECK(CR::to_json(chosen.journal) == CR::to_json(project.recipe.journal));
    REQUIRE(CR::use_reading(chosen, likely, 1));
    for (int saved = 0; saved < 2; ++saved) {
        INFO("saved " << saved);
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, chosen, files);
        // No question any more, and the note says where the plane comes from.
        CHECK(plan.readings.empty());
        CHECK_FALSE(plan.has(Reason::InferredAmbiguous));
        CHECK(plan.has(Reason::ReadingChosen));
        CHECK(plan.has(Reason::InferredCut));
        CHECK(plan.level == Level::Warn);
        CHECK(CR::question(plan, chosen).ask == CR::Ask::Confirm);
        CHECK(CR::reading_choice(plan, chosen).readings.empty());
        REQUIRE(plan.pieces.size() == 2);
        // Turned by 180 degrees, the knob is at the end of the long piece.
        CHECK(knobs(plan)[0] == Approx(12. * area).epsilon(1e-4));
        CHECK(knobs(plan)[1] == Approx(48. * area + extra).epsilon(1e-4));
        const auto read = CR::from_json(CR::to_json(chosen.journal));
        REQUIRE(read);
        chosen.journal = *read;
    }
    // The pieces stay where they are: with the file as it was, nothing changes but the reading.
    const CR::RefreshPlan back = CR::plan_refresh(project.model, chosen, { { "part#0.stl", bar(20.) + box({ 24., 1., 11.9 }, { 28., 4., 12.001 }) } });
    for (const CR::PiecePlan &p : back.pieces)
        for (const ModelObject *o : live)
            if (p.volume_id == o->volumes[0]->id())
                CHECK(CR::compare(p.mesh, o->volumes[0]->mesh().its).within(5e-3, 1e-3));
    // A reading of an older build has no pose, so it cannot be chosen.
    CR::Recipe old = project.recipe;
    for (CR::Op &o : old.journal.ops)
        for (CR::Reading &r : o.readings)
            r.M.reset();
    const std::string before = CR::to_json(old.journal);
    const CR::RefreshPlan without = CR::plan_refresh(project.model, old, files);
    CHECK(without.level == Level::Warn);
    CHECK_FALSE(CR::use_reading(old, without, 1));
    CHECK(CR::reading_choice(without, old).readings.empty()); // so it is not offered, and the warning has to do
    CHECK(CR::question(without, old).ask == CR::Ask::Confirm);
    CHECK(CR::to_json(old.journal) == before);
}

TEST_CASE("Nothing is called likely when the part was turned on the plate before the cut", "[recut][infer]")
{
    // The pieces of such a cut are turned, too. So the reading with the least turn can be the wrong one.
    const auto   part   = box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. });
    Project      project;
    ModelObject *object = project.import("bar", { part });
    object->instances[0]->set_rotation(Vec3d(0.3, 0.2, 2.1));
    CR::CutCall  call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(8., 5., 0.), rotation_to(Vec3d(1., 0.1, 0.2).normalized()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op   = -1;
    const auto live = project.cut(object, call, op);
    project.recipe  = CR::Recipe();
    ModelVolume &v  = *live[0]->volumes[0];
    v.set_part_guid("");
    const auto inferred = CR::infer_view(v.mesh().its, part);
    REQUIRE(inferred);
    REQUIRE(inferred->readings.size() == 2);
    CHECK(inferred->readings[0].turn > 1.);
    REQUIRE(CR::adopt_piece(project.recipe, v, *inferred, "part#0.stl").can_refresh);
    const CR::RefreshPlan plan    = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", moved(part, Vec3d::Zero()) - box({ -5., 1., 11. }, { -3., 2., 13. }) } });
    const auto            finding = std::find_if(plan.findings.begin(), plan.findings.end(), [](const CR::Finding &f) { return f.reason == Reason::InferredAmbiguous; });
    REQUIRE(finding != plan.findings.end());
    CHECK(plan.level == Level::Ask);
    CHECK(CR::question(plan, project.recipe).ask == CR::Ask::Reading);
    CHECK_FALSE(CR::reading_choice(plan, project.recipe).likely);
    CR::Recipe picked = project.recipe;
    REQUIRE(CR::use_reading(picked, plan, CR::reading_choice(plan, project.recipe).readings[0].first));
    CHECK(CR::question(CR::plan_refresh(project.model, picked, { { "part#0.stl", part - box({ -5., 1., 11. }, { -3., 2., 13. }) } }), picked).ask == CR::Ask::Confirm);
    const std::string text = CR::describe(*finding, plan);
    INFO(text);
    CHECK(text.find("ikely") == std::string::npos);
    CHECK(text.find("It could be: cut at ") != std::string::npos);
}

TEST_CASE("A pose that only nearly fits is no reading", "[recut][infer]")
{
    // The notch is small, but it says which end is which.
    const auto part = box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. }) - box({ -31., 2., 11. }, { -29., 3., 13. });
    Project      project;
    ModelObject *object = project.import("bar", { part });
    CR::CutCall  call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(-10., 0., 0.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op = -1;
    for (ModelObject *o : project.cut(object, call, op)) {
        const auto inferred = CR::infer_view(o->volumes[0]->mesh().its, part);
        REQUIRE(inferred);
        CHECK(inferred->reproduced);
        // The half without the notch has all its corners in the file when it is turned around, too. But cut there it
        // would have the notch.
        CHECK(inferred->readings.size() == 1);
        CHECK(inferred->poses == 1);
    }
}

TEST_CASE("A journal from another build is read as far as it is safe", "[recut][json]")
{
    Cut30             c({ block() });
    const std::string text = CR::to_json(c.project.recipe.journal);
    auto              with = [&text](const std::string &from, const std::string &to) {
        const size_t at = text.find(from);
        REQUIRE(at != std::string::npos);
        return text.substr(0, at) + to + text.substr(at + from.size());
    };
    REQUIRE(CR::from_json(text));
    CHECK(CR::from_json(with("\"notes\":[]", "\"notes\":[\"from-the-future\"],\"later\":{\"x\":1}")));
    CHECK(CR::from_json(with("\"anchor\":\"absolute\",", ""))->ops[0].anchor == CR::Anchor::Absolute);
    CHECK(CR::from_json(with("\"anchor\":\"absolute\"", "\"anchor\":\"by-face\""))->ops[0].anchor != CR::Anchor::Absolute);
    CHECK(CR::from_json(with("\"mode\":\"planar\"", "\"mode\":\"spline\""))->ops[0].mode == CR::Mode::Unsupported);
    CHECK_FALSE(CR::from_json(with("\"solid\":0", "\"solid\":7")));
    CHECK_FALSE(CR::from_json(with("\"solid\":0", "\"solid\":-1")));
    CHECK_FALSE(CR::from_json(with("\"version\":0", "\"version\":3")));
    CHECK_FALSE(CR::from_json(with("\"id\":\"", "\"id\":\"../../x")));
}

TEST_CASE("Bodies that touch are cut, recorded and refreshed", "[recut][plan]")
{
    // A rod in a groove that fits: both bodies have the same points where they touch.
    auto part = [](double y1) {
        indexed_triangle_set rod = its_make_cylinder(7., 35., PI / 12.);
        its_transform(rod, rotation_to(Vec3d::UnitX()));
        rod = moved(rod, Vec3d(10., 21., 15.));
        return together(box({ 0., 0., 0. }, { 60., y1, 18. }) - rod, rod);
    };
    const indexed_triangle_set old_part = part(30.), new_part = part(33.);
    REQUIRE(its_num_open_edges(old_part) == 0);
    REQUIRE(CR::split_solid(old_part).size() == 2);
    Cut30 c({ old_part });
    size_t stock_open = 0;
    for (const ModelObject *o : c.pieces)
        stock_open += its_num_open_edges(o->volumes[0]->mesh().its);
    CHECK(stock_open > 0); // otherwise this tests nothing
    REQUIRE(c.project.recorded.can_refresh);
    CHECK(c.plan(old_part).has(Reason::Unchanged));

    const CR::RefreshPlan plan = c.plan(new_part);
    CHECK_FALSE(plan.has(Reason::PieceEdited));
    CHECK_FALSE(plan.has(Reason::PieceNotClosed));
    REQUIRE(plan.can_apply());
    REQUIRE(plan.pieces.size() == 2);
    double volume = 0.;
    for (const CR::PiecePlan &p : plan.pieces) {
        CHECK(its_num_open_edges(p.mesh) == 0);
        volume += CR::mesh_volume(p.mesh);
    }
    CHECK(volume == Approx(CR::mesh_volume(new_part)));
    REQUIRE(c.apply(plan).ok);

    // And once more from there.
    const CR::RefreshPlan next = c.plan(part(35.));
    CHECK_FALSE(next.has(Reason::PieceEdited));
    CHECK_FALSE(next.has(Reason::StockCutBroken));
    CHECK(next.can_apply());
}

TEST_CASE("A large change away from the cut warns", "[recut][plan]")
{
    // The far end of a 60 x 40 x 20 plate grows by 1 mm. The cut at x = 30 and its surroundings stay.
    const indexed_triangle_set plate = box({ 0., 0., 0. }, { 60., 40., 20. });
    const indexed_triangle_set all_sides = plate + box({ 35., -1., -1. }, { 61., 41., 21. }), top_only = plate + box({ 35., 0., 0. }, { 60., 40., 21. });
    Cut30 c({ plate });

    const CR::RefreshPlan large = c.plan(all_sides);
    CHECK(large.level == Level::Warn);
    REQUIRE(large.findings.size() == 1);
    CHECK(large.findings[0].reason == Reason::SurfaceChanged);
    REQUIRE(large.solids.size() == 1);
    // Four sides of 25 mm and the end, of 8800 mm2 in all.
    CHECK(large.solids[0].changed == Approx((25. * 2. * (40. + 20.) + 800.) / 8800.).margin(0.02));
    CHECK(large.findings[0].value == large.solids[0].changed);
    CHECK(large.can_apply());

    const CR::RefreshPlan minor = c.plan(top_only);
    CHECK(minor.level == Level::Silent);
    CHECK(minor.solids[0].changed == Approx(1000. / 8800.).margin(0.02));

    CR::Options strict, off;
    strict.max_surface_change = 0.05;
    off.max_surface_change    = 1.;
    CHECK(c.plan(top_only, strict).has(Reason::SurfaceChanged));
    CHECK(c.plan(all_sides, off).level == Level::Silent);
}

TEST_CASE("A plan says in words what changed", "[recut][plan]")
{
    const indexed_triangle_set plate = box({ 0., 0., 0. }, { 60., 40., 20. });
    Cut30                 c({ plate });
    const CR::RefreshPlan plan = c.plan(box({ 0., 0., 0. }, { 60., 112.5, 20. }));
    REQUIRE(plan.level == Level::Refuse);
    const auto it = std::find_if(plan.findings.begin(), plan.findings.end(), [](const CR::Finding &f) { return f.reason == Reason::AnotherPart; });
    REQUIRE(it != plan.findings.end());
    CHECK(CR::can_override(it->reason));
    const std::string text = CR::describe(*it, plan);
    INFO(text);
    CHECK(text.find("Y: 40.0 mm before, 112.5 mm now") != std::string::npos);
    CHECK(text.find("X:") == std::string::npos);
    CHECK(text.find("Z:") == std::string::npos);
    CHECK_FALSE(plan.has(Reason::SurfaceChanged)); // says the same, only weaker

    // Every reason has a text of its own.
    std::set<std::string> texts;
    int                   count = 0;
    for (int i = 0; std::string(CR::to_string(Reason(i))) != "unknown"; ++i, ++count)
        texts.insert(CR::describe({ Reason(i) }, {}));
    CHECK(count > 30);
    CHECK(texts.size() == size_t(count));
    CHECK(texts.count("") == 0);
}

TEST_CASE("The text of a reading has no negative zero", "[refresh][text]")
{
    CR::Reading reading;
    reading.planes = { { Vec3d(-0.921, 0.389, 1e-9).normalized(), 13.89 } };
    CHECK(CR::describe(reading) == "cut at -13.89 mm along (0.921, -0.389, 0.000)");
    reading.planes = { { Vec3d(-1., 0., 0.), 0.001 } };
    CHECK(CR::describe(reading) == "cut at x = 0.00 mm");
}
