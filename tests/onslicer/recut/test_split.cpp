// "Split to parts" and "split to objects": each piece keeps following its own body of the file.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutRemember.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>

#include <cstdio>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::Level;
using CR::Reason;

namespace {

// Three bodies that cannot be mixed up. Heights and places change by the arguments.
indexed_triangle_set block(double z = 20.) { return box({ 0., 0., 0. }, { 20., 30., z }); }
indexed_triangle_set ell(double z = 15.) { return box({ 30., 0., 0. }, { 60., 10., z }) + box({ 30., 0., 0. }, { 40., 25., z }); }
indexed_triangle_set post(double r = 6.) { return moved(its_make_cylinder(r, 35., PI / 24.), Vec3d(80., 12., 0.)); }
indexed_triangle_set all_of(const std::vector<indexed_triangle_set> &bodies)
{
    indexed_triangle_set out;
    for (const indexed_triangle_set &b : bodies)
        its_merge(out, b);
    return out;
}
indexed_triangle_set plate() { return all_of({ block(), ell(), post() }); }

Transform3d a_pose()
{
    Transform3d t = Geometry::translation_transform({ 40., -25., 7. });
    t.linear() = Eigen::AngleAxisd(0.7, Vec3d(1., 2., 3.).normalized()).toRotationMatrix();
    return t;
}

struct Split
{
    Project                    project;
    ModelObject *              object;
    std::vector<ModelVolume *> parts;
    explicit Split(const indexed_triangle_set &solid = plate(), const Transform3d &pose = Transform3d::Identity())
    {
        object = project.import("part", { solid });
        object->instances.front()->set_transformation(Geometry::Transformation(pose));
        parts = project.split(object);
    }
    CR::RefreshPlan plan(const indexed_triangle_set &now, const CR::Options &options = {}) const { return CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }, options); }
    CR::ApplyResult apply(const CR::RefreshPlan &plan, const CR::Options &options = {})
    {
        const CR::ApplyResult out = CR::apply_refresh(project.model, project.recipe, plan, options);
        if (!out.ok)
            for (const CR::Finding &f : plan.findings)
                UNSCOPED_INFO(CR::to_string(f.reason) << " level " << int(f.level) << " op " << f.op << " output " << f.output << " value " << f.value);
        return out;
    }
};

// Where a volume is in the world, seen from the file: free of all centering.
indexed_triangle_set in_world(const ModelVolume &v)
{
    indexed_triangle_set its = v.mesh().its;
    its_transform(its, v.get_object()->instances.front()->get_matrix() * v.get_matrix());
    return its;
}
indexed_triangle_set at(indexed_triangle_set its, const Transform3d &pose)
{
    its_transform(its, pose);
    return its;
}
bool same(const indexed_triangle_set &a, const indexed_triangle_set &b) { return CR::compare(a, b).within(5e-3, 1e-3); }

// Import centers the mesh and leaves the shift in the volume matrix, so the file frame is the object frame.
void check_places(const ModelObject &object, const std::vector<indexed_triangle_set> &want, const Transform3d &pose = Transform3d::Identity())
{
    REQUIRE(object.volumes.size() == want.size());
    for (size_t i = 0; i < want.size(); ++i) {
        INFO("part " << i << " " << object.volumes[i]->name);
        CHECK(same(in_world(*object.volumes[i]), at(want[i], pose)));
    }
}

} // namespace

TEST_CASE("A split is recorded, and an unchanged file changes nothing", "[recut][split]")
{
    for (const Transform3d &pose : { Transform3d(Transform3d::Identity()), a_pose() }) {
        Split s(plate(), pose);
        REQUIRE(s.project.recorded.op == 0);
        CHECK(s.project.recorded.can_refresh);
        REQUIRE(s.parts.size() == 3);
        const CR::Journal &journal = s.project.recipe.journal;
        REQUIRE(journal.ops.size() == 1);
        CHECK(journal.ops[0].mode == CR::Mode::Split);
        REQUIRE(journal.ops[0].outputs.size() == 3);
        std::set<std::string> guids;
        for (size_t i = 0; i < 3; ++i) {
            const CR::Match m = CR::resolve(journal, *s.parts[i]);
            CHECK(m.found());
            CHECK(m.output == int(i));
            CHECK(journal.ops[0].outputs[i].gens[0].bodies.size() == 1);
            guids.insert(s.parts[i]->part_guid());
        }
        CHECK(guids.size() == 3);
        CHECK(guids.count("") == 0);
        check_places(*s.object, { block(), ell(), post() }, pose);
        CHECK(s.plan(plate()).has(Reason::Unchanged));
    }
}

TEST_CASE("Each part of a split follows its own body", "[recut][split]")
{
    for (const Transform3d &pose : { Transform3d(Transform3d::Identity()), a_pose() }) {
        Split                 s(plate(), pose);
        const CR::RefreshPlan plan = s.plan(all_of({ block(24.), ell(), post(7.) }));
        for (const CR::Finding &f : plan.findings)
            INFO(CR::to_string(f.reason));
        CHECK(plan.level <= Level::Warn);
        REQUIRE(plan.pieces.size() == 3);
        REQUIRE(s.apply(plan).ok);
        check_places(*s.object, { block(24.), ell(), post(7.) }, pose);
        // The order of the bodies in the file means nothing.
        REQUIRE(s.apply(s.plan(all_of({ post(6.5), block(25.), ell(16.) }))).ok);
        check_places(*s.object, { block(25.), ell(16.), post(6.5) }, pose);
    }
}

TEST_CASE("Parts that were only split stay where they are in the object, unless both ends moved", "[recut][split][moved]")
{
    const auto two = [](double from, double to) {
        const auto one = [&](double x) { return box({ x, 0., from }, { x + 40., 30., to }) - moved(its_make_cylinder(4., 60., PI / 24.), Vec3d(x + 12., 15., -20.)); };
        return std::vector<indexed_triangle_set> { one(0.), one(50.) };
    };
    struct Case { std::string name; double from, to, follow; };
    const Case c = GENERATE(Case { "thicker on both sides", -1., 21., 0. }, Case { "much thicker on both sides", -5., 25., 0. }, Case { "more on one side", -1., 23., 0. },
                            Case { "thicker at the top", 0., 22., 0. }, Case { "thicker at the bottom", -2., 20., 0. }, Case { "moved", 5., 25., 5. });
    INFO(c.name);
    Split                 s(all_of(two(0., 20.)));
    REQUIRE(s.parts.size() == 2);
    const CR::RefreshPlan plan = s.plan(all_of(two(c.from, c.to)));
    REQUIRE_FALSE(plan.solids.empty());
    for (const auto &solid : plan.solids)
        CHECK((solid.follow - Vec3d(0., 0., c.follow)).norm() < 0.03);
    CHECK(plan.level < Level::Ask);
    REQUIRE(s.apply(plan).ok);
    check_places(*s.object, two(c.from - c.follow, c.to - c.follow));
}

TEST_CASE("Parts that were only split and moved go by the whole shift when they also changed on another axis", "[recut][split][moved][across]")
{
    // Moved by `x`, thicker at the top and wider at both sides. What grew is part of the shift, see also test_finer.cpp.
    const auto two = [](double x, double top, double side) {
        const auto one = [&](double at) { return box({ x + at, -side, 0. }, { x + at + 40., 30. + side, 20. + top }) + box({ x + at + 5., 5., 19. + top }, { x + at + 15., 15., 45. + top }); };
        return std::vector<indexed_triangle_set> { one(0.), one(50.) };
    };
    for (const double x : { 4., 13. })
        for (const auto &[top, side] : { std::pair(1., 0.), std::pair(0., 1.) }) {
            INFO("by " << x << ", top " << top << ", side " << side);
            const Vec3d by(x, side, top);
            Split                 s(all_of(two(0., 0., 0.)));
            const CR::RefreshPlan plan = s.plan(all_of(two(x, top, side)));
            REQUIRE_FALSE(plan.solids.empty());
            for (const auto &solid : plan.solids)
                CHECK((solid.follow - by).norm() < 0.03);
            CHECK(plan.level < Level::Ask);
            REQUIRE(s.apply(plan).ok);
            std::vector<indexed_triangle_set> want = two(x, top, side);
            for (indexed_triangle_set &its : want)
                its = moved(its, -by);
            check_places(*s.object, want);
        }
}

