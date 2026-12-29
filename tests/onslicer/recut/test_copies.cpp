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

TEST_CASE("A copy that was changed stays as it is, and the pieces follow", "[recut][links][copies][changed]")
{
    const bool saved = GENERATE(false, true), gone = GENERATE(false, true);
    INFO("saved and opened: " << saved << ", the pieces were deleted: " << gone);
    Parts                      p({ "1" }, false);
    Model &                    model  = p.project.model;
    std::vector<ModelObject *> halves = cut(p, p.object_of('1'));
    // One that keeps the name of the program for a half, and one with a name of its own.
    ModelObject *same = copy_of(model, *halves[0]), *lid = copy_of(model, *halves[1], true, { 0., 200., 0. });
    lid->name         = lid->volumes[0]->name = "lid";
    for (ModelObject *o : { same, lid })
        o->volumes[0]->set_mesh(TriangleMesh(box({ -9., -9., -4. }, { 9., 9., 4. })));
    if (saved) {
        CR::keep_copies(p.project.recipe.journal, model);
        const auto read = CR::from_json(CR::to_json(p.project.recipe.journal));
        REQUIRE(read);
        for (ModelObject *o : { same, lid })
            CHECK(CR::piece_of(*read, *o->volumes[0]).copy);
    }
    const std::string first = same->name;
    double            were  = volume_of(*halves[0]) + volume_of(*halves[1]);
    if (gone)
        for (ModelObject *o : halves)
            model.delete_object(o);
    const CR::LinkResult r = p.update('1', block(44.));
    INFO(r.message);
    CHECK(r.status == (gone ? LinkStatus::NotFound : LinkStatus::Updated));
    CHECK(r.code.empty());
    std::string said = r.message;
    for (const std::string &w : r.warnings)
        said += " " + w;
    INFO(said);
    for (const std::string &name : { first, std::string("lid") })
        CHECK(said.find(name + " is a changed copy of a piece of a.stl and stays as it is.") != std::string::npos);
    for (ModelObject *o : { same, lid })
        CHECK(volume_of(*o) == Approx(18. * 18. * 8.));
    if (!gone)
        CHECK(volume_of(*halves[0]) + volume_of(*halves[1]) > were + 100.);

    // The same for "Reload from disk".
    const CR::RefreshPlan plan = CR::plan_refresh(model, p.project.recipe, { { "a.stl", block(48.) } });
    CHECK_FALSE(plan.has(Reason::PieceEdited));
    CHECK(std::count_if(plan.left.begin(), plan.left.end(), [](const CR::LeftPart &l) { return l.changed; }) == 2);
    if (gone) {
        const CR::Question q = CR::question(plan, p.project.recipe, {});
        CHECK(q.ask == CR::Ask::Refuse);
        CHECK(q.text.find("lid is a changed copy of a piece of a.stl and stays as it is.") != std::string::npos);
    }
}

TEST_CASE("A changed copy in a project that was opened again is found without asking for its file", "[recut][reload][copies][changed][old]")
{
    const bool noted = GENERATE(true, false); // the note about the copy is still there, or only the record has it
    INFO("noted: " << noted);
    Halves       h(block(), 25.);
    ModelObject *copy = copy_of(h.project.model, *h.pieces[0], noted);
    if (!noted)
        h.project.recipe.journal.ops[0].outputs[0].copies.push_back(copy->volumes[0]->part_guid());
    copy->name = "lid";
    copy->volumes[0]->set_mesh(TriangleMesh(box({ -9., -9., -4. }, { 9., 9., 4. })));
    copy->volumes[0]->source.input_file = "/x/project.3mf"; // as the program reads a part without a file of its own
    REQUIRE(CR::lacks_file(*copy->volumes[0]));
    const CR::PiecesFound found = CR::find_pieces(h.project.recipe.journal, { copy->volumes[0] });
    CHECK(found.volumes == std::vector<const ModelVolume *> { copy->volumes[0] });
    CHECK(found.solids.size() == 1);

    // Whoever asks for the file all the same changes nothing, and says so.
    const std::string   record = CR::to_json(h.project.recipe.journal), id = copy->volumes[0]->part_guid();
    const double        volume = volume_of(*copy);
    const CR::OldPieces old    = CR::adopt_old_pieces(h.project.model, h.project.recipe, { copy->volumes[0] }, "/cad/part.stl", block());
    CHECK(old.found.empty());
    CHECK(old.missing.empty());
    CHECK(old.equal.empty());
    CHECK(old.marked.empty());
    CHECK(CR::describe(old) == "The project could not find out how these parts were made, so nothing was changed.");
    CHECK(CR::to_json(h.project.recipe.journal) == record);
    CHECK(copy->volumes[0]->part_guid() == id);
    CHECK(volume_of(*copy) == Approx(volume));
}

