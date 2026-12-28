// Copies of cut parts, as the program makes them: a copy gets an id of its own.
#include "equal_parts.hpp"

using namespace RecutTest;
using CR::Level;
using CR::Reason;

namespace {

// Copy and paste of an object, a clone, "Fill bed".
ModelObject *copy_of(Model &model, const ModelObject &object, bool noted = true, const Vec3d &by = { 200., 0., 0. })
{
    ModelObject *copy = model.add_object(object);
    for (size_t i = 0; i < copy->volumes.size(); ++i)
        if (copy->volumes[i]->is_model_part())
            copied(*object.volumes[i], *copy->volumes[i], noted);
    copy->instances.front()->set_offset(copy->instances.front()->get_offset() + by);
    return copy;
}

// A part of part.stl that was cut across x.
struct Halves
{
    Project                    project;
    std::vector<ModelObject *> pieces;
    Halves(const indexed_triangle_set &mesh, double x)
    {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(x, 20., 10.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op          = -1;
        pieces          = project.cut(project.import("part", { mesh }), call, op);
        REQUIRE(project.recorded.can_refresh);
        REQUIRE(pieces.size() == 2);
    }
    CR::RefreshPlan plan(const indexed_triangle_set &now) const { return CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }); }
    bool            apply(const CR::RefreshPlan &plan) { return CR::apply_refresh(project.model, project.recipe, plan).ok; }
};
double volume_of(const ModelObject &object, size_t i = 0) { return CR::mesh_volume(object.volumes[i]->mesh().its); }

indexed_triangle_set plate(double x, double y = 40.) { return box({ 0., 0., 0. }, { x, y, 20. }); }

CR::CutCall across(const ModelObject &object, const Vec3d &normal)
{
    const ModelVolume &v = *object.volumes.front();
    CR::CutCall        call;
    call.C          = plane_at(without_offset(object.instances.front()->get_matrix()) * v.get_matrix() * v.mesh().bounding_box().center(), rotation_to(normal));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    return call;
}

} // namespace

TEST_CASE("A copy of a cut half follows with an id of its own", "[recut][plan][copies]")
{
    Halves       h(block(), 25.);
    ModelObject *copy = copy_of(h.project.model, *h.pieces[0]);
    REQUIRE(copy->volumes[0]->part_guid() != h.pieces[0]->volumes[0]->part_guid());
    const double          before = volume_of(*copy);
    const CR::RefreshPlan plan   = h.plan(block(40., 21.));
    CHECK(plan.pieces.size() == 3);
    REQUIRE(h.apply(plan));
    REQUIRE(volume_of(*h.pieces[0]) > before + 1.);
    CHECK(volume_of(*copy) == Approx(volume_of(*h.pieces[0])));
}

TEST_CASE("A copy of one of two equal halves gets the shape of that half", "[recut][plan][copies]")
{
    const int    left   = GENERATE(0, 1); // the half that stays and is copied
    Halves       h(plate(60.), 30.);
    REQUIRE(volume_of(*h.pieces[0]) == Approx(volume_of(*h.pieces[1])));
    // The new part is longer at one end, so one half stays as it was.
    Halves       want(plate(66.), 30.);
    const double expected = volume_of(*want.pieces[left]);
    ModelObject *copy     = copy_of(h.project.model, *h.pieces[left]);
    h.project.model.delete_object(h.pieces[1 - left]);
    const CR::RefreshPlan plan = h.plan(plate(66.));
    INFO("half " << left << ", pieces in the plan " << plan.pieces.size());
    CHECK(plan.has(Reason::PieceMissing));
    REQUIRE(h.apply(plan));
    CHECK(volume_of(*h.pieces[left]) == Approx(expected));
    CHECK(volume_of(*copy) == Approx(expected));
}

TEST_CASE("The copy of a piece is cut as this piece, also beside an equal piece of another file", "[recut][links][copies]")
{
    const bool other_first = GENERATE(false, true);
    Parts      p({ "1", "2" }, false);
    if (other_first)
        cut(p, p.object_of('2'));
    const auto halves = cut(p, p.object_of('1'));
    if (!other_first)
        cut(p, p.object_of('2'));
    Model &      model = p.project.model;
    ModelObject *copy  = copy_of(model, *halves.front());
    int          op    = -1;
    p.project.files.clear(); // a piece has no file of its own
    p.project.cut(halves.front(), across(*halves.front(), Vec3d::UnitX()), op);
    REQUIRE(p.project.recorded.can_refresh);
    const auto quarters = p.project.cut(copy, across(*copy, Vec3d::UnitX()), op);
    INFO("the other part was cut " << (other_first ? "first" : "second"));
    CHECK(p.project.recorded.can_refresh);
    for (const ModelObject *o : quarters) {
        const CR::Match match = CR::resolve(p.project.recipe.journal, *o->volumes.front());
        CHECK(match.op >= 0);
        if (match.op >= 0)
            CHECK(p.project.recipe.journal.solids[CR::root_solid(p.project.recipe.journal, match.op, match.output)].file == "a.stl");
    }
}