TEST_CASE("Split, cut one part, refresh twice, with an undo in between", "[recut][split][chain]")
{
    Split                 s;
    ModelObject *         object = s.object;
    CR::CutCall           call;
    call.C          = plane_at(Vec3d(0., 0., 8.), Transform3d::Identity());
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    // The block alone, as an object of its own.
    const std::vector<ModelObject *> objects = s.project.split_to_objects(object);
    REQUIRE(objects.size() == 3);
    int  op     = -1;
    auto pieces = s.project.cut(objects[0], call, op);
    REQUIRE(s.project.recorded.can_refresh);
    REQUIRE(op == 1);
    CHECK(s.project.recipe.journal.ops[1].inputs[0].op == 0);

    auto check = [&](double z, double r) {
        double volume = 0.;
        int    halves = 0, posts = 0;
        for (const LivePiece &p : live_pieces(s.project)) {
            if (p.op == 1) {
                volume += CR::mesh_volume(p.volume->mesh().its);
                ++halves;
            } else if (p.output == 2) {
                CHECK(CR::mesh_volume(p.volume->mesh().its) == Approx(CR::mesh_volume(post(r))).epsilon(1e-4));
                ++posts;
            }
        }
        CHECK(halves == 2);
        CHECK(posts == 1);
        CHECK(volume == Approx(20. * 30. * z).epsilon(1e-4));
    };
    check(20., 6.);
    REQUIRE(s.apply(s.plan(all_of({ block(24.), ell(), post(7.) }))).ok);
    check(24., 7.);
    // Undo puts back the model and the text of the journal.
    const std::string journal = CR::to_json(s.project.recipe.journal);
    const Model       model   = s.project.model;
    REQUIRE(s.apply(s.plan(all_of({ block(27.), ell(), post(5.) }))).ok);
    check(27., 5.);
    s.project.model          = model;
    s.project.recipe.journal = *CR::from_json(journal);
    check(24., 7.);
    REQUIRE(s.apply(s.plan(all_of({ ell(17.), block(29.), post(6.) }))).ok);
    check(29., 6.);
    REQUIRE(s.apply(s.plan(all_of({ block(31.), ell(17.), post(6.) }))).ok);
    check(31., 6.);
}

TEST_CASE("Cut, then split a half", "[recut][split][chain]")
{
    // A U: above z = 10 there are two towers.
    auto u = [](double left, double right) { return box({ 0., 0., 0. }, { 60., 20., 10. }) + box({ 0., 0., 5. }, { 15., 20., left }) + box({ 40., 0., 5. }, { 60., 20., right }); };
    Project      project;
    ModelObject *object = project.import("part", { u(30., 40.) });
    CR::CutCall  call;
    call.C          = plane_at(Vec3d(0., 0., 15.), Transform3d::Identity());
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int  op     = -1;
    auto pieces = project.cut(object, call, op);
    REQUIRE(pieces.size() == 2);
    ModelObject *upper = CR::split_shells(pieces[0]->volumes[0]->mesh().its).size() == 2 ? pieces[0] : pieces[1];
    auto         parts = project.split(upper);
    REQUIRE(parts.size() == 2);
    REQUIRE(project.recorded.can_refresh);
    CHECK(project.recipe.journal.ops[1].inputs[0].op == 0);
    const auto plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", u(33., 44.) } });
    REQUIRE(plan.pieces.size() == 3);
    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    std::multiset<int> volumes;
    for (const ModelVolume *v : upper->volumes)
        volumes.insert(int(std::lround(CR::mesh_volume(v->mesh().its))));
    CHECK(volumes == std::multiset<int> { 15 * 20 * 18, 20 * 20 * 29 });
}

TEST_CASE("A reload changes nothing when the folder of the project cannot be made", "[recut][split][store]")
{
    const boost::filesystem::path folder = test_folder(), file = folder / "file";
    boost::filesystem::create_directories(folder);
    REQUIRE(CR::write_solid(file.string(), block(24.)));
    Split  s;
    Model &model = s.project.model;
    model.set_backup_path((file / "project").string()); // a file is no folder
    const auto look = [&] {
        std::string out = CR::to_json(s.project.recipe.journal);
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                out += "\n" + v->name + " " + v->part_guid() + " " + CR::content_id(v->mesh().its) + " " + std::to_string(v->id().id);
        return out;
    };
    const std::string     before = look();
    const CR::RefreshPlan plan   = s.plan(all_of({ block(24.), ell(), post() }));
    REQUIRE(plan.can_apply());
    bool                  ready  = false;
    const CR::ApplyResult failed = CR::apply_refresh(model, s.project.recipe, plan, {}, [&](const CR::Recipe &next) { return CR::save_recipe(model, next, [&] { ready = true; }).ok; });
    CHECK_FALSE(failed.ok);
    CHECK((failed.error && *failed.error == Reason::RecordNotStored));
    CHECK_FALSE(ready); // no undo step
    const bool untouched = look() == before;
    CHECK(untouched);
    CHECK((!model.model_info || model.model_info->metadata_items.count(CR::MetadataKey) == 0));
}

TEST_CASE("The record of a reload is stored before a part changes, or nothing is changed", "[recut][split][store]")
{
    struct Folder {
        boost::filesystem::path path { test_folder() };
        ~Folder() { boost::system::error_code ec; boost::filesystem::remove_all(path, ec); }
    } folder;
    Split  s;
    Model &model = s.project.model;
    model.set_backup_path((folder.path / "project").string());
    s.project.recipe.journal.id = "p_1";
    // Two files in one reload. Only the mesh of the second cannot be stored.
    const auto two = [](double x) { return all_of({ box({ 0., 0., 0. }, { x, 11., 13. }), box({ 0., 50., 0. }, { x + 5., 61., 17. }) }); };
    REQUIRE(s.project.split(s.project.import("other", { two(31.) })).size() == 2);
    REQUIRE(CR::save_recipe(model, s.project.recipe).ok);
    const auto look = [&] {
        std::string out = model.model_info->metadata_items.at(CR::MetadataKey) + CR::to_json(s.project.recipe.journal);
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                out += "\n" + v->name + " " + v->part_guid() + " " + CR::content_id(v->mesh().its) + " " + std::to_string(v->id().id);
        return out;
    };
    const std::string     before = look();
    // With a new part in the first one.
    const CR::RefreshPlan plan = CR::plan_refresh(model, s.project.recipe, { { "part#0.stl", all_of({ block(24.), ell(), post(), box({ 200., 0., 0. }, { 212., 9., 14. }) }) }, { "other#0.stl", two(35.) } });
    REQUIRE(plan.solids.size() == 2);
    REQUIRE(plan.can_apply());
    REQUIRE(plan.new_bodies.size() == 1);
    int        asked = 0, ready = 0;
    bool       same  = false;
    const auto store = [&](const CR::Recipe &next) {
        ++asked;
        // The undo step begins in the inner one.
        return CR::save_recipe(model, next, [&] { ++ready; same = look() == before; }).ok;
    };
    const boost::filesystem::path blocked = boost::filesystem::path(model.get_auxiliary_file_temp_path()) / CR::SidecarFolder / ("src-" + CR::content_id(plan.solids.at(1).mesh) + ".stl.part");
    boost::filesystem::create_directories(blocked / "x");
    const CR::ApplyResult failed = CR::apply_refresh(model, s.project.recipe, plan, {}, store);
    CHECK_FALSE(failed.ok);
    CHECK((failed.error && std::string(CR::to_string(*failed.error)) == "record-not-stored"));
    CHECK(asked == 1);
    CHECK(ready == 0);
    const bool untouched = look() == before;
    CHECK(untouched);

    // "You can try again."
    boost::filesystem::remove_all(blocked);
    REQUIRE(CR::apply_refresh(model, s.project.recipe, plan, {}, store).ok);
    CHECK(asked == 2);
    CHECK(ready == 1);
    CHECK(same);
    CHECK(s.object->volumes.size() == 4);
    // It knows the new part, too.
    const std::string now    = CR::to_json(s.project.recipe.journal);
    const bool        stored = model.model_info->metadata_items.at(CR::MetadataKey) == now;
    CHECK(stored);
    CHECK_FALSE(s.object->volumes.back()->part_guid().empty());
    CHECK(now.find(s.object->volumes.back()->part_guid()) != std::string::npos);
}

