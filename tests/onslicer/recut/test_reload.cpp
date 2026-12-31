// What the app does around a cut and a reload, without the app.
#include "recut_utils.hpp"
#include "../changed_part_cases.hpp"

#include "libslic3r/onslicer/OpenedFiles.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutRemember.hpp"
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
    fs::path path { test_folder() };
    Folder() { fs::create_directories(path); set_temporary_dir(path.string()); }
    ~Folder() { boost::system::error_code ec; fs::remove_all(path, ec); }
    std::string file(const std::string &name) const { return (path / name).make_preferred().string(); } // as the code returns it, also on Windows
    std::string write(const std::string &name, const indexed_triangle_set &its) const
    {
        const fs::path file = this->file(name);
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
    ModelObjectPtrs cut(ModelObject *object, double z, const std::map<std::string, std::string> &known = {}) { return cut(object, plane_at(Vec3d(0., 0., z), Rng(3).rotation()), known); }
    ModelObjectPtrs cut(ModelObject *object, const Transform3d &plane, const std::map<std::string, std::string> &known = {})
    {
        CR::CutCall call;
        call.C          = plane;
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        sources         = CR::sources_at_cut(*object, [&known](const std::string &file) { return CR::file_of_part(file, "", known); }, known);
        Cut             tool(object, 0, call.C, call.attributes);
        ModelObjectPtrs live;
        for (const ModelObject *r : tool.perform_with_plane())
            live.push_back(model.add_object(*r));
        recorded = CR::record_cut(recipe, *object, call, live, sources);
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

TEST_CASE("Where a source is read from", "[reload][files]")
{
    Folder            dir;
    const std::string original = dir.write("a/part.stl", block(40.)), copy = dir.write("b/part.stl", block(44.));
    const std::string in_a = (dir.path / "a" / "one.3mf").string(), in_b = (dir.path / "b" / "one.3mf").string(), in_c = (dir.path / "c" / "one.3mf").string();
    fs::create_directories(dir.path / "c");

    // A copied project folder, or another project with a source of the same name: each reads its own file.
    CHECK(CR::find_source_file(in_a, "part.stl", copy).path == original);
    CHECK(CR::find_source_file(in_b, "part.stl", original).path == copy);
    CHECK(CR::find_source_file(in_b, "part.stl", original).beside);
    CHECK(CR::find_source_file(in_b, "part.stl~2", original).path == copy);

    // Its own file is gone: the remembered one, marked as coming from elsewhere.
    const CR::SourcePath elsewhere = CR::find_source_file(in_c, "part.stl", original);
    CHECK(elsewhere.path == original);
    CHECK_FALSE(elsewhere.beside);
    CHECK_FALSE(CR::find_source_file("", "part.stl", original).beside); // a project that was never saved

    // Two sources with the same file name in one project.
    CR::Journal twins;
    twins.solids = { { "part.stl", true, {} }, { "part.stl~2", true, {} } };
    CHECK(CR::find_source_file(in_a, "part.stl~2", copy, twins).path == copy);
    CHECK_FALSE(CR::find_source_file(in_a, "part.stl~2", copy, twins).beside);
    CHECK(CR::find_source_file(in_a, "part.stl", original, twins).beside);

    CHECK(CR::find_source_file(in_c, "part.stl").path.empty());
    CHECK(CR::find_source_file(in_c, "part.stl", (dir.path / "gone.stl").string()).path.empty());
    // A bare name depends on the folder that the program was started in.
    const fs::path before = fs::current_path();
    fs::current_path(dir.path / "a");
    CHECK(CR::find_source_file(in_c, "part.stl", "part.stl").path.empty());
    fs::current_path(before);
}

TEST_CASE("The user is asked once for a file, not once per session", "[reload][files][untrusted]")
{
    // Imported from a folder, saved elsewhere, opened again the next day: this program has not opened the file since.
    Folder            dir;
    App               app;
    const std::string project = dir.file("projects/one.3mf");
    fs::create_directories(dir.path / "projects");
    const std::string path = dir.file("cad/part.stl"), other = dir.file("cad/other.stl");
    std::map<std::string, std::string> settings; // of this computer
    const CR::PathMemory memory { [&](const std::string &key) { return settings.count(key) ? settings[key] : std::string(); }, [&](const std::string &key, const std::string &value) { settings[key] = value; } };

    dir.write("cad/part.stl", block(40.));
    Model        model; // as it is read from the project
    ModelObject *object = model.add_object();
    ModelVolume *volume = object->add_volume(TriangleMesh(block(40.)));
    volume->source.input_file = path;
    object->center_around_origin();
    object->add_instance();
    app.recipe.journal.id = "0a";
    ModelObject *part     = app.model.add_object(*object);
    CHECK_FALSE(CR::was_opened(path));
    const auto live = app.cut(part, 2., CR::known_paths(memory, project, app.recipe.journal));
    CHECK(app.sources.paths.empty()); // not read, but recorded
    REQUIRE(app.recorded.can_refresh);

    // The first reload finds nothing, so the user picks the file. It is the same as before.
    const std::string      name   = app.recipe.journal.solids[0].file;
    const std::vector<int> solids = { 0 };
    CHECK(CR::find_source_file(memory, project, app.recipe.journal, name, solids).path.empty());
    // That the part names it does not make it a file that may be read.
    CR::remember_named(memory, app.recipe.journal, solids, path);
    CHECK(CR::file_of_part(path, project, CR::known_paths(memory, project, app.recipe.journal)).empty());
    CHECK(CR::known_paths(memory, project, app.recipe.journal).empty()); // the user may pick the file from another folder
    settings.clear();
    CHECK(CR::question(app.plan(name, path), app.recipe).ask == Ask::Unchanged);
    CR::remember_path(memory, app.recipe.journal, solids, path);
    CHECK(settings.size() == 1);

    // From now on nobody asks: for a reload, also after the part changed, and for a second cut.
    CHECK(CR::find_source_file(memory, project, app.recipe.journal, name, solids).path == path);
    dir.write("cad/part.stl", block(43.));
    REQUIRE(CR::apply_refresh(app.model, app.recipe, app.plan(name, path)).ok);
    CHECK(CR::find_source_file(memory, project, app.recipe.journal, name, solids).path == path);
    const auto known = CR::known_paths(memory, project, app.recipe.journal);
    CHECK(known == std::map<std::string, std::string> { { "part.stl", path } });
    CHECK(CR::file_of_part(path, project, known) == path);
    // Only this file, and only for this project.
    dir.write("cad/other.stl", block(41.));
    CHECK(CR::file_of_part(other, project, known).empty());
    CR::Journal another = app.recipe.journal;
    another.id          = "0b";
    CHECK(CR::known_paths(memory, project, another).empty());
    // A file beside the project still wins, and a file that is gone is not remembered.
    const std::string beside = dir.write("projects/part.stl", block(44.));
    CHECK(CR::find_source_file(memory, project, app.recipe.journal, name, solids).path == beside);
    CR::remember_path(memory, app.recipe.journal, solids, dir.file("cad/gone.stl"));
    CHECK(settings.begin()->second == path);
}

TEST_CASE("A file from elsewhere is never applied without a question", "[reload][files]")
{
    Folder            dir;
    App               app;
    const std::string path = dir.write("part.stl", block(40.));
    app.cut(app.import(path), 2.);
    dir.write("part.stl", block(43.));
    const CR::RefreshPlan plan = app.plan("part.stl", path);
    REQUIRE(plan.level == Level::Silent);
    CHECK(CR::question(plan, app.recipe).ask == Ask::Apply);
    CHECK(CR::question(plan, app.recipe, { { "part.stl", { path, true } } }).ask == Ask::Apply);
    const CR::Question q = CR::question(plan, app.recipe, { { "part.stl", { path, false } } });
    CHECK(q.ask == Ask::Confirm);
    CHECK(q.text.find("part.stl is not in the folder of this project. This file is used: " + path) != std::string::npos);
    CHECK(q.text.find("part.stl_A: ") != std::string::npos);
    // The other questions name it as well.
    dir.write("part.stl", block(100., 45.));
    CHECK(CR::question(app.plan("part.stl", path), app.recipe, { { "part.stl", { path, false } } }).text.find(path) != std::string::npos);
    dir.write("part.stl", moved(block(40.), Vec3d(0., 0., 5.)));
    CHECK(CR::choice(app.plan("part.stl", path), app.plan("part.stl", path), app.recipe, { { "part.stl", { path, false } } }).moved.find(path) != std::string::npos);
}

TEST_CASE("Reload, undo, reload: the same question as the first time", "[reload][undo]")
{
    Folder            dir;
    App               app;
    const std::string path  = dir.write("part.stl", block(40.));
    const auto        live  = app.cut(app.import(path), 2.);
    struct Before { ModelVolume *volume; TriangleMesh mesh; Transform3d matrix; Vec3d offset; };
    std::vector<Before> pieces;
    for (ModelObject *o : live)
        for (ModelVolume *v : o->volumes)
            pieces.push_back({ v, v->mesh(), v->get_matrix(), v->source.mesh_offset });

    dir.write("part.stl", block(40.) + box({ 80., 0., 0. }, { 90., 10., 10. }));
    const CR::RefreshPlan first = app.plan("part.stl", path);
    const CR::Question    asked = CR::question(first, app.recipe);
    REQUIRE(asked.ask == Ask::Confirm);
    REQUIRE(CR::apply_refresh(app.model, app.recipe, first).ok);
    REQUIRE(app.recipe.journal.solids[0].versions.size() == 2);

    // Undo without the record, as in the first builds. The app restores the record, too.
    for (const Before &b : pieces) {
        b.volume->set_mesh(b.mesh);
        b.volume->set_transformation(b.matrix);
        b.volume->source.mesh_offset = b.offset;
    }
    const CR::RefreshPlan second = app.plan("part.stl", path);
    CHECK(CR::question(second, app.recipe).ask == Ask::Confirm);
    CHECK(CR::question(second, app.recipe).text == asked.text);
    REQUIRE(CR::apply_refresh(app.model, app.recipe, second).ok);
    CHECK(app.plan("part.stl", path).has(Reason::Unchanged));
    // And back to the file of the cut.
    dir.write("part.stl", block(40.));
    CHECK(app.plan("part.stl", path).can_apply());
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
    CHECK(CR::report(next, app.recipe) == "Reloaded part.stl: 2 pieces updated.");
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

TEST_CASE("A cut that is not recorded says so, and why", "[reload][text]")
{
    Folder            dir;
    App               app;
    ModelObject *     object = app.import(dir.write("part.stl", block(40.)));
    ModelVolume &     volume = *object->volumes[0];
    std::string       expected;
    SECTION("recorded") {}
    SECTION("made here: nobody expects a reload") { volume.source.input_file.clear(); }
    SECTION("from a project")
    {
        volume.source.input_file = "/a/old.3mf";
        expected                 = "These pieces are not recorded, because the project does not know which file the part comes from. \"Reload from disk\" will ask for that file.";
    }
    SECTION("inches")
    {
        volume.source.is_converted_from_inches = true;
        expected                               = "\"Reload from disk\" will not work for these pieces: the part was converted from another unit.";
    }
    Model              copy;
    const ModelObject &before = *copy.add_object(*object);
    app.cut(object, 2.);
    CHECK(CR::not_recorded(before, { app.recorded }) == expected);
    // Recorded, but it cannot be repeated.
    CHECK(CR::not_recorded(before, { { 0, false, { Reason::StockCutBroken, Reason::ContourCut } } }) == "\"Reload from disk\" will not work for these pieces: This was cut by its contours, with parts moved to the other side. Such a cut cannot be repeated.");
    CHECK(CR::not_recorded(before, { { 0, true, { Reason::StockCutBroken } } }).empty());
}

// Pieces that no record knows: cut or split by a program that keeps none, then saved and opened.
static void forget(App &app)
{
    app.recipe = CR::Recipe();
    for (ModelObject *object : app.model.objects)
        for (ModelVolume *volume : object->volumes) {
            volume->set_part_guid("");
            volume->source            = ModelVolume::Source();
            volume->source.input_file = "old.3mf";
        }
}
static std::vector<const ModelVolume *> volumes_of(const Model &model)
{
    std::vector<const ModelVolume *> out;
    for (const ModelObject *object : model.objects)
        out.insert(out.end(), object->volumes.begin(), object->volumes.end());
    return out;
}

TEST_CASE("Whose file the project does not know", "[reload][old]")
{
    Folder       dir;
    App          app;
    ModelVolume &volume = *app.import(dir.write("part.stl", block(40.)))->volumes[0];
    CHECK_FALSE(CR::lacks_file(volume));
    volume.source.input_file = "old.3mf";
    CHECK(CR::lacks_file(volume));
    SECTION("made in the program, before it is saved") { volume.source.input_file.clear(); }
    SECTION("made in the program") { volume.source.is_from_builtin_objects = true; }
    SECTION("a modifier") { volume.set_type(ModelVolumeType::PARAMETER_MODIFIER); }
    SECTION("a connector") { volume.cut_info.is_connector = true; }
    SECTION("text") { TextInfo text; text.m_text = "a"; volume.set_text_info(text); }
    SECTION("a drawing") { volume.emboss_shape = EmbossShape(); }
    CHECK_FALSE(CR::lacks_file(volume));
}

// With enough corners to know a piece by.
static indexed_triangle_set stand(double y, double z = 20.) { return block(y, z) - box({ 40., 11., 2. }, { 60., 30., 4. + z }); }

TEST_CASE("An old piece that cannot be worked out is named", "[reload][old]")
{
    // The second cut makes a plain box of one part of the stand: too few corners to know it by.
    Folder            dir;
    App               app;
    const std::string path = dir.write("cad/part.stl", stand(40.));
    const auto        file = *CR::read_source(path);
    app.cut(app.import(path), 2.);
    ModelObject *other = app.import(dir.write("other.stl", box({ 0., 0., 0. }, { 31., 17., 5. })));
    other->name        = "other";
    ModelObject *box_piece = app.model.objects[0];
    box_piece->volumes[0]->set_mesh(box({ -4., -15., -5.5 }, { 4., 15., 5.5 }));
    const std::string left = box_piece->name;
    forget(app);
    const auto adopt = [&](size_t i) { return CR::adopt_old_pieces(app.model, app.recipe, { app.model.objects[i]->volumes[0] }, path, file); };
    SECTION("another one of the same cut is selected")
    {
        const CR::OldPieces old = adopt(1);
        INFO(old.doubt);
        INFO(CR::describe(old));
        REQUIRE(old.found.size() == 1);
        CHECK(old.missing == std::vector<const ModelVolume *> { box_piece->volumes[0] });
        CHECK(CR::describe(old).find(" Not found in it: " + left + ".") != std::string::npos);
        CHECK(old.doubt.find("This piece could not be worked out, so it may be the other side: " + left + ".") != std::string::npos);
        CHECK(old.doubt.find("If it is, or if you deleted the other side, this is right.") != std::string::npos);
        CHECK(old.question == "Is this the file as it was when the part was cut?");
        CHECK(CR::describe(old).find("other.") == std::string::npos);
    }
    SECTION("only its name tells that it belongs to the file")
    {
        for (ModelObject *o : app.model.objects)
            o->cut_id.invalidate();
        const CR::OldPieces old = adopt(1);
        INFO(CR::describe(old));
        CHECK(old.missing == std::vector<const ModelVolume *> { box_piece->volumes[0] });
    }
    SECTION("nothing is missing but the deleted half")
    {
        app.model.delete_object(size_t(0));
        const CR::OldPieces old = adopt(0);
        INFO(old.doubt);
        CHECK(old.missing.empty());
        CHECK(old.question == "Did you delete the other side?");
        CHECK(old.doubt.find("If you deleted the other side, this is right.") != std::string::npos);
    }
}

TEST_CASE("Old pieces are found in the file that they were made from", "[reload][old]")
{
    Folder            dir;
    App               app;
    const std::string path = dir.write("cad/part.stl", stand(40.));
    app.cut(app.import(path), 2.);
    ModelObject *other = app.import(dir.write("other.stl", box({ 0., 0., 0. }, { 31., 17., 5. })));
    other->name        = "other";
    forget(app);
    const auto selected = [&](size_t i) { return std::vector<const ModelVolume *> { app.model.objects[i]->volumes[0] }; };
    const auto file     = [&](const indexed_triangle_set &its) { return *CR::read_source(dir.write("cad/part.stl", its)); };

    SECTION("all pieces of the file, also those that were not selected")
    {
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, selected(0), path, file(stand(40.)));
        CHECK(old.source == "part.stl");
        CHECK(old.found == std::vector<ModelVolume *> { app.model.objects[0]->volumes[0], app.model.objects[1]->volumes[0] });
        CHECK(old.missing.empty());
        CHECK(old.doubt.empty());
        CHECK(CR::describe(old) == "Found in part.stl: part.stl_A, part.stl_B. The project now knows how they were made, so \"Reload from disk\" updates them when the file has changed.");
        CHECK(CR::open_readings(app.model, app.recipe).readings.empty());
        // From here on it is a normal reload.
        CHECK(app.plan("part.stl", path).has(Reason::Unchanged));
        file(stand(43.));
        const CR::RefreshPlan plan = app.plan("part.stl", path);
        CHECK(CR::question(plan, app.recipe).ask == Ask::Confirm);
        CHECK(plan.pieces.size() == 2);
        REQUIRE(CR::apply_refresh(app.model, app.recipe, plan).ok);
        double volume = 0.;
        for (size_t i : { 0, 1 })
            volume += CR::mesh_volume(app.model.objects[i]->volumes[0]->mesh().its);
        CHECK(volume == Approx(CR::mesh_volume(stand(43.))).epsilon(1e-4));
    }
    SECTION("a selected part that is not from this file is named")
    {
        std::vector<const ModelVolume *> both = selected(0);
        both.push_back(other->volumes[0]);
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, both, path, file(stand(40.)));
        CHECK(old.found.size() == 2);
        CHECK(CR::describe(old).find(" Not found in it: other.") != std::string::npos);
    }
    SECTION("the file has another shape now")
    {
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, selected(0), path, file(stand(43., 26.)));
        CHECK(old.found.empty());
        CHECK(CR::describe(old) == "How part.stl_A was made cannot be worked out from part.stl, most likely because the file no longer has the shape that was cut, so nothing was changed.");
        CHECK(app.recipe.journal.solids.empty());
        for (const ModelVolume *v : volumes_of(app.model))
            CHECK(v->part_guid().empty());
    }
    SECTION("a file that has grown looks like one more cut")
    {
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, selected(0), path, file(stand(43.)));
        INFO(old.doubt);
        for (const ModelVolume *v : old.found)
            UNSCOPED_INFO("found " << v->get_object()->name);
        CHECK((old.found.empty() || old.doubt.find("only fits with a cut whose other side was not found in this project:\n- part.stl_") != std::string::npos));
    }
    SECTION("the other half was deleted")
    {
        app.model.delete_object(size_t(1));
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, selected(0), path, file(stand(40.)));
        CHECK(old.found.size() == 1);
        CHECK(old.doubt.find("- part.stl_A: cut at ") != std::string::npos);
    }
    SECTION("the selected piece decides")
    {
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, selected(2), path, file(stand(40.)));
        CHECK(old.found.empty());
        CHECK(app.recipe.journal.ops.empty());
    }
    SECTION("taken back")
    {
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, selected(0), path, file(stand(40.)));
        REQUIRE(old.found.size() == 2);
        CR::take_back(old);
        for (const ModelVolume *v : volumes_of(app.model))
            CHECK(v->part_guid().empty());
    }
    SECTION("another file of the same name")
    {
        app.cut(app.import(dir.write("new/part.stl", stand(30.))), 2.);
        REQUIRE(app.recorded.can_refresh);
        const std::map<std::string, std::string> known { { "part.stl", dir.file("new/part.stl") } };
        CHECK(CR::adopt_old_pieces(app.model, app.recipe, selected(0), path, file(stand(40.)), known).source == "part.stl~2");
    }
    SECTION("the same file as for recorded pieces")
    {
        app.cut(app.import(path), 2.);
        REQUIRE(app.recorded.can_refresh);
        CHECK(CR::adopt_old_pieces(app.model, app.recipe, selected(0), path, file(stand(40.)), { { "part.stl", path } }).source == "part.stl");
    }
}

