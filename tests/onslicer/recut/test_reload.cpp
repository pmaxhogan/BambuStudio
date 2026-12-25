// What the app does around a cut and a reload, without the app.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
namespace fs = boost::filesystem;
using CR::Ask;
using CR::Level;
using CR::Reason;

namespace {

struct Folder
{
    fs::path path { fs::temp_directory_path() / fs::unique_path("reload-%%%%%%%%") };
    Folder() { fs::create_directories(path); set_temporary_dir(path.string()); }
    ~Folder() { boost::system::error_code ec; fs::remove_all(path, ec); }
    std::string write(const std::string &name, const indexed_triangle_set &its) const
    {
        const fs::path file = path / name;
        fs::create_directories(file.parent_path());
        REQUIRE(CR::write_solid(file.string(), its));
        return file.string();
    }
};

indexed_triangle_set block(double y, double z = 20.) { return box({ 5., 7., 3. }, { 65., 7. + y, 3. + z }) + box({ 10., 12., 3. }, { 25., 30., 11. + z }); }

// The steps of the app: import a file, cut, reload.
struct App
{
    Model         model;
    CR::Recipe    recipe;
    CR::CutSources sources;
    CR::RecordResult recorded;

    ModelObject *import(const std::string &path)
    {
        Model        read   = Model::read_from_file(path, nullptr, nullptr, LoadStrategy::AddDefaultInstances | LoadStrategy::LoadModel);
        ModelObject *object = model.add_object(*read.objects.front());
        object->center_around_origin();
        object->instances.front()->set_offset(Vec3d(100., 120., -object->origin_translation.z()));
        object->ensure_on_bed();
        return object;
    }
    ModelObjectPtrs cut(ModelObject *object, double z, const std::map<std::string, std::string> &known = {})
    {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(0., 0., z), Rng(3).rotation());
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        sources         = CR::sources_at_cut(*object, {}, known);
        Cut             tool(object, 0, call.C, call.attributes);
        ModelObjectPtrs live;
        for (const ModelObject *r : tool.perform_with_plane())
            live.push_back(model.add_object(*r));
        recorded = CR::record_cut(recipe, *object, call, live, sources.files);
        model.delete_object(object);
        return live;
    }
    CR::RefreshPlan plan(const std::string &name, const std::string &path, const CR::Options &options = {})
    {
        const auto mesh = CR::read_source(path);
        REQUIRE(mesh);
        return CR::plan_refresh(model, recipe, { { name, *mesh } }, options);
    }
};

} // namespace

TEST_CASE("Names of source files", "[reload]")
{
    CHECK(CR::source_name("/a/b/part.stl") == "part.stl");
    CHECK(CR::source_name("C:\\a\\part.STEP") == "part.STEP");
    CHECK(CR::source_name("part.stl") == "part.stl");
    CHECK(CR::source_name("/a/project.3mf").empty());
    CHECK(CR::source_name("").empty());
    CHECK(CR::source_name("Cube").empty());
    CHECK(CR::file_name_of("part.stl~2") == "part.stl");
    CHECK(CR::file_name_of("part.stl") == "part.stl");
    CHECK(CR::file_name_of("a~b.stl") == "a~b.stl");
    CHECK(CR::file_name_of("a.stl~") == "a.stl~");
}

TEST_CASE("Cut, then reload the untouched file: nothing to do", "[reload]")
{
    Folder            dir;
    App               app;
    const std::string path = dir.write("part.stl", block(40.));
    app.cut(app.import(path), 2.);
    REQUIRE(app.recorded.can_refresh);
    CHECK(app.recipe.journal.solids[0].file == "part.stl");
    CHECK(app.recipe.journal.solids[0].whole_file);
    CHECK(app.sources.paths.at("part.stl") == path);

    const CR::RefreshPlan plan = app.plan("part.stl", path);
    CHECK(plan.pieces.empty());
    CHECK(CR::question(plan, app.recipe).ask == Ask::Unchanged);

    dir.write("part.stl", block(43.));
    const CR::RefreshPlan next = app.plan("part.stl", path);
    CHECK(next.level == Level::Silent);
    CHECK(CR::question(next, app.recipe).ask == Ask::Apply);
    CHECK(CR::report(next, app.recipe) == "Reloaded part.stl: 2 cut pieces updated.");
    CHECK(CR::apply_refresh(app.model, app.recipe, next).ok);
    CHECK(CR::question(app.plan("part.stl", path), app.recipe).ask == Ask::Unchanged);
}