// Copied, then the file is reloaded, then the original is deleted and the copy pasted. It has the parts as they were, under
// new ids, and is all that the project has of them.
TEST_CASE("A copy from before a reload follows with the next one, also when a part only moved", "[recut][split][copies]")
{
    const bool grows = GENERATE(false, true); // one of the others gets a new shape, too
    INFO("grows " << grows);
    Split                                   s;
    const double                            height = grows ? 24. : 20.;
    const std::vector<indexed_triangle_set> want { block(height), ell(), moved(post(), Vec3d(0., 5., 0.)) };
    Model                                   clipboard;
    ModelObject *                           copied = clipboard.add_object(*s.object);
    REQUIRE(s.apply(s.plan(all_of(want))).ok);
    check_places(*s.object, want);
    CHECK(s.plan(all_of(want)).has(Reason::Unchanged));

    s.project.model.delete_object(s.object);
    s.object = s.project.model.add_object(*copied);
    for (ModelVolume *v : s.object->volumes)
        v->ensure_part_guid(true);
    CHECK(s.plan(all_of(want)).has(Reason::FoundByShape));
    CR::confirm_shapes(s.project.model, s.project.recipe.journal, s.plan(all_of(want)));
    const CR::RefreshPlan plan = s.plan(all_of(want));
    CHECK_FALSE(plan.has(Reason::Unchanged));
    CHECK(plan.can_apply());
    CHECK(s.apply(plan).ok);
    check_places(*s.object, want);
    CHECK(s.plan(all_of(want)).has(Reason::Unchanged));
}

// The control: with this one the advice "copy again after the update" is true.
TEST_CASE("A copy from after a reload is up to date and follows with the next one", "[recut][split][copies]")
{
    Split                                   s;
    const std::vector<indexed_triangle_set> want { block(), ell(), moved(post(), Vec3d(0., 5., 0.)) }, later { block(), ell(), moved(post(), Vec3d(0., 8., 0.)) };
    REQUIRE(s.apply(s.plan(all_of(want))).ok);
    Model        clipboard;
    ModelObject *copied = clipboard.add_object(*s.object);
    s.project.model.delete_object(s.object);
    s.object = s.project.model.add_object(*copied);
    for (ModelVolume *v : s.object->volumes)
        v->ensure_part_guid(true);
    CHECK(s.plan(all_of(want)).has(Reason::Unchanged));
    check_places(*s.object, want);
    CR::confirm_shapes(s.project.model, s.project.recipe.journal, s.plan(all_of(later)));
    CHECK(s.apply(s.plan(all_of(later))).ok);
    check_places(*s.object, later);
}

// "Replace with STL" moves the new part by the difference of the two places.
TEST_CASE("The parts of a recorded split know their place in the file", "[recut][split]")
{
    Split                                   s;
    const std::vector<indexed_triangle_set> want { block(), ell(), post() };
    REQUIRE(s.parts.size() == want.size());
    for (size_t i = 0; i < want.size(); ++i)
        CHECK(same(CR::translated(s.parts[i]->mesh().its, s.parts[i]->source.mesh_offset), want[i]));
}

// A project from before the places were saved. Its parts stand to each other as in one of the versions of the file.
TEST_CASE("Parts that are arranged as in an older version of the file are asked about", "[recut][split][copies]")
{
    const std::string ids  = GENERATE("the same", "all lost");
    const bool        done = GENERATE(false, true); // the parts are those from after the reload
    INFO("ids " << ids << ", from after the reload " << done);
    Split                                   s;
    const std::vector<indexed_triangle_set> old { block(), ell(), post() }, want { block(), ell(), moved(post(), Vec3d(0., 5., 0.)) };
    Model                                   stored;
    if (!done)
        stored.add_object(*s.object);
    REQUIRE(s.apply(s.plan(all_of(want))).ok);
    if (done)
        stored.add_object(*s.object);
    s.project.model.delete_object(s.object);
    s.object = s.project.model.add_object(*stored.objects.front());
    for (ModelVolume *v : s.object->volumes) {
        v->source = ModelVolume::Source();
        if (ids == "all lost")
            v->ensure_part_guid(true);
    }
    CR::RefreshPlan plan = s.plan(all_of(want));
    if (done) {
        CHECK_FALSE(plan.has(Reason::OlderPlace));
        CHECK(plan.has(Reason::Unchanged));
        check_places(*s.object, want);
        return;
    }
    CHECK_FALSE(plan.has(Reason::Unchanged));
    if (ids == "all lost") { // that they are pieces is asked first
        CHECK(CR::question(plan, s.project.recipe).ask == CR::Ask::Shape);
        CR::confirm_shapes(s.project.model, s.project.recipe.journal, plan);
        plan = s.plan(all_of(want));
    }
    REQUIRE(plan.has(Reason::OlderPlace));
    CHECK(plan.level == Level::Ask);
    CHECK_FALSE(plan.can_apply());
    const std::string part = s.object->volumes[2]->name, file = CR::file_name_of(s.project.recipe.journal, s.project.recipe.journal.solids[0].file);
    const std::string arranged = "The parts of " + s.object->name + " are arranged as in an older version of " + file + ".";
    CR::Question      question = CR::question(plan, s.project.recipe);
    INFO(question.text << " / " << question.question);
    CHECK(question.ask == CR::Ask::Arrange);
    CHECK(question.text.rfind(arranged, 0) == 0);
    CHECK(question.text.find("- " + part + ": The body of this piece moved by 5.00 mm within the part.") != std::string::npos);
    CHECK(question.question == "Move " + part + " to its place in the newest version?");
    CHECK(CR::left_where_it_is(plan, s.project.recipe) == part + " was left where it is. " + arranged);
    check_places(*s.object, old);

    // Yes.
    const CR::Options yes = CR::overridden({}, plan, Level::Ask);
    plan                  = s.plan(all_of(want), yes);
    question              = CR::question(plan, s.project.recipe);
    CHECK(question.ask != CR::Ask::Arrange);
    bool told = false; // both places, whoever said yes
    for (const std::string &line : CR::lines_of(plan, s.project.recipe, Level::Warn))
        told = told || line == part + ": The parts of its object are arranged as in an older version of the file. Its place in the file was 80.00, 12.00, 17.50 mm then and is 80.00, 17.00, 17.50 mm in the newest version loaded into this project.";
    CHECK(told);
    REQUIRE(s.apply(plan, yes).ok);
    check_places(*s.object, want);
    CHECK(s.plan(all_of(want)).has(Reason::Unchanged));
}

// Known limit: nothing tells where a part belongs that is alone in its object.
TEST_CASE("A part of an older project that is alone in its object is not asked about", "[recut][split][copies]")
{
    Split                                   s;
    const std::vector<indexed_triangle_set> want { block(), ell(), moved(post(), Vec3d(0., 5., 0.)) };
    REQUIRE(s.apply(s.plan(all_of(want))).ok);
    ModelObject *alone = s.project.model.add_object(*s.object);
    s.project.model.delete_object(s.object);
    alone->delete_volume(1);
    alone->delete_volume(0);
    alone->volumes.front()->source = ModelVolume::Source();
    CHECK_FALSE(s.plan(all_of(want)).has(Reason::OlderPlace));
}