TEST_CASE("The pieces of a cut that was not recorded can still be found in their file", "[reload][old]")
{
    Folder            dir;
    App               app;
    const std::string path   = dir.write("part.stl", stand(40.));
    ModelObject *     object = app.import(path);
    Model             copy;
    SECTION("from a project") { object->volumes[0]->source.input_file = "old.3mf"; }
    SECTION("made in the program") { object->volumes[0]->source.input_file.clear(); }
    const ModelObject &before = *copy.add_object(*object);
    const bool         known  = CR::lacks_file(*before.volumes[0]);
    app.cut(object, 2.);
    CHECK(app.recorded.op == -1);
    std::vector<ModelVolume *> pieces;
    for (ModelObject *o : app.model.objects)
        pieces.insert(pieces.end(), o->volumes.begin(), o->volumes.end());
    CR::keep_origin(before, pieces);
    CHECK(CR::lacks_file(*pieces[0]) == known);
    if (known)
        CHECK(CR::adopt_old_pieces(app.model, app.recipe, { pieces[0] }, path, *CR::read_source(path)).found.size() == 2);
}

TEST_CASE("Pieces without a record can be found in the file that the part had", "[reload][old][split]")
{
    const bool        split = GENERATE(false, true);
    Folder            dir;
    App               app;
    const std::string path   = dir.write("part.stl", split ? block(40.) + box({ 80., 0., 0. }, { 95., 15., 25. }) + box({ 80., 30., 0. }, { 90., 38., 9. }) : stand(40.));
    ModelObject *     object = app.import(path);
    Model             copy;
    ModelObject &     before = *copy.add_object(*object);
    if (split)
        object->volumes[0]->split(16, 1.f);
    else
        app.cut(object, 2.);
    app.recipe = CR::Recipe(); // it could not be stored
    std::vector<ModelVolume *> pieces;
    for (ModelObject *o : app.model.objects)
        for (ModelVolume *v : o->volumes) {
            v->set_part_guid("");
            pieces.push_back(v);
        }
    REQUIRE(pieces.size() == (split ? 3 : 2));
    for (const ModelVolume *v : pieces)
        REQUIRE(v->source.input_file.empty());
    SECTION("found")
    {
        CR::keep_origin(before, pieces);
        for (const ModelVolume *v : pieces)
            CHECK(CR::lacks_file(*v));
        CHECK(CR::adopt_old_pieces(app.model, app.recipe, { pieces[0] }, path, *CR::read_source(path)).found.size() == pieces.size());
    }
    SECTION("there was no copy to take the name from: once the project was opened again")
    {
        for (ModelVolume *v : pieces) {
            CHECK_FALSE(CR::lacks_file(*v));
            v->source.input_file = dir.file("project.3mf"); // as the reader of project files does for a part without a name
        }
        const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, { pieces[0] }, path, *CR::read_source(path));
        CHECK(old.found.size() == pieces.size());
        CHECK(old.source == "part.stl");
    }
    SECTION("cut again: the user hears that this is not recorded")
    {
        CR::keep_origin(before, pieces);
        Model              second;
        const ModelObject &piece = *second.add_object(*pieces[0]->get_object());
        app.cut(pieces[0]->get_object(), 1.);
        CHECK(app.recorded.op == -1);
        CHECK(CR::not_recorded(piece, { app.recorded }) == "These pieces are not recorded, because the project does not know which file the part comes from. \"Reload from disk\" will ask for that file.");
    }
    SECTION("made in the program")
    {
        before.volumes[0]->source.is_from_builtin_objects = true;
        CR::keep_origin(before, pieces);
        for (const ModelVolume *v : pieces)
            CHECK(v->source.input_file.empty());
    }
}