TEST_CASE("A copy that nobody noted is left and named", "[recut][links][copies]")
{
    // From an older version of the program: the id is new, and nothing says that it is a copy.
    const bool renamed = GENERATE(false, true), gone = GENERATE(false, true); // gone: the piece that was copied is deleted
    Parts        p({ "1" }, false);
    const auto   halves = cut(p, p.object_of('1'));
    ModelObject *copy   = copy_of(p.project.model, *halves.front(), false);
    copy->name = copy->volumes.front()->name = renamed ? "the lid" : "a.stl_A copy";
    const std::string name   = copy->name;
    const double      before = volume_of(*copy);
    if (gone)
        p.project.model.delete_object(halves.front());
    const CR::LinkResult r = p.update('1', block(38., 22.));
    std::string          text = r.message;
    for (const std::string &w : r.warnings)
        text += " | " + w;
    INFO((renamed ? "renamed" : "with its name") << (gone ? ", the piece is gone" : "") << ", status " << int(r.status) << ", text " << text);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(volume_of(*copy) == Approx(before));
    CHECK(text.find(name) != std::string::npos);
}

TEST_CASE("Copies of a piece in one object follow after a split to objects", "[recut][links][copies]")
{
    Parts        p({ "1" }, false);
    const auto   halves = cut(p, p.object_of('1'));
    ModelObject *object = halves.front();
    for (int i = 1; i < 4; ++i) {
        ModelVolume *v = object->add_volume(*object->volumes.front());
        copied(*object->volumes.front(), *v);
        v->set_offset(v->get_offset() + Vec3d(0., 60. * i, 0.));
    }
    const double before = volume_of(*object);
    const auto   parts  = p.project.split_to_objects(object);
    REQUIRE(parts.size() == 4);
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO("status " << int(r.status) << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    int followed = 0;
    for (const ModelObject *o : parts)
        followed += volume_of(*o) != Approx(before);
    CHECK(followed == 4);
}

TEST_CASE("Two equal halves of an old cut are two pieces in the record", "[recut][infer][copies]")
{
    // The second half is the first one, 30 further.
    const auto part = [](double last) {
        return box({ 0., 0., 0. }, { 60. + last, 40., 20. }) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(9., 12., -10.)) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(39., 12., -10.));
    };
    Halves h(part(0.), 30.);
    h.project.recipe = CR::Recipe();
    std::vector<const ModelVolume *> selected;
    for (ModelObject *o : h.pieces) {
        ModelVolume &v        = *o->volumes.front();
        v.source              = ModelVolume::Source();
        v.source.input_file   = "old.3mf";
        v.set_part_guid("");
        v.ensure_part_guid();
        selected.push_back(&v);
    }
    REQUIRE(h.pieces[0]->volumes[0]->part_guid() != h.pieces[1]->volumes[0]->part_guid());
    const CR::OldPieces old = CR::adopt_old_pieces(h.project.model, h.project.recipe, selected, "/cad/part.stl", part(0.));
    std::set<std::string> guids;
    for (const CR::Op &op : h.project.recipe.journal.ops)
        for (const CR::Output &out : op.outputs)
            guids.insert(out.guid);
    guids.erase("");
    INFO("found " << old.found.size() << ", " << CR::describe(old) << " " << old.doubt);
    CHECK(old.found.size() == 2);
    CHECK(guids.size() == 2);
}

TEST_CASE("The bodies of a piece that was split without a record are not copies of it", "[recut][plan][copies]")
{
    const auto pair = [](double y) { return box({ 0., 0., 0. }, { 60., y, 20. }) + box({ 0., 60., 0. }, { 60., 90., 20. }); };
    Halves     h(pair(40.), 30.);
    ModelObject *object = h.pieces[0];
    object->volumes.front()->split(16, 1.f); // nobody records it
    REQUIRE(object->volumes.size() == 2);
    const std::vector<double> before { volume_of(*object, 0), volume_of(*object, 1) };
    const CR::RefreshPlan     plan = h.plan(pair(42.));
    for (const CR::PiecePlan &piece : plan.pieces)
        for (const ModelVolume *v : object->volumes)
            CHECK(piece.volume_id != v->id());
    if (plan.can_apply())
        h.apply(plan);
    CHECK(volume_of(*object, 0) == Approx(before[0]));
    CHECK(volume_of(*object, 1) == Approx(before[1]));
}