TEST_CASE("A part that was cut out during a reload and pasted after it follows with the next one", "[recut][split][copies]")
{
    // Known limit: when an older version of the program pasted it, nothing tells that it is that part. It is left where it is.
    const bool noted = GENERATE(true, false);
    INFO("noted " << noted);
    Split                                   s;
    const std::vector<indexed_triangle_set> old { block(), ell(), post() }, want { block(24.), ell(), moved(post(), Vec3d(0., 5., 0.)) };
    Model                                   clipboard;
    ModelObject *                           before = clipboard.add_object(*s.object);
    s.object->delete_volume(2);
    REQUIRE(s.apply(s.plan(all_of(want))).ok);
    ModelVolume *pasted = s.object->add_volume(*before->volumes[2]);
    copied(*before->volumes[2], *pasted, noted);
    const CR::RefreshPlan plan = s.plan(all_of(want));
    CHECK(plan.has(Reason::Unchanged) != noted);
    if (noted) {
        CHECK(plan.can_apply());
        CHECK(s.apply(plan).ok);
    }
    check_places(*s.object, { want[0], want[1], noted ? want[2] : old[2] });
}

TEST_CASE("What happens when the bodies change", "[recut][split][bodies]")
{
    SECTION("one is gone: a warning, and the part stays; when it is back it follows again") {
        Split      s;
        const auto plan = s.plan(all_of({ block(24.), post() }));
        CHECK(plan.has(Reason::BodyGone));
        CHECK(plan.level == Level::Warn);
        REQUIRE(s.apply(plan).ok);
        check_places(*s.object, { block(24.), ell(), post() });
        REQUIRE(s.apply(s.plan(all_of({ block(25.), post() }))).ok);
        check_places(*s.object, { block(25.), ell(), post() });
        REQUIRE(s.apply(s.plan(all_of({ block(25.), ell(18.), post() }))).ok);
        check_places(*s.object, { block(25.), ell(18.), post() });
    }
    SECTION("after a split to objects the text has the name that the object has now") {
        Split s;
        const std::vector<ModelObject *> objects = s.project.split_to_objects(s.object);
        for (size_t i = 0; i < objects.size(); ++i)
            objects[i]->name = "body " + std::to_string(i + 1);
        const std::string text = CR::question(s.plan(all_of({ block(24.), post() })), s.project.recipe, {}).text;
        INFO(text);
        CHECK(text.find("- body 2: The body of this piece is no longer in the part.") != std::string::npos);
    }
    SECTION("one is gone and back, saved and opened after each step") {
        Split      s;
        const bool cut_too = GENERATE(false, true); // then the pieces of the cut wait for the body
        INFO("cut too " << cut_too);
        if (cut_too) {
            CR::CutCall call;
            call.C          = plane_at(Vec3d(40., 15., 8.), Transform3d::Identity());
            call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
            int op          = -1;
            s.project.cut(s.object, call, op);
            REQUIRE(s.project.recorded.can_refresh);
        }
        auto save = [&s] {
            REQUIRE(CR::save_recipe(s.project.model, s.project.recipe).ok);
            const size_t removed = CR::remove_unneeded_files(s.project.model);
            REQUIRE(CR::load_recipe(s.project.model, s.project.recipe) == CR::LoadStatus::Loaded);
            return removed;
        };
        auto count = [&s] { size_t n = 0; for (const ModelObject *o : s.project.model.objects) n += o->volumes.size(); return n; };
        const size_t pieces = count();
        save();
        REQUIRE(s.apply(s.plan(all_of({ block(24.), post() }))).ok);
        CHECK(save() == 0); // the first version is the only one that has the body
        REQUIRE(s.apply(s.plan(all_of({ block(25.), post() }))).ok);
        CHECK(save() == 1); // the second one has nothing that others do not have
        const auto plan = s.plan(all_of({ block(25.), ell(18.), post() }));
        CHECK_FALSE(plan.has(Reason::BodyAdded));
        CHECK(plan.new_bodies.empty());
        REQUIRE(s.apply(plan).ok);
        CHECK(count() == pieces);
        double volume = 0.;
        for (const ModelObject *o : s.project.model.objects)
            for (const ModelVolume *v : o->volumes)
                volume += CR::mesh_volume(v->mesh().its);
        CHECK(volume == Approx(CR::mesh_volume(block(25.)) + CR::mesh_volume(ell(18.)) + CR::mesh_volume(post())).epsilon(1e-4));
        CHECK(save() == 2); // back to one
    }
    SECTION("one became two: the part holds both") {
        Split      s;
        const auto two  = box({ 0., 0., 0. }, { 20., 13., 20. });
        const auto rest = box({ 0., 17., 0. }, { 20., 30., 20. });
        const auto plan = s.plan(all_of({ two, rest, ell(), post() }));
        CHECK(plan.has(Reason::BodyDivided));
        CHECK(plan.level == Level::Warn);
        REQUIRE(s.apply(plan).ok);
        check_places(*s.object, { all_of({ two, rest }), ell(), post() });
        REQUIRE(s.apply(s.plan(plate())).ok);
        check_places(*s.object, { block(), ell(), post() });
    }
    SECTION("two became one: refused") {
        Split      s;
        const auto plan = s.plan(all_of({ block() + ell() + box({ 15., 2., 2. }, { 35., 8., 12. }), post() }));
        CHECK(plan.has(Reason::BodiesMerged));
        CHECK(plan.level == Level::Refuse);
        CHECK_FALSE(CR::can_override(Reason::BodiesMerged));
        CHECK_FALSE(s.apply(plan).ok);
        check_places(*s.object, { block(), ell(), post() });
    }
    SECTION("one moved: parts follow, an object of its own stays") {
        const Vec3d by(4., 50., 0.);
        for (bool objects : { false, true }) {
            Split                      s;
            std::vector<ModelObject *> own;
            if (objects)
                own = s.project.split_to_objects(s.object);
            const auto plan = s.plan(all_of({ block(), moved(ell(), by), post() }));
            CHECK(plan.has(Reason::BodyMoved));
            CHECK(plan.level == Level::Warn);
            REQUIRE(s.apply(plan).ok);
            if (objects)
                CHECK(same(in_world(*own[1]->volumes[0]), ell()));
            else
                check_places(*s.object, { block(), moved(ell(), by), post() });
        }
    }
    SECTION("equal bodies that all moved: refused") {
        const auto cube = [](double x) { return box({ x, 0., 0. }, { x + 10., 10., 10. }); };
        Split      s(all_of({ cube(0.), cube(20.), post() }));
        const auto plan = s.plan(all_of({ cube(-105.), cube(-135.), post() }));
        CHECK(plan.has(Reason::BodyAmbiguous));
        CHECK(plan.level == Level::Refuse);
    }
    SECTION("the whole part moved: nothing was cut, so there is nothing to ask") {
        Split      s;
        const auto plan = s.plan(moved(plate(), { 12., -7., 3. }));
        CHECK(plan.level < Level::Ask);
        REQUIRE(s.apply(plan).ok);
        CHECK(s.object->volumes.size() == 3);
    }
}

TEST_CASE("Each body of a split is measured once for each version", "[recut][split][count]")
{
    static constexpr int Bodies = 24; // static: used in lambdas without a capture
    // `gone`: that many of the first ones are left out.
    const auto file = [](double z, int gone) {
        indexed_triangle_set out;
        for (int i = gone; i < Bodies; ++i)
            its_merge(out, box({ 20. * i, 0., 0. }, { 20. * i + 5. + 0.3 * i, 10. + 0.2 * i, z + 0.4 * i }));
        return out;
    };
    Split s(file(10., 0));
    REQUIRE(s.parts.size() == Bodies);
    size_t     marks = CR::marks_made(), apart = CR::taken_apart();
    const auto count = [&](const char *what) {
        const std::pair<size_t, size_t> out { CR::marks_made() - marks, CR::taken_apart() - apart };
        std::printf("%d bodies, %s: %zu measured, %zu times taken apart\n", Bodies, what, out.first, out.second);
        marks = CR::marks_made();
        apart = CR::taken_apart();
        return out;
    };
    const CR::RefreshPlan less = s.plan(file(11., 8));
    CHECK(count("8 of them leave") == std::make_pair(size_t(Bodies + Bodies - 8), size_t(2)));
    REQUIRE(s.apply(less).ok);
    count("applied");
    // All eight were there in the same version, which is taken apart once.
    const CR::RefreshPlan back = s.plan(file(12., 0));
    CHECK(count("they are back") == std::make_pair(size_t(Bodies - 8 + Bodies + Bodies), size_t(3)));
    CHECK(!back.has(Reason::BodyAdded));
    REQUIRE(s.apply(back).ok);
    std::vector<indexed_triangle_set> want;
    for (int i = 0; i < Bodies; ++i)
        want.push_back(box({ 20. * i, 0., 0. }, { 20. * i + 5. + 0.3 * i, 10. + 0.2 * i, 12. + 0.4 * i }));
    check_places(*s.object, want);
}