// Has corners of its own in each quarter.
static indexed_triangle_set bar(double z)
{
    return box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. }) + box({ -34., 8., 1. }, { -29., 12., 4. }) + box({ 29., 6., 1. }, { 36., 12., 3. }) + box({ 10., 1., 11. }, { 20., 5., z }) +
           box({ -24., 15., 11. }, { -18., 19., 15. });
}

TEST_CASE("A recorded piece that is cut again without a record can be found once the project was opened again", "[reload][old]")
{
    const bool halves = GENERATE(true, false); // or most of the piece, and a small rest that says too little about the file
    INFO("halves " << halves);
    Folder            dir;
    App               app;
    const auto        shape  = [halves](double by) { return halves ? bar(16. + by) : stand(40. + by); };
    const std::string path   = dir.write("part.stl", shape(0.));
    const Transform3d tilted = Rng(3).rotation();
    ModelObject *     part   = app.import(path);
    app.cut(part, halves ? plane_at(part->instance_bounding_box(0, true).center() - Vec3d(0., 0., 2.), Transform3d::Identity()) : plane_at(Vec3d(0., 0., 2.), tilted));
    REQUIRE(app.recorded.can_refresh);
    const CR::Recipe   recorded = app.recipe;
    ModelObject *      piece    = app.model.objects.back();
    Model              copy;
    const ModelObject &before = *copy.add_object(*piece);
    const size_t       others = app.model.objects.size() - 1;
    const Vec3d        center   = piece->instance_bounding_box(0, true).center();
    app.cut(piece, halves ? plane_at(center, rotation_to(Vec3d::UnitX())) : plane_at(Vec3d(0., 0., center.z()), tilted));
    app.recipe = recorded; // the second cut could not be stored
    std::vector<ModelVolume *> pieces;
    for (size_t o = others; o < app.model.objects.size(); ++o)
        for (ModelVolume *v : app.model.objects[o]->volumes) {
            v->set_part_guid("");
            pieces.push_back(v);
        }
    REQUIRE(pieces.size() == 2);
    CR::keep_origin(before, pieces);
    // A recorded piece has no file name, so these get none. They are no pieces of the record either.
    for (const ModelVolume *v : pieces)
        CHECK_FALSE(CR::lacks_file(*v));
    CHECK(CR::find_pieces(app.recipe.journal, { pieces[0], pieces[1] }).volumes.empty());
    // The reader of project files gives its file's name to a part without a name.
    for (ModelVolume *v : pieces)
        v->source.input_file = dir.file("project.3mf");
    const std::string   stored = CR::to_json(app.recipe.journal);
    const CR::OldPieces old    = CR::adopt_old_pieces(app.model, app.recipe, { pieces[0] }, path, *CR::read_source(path), { { "part.stl", path } });
    if (!halves) {
        // The user hears which one is not found, and nothing is changed.
        CHECK(old.found.empty());
        CHECK(old.missing == std::vector<const ModelVolume *> { pieces[0] });
        CHECK(CR::to_json(app.recipe.journal) == stored);
        return;
    }
    CHECK(old.found.size() == 2);
    CHECK(old.source == "part.stl");
    dir.write("part.stl", shape(3.));
    const CR::RefreshPlan plan = app.plan("part.stl", path);
    CHECK(plan.pieces.size() == 3);
    CHECK(CR::apply_refresh(app.model, app.recipe, plan).ok);
    double volume = 0.;
    for (const ModelObject *o : app.model.objects)
        volume += CR::mesh_volume(o->volumes.front()->mesh().its);
    CHECK(volume == Approx(CR::mesh_volume(shape(3.))).epsilon(1e-4));
}