TEST_CASE("A piece that was changed still stops the update of its part", "[recut][links][copies][changed]")
{
    Parts                      p({ "1" }, false);
    std::vector<ModelObject *> halves = cut(p, p.object_of('1'));
    copy_of(p.project.model, *halves[0]);
    halves[0]->volumes[0]->set_mesh(TriangleMesh(box({ -9., -9., -4. }, { 9., 9., 4. })));
    const CR::LinkResult r = p.update('1', block(44.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.code == CR::to_string(Reason::PieceEdited));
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

// ---- The same file again, after an update that a copy did not follow ----------------------------

namespace {
// What the program or its tool does when somebody says that a part is a copy of a piece.
void say_copy(Project &project, const ModelVolume &copy, int op, int output) { project.recipe.journal.ops[op].outputs[output].copies.push_back(copy.part_guid()); }
size_t versions(const Project &project) { return project.recipe.journal.solids.front().versions.size(); }
CR::Options follow() { CR::Options out; out.moved_part = CR::MovedPart::FollowPart; return out; }
}

TEST_CASE("A copy gets the version that the project has, without a question and without a new version", "[recut][plan][copies][catch_up]")
{
    Halves             h(block(), 25.);
    ModelObject *      copy  = copy_of(h.project.model, *h.pieces[0], false);
    const std::string  id    = copy->volumes[0]->part_guid();
    const auto         fresh = moved(block(40., 21.), Vec3d(12., 0., 0.)); // that the part moved was a question
    CR::RefreshPlan    first = h.plan(fresh);
    REQUIRE(first.has(Reason::PartMoved));
    REQUIRE(first.level == Level::Ask);
    first = CR::plan_refresh(h.project.model, h.project.recipe, { { "part#0.stl", fresh } }, follow());
    REQUIRE(first.pieces.size() == 2);
    REQUIRE(first.left.size() == 1);
    CHECK(first.left[0].volume_id == copy->volumes[0]->id());
    REQUIRE(CR::apply_refresh(h.project.model, h.project.recipe, first, follow()).ok);
    REQUIRE(versions(h.project) == 2);
    const double      piece  = volume_of(*h.pieces[0]);
    const std::string record = CR::to_json(h.project.recipe.journal);
    REQUIRE(volume_of(*copy) < piece - 1.);

    say_copy(h.project, *copy->volumes[0], first.left[0].op, first.left[0].output);
    const std::string     said = CR::to_json(h.project.recipe.journal);
    const CR::RefreshPlan plan = h.plan(fresh);
    INFO(CR::report(plan, h.project.recipe));
    CHECK(plan.level < Level::Ask);
    CHECK_FALSE(plan.has(Reason::PartMoved));
    REQUIRE(plan.pieces.size() == 1);
    CHECK(plan.pieces[0].volume_id == copy->volumes[0]->id());
    CHECK(plan.left.empty());
    REQUIRE(h.apply(plan));
    CHECK(volume_of(*copy) == Approx(piece));
    CHECK(copy->volumes[0]->part_guid() == id);
    CHECK(CR::to_json(h.project.recipe.journal) == said); // no version, no other shape of the piece
    CHECK(said != record);
    CHECK(h.plan(fresh).has(Reason::Unchanged));
    // The next file is for all three.
    const CR::RefreshPlan next = h.plan(moved(block(40., 22.), Vec3d(12., 0., 0.)));
    CHECK(next.pieces.size() == 3);
}

TEST_CASE("When all pieces are old, the same file is asked about again", "[recut][plan][copies][catch_up]")
{
    const bool grew = GENERATE(false, true); // then one half has the same shape in both versions
    Halves     h(plate(60.), 20.);
    const auto fresh = grew ? plate(66.) : moved(plate(60., 42.), Vec3d(12., 0., 0.));
    std::vector<TriangleMesh> old;
    std::vector<Vec3d>        at;
    for (const ModelObject *o : h.pieces) {
        old.push_back(o->volumes[0]->mesh());
        at.push_back(o->volumes[0]->source.mesh_offset);
    }
    const CR::RefreshPlan first = h.plan(fresh);
    REQUIRE(CR::apply_refresh(h.project.model, h.project.recipe, CR::plan_refresh(h.project.model, h.project.recipe, { { "part#0.stl", fresh } }, follow()), follow()).ok);
    REQUIRE(versions(h.project) == 2);
    // A program that knows no record undid it.
    for (size_t i = 0; i < 2; ++i) {
        h.pieces[i]->volumes[0]->set_mesh(old[i]);
        h.pieces[i]->volumes[0]->source.mesh_offset = at[i];
    }
    const CR::RefreshPlan again = h.plan(fresh);
    INFO("grew " << grew << ": " << CR::report(again, h.project.recipe));
    CHECK(again.level == first.level);
    CHECK(again.has(Reason::PartMoved) == first.has(Reason::PartMoved));
    CHECK(again.pieces.size() == 2);
}

TEST_CASE("A copy that comes later loses the connector that no longer fits, and the plan says so", "[recut][plan][copies][catch_up][drop]")
{
    Project      project;
    ModelObject *object = project.import("part", { plate(60.) });
    CR::CutCall  call;
    call.C          = plane_at(Vec3d(30., 20., 10.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::CreateDowels;
    call.connectors = { connector(CutConnectorType::Plug, Vec3d(30., 10., 10.), 3., 6., 0.1), connector(CutConnectorType::Plug, Vec3d(30., 34., 10.), 3., 6., 0.1) };
    CR::add_connector_volumes(*object, call.connectors, call.C);
    int  op   = -1;
    auto live = project.cut(object, call, op);
    REQUIRE(project.recorded.can_refresh);
    ModelObject *copy = project.model.add_object(*live[0]);
    for (ModelVolume *v : copy->volumes)
        v->ensure_part_guid(true);
    const size_t          parts = copy->volumes.size();
    const CR::SourceFiles files { { "part#0.stl", plate(60., 30.) } };
    const CR::RefreshPlan first = CR::plan_refresh(project.model, project.recipe, files);
    REQUIRE(first.left.size() == 1);
    REQUIRE(CR::apply_refresh(project.model, project.recipe, first).ok);
    REQUIRE(copy->volumes.size() == parts);
    REQUIRE(live[0]->volumes.size() == parts - 1);
    for (const ModelVolume *v : copy->volumes)
        if (CR::is_solid(*v))
            say_copy(project, *v, first.left[0].op, first.left[0].output);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, files);
    INFO(CR::report(plan, project.recipe));
    CHECK(plan.has(Reason::ConnectorSticksOut));
    CHECK(plan.dropped.size() == 1);
    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    CHECK(copy->volumes.size() == parts - 1);
    CHECK(live[0]->volumes.size() == parts - 1);
    CHECK(volume_of(*copy) == Approx(volume_of(*live[0])));
}

TEST_CASE("A copy of a split part moves on the plate as the part did", "[recut][plan][split][copies][catch_up]")
{
    const bool   alone = GENERATE(false, true); // each body in an object of its own
    const auto   pair  = [](double by) { return together(plate(20.), moved(block(40., 20. + by), Vec3d(60. + 5. * by, 0., 0.))); };
    Project      project;
    ModelObject *object = project.import("part", { pair(0.) });
    auto         parts  = project.split(object);
    REQUIRE(parts.size() == 2);
    if (alone) {
        std::vector<ModelObject *> made = project.split_to_objects(object);
        REQUIRE(made.size() == 2);
        parts  = { made[0]->volumes[0], made[1]->volumes[0] };
        object = made[parts[0]->mesh().bounding_box().size().x() > 30. ? 0 : 1];
    }
    ModelObject *copy  = copy_of(project.model, *object, false, Vec3d::Zero());
    const auto   place = [](const ModelObject &o) {
        std::vector<Vec3d> out;
        for (const ModelVolume *v : o.volumes)
            out.push_back(o.instances.front()->get_matrix() * v->get_matrix() * v->mesh().bounding_box().center());
        return out;
    };
    const CR::SourceFiles files { { "part#0.stl", pair(1.) } };
    CR::RefreshPlan       plan = CR::plan_refresh(project.model, project.recipe, files, follow());
    REQUIRE(plan.can_apply());
    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan, follow()).ok);
    for (size_t i = 0; i < object->volumes.size(); ++i) {
        const CR::Match m = CR::match_of(project.recipe.journal, *object->volumes[i]);
        REQUIRE(m.found());
        say_copy(project, *copy->volumes[i], m.op, m.output);
    }
    const size_t before = versions(project);
    plan                = CR::plan_refresh(project.model, project.recipe, files);
    INFO("alone " << alone << ": " << CR::report(plan, project.recipe));
    CHECK(plan.level < Level::Ask);
    CHECK(plan.pieces.size() == 1);
    CHECK(CR::apply_refresh(project.model, project.recipe, plan).ok);
    CHECK(versions(project) == before);
    const auto a = place(*object), b = place(*copy);
    for (size_t i = 0; i < a.size(); ++i)
        CHECK((a[i] - b[i]).norm() < 1e-3);
}

TEST_CASE("A copy from before the first reload of an old cut is asked about when the part only moved", "[recut][reload][copies][place][unplaced]")
{
    const bool beside = GENERATE(false, true); // the copy brings the part along that was next to it
    INFO("beside another piece: " << beside);
    // Both halves have enough corners to be read off the file.
    Halves       h(bracket(), 40.);
    Project &    project = h.project;
    // Nobody recorded the cut. Its pieces were read off the file later, so their first place in the record is not the one that they have.
    project.recipe = {};
    std::vector<const ModelVolume *> selected;
    for (ModelObject *o : h.pieces) {
        o->volumes[0]->source.input_file = "/x/project.3mf";
        REQUIRE(o->volumes[0]->source.mesh_offset != Vec3d::Zero());
        selected.push_back(o->volumes[0]);
    }
    REQUIRE(CR::adopt_old_pieces(project.model, project.recipe, selected, "/cad/part.stl", bracket()).found.size() == 2);
    if (beside) {
        h.pieces[0]->add_volume(*h.pieces[1]->volumes[0])->set_part_guid(h.pieces[1]->volumes[0]->part_guid());
        project.model.delete_object(h.pieces[1]);
    }
    Model        keep;
    ModelObject *early = keep.add_object(*h.pieces[0]);
    for (size_t i = 0; i < early->volumes.size(); ++i)
        copied(*h.pieces[0]->volumes[i], *early->volumes[i]);
    CR::Options stay;
    stay.moved_part    = CR::MovedPart::KeepPlane;
    const auto   to    = [&](const CR::Options &options, double y) { return CR::plan_refresh(project.model, project.recipe, { { "part.stl", moved(bracket(), Vec3d(0., y, 0.)) } }, options); };
    const CR::RefreshPlan first = to(stay, 7.);
    CHECK_FALSE(first.has(Reason::OlderPlace)); // the pieces themselves are not asked about
    REQUIRE(CR::apply_refresh(project.model, project.recipe, first, stay).ok);
    CHECK(to(stay, 7.).has(Reason::Unchanged));
    CHECK_FALSE(to(stay, 7.).has(Reason::OlderPlace));

    ModelObject *copy = project.model.add_object(*early);
    copy->name        = "lid";
    const auto place  = [](const ModelObject &o) { return Vec3d(o.instances.front()->get_matrix() * o.volumes[0]->get_matrix() * o.volumes[0]->mesh().bounding_box().center()); };
    CHECK_FALSE((place(*copy) - place(*h.pieces[0])).norm() < 1.);
    for (double y : { 7., 9. }) { // the same file again, and a newer one
        const CR::RefreshPlan plan = to(stay, y);
        INFO("moved by " << y);
        CHECK(plan.has(Reason::OlderPlace));
        CHECK(plan.level == Level::Ask);
        const CR::Question q = CR::question(plan, project.recipe);
        CHECK(q.ask == CR::Ask::Arrange);
        INFO(q.text);
        if (!beside) {
            CHECK(q.text.find("The project does not know which version of part.stl the place of lid is from. It may be an older one.") == 0);
            CHECK(q.question == "Move lid to its place in the newest version?");
            CHECK(CR::may_be_moved(plan) == "The project does not know which version the place of lid is from. lid can be moved to its place in the newest version, or stay.");
            CHECK(CR::left_where_it_is(plan, project.recipe) == "lid was left where it is. The project does not know which version its place is from.");
        } else // both moved together, so the piece next to it tells nothing
            CHECK(q.text.find("The project does not know which version of part.stl the place of ") == 0);
    }
    const CR::Options     yes  = CR::overridden(stay, to(stay, 9.));
    const CR::RefreshPlan plan = to(yes, 9.);
    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan, yes).ok);
    CHECK((place(*copy) - place(*h.pieces[0])).norm() == Approx(0.).margin(0.01));
    CHECK_FALSE(to(stay, 9.).has(Reason::OlderPlace));
}