TEST_CASE("A long name is short in a plan and stays as it is in the project", "[recut][split][names]")
{
    static constexpr int Parts = 100;
    const auto file = [](double z) {
        indexed_triangle_set out;
        for (int i = 0; i < Parts; ++i)
            its_merge(out, box({ 20. * i, 0., 0. }, { 20. * i + 5. + 0.1 * i, 10. + 0.1 * i, z + 0.1 * i }));
        return out;
    };
    Split s(file(10.));
    REQUIRE(s.parts.size() == Parts);
    std::string name = "a";
    while (name.size() < 1000000)
        name += "\xC3\xA9"; // two bytes, so one begins at byte 199
    const std::string in_plan = name.substr(0, 199);
    for (ModelVolume *part : s.parts)
        part->name = name;
    s.object->name             = name;
    const CR::RefreshPlan plan = s.plan(file(30.));
    size_t                bytes = 0;
    for (const CR::Finding &f : plan.findings)
        bytes += f.object_name.size() + f.part_name.size();
    for (const CR::PiecePlan &p : plan.pieces) {
        const bool cut = p.object_name == in_plan && p.part_name == in_plan;
        CHECK(cut);
        bytes += p.object_name.size() + p.part_name.size();
    }
    CHECK(plan.pieces.size() == Parts);
    std::printf("%d parts with a name of %zu bytes: %zu bytes of names in the plan, %zu findings\n", Parts, name.size(), bytes, plan.findings.size());
    CHECK(bytes <= 400 * (plan.findings.size() + plan.pieces.size()));
    CR::Options all_of_it;
    all_of_it.same_part = true;
    CHECK(CR::question(plan, s.project.recipe, {}).text.size() < 10000);
    REQUIRE(s.apply(s.plan(file(10.5), all_of_it), all_of_it).ok);
    const bool kept = s.object->name == name && std::all_of(s.object->volumes.begin(), s.object->volumes.end(), [&](const ModelVolume *v) { return v->name == name; });
    CHECK(kept);

    // Two new bodies: the short name is the same, and their numbers tell them apart.
    const CR::RefreshPlan more = s.plan(file(10.5) + box({ 0., 100., 0. }, { 9., 109., 9. }) + box({ 40., 100., 0. }, { 47., 111., 8. }));
    REQUIRE(more.new_bodies.size() == 2);
    const bool numbered = more.new_bodies[0].name == in_plan + "_1" && more.new_bodies[1].name == in_plan + "_2";
    CHECK(numbered);
}

TEST_CASE("One body is gone and another one is new: is it the same part?", "[recut][split][replaced]")
{
    Split      s;
    const bool objects = GENERATE(false, true);
    INFO("objects " << objects);
    if (objects)
        s.project.split_to_objects(s.object);
    CR::Options options;
    options.same_part   = GENERATE(false, true); // that says something about the file, not about its bodies
    const auto  volumes = [&s] {
        std::vector<const ModelVolume *> out;
        for (const ModelObject *o : s.project.model.objects)
            out.insert(out.end(), o->volumes.begin(), o->volumes.end());
        return out;
    };
    const auto  height  = [&volumes](size_t i) { return volumes()[i]->mesh().bounding_box().size().z(); };
    const auto  asked   = [&](const CR::RefreshPlan &plan) {
        CHECK(plan.level == Level::Ask);
        CHECK(plan.has(Reason::BodyReplaced));
        CHECK_FALSE(plan.has(Reason::BodyGone));
        CHECK_FALSE(plan.has(Reason::BodyAdded));
        CHECK_FALSE(plan.has(Reason::BodyLeftOut));
        CHECK_FALSE(s.apply(plan, options).ok);
    };
    SECTION("they overlap, but not enough to be taken for the same")
    {
        // The post is a wide and flat block now, around the same middle, or off to one side.
        const bool            around = GENERATE(true, false);
        const auto            now  = all_of({ block(24.), ell(), around ? box({ 62., -13., 0. }, { 104., 37., 50. }) : box({ 78., 10., 0. }, { 120., 60., 50. }) });
        const CR::RefreshPlan plan = s.plan(now, options);
        asked(plan);
        REQUIRE(plan.replaced.size() == 1);
        CHECK(plan.replaced[0].likely == around);
        CHECK(plan.replaced[0].output == 2);
        CHECK((plan.replaced[0].size_new - Vec3d(42., 50., 50.)).norm() < 1e-3);
        const CR::Question q = CR::question(plan, s.project.recipe, {});
        INFO(q.text);
        CHECK(q.ask == CR::Ask::Replace);
        CHECK(q.text.find("The new file has no body like this one, but another one: ") != std::string::npos);
        CHECK(q.text.find(around ? "mm before, 42.0 x 50.0 x 50.0 mm now." : "mm before, 42.0 x 50.0 x 50.0 mm now, at another place.") != std::string::npos);
        CHECK(q.text.find("If they are different parts, change nothing here, delete the old one, and do this again.") != std::string::npos);
        const CR::RefreshPlan yes = s.plan(now, CR::overridden(options, plan, Level::Ask));
        CHECK(yes.level == Level::Warn);
        REQUIRE(s.apply(yes, CR::overridden(options, plan, Level::Ask)).ok);
        CHECK(volumes().size() == 3);
        CHECK(height(2) == Approx(50.));
        // From then on it is that body.
        const CR::RefreshPlan next = s.plan(all_of({ block(24.), ell(), around ? box({ 62., -13., 0. }, { 104., 37., 55. }) : box({ 78., 10., 0. }, { 120., 60., 55. }) }), options);
        CHECK_FALSE(next.has(Reason::BodyReplaced));
        REQUIRE(s.apply(next, options).ok);
        CHECK(height(2) == Approx(55.));
    }
    SECTION("the only ones left, at different places")
    {
        const CR::RefreshPlan plan = s.plan(all_of({ block(), ell(), box({ 0., 100., 0. }, { 12., 110., 9. }) }), options);
        asked(plan);
        REQUIRE(plan.replaced.size() == 1);
        CHECK_FALSE(plan.replaced[0].likely);
    }
    SECTION("two of each: only those that overlap are pairs")
    {
        options.same_part          = true; // else too little of the file is left to know it by
        const CR::RefreshPlan plan = s.plan(all_of({ block(), box({ 0., 100., 0. }, { 12., 110., 9. }), box({ 78., 10., 0. }, { 120., 60., 50. }) }), options);
        asked(plan);
        REQUIRE(plan.replaced.size() == 2);
        CHECK(plan.replaced[0].output == 1);
        CHECK_FALSE(plan.replaced[0].likely);
        CHECK((plan.replaced[0].size_new - Vec3d(12., 10., 9.)).norm() < 1e-3);
        CHECK(plan.replaced[1].output == 2);
        CHECK_FALSE(plan.replaced[1].likely); // it only touches the corner of the old one
    }
    SECTION("two new ones, and none is near")
    {
        const CR::RefreshPlan plan = s.plan(all_of({ block(), ell(), box({ 0., 100., 0. }, { 12., 110., 9. }), box({ 50., 100., 0. }, { 62., 112., 9. }) }), options);
        CHECK(plan.replaced.empty());
        CHECK(plan.has(Reason::BodyGone));
        CHECK(plan.has(objects ? Reason::BodyLeftOut : Reason::BodyAdded));
    }
    SECTION("the caller knows that they are different")
    {
        options.pair_bodies        = false;
        const CR::RefreshPlan plan = s.plan(all_of({ block(), ell(), box({ 78., 10., 0. }, { 120., 60., 50. }) }), options);
        CHECK(plan.level == Level::Warn);
        CHECK(plan.has(Reason::BodyGone));
        CHECK(plan.has(objects ? Reason::BodyLeftOut : Reason::BodyAdded));
    }
    SECTION("the user deletes the old part, then the new one is only new")
    {
        if (objects)
            s.project.model.delete_object(size_t(2));
        else
            s.object->delete_volume(2);
        const CR::RefreshPlan plan = s.plan(all_of({ block(), ell(), box({ 78., 10., 0. }, { 120., 60., 50. }) }), options);
        CHECK_FALSE(plan.has(Reason::BodyReplaced));
        CHECK(plan.has(objects ? Reason::BodyLeftOut : Reason::BodyAdded));
    }
}