TEST_CASE("Only the pieces of a part from a file take over its name", "[reload][old]")
{
    Folder            dir;
    App               app;
    const std::string path   = dir.write("part.stl", stand(40.));
    ModelObject *     object = app.import(path);
    ModelVolume *     cube   = object->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 9., 9., 9. })));
    cube->name                              = "Cube";
    cube->source.is_from_builtin_objects    = true;
    const bool converted                    = GENERATE(false, true);
    INFO("converted " << converted);
    object->volumes[0]->source.is_converted_from_inches = converted;
    Model                      copy;
    const ModelObject &        before = *copy.add_object(*object);
    const CR::RecordResult     no_file { -1, false, { CR::Reason::SourceNotFound } };
    std::vector<ModelVolume *> pieces;
    SECTION("split to objects")
    {
        ModelObjectPtrs made;
        object->split(&made);
        REQUIRE(made.size() == 2);
        for (size_t i = 0; i < 2; ++i) {
            pieces.push_back(made[i]->volumes.front());
            CR::keep_origin({ before.volumes[i] }, { pieces.back() });
        }
        CHECK(CR::not_recorded({ before.volumes[1] }, { no_file }).empty()); // nobody expects it of a cube
        CHECK((CR::not_recorded({ before.volumes[0] }, { no_file }).find("another unit") != std::string::npos) == converted);
    }
    SECTION("cut")
    {
        app.cut(object, 2.); // the names of the pieces do not depend on whether this was recorded
        for (ModelObject *o : app.model.objects)
            pieces.insert(pieces.end(), o->volumes.begin(), o->volumes.end());
        REQUIRE(pieces.size() == 4);
        CR::keep_origin(before, pieces);
    }
    for (const ModelVolume *v : pieces) {
        INFO(v->name);
        // One that gets no file name does not stop the reload of the parts selected with it.
        CHECK(v->source.input_file == (converted || v->name.compare(0, 4, "Cube") == 0 ? "" : "part.stl.3mf"));
    }
}