TEST_CASE("Each piece moves by what its body moved since the version that it shows", "[recut][plan][split][copies][versions]")
{
    // The second body moves with each version. Its part has the second one, and a copy from before that is put back.
    const auto   pair   = [](double by) { return together(plate(60.), box({ 80. + 5. * by, 3., 0. }, { 92. + 5. * by, 17., 35. })); };
    Project      project;
    ModelObject *object = project.import("part", { pair(0.) });
    REQUIRE(project.split(object).size() == 2);
    std::vector<ModelObject *> made = project.split_to_objects(object);
    REQUIRE(made.size() == 2);
    ModelObject *body  = made[made[0]->volumes[0]->mesh().bounding_box().size().x() < 30. ? 0 : 1];
    Model        keep;
    ModelObject *early = keep.add_object(*body);
    copied(*body->volumes[0], *early->volumes[0]);
    const CR::Match piece = CR::piece_of(project.recipe.journal, *body->volumes[0]);
    REQUIRE(piece.found());
    // As a project keeps it. That tells later which version the copy shows.
    const auto states = [&] { return project.recipe.journal.ops[size_t(piece.op)].outputs[size_t(piece.output)].gens; };
    early->volumes[0]->source.mesh_offset = states().front().c;
    const auto reload = [&](double by) {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", pair(by) } });
        INFO(CR::report(plan, project.recipe));
        for (const CR::Finding &f : plan.findings)
            UNSCOPED_INFO(CR::to_string(f.reason));
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
        return plan.pieces.size();
    };
    reload(1.);
    ModelObject *copy  = project.model.add_object(*early);
    const auto   place = [](const ModelObject &o) { return Vec3d(o.instances.front()->get_matrix() * o.volumes[0]->get_matrix() * o.volumes[0]->mesh().bounding_box().center()); };
    const Vec3d  was = place(*body), old = place(*copy);
    REQUIRE(CR::piece_of(project.recipe.journal, *body->volumes[0]).generation == 1);
    REQUIRE(CR::piece_of(project.recipe.journal, *copy->volumes[0]).generation == 0);
    CHECK(reload(2.) == 3);
    CHECK(volume_of(*copy) == Approx(volume_of(*body)));
    // An object of its own stays on the plate where the user put it, and only grows.
    CHECK(place(*body).x() == Approx(was.x()));
    CHECK(place(*copy).x() == Approx(old.x()));
}