TEST_CASE("A body is replaced in other plans", "[recut][split][replaced]")
{
    const auto now = [](const Vec3d &by = Vec3d::Zero()) { return moved(all_of({ block(), ell(), box({ 62., -13., 0. }, { 104., 37., 50. }) }), by); };
    Split      s;
    CR::Options options;
    options.same_part = true;
    SECTION("the whole part moved, too: the choice says what to do when it is another part")
    {
        const CR::RefreshPlan plan = s.plan(now({ 0., 0., 7. }), options);
        CHECK(plan.has(Reason::BodyReplaced));
        for (const CR::Finding &f : plan.findings)
            UNSCOPED_INFO(CR::to_string(f.reason) << " level " << int(f.level) << " value " << f.value);
        CHECK(plan.level == Level::Ask);
        CHECK(CR::question(plan, s.project.recipe, {}).text.find("If they are different parts, change nothing here") != std::string::npos);
        CHECK(CR::choice(plan, plan, s.project.recipe, {}).keep.find("If they are different parts, change nothing here") != std::string::npos);
    }
    SECTION("the part was cut after the split: both halves get the new body")
    {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(40., 15., 8.), Transform3d::Identity());
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op          = -1;
        s.project.cut(s.object, call, op);
        REQUIRE(s.project.recorded.can_refresh);
        const CR::RefreshPlan plan = s.plan(now(), options);
        for (const CR::Finding &f : plan.findings)
            UNSCOPED_INFO(CR::to_string(f.reason) << " op " << f.op << " output " << f.output << " value " << f.value);
        CHECK(plan.level == Level::Ask);
        REQUIRE(plan.replaced.size() == 1);
        CHECK(CR::question(plan, s.project.recipe, {}).text.find("- part#0.stl_3: The new file has no body like this one") != std::string::npos);
        options = CR::overridden(options, plan, Level::Ask);
        REQUIRE(s.apply(s.plan(now(), options), options).ok);
        double volume = 0.;
        for (const ModelObject *o : s.project.model.objects)
            for (const ModelVolume *v : o->volumes)
                volume += CR::mesh_volume(v->mesh().its);
        CHECK(volume == Approx(CR::mesh_volume(now())).epsilon(1e-4));
    }
    SECTION("only the replaced body was cut after a split to objects: the line names both halves")
    {
        ModelObject *last = s.project.split_to_objects(s.object).back();
        last->name        = "post";
        CR::CutCall call;
        call.C          = plane_at(last->instance_bounding_box(0).center() - last->instances.front()->get_offset(), Transform3d::Identity());
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op          = -1;
        s.project.cut(last, call, op);
        REQUIRE(s.project.recorded.can_refresh);
        const CR::RefreshPlan plan = s.plan(now(), options);
        REQUIRE(plan.replaced.size() == 1);
        const std::string text = CR::question(plan, s.project.recipe, {}).text;
        INFO(text);
        CHECK(text.find("- post_A, post_B: The new file has no body like this one") != std::string::npos);
    }
    SECTION("only one of the bodies stays: that may be another file")
    {
        options.same_part = false;
        const CR::RefreshPlan plan = s.plan(all_of({ post(), box({ -200., 0., 0. }, { -150., 70., 90. }), box({ 200., 0., 0. }, { 290., 40., 60. }) }), options);
        CHECK(plan.level >= Level::Ask);
        CHECK_FALSE(plan.can_apply());
    }
}

TEST_CASE("New bodies of a split part", "[recut][split][added]")
{
    const auto fresh = [](double z) { return box({ 0., 50., 0. }, { 12., 60., z }); };
    SECTION("split to parts: a new part next to the others, that follows from then on") {
        for (const Transform3d &pose : { Transform3d(Transform3d::Identity()), a_pose() }) {
            Split s(plate(), pose);
            const ModelInstance *copy = s.object->add_instance(*s.object->instances.front());
            REQUIRE(copy != nullptr);
            const auto plan = s.plan(all_of({ fresh(9.), block(24.), ell(), post() }));
            CHECK(plan.has(Reason::BodyAdded));
            CHECK(plan.level == Level::Warn);
            REQUIRE(plan.new_bodies.size() == 1);
            const std::string text = CR::question(plan, s.project.recipe, {}).text;
            INFO(text);
            for (const ModelVolume *v : s.parts) // the object has one name for all of them
                CHECK(text.find("- " + v->name + ": ") != std::string::npos);
            CHECK(CR::report(plan, s.project.recipe).find(" New parts: " + plan.new_bodies[0].name + ".") != std::string::npos);
            const auto result = s.apply(plan);
            REQUIRE(result.ok);
            CHECK(result.extended == std::set<size_t> { 0 });
            check_places(*s.object, { block(24.), ell(), post(), fresh(9.) }, pose);
            CHECK(s.object->volumes[3]->name == plan.new_bodies[0].name);
            CHECK(CR::resolve(s.project.recipe.journal, *s.object->volumes[3]).output == 3);
            REQUIRE(s.apply(s.plan(all_of({ block(24.), ell(), post(), fresh(14.) }))).ok);
            check_places(*s.object, { block(24.), ell(), post(), fresh(14.) }, pose);
        }
    }
    SECTION("split to objects: only told, once") {
        Split s;
        s.project.split_to_objects(s.object);
        const auto now  = all_of({ block(), ell(), post(), fresh(9.) });
        const auto plan = s.plan(now);
        CHECK(plan.has(Reason::BodyLeftOut));
        CHECK(plan.level == Level::Warn);
        CHECK(CR::question(plan, s.project.recipe, {}).text.find("not in this project: 1 (12.0 x 10.0 x 9.0 mm).") != std::string::npos);
        REQUIRE(s.apply(plan).ok);
        CHECK(s.project.model.objects.size() == 3);
        CHECK_FALSE(s.plan(all_of({ block(22.), ell(), post(), fresh(9.) })).has(Reason::BodyLeftOut));
    }
    SECTION("undo of an apply takes the new part and its record back") {
        Split             s;
        const std::string journal = CR::to_json(s.project.recipe.journal);
        const Model       model   = s.project.model;
        const auto        now     = all_of({ block(), ell(), post(), fresh(9.) });
        REQUIRE(s.apply(s.plan(now)).ok);
        s.project.model          = model;
        s.project.recipe.journal = *CR::from_json(journal);
        REQUIRE(s.apply(s.plan(now)).ok);
        check_places(*s.project.model.objects[0], { block(), ell(), post(), fresh(9.) });
    }
}