TEST_CASE("Old pieces that the record has no room for are told and stay as they are", "[reload][old][full]")
{
    const bool        room = GENERATE(false, true);
    Folder            dir;
    App               app;
    const std::string path = dir.write("part.stl", stand(40.)), other = dir.write("other.stl", block(30.));
    app.cut(app.import(other), 2.);
    REQUIRE(app.recorded.op == 0);
    almost_full(app.recipe.journal, room ? 100000 : 300);
    ModelObject *object = app.import(path);
    Model        copy;
    ModelObject &before = *copy.add_object(*object);
    const size_t first  = app.model.objects.size() - 1;
    app.cut(object, 2.);
    std::vector<ModelVolume *> pieces;
    for (size_t o = first; o < app.model.objects.size(); ++o)
        for (ModelVolume *v : app.model.objects[o]->volumes)
            pieces.push_back(v);
    REQUIRE(pieces.size() == 2);
    if (room) {
        CHECK(app.recorded.can_refresh);
        return;
    }
    CHECK(app.recorded.op == -1);
    // What the notice says after the cut is true: the reload asks for the file, and then changes nothing.
    CR::keep_origin(before, pieces);
    for (const ModelVolume *v : pieces)
        CHECK(v->source.input_file == "part.stl.3mf");
    CHECK(CR::lacks_file(*pieces[0]));
    CHECK(CR::find_pieces(app.recipe.journal, { pieces[0], pieces[1] }).volumes.empty());
    std::vector<std::string> ids;
    for (const ModelVolume *v : pieces)
        ids.push_back(v->part_guid() + CR::content_id(v->mesh().its));
    const std::string   record = CR::to_json(app.recipe.journal);
    const CR::OldPieces old    = CR::adopt_old_pieces(app.model, app.recipe, { pieces[0] }, path, *CR::read_source(path));
    CHECK(old.full);
    CHECK(old.found.empty());
    CHECK(old.marked.empty());
    CHECK(CR::describe(old) == "The parts could not be reloaded.\n\nThe record of cuts and splits in this project is full.");
    const bool as_before = CR::to_json(app.recipe.journal) == record;
    CHECK(as_before);
    for (size_t i = 0; i < pieces.size(); ++i)
        CHECK(pieces[i]->part_guid() + CR::content_id(pieces[i]->mesh().its) == ids[i]);
}

TEST_CASE("Only solid parts take over the file name of the project", "[reload][old]")
{
    Folder            dir;
    App               app;
    const std::string path   = dir.write("part.stl", block(40.));
    ModelObject *     object = app.import(path);
    object->volumes[0]->source.input_file = "/somewhere/plate.3mf";
    Model              copy;
    const ModelObject &before = *copy.add_object(*object); // one part, and all below are made from it
    for (const ModelVolumeType type : { ModelVolumeType::MODEL_PART, ModelVolumeType::PARAMETER_MODIFIER, ModelVolumeType::NEGATIVE_VOLUME, ModelVolumeType::SUPPORT_BLOCKER, ModelVolumeType::SUPPORT_ENFORCER }) {
        ModelVolume *v = object->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 5., 5., 5. })), type);
        v->source      = {};
    }
    CR::keep_origin(before, object->volumes);
    for (const ModelVolume *v : object->volumes) {
        INFO("type " << int(v->type()));
        CHECK(v->source.input_file == (v->type() == ModelVolumeType::MODEL_PART ? "/somewhere/plate.3mf" : ""));
    }
}

TEST_CASE("Old parts of a split, and an old part that was never cut", "[reload][old][split]")
{
    Folder            dir;
    App               app;
    const auto        three = block(40.) + box({ 80., 0., 0. }, { 95., 15., 25. }) + box({ 80., 30., 0. }, { 90., 38., 9. });
    const std::string path  = dir.write("part.stl", three);
    ModelObject *     object = app.import(path);
    size_t            parts  = 3;
    SECTION("split") { object->volumes[0]->split(16, 1.f); }
    SECTION("whole") { parts = 1; }
    forget(app);
    REQUIRE(object->volumes.size() == parts);
    const CR::OldPieces old = CR::adopt_old_pieces(app.model, app.recipe, { object->volumes[0] }, path, *CR::read_source(path));
    CHECK(old.found.size() == parts);
    dir.write("part.stl", block(43.) + box({ 80., 0., 0. }, { 95., 15., 25. }) + box({ 80., 30., 0. }, { 90., 38., 9. }));
    const CR::RefreshPlan plan = app.plan("part.stl", path);
    REQUIRE(CR::apply_refresh(app.model, app.recipe, plan).ok);
    CHECK(CR::used_bounding_box(object->volumes[0]->mesh().its).size().y() == Approx(parts == 1 ? 50. : 43.).margin(1e-3));
}

TEST_CASE("An old cut with several readings is asked about while the file is still the same", "[reload][old][readings]")
{
    Folder            dir;
    App               app;
    const std::string path   = dir.write("bar.stl", box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. }));
    ModelObject *     object = app.import(path);
    CR::CutCall       call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(18., 0., 0.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    Cut tool(object, 0, call.C, call.attributes);
    for (const ModelObject *r : tool.perform_with_plane())
        app.model.add_object(*r);
    app.model.delete_object(object);
    forget(app);
    REQUIRE(CR::adopt_old_pieces(app.model, app.recipe, volumes_of(app.model), path, *CR::read_source(path)).found.size() == 2);
    int asked = 0;
    for (;; ++asked) {
        const CR::RefreshPlan   open = CR::open_readings(app.model, app.recipe);
        const CR::ReadingChoice pick = CR::reading_choice(open, app.recipe);
        if (pick.readings.empty())
            break;
        REQUIRE(asked < 3);
        CHECK(pick.readings.size() == 2);
        REQUIRE(CR::use_reading(app.recipe, open, pick.readings[1].first));
    }
    CHECK(asked >= 1);
    CHECK(app.plan("bar.stl", path).has(Reason::Unchanged));
}