TEST_CASE("The file changed or went away between import and cut", "[reload]")
{
    Folder            dir;
    App               app;
    const std::string path   = dir.write("part.stl", block(40.));
    ModelObject *     object = app.import(path);
    SECTION("changed") { dir.write("part.stl", block(43.)); }
    SECTION("deleted") { fs::remove(path); }
    app.cut(object, 2.);
    REQUIRE(app.recorded.can_refresh);
    CHECK(vertex_set_deviation(app.recipe.solids.begin()->second, block(40.)) < 1e-4);

    dir.write("part.stl", block(43.));
    const CR::RefreshPlan plan = app.plan("part.stl", path);
    CHECK(plan.level == Level::Silent);
    CHECK(plan.pieces.size() == 2);
    CHECK_FALSE(plan.has(Reason::PartMoved));
}

TEST_CASE("Parts of the program, projects and parts in inches are not recorded", "[reload]")
{
    Folder dir;
    App    app;
    ModelObject *object = app.import(dir.write("part.stl", block(40.)));
    SECTION("made here") { object->volumes[0]->source.input_file.clear(); }
    SECTION("from a project") { object->volumes[0]->source.input_file = "/a/old.3mf"; }
    SECTION("inches") { object->volumes[0]->source.is_converted_from_inches = true; }
    CHECK(app.cut(object, 2.).size() == 2);
    CHECK(app.recorded.op == -1);
    CHECK(app.recipe.journal.ops.empty());
}

TEST_CASE("Two files with the same name are told apart", "[reload]")
{
    Folder            dir;
    App               app;
    const std::string a = dir.write("one/part.stl", block(40.)), b = dir.write("two/part.stl", block(46., 12.));
    app.cut(app.import(a), 2.);
    app.cut(app.import(b), 1., app.sources.paths);
    REQUIRE(app.recipe.journal.solids.size() == 2);
    CHECK(app.recipe.journal.solids[0].file == "part.stl");
    CHECK(app.recipe.journal.solids[1].file == "part.stl~2");
    CHECK(app.sources.paths.at("part.stl~2") == b);

    dir.write("two/part.stl", block(48., 12.));
    const CR::RefreshPlan plan = app.plan("part.stl~2", b);
    CHECK(plan.pieces.size() == 2);
    CHECK(CR::report(plan, app.recipe) == "Reloaded part.stl: 2 cut pieces updated.");

    // The same file again keeps its name.
    app.cut(app.import(b), 1., { { "part.stl", a }, { "part.stl~2", b } });
    CHECK(app.recipe.journal.solids.back().file == "part.stl~2");
}

TEST_CASE("Pieces are found among selected volumes", "[reload]")
{
    Folder                dir;
    App                   app;
    const std::string     path   = dir.write("part.stl", block(40.));
    const ModelObjectPtrs pieces = app.cut(app.import(path), 2.);
    // From the same file and with the same name, but not cut.
    const ModelObject *   whole = app.import(path);
    pieces[0]->volumes[0]->name = whole->volumes[0]->name;

    const CR::Journal &journal = app.recipe.journal;
    CHECK(CR::may_be_piece(journal, *pieces[0]->volumes[0]));
    CHECK_FALSE(CR::may_be_piece(journal, *whole->volumes[0]));
    const CR::PiecesFound found = CR::find_pieces(journal, { whole->volumes[0], pieces[0]->volumes[0] });
    CHECK(found.volumes == std::vector<const ModelVolume *> { pieces[0]->volumes[0] });
    CHECK(found.solids == std::map<std::string, std::vector<int>> { { "part.stl", { 0 } } });

    // One piece selected: both are planned. The whole part is left to the normal reload.
    dir.write("part.stl", block(43.));
    const CR::RefreshPlan plan = app.plan("part.stl", path);
    CHECK(plan.pieces.size() == 2);
    for (const CR::PiecePlan &p : plan.pieces)
        CHECK(p.volume_id != whole->volumes[0]->id());

    // An edited piece still counts, so that the reload can say why it does not touch it.
    pieces[1]->volumes[0]->set_mesh(block(10.));
    CHECK(CR::find_pieces(journal, { pieces[1]->volumes[0] }).volumes.size() == 1);
}