TEST_CASE("Voids, deleted parts, copies and the text of the journal", "[recut][split]")
{
    SECTION("a hollow body becomes two parts, and both follow") {
        auto hollow = [](double z) {
            indexed_triangle_set out = box({ 0., 0., 0. }, { 30., 30., z }), in = box({ 5., 5., 5. }, { 25., 25., z - 5. });
            its_flip_triangles(in);
            its_merge(out, in);
            its_merge(out, post());
            return out;
        };
        Split s(hollow(30.));
        INFO(CR::to_json(s.project.recipe.journal));
        REQUIRE(s.project.recorded.can_refresh);
        REQUIRE(s.parts.size() == 3);
        REQUIRE(s.apply(s.plan(hollow(34.))).ok);
        std::multiset<int> volumes;
        for (const ModelVolume *v : s.object->volumes)
            volumes.insert(int(std::lround(CR::mesh_volume(v->mesh().its))));
        CHECK(volumes.count(30 * 30 * 34) == 1);
        CHECK(volumes.count(20 * 20 * 24) == 1);
    }
    SECTION("a deleted part is no reason to warn") {
        Split s;
        s.object->delete_volume(1);
        const auto plan = s.plan(all_of({ block(24.), ell(), post() }));
        CHECK(plan.level == Level::Silent);
        REQUIRE(s.apply(plan).ok);
        check_places(*s.object, { block(24.), post() });
        CHECK(s.object->volumes.size() == 2);
    }
    SECTION("a copy of the object is refreshed and extended too") {
        Split        s;
        ModelObject *copy = s.project.model.add_object(*s.object);
        const auto   now  = all_of({ block(24.), ell(), post(), box({ 0., 50., 0. }, { 12., 60., 9. }) });
        const auto   res  = s.apply(s.plan(now));
        REQUIRE(res.ok);
        CHECK(res.extended == std::set<size_t> { 0, 1 });
        for (const ModelObject *o : { s.object, copy })
            check_places(*o, { block(24.), ell(), post(), box({ 0., 50., 0. }, { 12., 60., 9. }) });
    }
    SECTION("text") {
        Split             s;
        REQUIRE(s.apply(s.plan(all_of({ block(24.), post() }))).ok);
        const std::string text = CR::to_json(s.project.recipe.journal);
        const auto        back = CR::from_json(text);
        REQUIRE(back);
        CHECK(CR::to_json(*back) == text);
        CHECK(back->ops[0].outputs[1].gens.back().gone);
        CHECK(back->ops[0].outputs[0].gens.back().bodies.size() == 1);
    }
}

TEST_CASE("Paint stays on the surfaces of a split part", "[recut][split][paint]")
{
    for (const Vec3d &by : { Vec3d(0., 0., 0.), Vec3d(4., 50., 0.) }) {
        Split s;
        for (size_t f = 0; f < s.parts[1]->mesh().its.indices.size(); ++f)
            s.parts[1]->supported_facets.set_triangle_from_string(int(f), "4");
        const auto now = all_of({ block(24.), moved(ell(), by), post() });
        REQUIRE(s.apply(s.plan(now)).ok);
        size_t painted = 0;
        for (size_t f = 0; f < s.object->volumes[1]->mesh().its.indices.size(); ++f)
            painted += !s.object->volumes[1]->supported_facets.get_triangle_as_string(int(f)).empty();
        CHECK(painted == s.object->volumes[1]->mesh().its.indices.size());
    }
}

TEST_CASE("Objects of a file with several parts follow after split to objects", "[recut][split][files]")
{
    Project      project;
    ModelObject *object = project.import("part", { block(), ell() });
    const auto   made   = project.split_to_objects(object);
    REQUIRE(made.size() == 2);
    REQUIRE(project.recipe.journal.ops.size() == 2);
    for (const CR::Op &op : project.recipe.journal.ops) {
        CHECK(op.mode == CR::Mode::Split);
        CHECK(op.outputs[0].gens[0].all);
    }
    const auto plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", block(24.) }, { "part#1.stl", ell(18.) } });
    REQUIRE(plan.pieces.size() == 2);
    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    CHECK(same(in_world(*made[0]->volumes[0]), block(24.)));
    CHECK(same(in_world(*made[1]->volumes[0]), ell(18.)));
}

TEST_CASE("Splits of old projects are read off the parts, and end where recorded ones do", "[recut][split][infer]")
{
    const Transform3d pose = a_pose();
    // What a file can become: all bodies change, one moves, one is new, another order.
    const std::vector<std::vector<indexed_triangle_set>> changes {
        { block(24.), ell(17.), post(7.) },
        { post(6.5), block(20.), ell(15.) },
        { block(20.), ell(15.), post(6.), box({ 0., 60., 0. }, { 8., 66., 9. }) },
    };
    for (size_t c = 0; c < changes.size(); ++c) {
        INFO("change " << c);
        Split known(plate(), pose);
        REQUIRE(known.apply(known.plan(all_of(changes[c]))).ok);

        Split old(plate(), pose);
        old.project.recipe = CR::Recipe(); // split by a program that records nothing
        for (ModelVolume *v : old.parts) {
            const auto inferred = CR::infer_view(v->mesh().its, plate());
            REQUIRE(inferred);
            REQUIRE(inferred->reproduced);
            CHECK(inferred->view.cells.front().empty());
            CHECK_FALSE(inferred->whole_file);
            REQUIRE(CR::adopt_piece(old.project.recipe, *v, *inferred, "part#0.stl").can_refresh);
        }
        const CR::RefreshPlan plan = old.plan(all_of(changes[c]));
        for (const CR::Finding &f : plan.findings)
            UNSCOPED_INFO(CR::to_string(f.reason) << " level " << int(f.level));
        CHECK(plan.level <= Level::Warn);
        if (!plan.has(Reason::Unchanged) || !plan.pieces.empty())
            REQUIRE(old.apply(plan).ok);
        for (size_t i = 0; i < 3; ++i) {
            INFO("part " << i);
            CHECK(same(in_world(*old.object->volumes[i]), in_world(*known.object->volumes[i])));
        }
    }
}

TEST_CASE("Equal bodies of an old split cannot be told apart", "[recut][split][infer]")
{
    const auto two = box({ 0., 0., 0. }, { 10., 10., 10. }) + box({ 50., 0., 0. }, { 60., 10., 10. });
    Split      s(two);
    s.project.recipe    = CR::Recipe();
    const auto inferred = CR::infer_view(s.parts[1]->mesh().its, two);
    REQUIRE(inferred);
    CHECK(inferred->poses > 1);
    const CR::RecordResult adopted = CR::adopt_piece(s.project.recipe, *s.parts[1], *inferred, "part#0.stl");
    CHECK((!adopted.can_refresh || s.plan(box({ 0., 0., 0. }, { 10., 10., 14. }) + box({ 50., 0., 0. }, { 60., 10., 12. })).has(Reason::InferredAmbiguous)));
}

// The assembly view has places of its own for the parts, around the same centered mesh.
TEST_CASE("Parts keep their place in the assembly view", "[recut][split]")
{
    Split              s;
    const Transform3d  apart = Geometry::translation_transform({ 7., 90., 3. }) * Eigen::AngleAxisd(0.4, Vec3d::UnitZ()) * Eigen::Scaling(Vec3d(1.5, 1.5, 1.5));
    const auto         corner = [](const ModelVolume &v) { return Vec3d(v.get_assemble_transformation().get_matrix() * v.mesh().bounding_box().min); };
    const bool         posed  = GENERATE(true, false);
    if (posed)
        for (ModelVolume *v : s.parts)
            v->set_assemble_from_transform(apart * v->get_matrix());
    const Vec3d block_at = corner(*s.parts[0]), ell_at = corner(*s.parts[1]);
    const CR::RefreshPlan plan = s.plan(all_of({ block(26.), ell(), post(), box({ 0., 50., 0. }, { 12., 60., 9. }) }));
    REQUIRE(s.apply(plan).ok);
    REQUIRE(s.object->volumes.size() == 4);
    CHECK((corner(*s.parts[0]) - block_at).norm() < 1e-4);
    CHECK((corner(*s.parts[1]) - ell_at).norm() < 1e-4);
    const auto fresh = std::find_if(s.object->volumes.begin(), s.object->volumes.end(), [&](const ModelVolume *v) { return std::count(s.parts.begin(), s.parts.end(), v) == 0; });
    REQUIRE(fresh != s.object->volumes.end());
    // 50 mm behind the corner of the block, as in the file.
    CHECK((corner(**fresh) - (block_at + (posed ? apart.linear() : Matrix3d(Matrix3d::Identity())) * Vec3d(0., 50., 0.))).norm() < 1e-4);
    CHECK((*fresh)->is_assemble_initialized() == posed);
}

// ---- Parts of a split without a record -----------------------------------------------------