TEST_CASE("One Yes for a file that is not beside the project", "[reload][files][untrusted]")
{
    Folder            dir;
    App               app;
    const std::string project = dir.file("projects/one.3mf"), path = dir.write("cad/part.stl", block(40.)), other = dir.write("other/part.stl", block(43.));
    fs::create_directories(dir.path / "projects");
    std::map<std::string, std::string> settings; // of this computer
    const CR::PathMemory   memory { [&](const std::string &key) { return settings.count(key) ? settings[key] : std::string(); }, [&](const std::string &key, const std::string &value) { settings[key] = value; } };
    const std::vector<int> solids = { 0 };
    app.recipe.journal.id         = "0a";
    app.cut(app.import(path), 2.);
    REQUIRE(app.recorded.can_refresh);
    CR::remember_path(memory, app.recipe.journal, solids, path);
    const indexed_triangle_set next = block(40.) + box({ 50., 20., 20. }, { 54., 24., 25. }); // a small change, nothing else to ask about
    dir.write("cad/part.stl", next);
    const std::string name = app.recipe.journal.solids[0].file;
    auto ask = [&](const CR::Recipe &recipe) {
        const CR::SourcePath found = CR::find_source_file(memory, project, recipe.journal, name, solids);
        REQUIRE_FALSE(found.path.empty());
        return CR::question(CR::plan_refresh(app.model, recipe, { { name, *CR::read_source(found.path) } }), recipe, { { name, found } });
    };

    // To remember where the file is says nothing about a Yes.
    CHECK(ask(app.recipe).ask == Ask::Confirm);
    CHECK(ask(app.recipe).text.find(path) != std::string::npos);
    CR::accept_path(memory, app.recipe.journal, solids, path);
    INFO(ask(app.recipe).text);
    CHECK(ask(app.recipe).ask == Ask::Apply);
    // Instead, the message at the end has the path.
    const CR::UsedFiles used = { { name, CR::find_source_file(memory, project, app.recipe.journal, name, solids) } };
    CHECK(used.at(name).accepted);
    CHECK(CR::report(app.plan(name, path), app.recipe, used) == "Reloaded part.stl: 2 pieces updated. File: " + path);
    CHECK(CR::report(app.plan(name, path), app.recipe, { { name, { path, true } } }) == "Reloaded part.stl: 2 pieces updated.");
    // A doubt about the part is a question as before, and does not mention the path.
    dir.write("cad/part.stl", block(40., 40.));
    CHECK(ask(app.recipe).ask != Ask::Apply);
    CHECK(ask(app.recipe).text.find(path) == std::string::npos);
    dir.write("cad/part.stl", next);

    SECTION("another path")
    {
        CR::remember_path(memory, app.recipe.journal, solids, other);
        CHECK(ask(app.recipe).text.find(other) != std::string::npos);
        CHECK_FALSE(CR::is_accepted(memory, app.recipe.journal, solids, other));
    }
    SECTION("another project, with the same part")
    {
        CR::Recipe another = app.recipe;
        another.journal.id = "0b";
        CR::remember_path(memory, another.journal, solids, path);
        CHECK(ask(another).ask == Ask::Confirm);
    }
    SECTION("a project that says that the path was accepted")
    {
        settings.erase(std::prev(settings.end()));
        REQUIRE(settings.size() == 1);
        std::string json = CR::to_json(app.recipe.journal);
        const size_t at  = json.find("\"file\":");
        REQUIRE(at != std::string::npos);
        json.insert(at, "\"accepted\":true,\"beside\":true,\"remembered\":\"" + fs::path(path).generic_string() + "\",");
        json.insert(1, "\"accepted\":true,\"onslicer_sources\":{\"0a\":\"yes\"},");
        const auto journal = CR::from_json(json);
        REQUIRE(journal);
        CR::Recipe made_up = app.recipe;
        made_up.journal    = *journal;
        CHECK(ask(made_up).ask == Ask::Confirm);
        CHECK(ask(made_up).text.find(path) != std::string::npos);
    }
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
    CHECK(CR::report(plan, app.recipe) == "Reloaded part.stl: 2 pieces updated.");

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

TEST_CASE("Many pieces of many files are each measured once", "[reload]")
{
    constexpr int                    Files = 12;
    Folder                           dir;
    App                              app;
    std::vector<const ModelVolume *> selected;
    std::map<std::string, std::vector<const ModelVolume *>> expected;
    for (int i = 0; i < Files; ++i) {
        const std::string name = "part" + std::to_string(i) + ".stl";
        for (const ModelObject *piece : app.cut(app.import(dir.write(name, block(40. + i))), 2.)) {
            selected.push_back(piece->volumes[0]);
            expected[name].push_back(piece->volumes[0]);
        }
    }
    REQUIRE(selected.size() == 2 * Files);

    const size_t          before = CR::looked_at();
    const CR::PiecesFound found  = CR::find_pieces(app.recipe.journal, selected);
    CHECK(CR::looked_at() - before == selected.size());
    CHECK(found.volumes == selected);
    CHECK(found.parts == expected);
    CHECK(found.solids.size() == Files);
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
    SECTION("a part that got thicker: no question about a move, but the summary says how it was taken")
    {
        dir.write("part.stl", block(40., 45.));
        CR::Options insist;
        insist.levels[Reason::AnotherPart] = Level::Warn; // it is more than twice as thick
        const CR::RefreshPlan plan = app.plan("part.stl", path, insist);
        CHECK(plan.has(Reason::PartGrew));
        CHECK(plan.can_apply());
        CHECK(CR::question(plan, app.recipe).text.find("growing") == std::string::npos);
        CHECK(CR::report(plan, app.recipe).find("part.stl: The change was taken as the part growing by 25.00 mm") != std::string::npos);
    }
    SECTION("the part moved: two results to choose from")
    {
        dir.write("part.stl", moved(block(40.), Vec3d(0., 0., 5.)));
        CHECK(CR::question(app.plan("part.stl", path), app.recipe).ask == Ask::Choose);
        CR::Options stay, follow;
        stay.moved_part     = CR::MovedPart::KeepPlane;
        follow.moved_part   = CR::MovedPart::FollowPart;
        const CR::Choice c  = CR::choice(app.plan("part.stl", path, stay), app.plan("part.stl", path, follow), app.recipe);
        CHECK(c.moved == "part.stl: The part seems to have moved by 5.00 mm in its CAD file.\n");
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
    SECTION("paint of too many levels on a piece: refused for good, also when the part moved")
    {
        const bool   shifted = GENERATE(false, true);
        ModelVolume &v       = *app.model.objects[1]->volumes[0];
        v.seam_facets.set_triangle_from_string(0, std::string(66, '4') + std::string(65, '1'));
        dir.write("part.stl", moved(block(43.), Vec3d(0., 0., shifted ? 5. : 0.)));
        const CR::RefreshPlan plan = app.plan("part.stl", path);
        const CR::Question    q    = CR::question(plan, app.recipe);
        const std::string     line = app.model.objects[1]->name + ": The paint is too detailed to be kept on a new mesh. Remove it, then update again.";
        CHECK(plan.level == Level::Refuse);
        CHECK(plan.pieces.size() == 2);
        CHECK(q.ask == (shifted ? Ask::Choose : Ask::Refuse));
        CHECK(q.text == "- " + line + "\n");
        CR::Options stay, follow;
        stay.moved_part   = CR::MovedPart::KeepPlane;
        follow.moved_part = CR::MovedPart::FollowPart;
        const CR::Choice c = CR::choice(app.plan("part.stl", path, stay), app.plan("part.stl", path, follow), app.recipe);
        CHECK_FALSE(c.possible); // so nobody is asked
        CHECK(c.keep.find(line) != std::string::npos);
        CHECK(app.plan("part.stl", path, CR::overridden(stay, plan)).level == Level::Refuse);
        v.seam_facets.reset();
        CHECK(app.plan("part.stl", path, stay).can_apply());
    }
    SECTION("a painted piece of a part that moved: the notice says that paint may be missing")
    {
        const std::string name = app.model.objects[1]->name, line = "Paint may be missing on " + name + ", as the part seems to have moved in its CAD file. Please check it.";
        CR::Options       how;
        how.moved_part = GENERATE(CR::MovedPart::KeepPlane, CR::MovedPart::FollowPart);
        const auto told = [&](double by) {
            dir.write("part.stl", moved(block(43.), Vec3d(0., 0., by)));
            const CR::RefreshPlan plan = app.plan("part.stl", path, how);
            CHECK(CR::report(plan, app.recipe, {}, false).find("aint") == std::string::npos); // a link has a warning for it
            return CR::report(plan, app.recipe);
        };
        CHECK(told(5.).find("aint") == std::string::npos);
        app.model.objects[1]->volumes[0]->seam_facets.set_triangle_from_string(0, "4");
        CHECK(told(5.).find(line) != std::string::npos);
        CHECK(told(0.).find("aint") == std::string::npos);
    }
    SECTION("another file")
    {
        CHECK(CR::question(CR::plan_refresh(app.model, app.recipe, { { "other.stl", block(1.) } }), app.recipe).ask == Ask::Nothing);
    }
}

TEST_CASE("A part that is known by its link is never refused for a large change", "[recut][reload][same_part]")
{
    Folder            dir;
    App               app;
    const std::string path = dir.write("part.stl", box({ 0., 0., 0. }, { 40., 30., 20. }));
    app.cut(app.import(path), 2.);
    CR::Options linked;
    linked.same_part = true;
    auto plan = [&](const indexed_triangle_set &now, const CR::Options &options) { dir.write("part.stl", now); return app.plan("part.stl", path, options); };

    SECTION("a thin plate that got thicker by a fifth: applied, and the summary has the sizes")
    {
        App               flat;
        const std::string file = dir.write("plate.stl", box({ 0., 0., 0. }, { 30., 20., 5. }));
        flat.cut(flat.import(file), 0.);
        dir.write("plate.stl", box({ 0., 0., 0. }, { 30., 20., 6. }));
        CHECK(flat.plan("plate.stl", file).has(Reason::AnotherPart));
        const CR::RefreshPlan now = flat.plan("plate.stl", file, linked);
        CHECK(now.level == Level::Silent);
        CHECK(now.can_apply());
        CHECK(now.has(Reason::SurfaceChanged));
        CHECK_FALSE(now.has(Reason::LargeChange));
        CHECK(CR::question(now, flat.recipe).ask == Ask::Apply);
        CHECK(CR::report(now, flat.recipe).find("Z: 5.0 mm before, 6.0 mm now") != std::string::npos);
    }
    SECTION("a block that is much higher: the user decides")
    {
        const auto high = box({ 0., 0., 0. }, { 40., 30., 35. });
        CHECK(plan(high, {}).level == Level::Refuse); // found by its name only
        const CR::RefreshPlan now = plan(high, linked);
        CHECK(now.level == Level::Ask);
        CHECK(now.has(Reason::LargeChange));
        CHECK_FALSE(now.has(Reason::AnotherPart));
        CHECK_FALSE(now.can_apply());
        CHECK_FALSE(CR::apply_refresh(app.model, app.recipe, now, linked).ok);
        const CR::Question q = CR::question(now, app.recipe);
        CHECK(q.ask == Ask::Override);
        CHECK(q.text.find("Z: 20.0 mm before, 35.0 mm now") != std::string::npos);
        CHECK(q.text.find("part.stl_A: ") != std::string::npos);
        const CR::Options     insist = CR::overridden(linked, now);
        const CR::RefreshPlan again  = plan(high, insist);
        CHECK(again.can_apply());
        CHECK(CR::apply_refresh(app.model, app.recipe, again, insist).ok);
    }
    SECTION("another shape of the same size")
    {
        CHECK(plan(box({ 0., 0., 0. }, { 40., 30., 3. }) + box({ 0., 0., 2. }, { 3., 3., 20. }), linked).has(Reason::LargeChange));
    }
    SECTION("moved and much higher: one question answers both")
    {
        const auto            now = moved(box({ 0., 0., 0. }, { 40., 30., 20. }) + box({ 10., 10., 19. }, { 30., 20., 60. }), Vec3d(0., 0., 5.));
        const CR::RefreshPlan both = plan(now, linked);
        REQUIRE(both.has(Reason::PartMoved));
        REQUIRE(both.has(Reason::LargeChange));
        CHECK(CR::question(both, app.recipe).ask == Ask::Choose);
        CR::Options stay = linked, follow = linked;
        stay.moved_part   = CR::MovedPart::KeepPlane;
        follow.moved_part = CR::MovedPart::FollowPart;
        const CR::RefreshPlan kept = plan(now, stay), followed = plan(now, follow);
        const CR::Choice      c    = CR::choice(kept, followed, app.recipe);
        CHECK(c.keep.find("changed a lot") != std::string::npos);
        CHECK(c.follow.find("changed a lot") != std::string::npos);
        CHECK(plan(now, CR::overridden(follow, followed, Level::Ask)).can_apply());
        // To insist on the size does not say where the cut should be.
        CHECK(CR::question(plan(now, CR::overridden(linked, both)), app.recipe).ask == Ask::Choose);
    }
    SECTION("moved past the cut: staying is impossible, moving along is not")
    {
        const auto            now  = moved(box({ 0., 0., 0. }, { 40., 30., 20. }), Vec3d(60. * (Rng(3).rotation() * Vec3d::UnitZ())));
        const CR::RefreshPlan both = plan(now, linked);
        std::string           why;
        for (const CR::Finding &f : both.findings)
            why += std::string(" ") + CR::to_string(f.reason) + " " + CR::to_string(f.level);
        INFO(why);
        REQUIRE(both.level == Level::Refuse);
        CHECK(CR::question(both, app.recipe).ask == Ask::Choose);
        CR::Options stay = linked, follow = linked;
        stay.moved_part   = CR::MovedPart::KeepPlane;
        follow.moved_part = CR::MovedPart::FollowPart;
        const CR::RefreshPlan kept = plan(now, stay), followed = plan(now, follow);
        const CR::Choice      c    = CR::choice(kept, followed, app.recipe);
        CHECK(c.possible);
        CHECK(c.keep.find("Not possible: ") != std::string::npos);
        CHECK(c.follow.find("Not possible: ") == std::string::npos);
        CHECK(CR::question(kept, app.recipe).ask == Ask::Refuse);
        CHECK(followed.can_apply());
        CHECK_FALSE(CR::choice(kept, kept, app.recipe).possible);
    }
    SECTION("no part on one side of the cut: impossible, and the reason says so")
    {
        CR::Options stay = linked;
        stay.moved_part  = CR::MovedPart::KeepPlane;
        const CR::RefreshPlan gone = plan(moved(box({ 0., 0., 0. }, { 40., 30., 20. }), Vec3d(0., 0., 500.)), stay);
        CHECK(gone.has(Reason::PieceEmpty));
        CHECK(CR::question(gone, app.recipe).ask == Ask::Refuse);
        CHECK(CR::question(gone, app.recipe).text.find("Nothing of the new part is left") != std::string::npos);
    }
}

TEST_CASE("How much a part that was not cut changed", "[recut][reload][same_part]")
{
    const auto  size = [](double z) { return box({ 0., 0., 0. }, { 40., 30., z }); };
    CR::Options linked;
    linked.same_part = true;
    CHECK(CR::compare_source(size(20.), size(20.), linked).unchanged);
    const CR::SourceChange thicker = CR::compare_source(size(5.), size(6.), linked);
    CHECK(thicker.level == Level::Silent);
    CHECK(thicker.size_new.z() == Approx(6.));
    CHECK_FALSE(thicker.moved);
    const CR::SourceChange high = CR::compare_source(size(20.), size(35.), linked);
    CHECK(high.reason == Reason::LargeChange);
    CHECK(high.level == Level::Warn);
    const CR::SourceChange unknown = CR::compare_source(size(20.), size(35.));
    CHECK(unknown.reason == Reason::AnotherPart);
    CHECK(unknown.level == Level::Refuse);
    // Thicker on both sides is no move of a part that was not cut.
    for (const double more : { 1., 5. }) {
        const CR::SourceChange both = CR::compare_source(size(20.), moved(size(20. + 2. * more), Vec3d(0., 0., -more)), linked);
        CHECK_FALSE(both.moved);
    }
    const CR::SourceChange shifted = CR::compare_source(size(20.), moved(size(20.), Vec3d(0., 0., 5.)), linked);
    CHECK(shifted.moved);
    CHECK_FALSE(shifted.reason);
}

TEST_CASE("The table of changed parts that is shared with onslicer-cli", "[recut][reload][same_part]")
{
    for (const ChangedPart::Case &c : ChangedPart::cases()) {
        INFO(c.name);
        CR::Options linked;
        linked.same_part = true;
        CHECK(CR::compare_source(c.before, c.after, linked).level == c.uncut);

        for (bool extra_void : { false, true }) {
            // A void does not make a part of one body two.
            auto with_void = [&](indexed_triangle_set part) {
                if (extra_void) {
                    const Vec3d          at = c.cut + Vec3d(4., 0., 0.);
                    indexed_triangle_set in = box(at - Vec3d(0.5, 0.5, 0.5), at + Vec3d(0.5, 0.5, 0.5));
                    its_flip_triangles(in);
                    its_merge(part, in);
                }
                return part;
            };
            Project      project;
            ModelObject *object = project.import("part", { with_void(c.before) });
            CR::CutCall  call;
            call.C          = plane_at(c.cut, rotation_to(Vec3d(1., 0.02, 0.01).normalized()));
            call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
            int op          = -1;
            project.cut(object, call, op);
            REQUIRE(project.recorded.can_refresh);
            const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", c.after } }, linked);
            std::string           why;
            for (const CR::Finding &f : plan.findings)
                why += std::string(CR::to_string(f.reason)) + " " + std::to_string(int(f.level)) + " " + std::to_string(f.value) + "\n";
            INFO(why << (extra_void ? "with a void" : ""));
            if (!extra_void)
                CHECK(plan.level == c.pieces);
            if (c.pieces != Level::Ask)
                continue;
            // "Apply anyway" makes the cut.
            const CR::Options     insist = CR::overridden(linked, plan, Level::Ask);
            const CR::RefreshPlan again  = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", c.after } }, insist);
            CHECK(again.pieces.size() == 2);
            CHECK(again.level == Level::Warn);
            CHECK(CR::apply_refresh(project.model, project.recipe, again, insist).ok);
            double volume = 0.;
            for (const LivePiece &p : live_pieces(project))
                volume += CR::mesh_volume(p.volume->mesh().its);
            CHECK(volume == Approx(CR::mesh_volume(c.after)).epsilon(1e-3));
        }
    }
}

TEST_CASE("A body that is found by its shape when it has another size", "[recut][reload][same_part]")
{
    // The project has one body of a file with several.
    const indexed_triangle_set mine = bracket(), other = moved(make_shape(4), { 200., 0., 0. });
    auto file = [](std::vector<indexed_triangle_set> bodies) {
        indexed_triangle_set out;
        for (const indexed_triangle_set &b : bodies)
            its_merge(out, b);
        return out;
    };
    Project      project;
    ModelObject *object = project.import("part", { mine });
    project.files["part#0.stl"] = file({ other, mine });
    CR::CutCall call;
    call.C          = plane_at({ 42., 25., 6. }, rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op          = -1;
    project.cut(object, call, op);
    REQUIRE(project.recorded.can_refresh);
    REQUIRE_FALSE(project.recipe.journal.solids[0].whole_file);
    CR::Options linked;
    linked.same_part  = true;
    linked.moved_part = CR::MovedPart::KeepPlane;
    auto plan = [&](const indexed_triangle_set &now, const CR::Options &options) { return CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }, options); };

    for (double by : { 1.45, 1.6, 2. }) {
        INFO("scaled by " << by);
        const auto now = ChangedPart::scaled(file({ other, mine }), by);
        const auto one = ChangedPart::scaled(mine, by);
        for (const auto &given : { now, one }) {
            const CR::RefreshPlan first = plan(given, linked);
            CHECK(first.has(Reason::LargeChange));
            CHECK_FALSE(first.has(Reason::BodyNotFound));
            CHECK_FALSE(first.has(Reason::BodyMissing));
            REQUIRE(first.solids.size() == 1);
            CHECK(CR::mesh_volume(first.solids[0].mesh) == Approx(CR::mesh_volume(one)).epsilon(1e-3));
        }
        // Around its own center the part still meets the cut.
        CHECK(plan(one, linked).level == Level::Ask);
        CHECK(plan(one, CR::overridden(linked, plan(one, linked), Level::Ask)).pieces.size() == 2);
        // By name only it stays refused.
        CHECK(plan(now, {}).level == Level::Refuse);
    }
    // Two look alike, or none does: refused in words, and "anyway" does not help.
    const auto twice = ChangedPart::scaled(mine, 2.);
    for (const auto &now : { file({ twice, moved(twice, { 300., 0., 0. }) }), file({ moved(make_shape(1), { 300., 0., 0. }), moved(make_shape(2), { 500., 0., 0. }) }) }) {
        const CR::RefreshPlan none = plan(now, linked);
        CHECK(none.level == Level::Refuse);
        CHECK(none.has(Reason::BodyNotFound));
        const CR::Question q = CR::question(none, project.recipe);
        CHECK(q.ask == Ask::Refuse);
        CHECK(q.text.find("which body") != std::string::npos);
        CHECK(plan(now, CR::overridden(linked, none)).level == Level::Refuse);
    }
}