TEST_CASE("Cut, undo, cut again: the undone cut is not mentioned", "[reload]")
{
    Folder            dir;
    App               app;
    const std::string path  = dir.write("part.stl", block(40.));
    ModelObjectPtrs   first = app.cut(app.import(path), 2.);
    auto              undo  = [&app](const ModelObjectPtrs &pieces) { for (ModelObject *o : pieces) app.model.delete_object(o); };

    SECTION("undone")
    {
        // Undo brings the object back; the recipe is not part of it.
        undo(first);
        app.cut(app.import(path), 4.);
        REQUIRE(app.recipe.journal.ops.size() == 2);
        dir.write("part.stl", block(43.));
        const CR::RefreshPlan plan = app.plan("part.stl", path);
        CHECK(plan.pieces.size() == 2);
        CHECK_FALSE(plan.has(Reason::PieceMissing));
        CHECK(plan.level == Level::Silent);
    }
    SECTION("a second cut undone")
    {
        Model        saved;
        saved.add_object(*first[0]);
        undo(app.cut(first[0], 1.));
        app.model.add_object(*saved.objects[0]);
        REQUIRE(app.recipe.journal.ops.size() == 2);
        dir.write("part.stl", block(43.));
        const CR::RefreshPlan plan = app.plan("part.stl", path);
        CHECK(plan.pieces.size() == 2);
        CHECK_FALSE(plan.has(Reason::PieceMissing));
    }
    SECTION("both pieces of a second cut deleted: their parent is missing, once")
    {
        undo(app.cut(first[0], 1.));
        dir.write("part.stl", block(43.));
        const CR::RefreshPlan plan = app.plan("part.stl", path);
        CHECK(plan.pieces.size() == 1);
        CHECK(std::count_if(plan.findings.begin(), plan.findings.end(), [](const CR::Finding &f) { return f.reason == Reason::PieceMissing; }) == 1);
    }
}

TEST_CASE("What the user is asked", "[reload]")
{
    Folder            dir;
    App               app;
    const std::string path = dir.write("part.stl", block(40.));
    app.cut(app.import(path), 2.);

    SECTION("a warning shows the pieces before and after")
    {
        dir.write("part.stl", block(40.) + box({ 80., 0., 0. }, { 90., 10., 10. }));
        const CR::Question q = CR::question(app.plan("part.stl", path), app.recipe);
        CHECK(q.ask == Ask::Confirm);
        CHECK(q.text.find("part.stl: New separate bodies in the file: 1.") != std::string::npos);
        CHECK(q.text.find("before") != std::string::npos);
        CHECK(q.text.find("part.stl_A: ") != std::string::npos);
    }
    SECTION("the part moved: two results to choose from")
    {
        dir.write("part.stl", moved(block(40.), Vec3d(0., 0., 5.)));
        CHECK(CR::question(app.plan("part.stl", path), app.recipe).ask == Ask::Choose);
        CR::Options stay, follow;
        stay.moved_part     = CR::MovedPart::KeepPlane;
        follow.moved_part   = CR::MovedPart::FollowPart;
        const CR::Choice c  = CR::choice(app.plan("part.stl", path, stay), app.plan("part.stl", path, follow), app.recipe);
        CHECK(c.moved == "part.stl: The part moved by 5.00 mm in its CAD file.\n");
        CHECK(c.keep.find("part.stl_A: ") != std::string::npos);
        CHECK(c.keep != c.follow);
        CHECK(c.keep.find("moved") == std::string::npos);
    }
    SECTION("another part: refused, but the user may insist")
    {
        dir.write("part.stl", block(100., 45.));
        const CR::RefreshPlan plan = app.plan("part.stl", path);
        const CR::Question    q    = CR::question(plan, app.recipe);
        CHECK(q.ask == Ask::Override);
        CHECK(q.text.find("Size along Y: 40.0 mm before, 100.0 mm now") != std::string::npos);
        const CR::RefreshPlan again = app.plan("part.stl", path, CR::overridden({}, plan));
        CHECK(again.can_apply());
        CHECK(CR::apply_refresh(app.model, app.recipe, again).ok);
    }
    SECTION("an edited piece: refused for good")
    {
        app.model.objects[0]->volumes[0]->set_mesh(block(10.));
        dir.write("part.stl", block(43.));
        const CR::RefreshPlan plan = app.plan("part.stl", path);
        CHECK(CR::question(plan, app.recipe).ask == Ask::Refuse);
        CHECK(app.plan("part.stl", path, CR::overridden({}, plan)).level == Level::Refuse);
    }
    SECTION("another file")
    {
        CHECK(CR::question(CR::plan_refresh(app.model, app.recipe, { { "other.stl", block(1.) } }), app.recipe).ask == Ask::Nothing);
    }
}