namespace {
// Three equal posts next to a block.
indexed_triangle_set peg(double x, double h = 10.) { return box({ x, 0., 0. }, { x + 8., 8., h }); }
indexed_triangle_set pegs(double second = 10.) { return all_of({ block(), peg(40.), peg(60., second), peg(80.) }); }
struct Unrecorded : Split
{
    CR::Recipe recipe; // knows nothing
    explicit Unrecorded(const Transform3d &pose = Transform3d::Identity()) : Split(pegs(), pose)
    {
        for (ModelVolume *v : parts) {
            v->set_part_guid("");
            // The names of a part of the file that it is looked for in.
            v->name = "part.stl" + v->name.substr(std::string("part#0.stl").size());
            if (!v->source.input_file.empty())
                v->source.input_file = "part.stl";
        }
    }
    CR::SplitParts adopt() { return CR::adopt_split(recipe, parts, pegs(), "part.stl"); }
    // The x of the body in the file that each part was taken for.
    std::vector<double> bodies() const
    {
        std::vector<double> out;
        for (const CR::Output &o : recipe.journal.ops.front().outputs)
            out.push_back(o.gens.front().bodies.front().center.x());
        return out;
    }
};
const std::vector<double> InOrder { 10., 44., 64., 84. };
} // namespace

TEST_CASE("Equal bodies of a split without a record", "[recut][split][old]")
{
    Unrecorded s(GENERATE(Transform3d(Transform3d::Identity()), a_pose()));
    REQUIRE(s.parts.size() == 4);
    SECTION("the places tell, whatever the names say")
    {
        s.parts[1]->name = "part_3";
        s.parts[2]->name = "part_2";
        s.parts[3]->name = "clip";
        CHECK(s.adopt().found.size() == 4);
        CHECK_THAT(s.bodies(), Catch::Approx(InOrder));
    }
    SECTION("the update reaches the right one")
    {
        REQUIRE(s.adopt().found.size() == 4);
        s.project.recipe = s.recipe;
        const CR::RefreshPlan plan = CR::plan_refresh(s.project.model, s.recipe, { { "part.stl", pegs(14.) } });
        REQUIRE(CR::apply_refresh(s.project.model, s.recipe, plan).ok);
        CHECK(s.parts[1]->mesh().bounding_box().size().z() == Approx(10.));
        CHECK(s.parts[2]->mesh().bounding_box().size().z() == Approx(14.));
        CHECK(s.parts[3]->mesh().bounding_box().size().z() == Approx(10.));
    }
    SECTION("parts that the user moved: the numbers tell")
    {
        for (size_t i = 0; i < 4; ++i)
            s.parts[i]->set_offset(s.parts[i]->get_offset() + Vec3d(0., 13. * double(i * i), 0.));
        CHECK(s.adopt().found.size() == 4);
        CHECK_THAT(s.bodies(), Catch::Approx(InOrder));
    }
    SECTION("moved, and one number is wrong: nobody guesses")
    {
        for (size_t i = 0; i < 4; ++i)
            s.parts[i]->set_offset(s.parts[i]->get_offset() + Vec3d(0., 13. * double(i * i), 0.));
        s.parts[0]->name = "part_2";
        const CR::SplitParts r = s.adopt();
        CHECK(r.found == std::vector<ModelVolume *> { s.parts[0] });
        CHECK(r.unsure.size() == 3);
        CHECK(r.marked.size() == 1);
        CHECK(s.parts[1]->part_guid().empty());
    }
    SECTION("a number that the file does not have: all numbers are of another file")
    {
        for (size_t i = 0; i < 4; ++i)
            s.parts[i]->set_offset(s.parts[i]->get_offset() + Vec3d(0., 13. * double(i * i), 0.));
        s.parts[3]->name = "part_5";
        const CR::SplitParts r = s.adopt();
        CHECK(r.found == std::vector<ModelVolume *> { s.parts[0] });
        CHECK(r.unsure.size() == 3);
    }
    SECTION("what told which one it is")
    {
        using By = CR::MatchedBy;
        CHECK(s.adopt().by == std::vector<By> { By::Shape, By::Place, By::Place, By::Place });
        s.recipe = CR::Recipe();
        for (size_t i = 0; i < 4; ++i) {
            s.parts[i]->set_part_guid("");
            s.parts[i]->set_offset(s.parts[i]->get_offset() + Vec3d(0., 13. * double(i * i), 0.));
        }
        CHECK(s.adopt().by == std::vector<By> { By::Shape, By::Number, By::Number, By::Number });
    }
    SECTION("two of three equal ones are left, with other names")
    {
        s.parts[2]->name = "clip";
        s.parts[3]->name = "clip";
        s.object->delete_volume(1); // the first peg
        s.object->delete_volume(0); // and the block, so the two can be the first and second or the second and third
        s.parts.erase(s.parts.begin(), s.parts.begin() + 2);
        const CR::SplitParts r = s.adopt();
        CHECK(r.found.empty());
        CHECK(r.unsure.size() == 2);
        CHECK(s.recipe.journal.ops.empty());
        CHECK(s.recipe.journal.solids.empty());
    }
    SECTION("a part from elsewhere")
    {
        ModelVolume *other = s.object->add_volume(TriangleMesh(peg(0., 11.)));
        s.parts.push_back(other);
        const CR::SplitParts r = s.adopt();
        CHECK(r.found.size() == 4);
        CHECK(r.other == std::vector<ModelVolume *> { other });
    }
}

TEST_CASE("Copies in a split without a record keep their guids and follow", "[recut][split][old]")
{
    Unrecorded   s;
    ModelObject *copy = s.project.model.add_object(*s.object);
    copy->instances.front()->set_offset(Vec3d(0., 90., 0.));
    const std::string guids = GENERATE(as<std::string>(), "none", "same", "different");
    INFO(guids);
    if (guids != "none")
        for (size_t i = 0; i < 4; ++i) {
            s.object->volumes[i]->ensure_part_guid(true);
            copy->volumes[i]->set_part_guid(s.object->volumes[i]->part_guid());
            if (guids == "different")
                copy->volumes[i]->ensure_part_guid(true);
        }
    std::vector<std::string> before, after;
    s.parts.insert(s.parts.end(), copy->volumes.begin(), copy->volumes.end());
    for (const ModelVolume *v : s.parts)
        before.push_back(v->part_guid());
    const CR::SplitParts r = s.adopt();
    CHECK(r.found.size() == 8);
    CHECK(r.marked.size() == (guids == "none" ? 8 : 0));
    CHECK(s.recipe.journal.ops.size() == 1);
    CHECK(s.recipe.journal.ops.front().outputs.size() == (guids == "same" ? 4 : 8));
    for (const ModelVolume *v : s.parts)
        after.push_back(v->part_guid());
    if (guids != "none")
        CHECK(before == after);

    // One is taller, one is gone, one is new: the same in both. Twice, and what was gone comes back.
    auto refresh = [&](const indexed_triangle_set &now) {
        const CR::RefreshPlan plan = CR::plan_refresh(s.project.model, s.recipe, { { "part.stl", now } });
        for (const CR::Finding &f : plan.findings)
            UNSCOPED_INFO(CR::to_string(f.reason) << " level " << int(f.level) << " output " << f.output);
        CHECK(CR::apply_refresh(s.project.model, s.recipe, plan).ok);
    };
    auto shapes = [](const ModelObject &o) {
        std::vector<double> out;
        for (const ModelVolume *v : o.volumes)
            out.push_back(v->mesh().bounding_box().size().z());
        return out;
    };
    refresh(pegs(14.));
    CHECK(s.object->volumes[2]->mesh().bounding_box().size().z() == Approx(14.));
    CHECK_THAT(shapes(*copy), Catch::Approx(shapes(*s.object)));
    refresh(all_of({ block(22.), peg(40.), peg(60., 14.), peg(80.), moved(ell(), Vec3d(0., 60., 0.)) }));
    CHECK(s.object->volumes.size() == 5);
    CHECK(copy->volumes.size() == 5);
    CHECK_THAT(shapes(*copy), Catch::Approx(shapes(*s.object)));
    CHECK(shapes(*copy).front() == Approx(22.));
}