TEST_CASE("Copies that nobody noted are named also when no piece is left", "[recut][links][copies]")
{
    Parts        p({ "1" }, false);
    const auto   halves = cut(p, p.object_of('1'));
    ModelObject *copy   = copy_of(p.project.model, *halves.front(), false);
    copy->name = copy->volumes.front()->name = "the lid";
    // Somebody still has an id that the project knows, or the shape alone would count.
    p.mesh['2'] = plate(21.);
    p.add('2');
    for (ModelObject *o : halves)
        p.project.model.delete_object(o);
    const CR::RefreshPlan plan = CR::plan_refresh(p.project.model, p.project.recipe, { { "a.stl", block(38., 22.) } });
    CHECK(plan.pieces.empty());
    CHECK(plan.without_piece.size() == 1);
    REQUIRE(plan.left.size() == 1);
    CHECK(plan.left[0].output == 0);
    CHECK(plan.left[0].solid == 0);
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::NotFound);
    CHECK(r.message.find("the lid") != std::string::npos);
}

TEST_CASE("When the file did not change, a copy that stayed old is named", "[recut][reload][copies]")
{
    const bool stays = GENERATE(false, true); // nobody noted the copy, so the update before did not change it
    Halves     h(block(), 25.);
    copy_of(h.project.model, *h.pieces.front(), !stays)->name = "the lid";
    h.project.model.objects.back()->volumes.front()->name     = "the lid";
    REQUIRE(h.apply(h.plan(block(40., 21.))));
    const CR::RefreshPlan plan = h.plan(block(40., 21.));
    REQUIRE(plan.left.size() == (stays ? 1 : 0));
    const CR::Question question = CR::question(plan, h.project.recipe);
    INFO((stays ? "stayed: " : "followed: ") << question.text);
    CHECK(question.ask == CR::Ask::Unchanged);
    CHECK((question.text.find("the lid has the shape of a piece of part") != std::string::npos) == stays);
}
