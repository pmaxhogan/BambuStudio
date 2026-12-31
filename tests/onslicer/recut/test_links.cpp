// New meshes for parts that are known by their link: found without a selection, whole or cut, and link.json kept in step.
#include "onslicer/handoff/log_text.hpp" // before libslic3r/Log.hpp, which stands in for a header of Boost
#include "failing_memory.hpp"
#include "recut_utils.hpp"

#include "libslic3r/onslicer/Json.hpp"
#include "libslic3r/onslicer/MeshFingerprint.hpp"
#include "libslic3r/onslicer/OpenedFiles.hpp"
#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutRemember.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <functional>
#include <random>
#include <regex>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::LinkStatus;
using CR::WhenMoved;
using CR::WhenUnsure;
using json = nlohmann::json;

namespace {

indexed_triangle_set block(double x = 40., double z = 20.) { return box({ 5., 5., 0. }, { 5. + x, 35., z }) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(15., 22., -10.)); }

json entry(const std::string &id, const std::string &file, const std::string &mid = "m1") { return { { "id", id }, { "mesh_file", file }, { "note", "kept" }, { "applied", { { "mid", mid }, { "fp", { { "cad", mid } } } } } }; }

// A project whose parts come from mesh files with links.
struct Linked
{
    Project                                     project;
    std::string                                 links;
    std::map<std::string, indexed_triangle_set> disk; // new mesh files, by path

    ModelObject *add(const std::string &id, const std::string &file, const indexed_triangle_set &mesh)
    {
        ModelObject *object = project.import(file, { mesh });
        ModelVolume &v      = *object->volumes.front();
        project.files.erase(v.name);
        project.files[file] = mesh;
        v.name = v.source.input_file = file;
        std::string error;
        const bool  ok = CR::set_link(project.model, project.recipe.journal, links, entry(id, file).dump(), { project.model.objects.size() - 1 }, "p_1", error);
        INFO(error);
        REQUIRE(ok);
        return object;
    }
    std::vector<ModelObject *> cut(ModelObject *object, double x = 25.)
    {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(x, 20., 10.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op          = -1;
        // As in the program, only with the file of this object: the others may hold the same mesh.
        const CR::SourceFiles all  = project.files;
        const std::string     file = object->volumes.front()->source.input_file;
        project.files              = { { file, all.at(file) } };
        const auto out             = project.cut(object, call, op);
        project.files              = all;
        return out;
    }
    CR::LinkUpdate update(const std::string &id, const std::string &file, const indexed_triangle_set &mesh, const std::string &mid = "m2")
    {
        disk["/new/" + file] = mesh;
        return { id, "/new/" + file, mid.empty() ? "" : entry(id, file, mid).dump() };
    }
    std::vector<CR::LinkPlan> plan(const std::vector<CR::LinkUpdate> &updates, const CR::UpdateAnswers &answers = {}) const
    {
        return CR::plan_links(project.model, project.recipe, links, updates, answers, [this](const std::string &path) {
            const auto it = disk.find(path);
            return it == disk.end() ? std::nullopt : std::optional<indexed_triangle_set>(it->second);
        });
    }
    std::vector<CR::LinkResult> run(const std::vector<CR::LinkUpdate> &updates, const CR::UpdateAnswers &answers = {})
    {
        changed.clear();
        return CR::apply_links(project.model, project.recipe, links, plan(updates, answers), changed);
    }
    std::set<ObjectID> changed;
    json               link(size_t i) const { return json::parse(links)["links"][i]; }
    double             volume() const
    {
        double out = 0.;
        for (const ModelObject *o : project.model.objects)
            for (const ModelVolume *v : o->volumes)
                out += CR::mesh_volume(v->mesh().its);
        return out;
    }
};

indexed_triangle_set in_world(const ModelObject &object, size_t i = 0)
{
    indexed_triangle_set its = object.volumes[i]->mesh().its;
    its_transform(its, object.instances.front()->get_matrix() * object.volumes[i]->get_matrix());
    return its;
}
bool same(const indexed_triangle_set &a, const indexed_triangle_set &b) { return CR::compare(a, b).within(5e-3, 1e-3); }

} // namespace

TEST_CASE("A new part is bound to its link", "[recut][links]")
{
    Linked       p;
    ModelObject *a = p.add("l_a", "a.stl", block());
    p.add("l_b", "b.stl", bracket());
    const json data = json::parse(p.links);
    CHECK(data["schema"] == "onslicer.link/1");
    CHECK(data["project_id"] == "p_1");
    REQUIRE(data["links"].size() == 2);
    CHECK(data["links"][0]["bind"]["guids"] == json::array({ a->volumes[0]->part_guid() }));
    CHECK(data["links"][0]["bind"]["object_names"] == json::array({ "a.stl" }));
    CHECK(data["links"][0]["bind"]["pieces"].empty());
    CHECK(data["links"][0]["note"] == "kept");
    CHECK(data["links"][0]["applied"]["mid"] == "m1");
    CHECK(data["links"][0]["applied"]["cad_center"][0].get<double>() == Approx(25.));

    const auto found = CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_b");
    REQUIRE(found.size() == 1);
    CHECK(found[0].object == 1);
    CHECK_FALSE(found[0].piece);
    CHECK(CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_c").empty());
    CHECK(CR::find_link(p.project.model, p.project.recipe.journal, "", "l_a").empty());

    // By guid, whatever the part is called now. And a name does not count when the guid is bound to another link.
    p.project.model.objects[0]->volumes[0]->name              = "renamed";
    p.project.model.objects[0]->volumes[0]->source.input_file = "b.stl";
    CHECK(CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_a").size() == 1);
    CHECK(CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_b").size() == 1);

    const std::string before = p.links;
    std::string       error;
    for (const std::string &bad : { std::string("no json"), std::string("{}"), entry("../x", "c.stl").dump(), entry("l_c", "A.STL").dump(), entry("l_c", "").dump() }) {
        error.clear();
        CHECK_FALSE(CR::set_link(p.project.model, p.project.recipe.journal, p.links, bad, { 0 }, "p_1", error));
        CHECK_FALSE(error.empty());
    }
    std::string newer = R"({"schema":"onslicer.link/2","links":[]})";
    CHECK_FALSE(CR::set_link(p.project.model, p.project.recipe.journal, newer, entry("l_c", "c.stl").dump(), { 0 }, "p_1", error));
    CHECK(p.links == before);
}

TEST_CASE("Files that become the parts of one object are linked one by one", "[recut][links]")
{
    Linked       p;
    ModelObject *object = p.project.import("group", { block(), moved(bracket(), { 100., 0., 0. }) });
    object->volumes[0]->name = object->volumes[0]->source.input_file = "a.stl";
    object->volumes[1]->name = object->volumes[1]->source.input_file = "b.stl";
    std::string error;
    REQUIRE(CR::set_link(p.project.model, p.project.recipe.journal, p.links, entry("l_a", "a.stl").dump(), { 0 }, "p_1", error));
    REQUIRE(CR::set_link(p.project.model, p.project.recipe.journal, p.links, entry("l_b", "b.stl").dump(), { 0 }, "p_1", error));
    CHECK_FALSE(CR::set_link(p.project.model, p.project.recipe.journal, p.links, entry("l_c", "c.stl").dump(), { 0 }, "p_1", error));
    CHECK(p.link(1)["bind"]["guids"] == json::array({ object->volumes[1]->part_guid() }));
    const auto r = p.run({ p.update("l_a", "a.stl", block(44.)) });
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(same(in_world(*object, 0), block(44.)));
    CHECK(same(in_world(*object, 1), moved(bracket(), { 100., 0., 0. })));
}

TEST_CASE("Whole parts and cut parts are updated in one call", "[recut][links]")
{
    Linked       p;
    ModelObject *a      = p.add("l_a", "a.stl", block());
    ModelObject *b      = p.add("l_b", "b.stl", block());
    const auto   pieces = p.cut(b);
    REQUIRE(pieces.size() == 2);
    ModelObject *      copy  = p.project.model.add_object(*a);
    const Transform3d  pose  = Geometry::translation_transform({ 70., 80., 0. }) * Transform3d(Eigen::AngleAxisd(0.6, Vec3d::UnitZ()));
    copy->instances[0]->set_transformation(Geometry::Transformation(pose));
    const std::string  guid = a->volumes[0]->part_guid();
    CHECK(CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_b").size() == 2);

    // A plan changes nothing.
    const std::string links = p.links, journal = CR::to_json(p.project.recipe.journal);
    const double      volume = p.volume();
    const auto        updates = std::vector<CR::LinkUpdate> { p.update("l_b", "b.stl", block(40., 23.)), p.update("l_a", "a.stl", block(44.)) };
    const auto        plans = p.plan(updates);
    CHECK(CR::changes_model(plans));
    CHECK(p.links == links);
    CHECK(CR::to_json(p.project.recipe.journal) == journal);
    CHECK(p.volume() == volume);

    const auto r = p.run(updates);
    REQUIRE(r.size() == 2);
    CHECK(r[0].link == "l_b");
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(r[0].pieces == 2);
    CHECK(r[0].parts == 0);
    CHECK(r[1].status == LinkStatus::Updated);
    CHECK(r[1].parts == 2);
    CHECK(p.changed.size() == 4);
    // What did not change in CAD stays where it is, also when the object is turned.
    CHECK(same(in_world(*a), block(44.)));
    indexed_triangle_set turned = block(44.);
    its_transform(turned, pose);
    CHECK(same(in_world(*copy), turned));
    CHECK(CR::mesh_volume(pieces[0]->volumes[0]->mesh().its) + CR::mesh_volume(pieces[1]->volumes[0]->mesh().its) == Approx(CR::mesh_volume(block(40., 23.))).epsilon(1e-4));

    CHECK(a->volumes[0]->part_guid() == guid);
    CHECK(p.link(0)["bind"]["guids"] == json::array({ guid }));
    CHECK(p.link(0)["applied"]["mid"] == "m2");
    CHECK(p.link(0)["applied"]["cad_center"][0].get<double>() == Approx(27.));
    CHECK(p.link(1)["bind"]["guids"].empty());
    CHECK(p.link(1)["bind"]["pieces"].size() == 2);
    std::set<std::string> guids;
    const json one = p.link(1);
    for (const json &piece : one["bind"]["pieces"])
        guids.insert(piece["guid"].get<std::string>());
    CHECK(guids == std::set<std::string> { pieces[0]->volumes[0]->part_guid(), pieces[1]->volumes[0]->part_guid() });

    // The same again, and a newer revision with the same mesh.
    const auto again = p.run({ p.update("l_a", "a.stl", block(44.), "m3"), p.update("l_b", "b.stl", block(40., 23.), "") });
    CHECK(again[0].status == LinkStatus::Unchanged);
    CHECK(again[1].status == LinkStatus::Unchanged);
    CHECK(p.changed.empty());
    CHECK(p.link(0)["applied"]["mid"] == "m3");
    CHECK(p.link(1)["applied"]["mid"] == "m2");
    // Without a new entry nobody knows the revision.
    CHECK(p.run({ p.update("l_a", "a.stl", block(46.), "") })[0].status == LinkStatus::Updated);
    CHECK(p.link(0)["applied"]["mid"].is_null());
    CHECK(p.link(0)["applied"]["fp"].is_null());
    CHECK(p.link(0)["note"] == "kept");
}

TEST_CASE("Questions of an update", "[recut][links]")
{
    const Vec3d by(0., 9., 0.);
    Linked      p;
    p.add("l_a", "a.stl", block());
    ModelObject *b = p.add("l_b", "b.stl", block());
    p.add("l_c", "c.stl", block());
    p.cut(p.project.model.objects[2]);
    REQUIRE(p.project.recorded.can_refresh);
    const std::string links = p.links, journal = CR::to_json(p.project.recipe.journal);
    const double      volume = p.volume();
    const auto        large = p.update("l_c", "c.stl", block(40., 36.)), small = p.update("l_a", "a.stl", block(42.)), shift = p.update("l_b", "b.stl", moved(block(), by));

    SECTION("open questions change nothing, and moved comes first") {
        const auto r = p.run({ large, small, shift });
        CHECK(r[0].status == LinkStatus::Waiting);
        CHECK(r[1].status == LinkStatus::Waiting);
        REQUIRE(r[2].status == LinkStatus::NeedsDecision);
        CHECK(r[2].decision == "moved");
        CHECK_FALSE(r[2].cut);
        CHECK_FALSE(r[2].stay.empty());
        CHECK_FALSE(r[2].follow.empty());
        CHECK(r[2].message.find("9.00 mm") != std::string::npos);

        const auto next = p.run({ large, small, shift }, { WhenMoved::Stay, WhenUnsure::Ask });
        REQUIRE(next[0].status == LinkStatus::NeedsDecision);
        CHECK(next[0].decision == "unsure");
        CHECK(next[0].cut);
        REQUIRE(next[0].size_before.size() == 3);
        REQUIRE(next[0].size_after.size() == 3);
        CHECK(next[0].size_before[2] == Approx(20.));
        CHECK(next[0].size_after[2] == Approx(36.));
        CHECK(next[0].stayed > 0.);
        CHECK(next[0].stayed < 1.);
        CHECK(next[2].status == LinkStatus::Waiting);
        CHECK(p.links == links);
        CHECK(CR::to_json(p.project.recipe.journal) == journal);
        CHECK(p.volume() == volume);
        CHECK(p.changed.empty());
    }
    SECTION("stay, and leave out what is unsure") {
        const auto r = p.run({ large, small, shift }, { WhenMoved::Stay, WhenUnsure::Skip });
        CHECK(r[0].status == LinkStatus::Declined);
        CHECK(r[1].status == LinkStatus::Updated);
        CHECK(r[2].status == LinkStatus::Updated);
        CHECK(same(in_world(*b), block()));
        CHECK(p.link(2) == json::parse(links)["links"][2]);
        CHECK(p.link(1)["applied"]["mid"] == "m2");
        // The next small change is no move any more.
        CHECK(p.run({ p.update("l_b", "b.stl", moved(block(40., 22.), by)) })[0].status == LinkStatus::Updated);
        CHECK(same(in_world(*b), block(40., 22.)));
    }
    SECTION("follow, and apply") {
        const auto r = p.run({ large, small, shift }, { WhenMoved::Follow, WhenUnsure::Apply });
        CHECK(r[0].status == LinkStatus::Updated);
        CHECK(r[0].pieces == 2);
        CHECK_FALSE(r[0].warnings.empty());
        CHECK(r[2].status == LinkStatus::Updated);
        CHECK(same(in_world(*b), moved(block(), by)));
    }
    SECTION("a cut part that moved") {
        const auto r = p.run({ p.update("l_c", "c.stl", moved(block(), by)) });
        REQUIRE(r[0].status == LinkStatus::NeedsDecision);
        CHECK(r[0].decision == "moved");
        CHECK(r[0].cut);
        CHECK(r[0].stay.find("cut") != std::string::npos);
    }
    SECTION("a large change of a whole part is a warning with both sizes") {
        const auto r = p.run({ p.update("l_a", "a.stl", block(40., 60.)) });
        CHECK(r[0].status == LinkStatus::Updated);
        REQUIRE(r[0].warnings.size() == 1);
        CHECK(r[0].warnings[0].find("40.0 x 30.0 x 60.0 mm now") != std::string::npos);
    }
    SECTION("what cannot be done has a reason, and does not stop the others") {
        const auto r = p.run({ { "l_x", "/new/a.stl", "" }, { "l_c", "/new/none.stl", "" }, { "l_b", "/new/a.stl", "" }, small, small, { "l_c", "/new/c.stl", "[" } });
        CHECK(r[0].status == LinkStatus::NotFound);
        CHECK(r[1].status == LinkStatus::Failed);
        CHECK(r[2].status == LinkStatus::Failed);
        CHECK(r[3].status == LinkStatus::Updated);
        CHECK(r[4].status == LinkStatus::Failed);
        CHECK(r[5].status == LinkStatus::Failed);
        for (const CR::LinkResult &one : r)
            CHECK_FALSE(one.message.empty());
    }
    SECTION("a cut that was never recorded is not replaced by the whole part") {
        // Three signs of a cut in another program. Each is enough.
        p.project.recipe = CR::Recipe();
        for (int sign = 0; sign < 3; ++sign) {
            for (ModelObject *half : { p.project.model.objects[2], p.project.model.objects[3] }) {
                sign == 0 ? half->cut_id.init() : half->cut_id.invalidate();
                half->name             = sign == 1 ? "c.stl_A" : "Body";
                half->volumes[0]->name = sign == 2 ? "c.stl_B_A" : "c.stl";
            }
            const auto r = p.run({ large });
            CHECK(r[0].status == LinkStatus::Refused);
            CHECK(r[0].code == CR::CutNotRecorded);
            CHECK(r[0].message.find(": The project has no record of this cut. Save and close the project, and update it under \"Projects\" in the Onshape tab.") != std::string::npos);
            CHECK(p.volume() == volume);
        }
    }
}

TEST_CASE("The old place in the file is found when the project has a wrong one", "[recut][links]")
{
    // "Reload from disk" of the program gives a part its new mesh and leaves the old center.
    Linked       p;
    ModelObject *a = p.add("l_a", "a.stl", block());
    SECTION("stored value is stale, the link knows it") { a->volumes[0]->source.mesh_offset = Vec3d(1., 2., 3.); }
    bool known = true;
    SECTION("nothing is stored: found by comparing, with a warning")
    {
        json data = json::parse(p.links);
        data["links"][0]["applied"].erase("cad_center");
        p.links = data.dump();
        a->volumes[0]->source.mesh_offset.setZero();
        a->volumes[0]->source.input_file.clear();
        known = false;
    }
    const auto r = p.run({ p.update("l_a", "a.stl", block(48.)) });
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(r[0].warnings.empty() == known);
    // A comparison finds the place to 0.02 mm.
    CHECK(CR::compare(in_world(*a), block(48.)).within(known ? 5e-3 : 0.04, 1e-3));
}

TEST_CASE("An old cut that can be read in several ways is left alone until somebody chooses", "[recut][links][readings]")
{
    // The bar was turned on the plate before the cut, so nothing says which end was cut off.
    const auto bar = [](double y1) { return box({ -30., 0., 0. }, { 30., y1, 12. }) - box({ -31., 0.5 * y1 - 3., 8. }, { 31., 0.5 * y1 + 3., 13. }); };
    Linked       p;
    ModelObject *whole = p.add("l_a", "a.stl", block());
    ModelObject *old   = p.add("l_b", "b.stl", bar(20.));
    old->instances[0]->set_rotation(Vec3d(0.3, 0.2, 2.1));
    const CR::Recipe none = p.project.recipe;
    const auto pieces     = p.cut(old, old->instance_bounding_box(0, true).center().x() + 6.);
    p.project.recipe      = none;
    for (ModelObject *o : pieces) {
        ModelVolume &v = *o->volumes[0];
        v.set_part_guid("");
        const auto inferred = CR::infer_view(v.mesh().its, bar(20.));
        REQUIRE(inferred);
        REQUIRE(inferred->readings.size() > 1);
        REQUIRE(CR::adopt_piece(p.project.recipe, v, *inferred, "b.stl").can_refresh);
    }
    const std::vector<CR::LinkUpdate> updates { p.update("l_a", "a.stl", block(42.)), p.update("l_b", "b.stl", bar(23.)) };
    const indexed_triangle_set        before = pieces[0]->volumes[0]->mesh().its;

    // Only the name says that these pieces are of the link. That is asked first.
    const auto named = p.plan(updates);
    REQUIRE(named[1].result.code == CR::SameName);
    REQUIRE(CR::answer_name(p.project.model, p.links, "l_b", named[1].by_name, true, p.project.recipe.journal));
    const auto asked = p.run(updates);
    CHECK(asked[1].status == LinkStatus::NeedsDecision);
    CHECK(asked[1].decision == "unsure");
    CHECK(asked[1].code == ""); // WhenUnsure::Apply is no dead end: the app asks for the reading then
    const auto r = p.run(updates, { WhenMoved::Stay, WhenUnsure::Apply });
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(same(whole->volumes[0]->mesh().its, moved(block(42.), -whole->volumes[0]->source.mesh_offset)));
    CHECK(r[1].status == LinkStatus::Declined);
    CHECK(r[1].code == CR::CutReadingUndecided);
    INFO(r[1].message);
    CHECK(r[1].message.find("It could be: cut at ") != std::string::npos);
    CHECK(same(pieces[0]->volumes[0]->mesh().its, before));
    CHECK(p.link(1)["applied"]["mid"] == "m1"); // still the old one, or the next check would find nothing to do

    // Somebody chooses.
    const CR::RefreshPlan plan = CR::plan_refresh(p.project.model, p.project.recipe, { { "b.stl", bar(23.) } });
    REQUIRE(CR::use_reading(p.project.recipe, plan, 1));
    const auto done = p.run({ updates[1] }, { WhenMoved::Stay, WhenUnsure::Apply });
    INFO(done[0].message);
    CHECK(done[0].status == LinkStatus::Updated);
    CHECK(p.link(1)["applied"]["mid"] == "m2");
}

TEST_CASE("link.json is a file of the project", "[recut][links]")
{
    const boost::filesystem::path folder = test_folder();
    {
        Model model;
        model.set_backup_path(folder.string());
        CHECK_FALSE(CR::read_link_file(model));
        REQUIRE(CR::write_link_file(model, std::string("one\n")));
        REQUIRE(CR::write_link_file(model, std::string("two\n")));
        CHECK(CR::read_link_file(model) == std::optional<std::string>("two\n"));
        CHECK(boost::filesystem::exists(folder / "Auxiliaries" / "Onshape" / "link.json"));
        CHECK(CR::write_link_file(model, {}));
        CHECK_FALSE(CR::read_link_file(model));
        CHECK(CR::write_link_file(model, {}));
    }
    boost::system::error_code ec;
    boost::filesystem::remove_all(folder, ec);
}

namespace {

// A project with a folder, one whole part and one that is cut, both with a link.
struct Stored
{
    boost::filesystem::path folder { test_folder() };
    Linked                  p;
    std::string             aux;

    Stored()
    {
        p.project.model.set_backup_path((folder / "project").string());
        aux = p.project.model.get_auxiliary_file_temp_path();
        std::string error;
        for (const char *name : { "a", "b" }) {
            ModelObject *object = p.add(std::string("l_") + name, std::string(name) + ".stl", block());
            object->volumes[0]->source.input_file = write(name, block());
            CR::note_opened(object->volumes[0]->source.input_file); // as an import does
            REQUIRE(CR::set_link(p.project.model, p.project.recipe.journal, p.links, entry(std::string("l_") + name, std::string(name) + ".stl").dump(), { p.project.model.objects.size() - 1 }, "p_1", error, aux));
            object->volumes[0]->source.input_file = std::string(name) + ".stl";
        }
        p.cut(p.project.model.objects[1]);
        store();
    }
    ~Stored() { boost::system::error_code ec; boost::filesystem::remove_all(folder, ec); }

    std::string write(const std::string &name, const indexed_triangle_set &mesh) const
    {
        const boost::filesystem::path path = folder / "disk" / (name + ".stl");
        boost::filesystem::create_directories(path.parent_path());
        REQUIRE(CR::write_solid(path.string(), mesh));
        return path.string();
    }
    void store()
    {
        REQUIRE(CR::save_recipe(p.project.model, p.project.recipe).ok);
        REQUIRE(CR::write_link_file(p.project.model, p.links));
    }
    // As the program does it: from the project's files and back into them.
    void update(double x)
    {
        Model &model = p.project.model;
        REQUIRE(CR::load_recipe(model, p.project.recipe) == CR::LoadStatus::Loaded);
        p.links = CR::read_link_file(model).value();
        // One with a new entry, which has a fingerprint of something else, and one without.
        const std::vector<CR::LinkUpdate> updates { { "l_a", write("a", block(x)), "" }, { "l_b", write("b", block(x)), entry("l_b", "b.stl", "m9").dump() } };
        std::set<ObjectID>                changed;
        const auto r = CR::apply_links(model, p.project.recipe, p.links, CR::plan_links(model, p.project.recipe, p.links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, aux), changed, aux);
        for (const CR::LinkResult &one : r) {
            INFO(one.message);
            CHECK(one.status == LinkStatus::Updated);
        }
        store();
    }
    std::set<std::string> files(const std::string &below) const
    {
        std::set<std::string> out;
        const auto            path = boost::filesystem::path(aux) / below;
        if (boost::filesystem::exists(path))
            for (const auto &f : boost::filesystem::directory_iterator(path))
                out.insert(f.path().filename().string());
        return out;
    }
    // All of the project that an update can change, with the ids, as a text to compare.
    std::string look()
    {
        Model &     model = p.project.model;
        std::string text  = CR::read_link_file(model).value_or("none");
        for (const auto &[key, value] : model.model_info->metadata_items)
            text += "\n" + key + " " + value;
        for (const ModelObject *o : model.objects) {
            text += "\n" + o->name + " " + std::to_string(o->id().id);
            for (const ModelVolume *v : o->volumes)
                text += "\n  " + v->name + " " + std::to_string(v->id().id) + " " + std::to_string(size_t(v->mesh_ptr())) + " " + v->part_guid();
        }
        for (const char *file : { "l_a.stl", "l_b.stl" })
            text += "\n" + CR::mesh_fingerprint(aux + "/" + CR::LinkSources + "/" + file).dump();
        return text;
    }
    indexed_triangle_set kept(const std::string &link) const { return CR::read_source((boost::filesystem::path(aux) / CR::LinkSources / (link + ".stl")).string()).value(); }
    void                 check(double x) const
    {
        INFO("size " << x);
        const json links = json::parse(CR::read_link_file(const_cast<Model &>(p.project.model)).value())["links"];
        for (size_t i = 0; i < 2; ++i)
        {
            const std::string name = std::string(i == 0 ? "l_a" : "l_b") + ".stl";
            CHECK(links[i]["applied"]["src_entry"] == "Auxiliaries/Onshape/src/" + name);
            // Of this mesh, not of an older one: with that, a change back to the older shape would not be noticed.
            const json fp = links[i]["applied"]["fp"];
            REQUIRE(fp.is_object());
            CHECK(fp == json(CR::mesh_fingerprint((boost::filesystem::path(aux) / CR::LinkSources / name).string())));
            CHECK(fp["bbox_max"][0].get<double>() - fp["bbox_min"][0].get<double>() == Approx(x));
        }
        CHECK(same(kept("l_a"), block(x)));
        CHECK(same(kept("l_b"), block(x)));
    }
};

} // namespace

TEST_CASE("A project keeps one mesh file for each link, and undo has the older ones", "[recut][links][store]")
{
    Stored s;
    Model &model = s.p.project.model;
    const std::set<std::string> both { "l_a.stl", "l_b.stl" };
    s.check(40.);

    // Snapshots before each change, as the program takes them.
    std::vector<std::shared_ptr<const CR::ProjectState>> undo;
    for (double x : { 44., 47., 50. }) {
        undo.push_back(CR::project_state(model));
        s.update(x);
        s.check(x);
        CHECK(s.files(CR::LinkSources) == both);
    }
    const auto redo = CR::project_state(model);
    CHECK(CR::project_state(model) == redo); // shared as long as nothing changes
    CHECK(s.files(".recut").size() == 4);

    // Saved: only what the present shapes were made from.
    CHECK(CR::remove_unneeded_files(model) == 3);
    CHECK(s.files(".recut").size() == 1);
    CHECK(s.files(CR::LinkSources) == both);
    CHECK(CR::remove_unneeded_files(model) == 0);
    CR::Recipe recipe;
    CHECK(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    s.check(50.);

    // Undo also after the project was saved, and redo.
    REQUIRE(CR::restore_project_state(model, undo[1].get()));
    s.check(44.);
    CHECK(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    CHECK(recipe.solids.size() == 2);
    REQUIRE(CR::restore_project_state(model, undo[0].get()));
    s.check(40.);
    REQUIRE(CR::restore_project_state(model, redo.get()));
    s.check(50.);
    CHECK(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    CHECK(recipe.solids.size() == 4);

    // Back to before there was any link.
    REQUIRE(CR::restore_project_state(model, nullptr));
    CHECK_FALSE(CR::read_link_file(model));
    CHECK(CR::remove_unneeded_files(model) == 6);
    CHECK_FALSE(CR::project_state(model));
    CHECK(s.files(CR::LinkSources).empty());
    REQUIRE(CR::restore_project_state(model, redo.get()));
    s.check(50.);
}

TEST_CASE("Undo asks the disk about the mesh files that are there, not about every version in the record", "[recut][links][store][count]")
{
    Stored     s;
    Model &    model = s.p.project.model;
    const auto in    = [&s](const std::string &id) { return boost::filesystem::path(s.aux) / CR::SidecarFolder / ("src-" + id + ".stl"); };
    const auto id_of = [](size_t i) {
        char out[40];
        std::snprintf(out, sizeof(out), "%032zx", i);
        return std::string(out);
    };
    // The files of older versions go when the project is saved, and the record keeps their names.
    const auto asked = [&](size_t versions) {
        CR::Journal journal = s.p.project.recipe.journal;
        auto &      all     = journal.solids[0].versions;
        for (size_t i = 0; i < versions; ++i)
            all.insert(all.end() - 1, { id_of(i), Vec3d::Zero() });
        model.model_info->metadata_items[CR::MetadataKey] = CR::to_json(journal);
        const size_t start = CR::files_asked();
        const auto   first = CR::project_state(model);
        const size_t then  = CR::files_asked();
        CHECK(CR::project_state(model) == first);
        CHECK(first->unread.empty());
        std::printf("%zu older versions: the disk is asked %zu times for the first state and %zu times for the next one\n", versions, then - start, CR::files_asked() - then);
        return CR::files_asked() - start;
    };
    const size_t few = asked(10);
    CHECK(asked(5000) == few);
    // A file that comes later is found, one that goes is missed, and what is no file cannot be read.
    const auto state = CR::project_state(model);
    const std::string name = std::string(CR::SidecarFolder) + "/src-" + id_of(7) + ".stl";
    CHECK(state->files.count(name) == 0);
    REQUIRE(CR::write_solid(in(id_of(7)).string(), block()));
    const auto later = CR::project_state(model);
    CHECK(later != state);
    CHECK(later->files.count(name) == 1);
    boost::filesystem::remove(in(id_of(7)));
    CHECK(CR::project_state(model)->files.count(name) == 0);
    boost::filesystem::create_directories(in(id_of(7)));
    CHECK(CR::project_state(model)->unread == std::set<std::string> { name });
    // Without the folder nothing is there.
    boost::filesystem::remove_all(in("x").parent_path());
    const auto none = CR::project_state(model);
    CHECK(none->unread.empty());
    CHECK(std::none_of(none->files.begin(), none->files.end(), [](const auto &file) { return file.first.find(CR::SidecarFolder) == 0; }));
}

TEST_CASE("An update that stops after the first part is taken back as a whole", "[recut][links][store]")
{
    // The undo stack belongs to the app. What it puts back is a copy of the model that keeps the ids, and the state.
    Stored     s;
    Model &    model = s.p.project.model;
    s.p.cut(model.objects[0], 30.); // both are cut
    s.store();
    const auto look  = [&s] { return s.look(); };
    const Model       kept(model);
    const auto        state  = CR::project_state(model);
    const std::string before = look();

    REQUIRE(CR::load_recipe(model, s.p.project.recipe) == CR::LoadStatus::Loaded);
    const std::string links = CR::read_link_file(model).value(), record = model.model_info->metadata_items.at(CR::MetadataKey);
    const auto        read  = [](const std::string &path) { return CR::read_source(path); };
    auto              plans = CR::plan_links(model, s.p.project.recipe, s.p.links, { { "l_b", s.write("b", block(44.)), "" }, { "l_a", s.write("a", block(44.)), "" } }, {}, read, s.aux);
    REQUIRE(plans.size() == 2);
    REQUIRE(plans[0].result.status == LinkStatus::Updated);
    REQUIRE(plans[1].has_refresh);
    plans[1].options.cancel = []() -> bool { throw std::runtime_error("stop"); };
    std::set<ObjectID> changed;
    CHECK_THROWS(CR::apply_links(model, s.p.project.recipe, s.p.links, plans, changed, s.aux));
    CHECK(s.p.links == links);
    s.p.links += "\n";
    s.store(); // more than can be in the project by then
    // Otherwise this tests nothing.
    CHECK(changed.size() == 2);
    CHECK(CR::read_link_file(model) != std::optional<std::string>(links));
    CHECK(model.model_info->metadata_items.at(CR::MetadataKey) != record);
    CHECK(look() != before);

    model = kept;
    CHECK(CR::restore_project_state(model, state.get()));
    CHECK(look() == before);
    s.check(40.);
    s.update(47.); // and the next update is a normal one
    s.check(47.);
}

TEST_CASE("When the links cannot be written after an update, the kept meshes are still those that the parts were made from", "[recut][links][store]")
{
    enum New { SameShape, Larger, Moved };
    const New  change = GENERATE(SameShape, Larger, Moved); // the first: another file with the same shape, so no part changes
    const auto mesh   = change == SameShape ? block() : change == Larger ? block(44.) : moved(block(), Vec3d(5., 0., 0.));
    INFO("change " << int(change));
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    const auto  bytes  = [&s](const std::string &name) { return *CR::read_bytes((boost::filesystem::path(s.aux) / CR::LinkSources / (name + ".stl")).string()); };
    const std::map<std::string, std::string> old { { "l_a", bytes("l_a") }, { "l_b", bytes("l_b") } };
    const auto        is_old = [&](const std::string &name) { return bytes(name) == old.at(name); }; // too long to print
    const std::string links  = CR::read_link_file(model).value();
    const auto        file   = [&s](const std::string &name, const indexed_triangle_set &mesh) {
        const std::string     path = s.write(name, mesh);
        boost::nowide::fstream out(path, std::ios::in | std::ios::out | std::ios::binary);
        out << "another title"; // other bytes, the same triangles
        return path;
    };
    const auto plan = [&](const indexed_triangle_set &now, const CR::UpdateAnswers &answers) {
        REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
        s.p.links = CR::read_link_file(model).value();
        const std::vector<CR::LinkUpdate> updates { { "l_a", file("a", now), entry("l_a", "a.stl", "m9").dump() }, { "l_b", file("b", now), entry("l_b", "b.stl", "m9").dump() } };
        return CR::plan_links(model, recipe, s.p.links, updates, answers, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    };
    CR::UpdateAnswers follow;
    follow.moved = CR::WhenMoved::Follow;

    const auto         state = CR::project_state(model);
    const auto         plans = plan(mesh, follow);
    const bool         undo  = CR::changes_model(plans); // then the program has an undo step, which takes back the meshes, too
    std::set<ObjectID> changed;
    REQUIRE(plans.size() == 2);
    REQUIRE(undo == (change != SameShape));
    for (const CR::LinkResult &r : CR::apply_links(model, recipe, s.p.links, plans, changed, s.aux))
        REQUIRE(r.status == (undo ? LinkStatus::Updated : LinkStatus::Unchanged));
    REQUIRE(CR::save_recipe(model, recipe).ok);
    const boost::filesystem::path blocked = boost::filesystem::path(s.aux) / "Onshape" / "link.json.part";
    boost::filesystem::create_directories(blocked / "x");
    REQUIRE_FALSE(CR::write_link_file(model, s.p.links));
    boost::filesystem::remove_all(blocked);
    REQUIRE(CR::read_link_file(model) == std::optional<std::string>(links));
    REQUIRE_FALSE(is_old("l_a")); // otherwise this tests nothing
    REQUIRE_FALSE(is_old("l_b"));
    if (!undo)
        CHECK(CR::restore_kept_meshes(model, state.get()));

    CHECK(is_old("l_a") == !undo);
    CHECK(is_old("l_b") == !undo);
    if (!undo)
        s.check(40.); // the links tell about the meshes that are there
    // The same update again: nobody is asked about a move that was made already.
    for (const CR::LinkPlan &p : plan(mesh, {})) {
        INFO(p.update.link << " " << p.result.message);
        CHECK(p.result.status == LinkStatus::Unchanged);
    }
    if (change == Moved) // and back again is a move
        for (const CR::LinkPlan &p : plan(block(), {})) {
            INFO(p.update.link << " " << p.result.message);
            CHECK(p.result.status == LinkStatus::NeedsDecision);
        }
    const bool here = is_old("l_a");
    CHECK(CR::restore_kept_meshes(model, nullptr)); // a project without any
    CHECK(is_old("l_a") == here);
}

TEST_CASE("A record of cuts from a newer version is told apart from a damaged one", "[recut][links][store]")
{
    Stored            s;
    Model &           model  = s.p.project.model;
    CR::Recipe        recipe;
    const std::string right  = model.model_info->metadata_items.at(CR::MetadataKey);
    const auto        status = [&](const std::string &record) {
        model.model_info->metadata_items[CR::MetadataKey] = record;
        return CR::load_recipe(model, recipe);
    };
    const auto        of_schema = [&right](const json &schema) {
        json record      = json::parse(right);
        record["schema"] = schema;
        return record.dump();
    };
    CHECK(status(right) == CR::LoadStatus::Loaded);
    CHECK_FALSE(CR::has_newer_record(model));
    for (const json &newer : { json(CR::Journal::CurrentSchema + 1), json(4000000000u), json(9000000000000000000ull) }) {
        INFO("schema " << newer.dump());
        CHECK(status(of_schema(newer)) == CR::LoadStatus::Unreadable);
        CHECK(CR::has_newer_record(model));
        CHECK(CR::has_newer_record(of_schema(newer)));
    }
    for (const std::string &damaged : { of_schema(0), of_schema(-1), of_schema("2"), of_schema(nullptr), right.substr(0, right.size() / 2), std::string("[2]"), std::string("2"), std::string("x") }) {
        INFO("record " << damaged.substr(0, 20));
        CHECK(status(damaged) == CR::LoadStatus::Unreadable);
        CHECK_FALSE(CR::has_newer_record(model));
        CHECK_FALSE(CR::has_newer_record(damaged));
    }
    // What the program tells the user to do. With a damaged record: the new file, cut again.
    ModelObject *added = s.p.project.import("c.stl", { block(50.) });
    added->volumes.front()->source.input_file = "c.stl";
    s.p.project.files["c.stl"]                = block(50.);
    const auto pieces = s.p.cut(added);
    REQUIRE(pieces.size() == 2);
    double volume = 0.;
    for (const ModelObject *piece : pieces)
        volume += CR::mesh_volume(piece->volumes.front()->mesh().its);
    CHECK(volume == Approx(CR::mesh_volume(block(50.))));
    // With one of a newer version: an app that knows it.
    CHECK(status(of_schema(CR::Journal::CurrentSchema)) == CR::LoadStatus::Loaded);
    CHECK_FALSE(CR::has_newer_record(model));
    s.update(44.);
    s.check(44.);
    // A project without a record.
    model.model_info->metadata_items.erase(CR::MetadataKey);
    CHECK_FALSE(CR::has_newer_record(model));
    model.model_info.reset();
    CHECK_FALSE(CR::has_newer_record(model));
}

// While it lives, the files for the new meshes of cut and split parts cannot be written.
struct NoNewRecord
{
    std::vector<boost::filesystem::path> blocked;
    NoNewRecord(const std::string &aux, const std::vector<CR::LinkPlan> &plans)
    {
        for (const CR::LinkPlan &plan : plans)
            for (const auto &solid : plan.refresh.solids) {
                blocked.push_back(boost::filesystem::path(aux) / CR::SidecarFolder / ("src-" + CR::content_id(solid.mesh) + ".stl.part"));
                boost::filesystem::create_directories(blocked.back() / "x");
            }
    }
    ~NoNewRecord()
    {
        boost::system::error_code ec;
        for (const auto &path : blocked)
            boost::filesystem::remove_all(path, ec);
    }
};
std::vector<CR::LinkPlan> plans_from_files(Stored &s, const std::vector<CR::LinkUpdate> &updates)
{
    REQUIRE(CR::load_recipe(s.p.project.model, s.p.project.recipe) == CR::LoadStatus::Loaded);
    s.p.links = CR::read_link_file(s.p.project.model).value();
    return CR::plan_links(s.p.project.model, s.p.project.recipe, s.p.links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
}
void check_not_stored(const CR::LinkResult &r)
{
    INFO(r.message);
    CHECK(r.status == LinkStatus::Failed);
    CHECK(r.code == "record-not-stored");
    const bool said = r.message == "The part was not updated. The record of cuts and splits could not be stored in the project. You can try again.";
    CHECK(said);
}

TEST_CASE("Cut parts are not updated when the record has no room for their new version", "[recut][links][store][full]")
{
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    const CR::Journal original = recipe.journal;
    almost_full(recipe.journal, 300);
    REQUIRE(CR::save_recipe(model, recipe).ok);
    const std::vector<CR::LinkUpdate> updates { { "l_b", s.write("b", block(44.)), "" }, { "l_a", s.write("a", block(44.)), "" } };
    const auto look = [&] {
        std::string out = model.model_info->metadata_items.at(CR::MetadataKey);
        for (const ModelObject *o : model.objects)
            if (o->is_cut())
                for (const ModelVolume *v : o->volumes)
                    out += " " + v->part_guid() + " " + CR::content_id(v->mesh().its);
        return out;
    };
    const std::string  before = look();
    std::set<ObjectID> changed;
    auto               results = CR::apply_links(model, recipe, s.p.links, plans_from_files(s, updates), changed, s.aux);
    INFO(results.at(0).message);
    CHECK(results.at(0).status == LinkStatus::Failed);
    CHECK(results.at(0).code == "record-full");
    CHECK(results.at(0).message == "The part was not updated. The record of cuts and splits in this project is full.");
    CHECK(results.at(1).status == LinkStatus::Updated); // in one piece, so it needs no record
    const bool as_before = look() == before;
    CHECK(as_before);
    // With room it is done.
    recipe.journal = original;
    REQUIRE(CR::save_recipe(model, recipe).ok);
    results = CR::apply_links(model, recipe, s.p.links, plans_from_files(s, { updates.front() }), changed, s.aux);
    CHECK(results.at(0).status == LinkStatus::Updated);
}

TEST_CASE("A cut part whose new record cannot be stored does not stop the next one", "[recut][links][store]")
{
    const int   stopped = GENERATE(0, 1);
    INFO("stopped " << stopped);
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    const auto  pair   = [](double x) { return block(x + 3.) + CR::translated(block(x + 7.), Vec3d(0., 60., 0.)); };
    REQUIRE(s.p.project.split(s.p.add("l_c", "c.stl", pair(40.))).size() == 2);
    s.store();
    const std::vector<CR::LinkUpdate> updates { { "l_b", s.write("b", block(44.)), "" }, { "l_c", s.write("c", pair(44.)), "" } };
    std::set<ObjectID>                changed;
    {
        auto              plans = plans_from_files(s, updates);
        CHECK(CR::is_stored(model, recipe.journal));
        const NoNewRecord blocked(s.aux, { plans[size_t(stopped)] });
        const auto        results = CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux);
        check_not_stored(results.at(size_t(stopped)));
        CHECK(results.at(size_t(1 - stopped)).status == LinkStatus::Updated);
    }
    // The record of what was done is in the project, and the caller has the same.
    CHECK(CR::is_stored(model, recipe.journal));
    s.store();
    const auto again = CR::apply_links(model, recipe, s.p.links, plans_from_files(s, updates), changed, s.aux);
    CHECK(again.at(size_t(stopped)).status == LinkStatus::Updated);
    CHECK(again.at(size_t(1 - stopped)).status == LinkStatus::Unchanged);
    CR::Journal other = recipe.journal;
    other.ops.pop_back();
    CHECK_FALSE(CR::is_stored(model, other));
}

TEST_CASE("Cut and split parts whose new record cannot be stored are not updated", "[recut][links][store]")
{
    const bool  whole = GENERATE(false, true); // a part in one piece is updated, too
    INFO("whole part " << whole);
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    const auto  pair   = [](double x) { return block(x + 3.) + CR::translated(block(x + 7.), Vec3d(0., 60., 0.)); }; // neither is like the other parts
    REQUIRE(s.p.project.split(s.p.add("l_c", "c.stl", pair(40.))).size() == 2);
    s.store();
    const auto updates = [&](double x) {
        std::vector<CR::LinkUpdate> out { { "l_b", s.write("b", block(x)), "" }, { "l_c", s.write("c", pair(x)), "" } };
        if (whole)
            out.push_back({ "l_a", s.write("a", block(x)), "" });
        return out;
    };
    const auto pieces = [&model] {
        std::vector<const TriangleMesh *> out;
        for (size_t i = 1; i < model.objects.size(); ++i)
            for (const ModelVolume *v : model.objects[i]->volumes)
                out.push_back(v->mesh_ptr());
        return out;
    };
    const auto        applied = [&](int link) { return json::parse(s.p.links)["links"][link]["applied"].dump(); };
    const auto        before  = pieces();
    const std::string known   = model.model_info->metadata_items.at(CR::MetadataKey), all = s.look();
    REQUIRE(before.size() == 4);
    std::set<ObjectID> changed;
    int                started = 0; // the undo step begins there
    {
        auto               plans = plans_from_files(s, updates(44.));
        const std::string  cut = applied(1), split = applied(2);
        const NoNewRecord  blocked(s.aux, plans);
        REQUIRE(blocked.blocked.size() == 2);
        const auto         results = CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux, [&started](const CR::LinkPlan &) { ++started; });
        check_not_stored(results.at(0));
        check_not_stored(results.at(1));
        if (whole)
            CHECK(results.at(2).status == LinkStatus::Updated);
        CHECK(applied(1) == cut); // so the next look finds the new version again
        CHECK(applied(2) == split);
    }
    CHECK(started == int(whole)); // so nothing can be undone when nothing was done
    CHECK(changed.size() == size_t(whole));
    CHECK(pieces() == before);
    const bool same_record = model.model_info->metadata_items.at(CR::MetadataKey) == known;
    CHECK(same_record);
    s.store(); // the rest of what the program does
    if (!whole) {
        const bool same_project = s.look() == all;
        CHECK(same_project);
    }
    // "You can try again.", and then a newer version.
    for (double x : { 44., 47. }) {
        INFO("size " << x);
        const auto last = pieces();
        for (const CR::LinkResult &r : CR::apply_links(model, recipe, s.p.links, plans_from_files(s, updates(x)), changed, s.aux)) {
            INFO(r.link << " " << r.message);
            CHECK(r.status == (r.link == "l_a" && x == 44. ? LinkStatus::Unchanged : LinkStatus::Updated));
        }
        s.store();
        const auto now = pieces();
        REQUIRE(now.size() == 4);
        for (size_t i = 0; i < 4; ++i)
            CHECK(now[i] != last[i]);
        CHECK(same(s.kept("l_b"), block(x)));
        CHECK(same(s.kept("l_c"), pair(x)));
    }
}

TEST_CASE("A link with a whole and a cut part is updated in all of them or in none", "[recut][links][store]")
{
    Stored       s;
    Model &      model = s.p.project.model;
    ModelObject *part  = s.p.add("l_d", "d.stl", block(50.));
    s.p.cut(model.add_object(*part));
    s.store();
    const auto look = [&] {
        std::string out;
        for (const CR::LinkedVolume &v : CR::find_link(model, s.p.project.recipe.journal, s.p.links, "l_d"))
            out += CR::content_id(model.objects[v.object]->volumes[v.volume]->mesh().its) + (v.piece ? " piece\n" : " whole\n");
        return out;
    };
    const std::string before = look(), links = CR::read_link_file(model).value();
    REQUIRE(std::count(before.begin(), before.end(), '\n') == 3);
    REQUIRE(before.find("whole") != std::string::npos);
    // The record cannot be stored, then the same again, and once more.
    for (const LinkStatus expected : { LinkStatus::Failed, LinkStatus::Updated, LinkStatus::Unchanged }) {
        INFO("expected " << int(expected));
        auto                       plans = plans_from_files(s, { { "l_d", s.write("d", block(54.)), "" } });
        std::set<ObjectID>         changed;
        std::optional<NoNewRecord> blocked;
        if (expected == LinkStatus::Failed) {
            blocked.emplace(s.aux, plans);
            REQUIRE(blocked->blocked.size() == 1);
        }
        const std::string    now = look();
        const CR::LinkResult r   = CR::apply_links(model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux).front();
        INFO(r.message);
        CHECK(r.status == expected);
        if (expected == LinkStatus::Updated) {
            CHECK(r.parts == 1);
            CHECK(r.pieces == 2);
            CHECK(changed.size() == 3);
        } else {
            CHECK(changed.empty());
            CHECK(look() == now);
        }
        if (expected == LinkStatus::Failed) {
            check_not_stored(r);
            const bool same_links = s.p.links == links; // with the old version, for all of its parts
            CHECK(same_links);
        }
        s.store();
    }
    CHECK(same(s.kept("l_d"), block(54.)));
}

TEST_CASE("Undo finds the project as it was before the first change of an update", "[recut][links][store]")
{
    Stored      s;
    Model &     model = s.p.project.model;
    const auto  bytes = [&s] { return *CR::read_bytes((boost::filesystem::path(s.aux) / CR::LinkSources / "l_a.stl").string()); };
    std::string file  = s.write("a", block());
    {
        boost::nowide::fstream out(file, std::ios::in | std::ios::out | std::ios::binary);
        out << "another title"; // other bytes, the same shape: the whole part is up to date, and its kept mesh is replaced
    }
    const std::string before = s.look(), old = bytes();
    auto              plans  = plans_from_files(s, { { "l_a", file, entry("l_a", "a.stl", "m9").dump() }, { "l_b", s.write("b", block(44.)), entry("l_b", "b.stl", "m9").dump() } });
    REQUIRE(plans.at(0).result.status == LinkStatus::Unchanged);
    REQUIRE(plans.at(1).has_refresh);
    std::unique_ptr<Model>                   kept;
    std::shared_ptr<const CR::ProjectState>  state;
    std::set<ObjectID>                       changed;
    const auto results = CR::apply_links(model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux, [&](const CR::LinkPlan &) {
        REQUIRE_FALSE(kept);
        kept  = std::make_unique<Model>(model);
        state = CR::project_state(model);
        const bool same_mesh = bytes() == old;
        CHECK(same_mesh);
    });
    REQUIRE(kept);
    REQUIRE(results.size() == 2); // in the order of the updates
    CHECK(results[0].link == "l_a");
    CHECK(results[0].status == LinkStatus::Unchanged);
    CHECK(results[1].link == "l_b");
    CHECK(results[1].status == LinkStatus::Updated);
    s.store();
    REQUIRE(bytes() != old); // otherwise this tests nothing
    REQUIRE(s.look() != before);
    model = *kept;
    CHECK(CR::restore_project_state(model, state.get()));
    const bool as_before = s.look() == before; // the parts, the record, the links and their meshes
    CHECK(as_before);
    const bool old_mesh = bytes() == old;
    CHECK(old_mesh);
    s.update(47.);
    s.check(47.);
}

TEST_CASE("An update that runs out of memory changes all parts of a link or none, and the next one does the rest", "[recut][links][store][memory]")
{
    struct Two : Stored // a link with a whole and a cut part
    {
        size_t started { 0 };
        Two()
        {
            ModelObject *part = p.add("l_d", "d.stl", block(50.));
            p.cut(p.project.model.add_object(*part));
            store();
        }
        std::vector<CR::LinkPlan> plan() { return plans_from_files(*this, { { "l_d", write("d", block(54.)), entry("l_d", "d.stl", "m54").dump() } }); }
        // Nothing: it stopped. Counts from the first piece on, when the whole part is prepared. `after`: from the undo step on.
        std::optional<LinkStatus> update(size_t fails_at = 0, bool after = false)
        {
            auto               plans = plan();
            std::set<ObjectID> changed;
            bool               begun               = false;
            plans.front().options.cancel           = [&] {
                if (!begun && !after)
                    Memory::start(fails_at);
                begun = true;
                return false;
            };
            std::optional<LinkStatus> out;
            started = 0;
            try {
                out = CR::apply_links(p.project.model, p.project.recipe, p.links, std::move(plans), changed, aux, [&](const CR::LinkPlan &) {
                    ++started;
                    if (after)
                        Memory::start(fails_at);
                }).front().status;
            } catch (const std::bad_alloc &) {
            }
            Memory::stop();
            return out;
        }
        std::string shapes() const
        {
            std::string out;
            for (const ModelObject *o : p.project.model.objects)
                for (const ModelVolume *v : o->volumes)
                    out += CR::content_id(v->mesh().its) + "\n";
            return out;
        }
        std::string look() const
        {
            std::string out = shapes() + p.project.model.model_info->metadata_items.at(CR::MetadataKey) + CR::to_json(p.project.recipe.journal) + p.links;
            for (const ModelObject *o : p.project.model.objects)
                for (const ModelVolume *v : o->volumes)
                    out += "\n" + std::to_string(v->id().id) + v->part_guid() + v->source.input_file;
            return out;
        }
    };
    std::string right;
    size_t      prepared = 0; // requests until the record is stored
    {
        Two  s;
        auto plans = s.plan();
        REQUIRE(plans.front().swaps.size() == 1);
        REQUIRE(plans.front().has_refresh);
        CR::Options options = plans.front().options;
        bool        begun   = false;
        options.cancel      = [&] {
            if (!begun)
                Memory::start();
            begun = true;
            return false;
        };
        CHECK_FALSE(CR::apply_refresh(s.p.project.model, s.p.project.recipe, plans.front().refresh, options, [&](const CR::Recipe &) { prepared = Memory::stop(); return false; }).ok);
        REQUIRE(s.update() == LinkStatus::Updated);
        CHECK(s.started == 1);
        right = s.shapes();
    }
    REQUIRE(prepared > 100);
    std::optional<Two> s;
    std::string        before;
    int                stops = 0, wrong = 0;
    for (size_t n = 1; n < prepared; n += std::max<size_t>(1, prepared / 60)) {
        if (!s)
            before = s.emplace().look();
        const auto r = s->update(n);
        if (r && *r != LinkStatus::Failed) { // some of what it calls goes on without the memory
            s.reset();
            continue;
        }
        ++stops;
        CHECK(s->started == 0); // so there is no undo step for nothing
        wrong += s->look() != before;
    }
    CHECK(wrong == 0);
    CHECK(stops > 20);

    // The first request after the undo step begins is one for the links. All parts are up to date then, and only the links
    // do not know it. The next update sees that and notes it.
    Two               late;
    const std::string links = late.p.links;
    CHECK_FALSE(late.update(1, true));
    CHECK(late.started == 1);
    const bool all_parts = late.shapes() == right, same_links = late.p.links == links;
    CHECK(all_parts);
    CHECK(same_links);
    CHECK(late.update() == LinkStatus::Unchanged);
    const bool still = late.shapes() == right;
    CHECK(still);
    late.store();
    CHECK(same(late.kept("l_d"), block(54.)));
}

// The parts have the new shape then, and so have the kept meshes. Only link.json is the old one.
TEST_CASE("When the links cannot be stored after an update, the next update still finds the parts", "[recut][links][store]")
{
    const bool lost = GENERATE(false, true); // the whole part does not know its centre any more, as after some saved projects
    const bool same = GENERATE(false, true); // the same update again, before a newer one
    INFO("centre lost " << lost << ", the same again " << same);
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    s.p.links          = CR::read_link_file(model).value();
    const auto  corner = [&model] {
        const ModelObject &o = *model.objects.front();
        return Vec3d(o.volumes.front()->mesh().transformed_bounding_box(o.instances.front()->get_matrix() * o.volumes.front()->get_matrix()).min);
    };
    const Vec3d before = corner();
    // With the whole new entry, as the page sends it.
    const std::vector<CR::LinkUpdate> updates { { "l_a", s.write("a", block(44.)), entry("l_a", "a.stl", "m44").dump() }, { "l_b", s.write("b", block(44.)), entry("l_b", "b.stl", "m44").dump() } };
    std::set<ObjectID>                changed;
    for (const CR::LinkResult &r : CR::apply_links(model, recipe, s.p.links, CR::plan_links(model, recipe, s.p.links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux), changed, s.aux))
        REQUIRE(r.status == LinkStatus::Updated);
    REQUIRE(CR::save_recipe(model, recipe).ok);
    const boost::filesystem::path blocked = boost::filesystem::path(s.aux) / "Onshape" / "link.json.part";
    boost::filesystem::create_directories(blocked / "x");
    REQUIRE_FALSE(CR::write_link_file(model, s.p.links));
    boost::filesystem::remove_all(blocked);
    if (lost)
        model.objects.front()->volumes.front()->source.mesh_offset = Vec3d::Zero();

    if (same) {
        REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
        s.p.links = CR::read_link_file(model).value();
        for (const CR::LinkResult &r : CR::apply_links(model, recipe, s.p.links, CR::plan_links(model, recipe, s.p.links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux), changed, s.aux)) {
            INFO(r.message);
            CHECK(r.status == LinkStatus::Unchanged);
        }
        s.store();
        s.check(44.);
    }
    s.update(47.);
    s.check(47.);
    CHECK((corner() - before).norm() < 1e-3); // the first corner of the part stays in its place
}

TEST_CASE("A new link is not written over link data that cannot be read", "[recut][links][store]")
{
    Stored                        s;
    Model &                       model   = s.p.project.model;
    const CR::Journal &           journal = s.p.project.recipe.journal;
    const boost::filesystem::path file    = boost::filesystem::path(s.aux) / "Onshape" / "link.json";
    const std::string             right   = CR::read_link_file(model).value();
    ModelObject *                 part    = s.p.project.import("c.stl", { block(30.) });
    part->volumes[0]->name                = "c.stl";
    const std::vector<size_t> objects { model.objects.size() - 1 };
    const std::string         text = entry("l_c", "c.stl").dump();
    const auto                ids  = [&model] { return model.model_info ? model.model_info->metadata_items : std::map<std::string, std::string>(); };
    const auto                had  = ids();
    std::string               error, links;
    SECTION("it is too long")
    {
        const std::string longer = right + std::string(CR::MaxJsonBytes, ' ');
        REQUIRE(CR::write_link_file(model, longer));
        CHECK_FALSE(CR::store_link(model, journal, text, objects, error));
        CHECK(error == "The link data of this project cannot be read.");
        CHECK(boost::filesystem::file_size(file) == longer.size());
        CHECK_FALSE(CR::read_links(model, links, error));
    }
    SECTION("it cannot be opened")
    {
        boost::filesystem::remove(file);
        boost::filesystem::create_directory(file);
        CHECK_FALSE(CR::store_link(model, journal, text, objects, error));
        CHECK(error == "The link data of this project cannot be read.");
        CHECK(boost::filesystem::is_directory(file));
        CHECK_FALSE(CR::read_links(model, links, error));
    }
    CHECK(ids() == had);
    // Later it can be read again, and then the others stay.
    boost::filesystem::remove(file);
    REQUIRE(CR::write_link_file(model, right));
    REQUIRE(CR::store_link(model, journal, text, objects, error));
    REQUIRE(CR::read_links(model, links, error));
    REQUIRE(json::parse(links)["links"].size() == 3);
    CHECK(json::parse(links)["links"][0] == json::parse(right)["links"][0]);
    CHECK(json::parse(links)["links"][1] == json::parse(right)["links"][1]);
}

TEST_CASE("An update with link data that cannot be read changes no part", "[recut][links][store]")
{
    Stored            s;
    Model &           model = s.p.project.model;
    const std::string right = CR::read_link_file(model).value();
    std::string       bad;
    bool              opened = true; // else the program stops before the first step below
    SECTION("damaged") { bad = right.substr(0, right.size() / 2); }
    SECTION("nested too deep")
    {
        const size_t many = size_t(CR::MaxJsonDepth) + 1;
        bad               = "{\"x\":" + std::string(many, '[') + std::string(many, ']') + "," + right.substr(right.find('{') + 1);
        REQUIRE(json::parse(bad)["links"].size() == 2); // apart from the depth it is right
    }
    SECTION("too long")
    {
        bad    = right + std::string(CR::MaxJsonBytes, ' ');
        opened = false;
    }
    REQUIRE(CR::write_link_file(model, bad));
    const std::string before = s.look();
    const auto        stored = s.files(CR::LinkSources), solids = s.files(".recut");

    // The steps of the program. Where it stops after the first one, the others must not change anything either.
    std::string links, error;
    CHECK(CR::read_links(model, links, error) == opened);
    CHECK(error == (opened ? "" : "The link data of this project cannot be read."));
    REQUIRE(CR::load_recipe(model, s.p.project.recipe) == CR::LoadStatus::Loaded);
    CR::Recipe &                      recipe = s.p.project.recipe;
    const CR::Journal                 known  = recipe.journal;
    const std::string                 had    = links;
    const std::vector<CR::LinkUpdate> updates { { "l_a", s.write("a", block(44.)), entry("l_a", "a.stl", "m9").dump() }, { "l_b", s.write("b", block(44.)), "" } };
    CHECK(CR::record_link_splits(model, recipe, links, updates, s.aux).empty());
    std::vector<CR::LinkPlan> plans = CR::plan_links(model, recipe, links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    CHECK_FALSE(CR::changes_model(plans));
    CHECK_FALSE(CR::stores_recipe(plans, known, recipe.journal));
    std::set<ObjectID> changed;
    const auto         results = CR::apply_links(model, recipe, links, std::move(plans), changed, s.aux);
    REQUIRE(results.size() == 2);
    for (const CR::LinkResult &r : results) {
        CHECK(r.status == LinkStatus::NotFound);
        CHECK(r.parts + r.pieces == 0);
    }
    CHECK(changed.empty());
    CHECK(links == had); // so the program does not write the file

    CHECK(s.look() == before);
    CHECK(s.files(CR::LinkSources) == stored);
    CHECK(s.files(".recut") == solids);
    boost::nowide::ifstream file((boost::filesystem::path(s.aux) / "Onshape" / "link.json").string(), std::ios::binary);
    const bool              same_file = std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>()) == bad;
    CHECK(same_file);
    // Once it can be read again, the update is a normal one.
    file.close();
    REQUIRE(CR::write_link_file(model, right));
    s.update(44.);
    s.check(44.);
}

TEST_CASE("A project can have 10000 links, and with more its link data cannot be read", "[recut][links][store]")
{
    // Warnings are logged, as in the app. Tests start with errors only.
    struct Level
    {
        const unsigned was = get_logging_level();
        Level() { set_logging_level(2); }
        ~Level() { set_logging_level(was); }
    } const level;
    Stored            s;
    Model &           model   = s.p.project.model;
    const CR::Journal journal = s.p.project.recipe.journal;
    json              data    = json::parse(CR::read_link_file(model).value());
    while (data["links"].size() < CR::MaxLinks) {
        const std::string number = std::to_string(data["links"].size());
        data["links"].push_back({ { "id", "x" + number }, { "mesh_file", "x" + number + ".stl" } });
    }
    ModelObject *part = s.p.project.import("c.stl", { block(30.) });
    part->volumes[0]->name = "c.stl";
    const std::vector<size_t>         objects { model.objects.size() - 1 };
    const std::vector<CR::LinkUpdate> updates { { "l_a", s.write("a", block(44.)), "" } };
    const CR::MeshReader              read = [](const std::string &path) { return CR::read_source(path); };
    std::string                       error;
    SECTION("as many as it can have")
    {
        const std::string text = data.dump();
        REQUIRE(CR::write_link_file(model, text));
        const LogText       log;
        const CR::LinkState state = CR::link_state(model, journal);
        CHECK(state.readable);
        const bool same = state.links == text; // too long to print
        CHECK(same);
        CHECK(state.without_part.size() == CR::MaxLinks - 2);
        CHECK(CR::plan_links(model, s.p.project.recipe, text, updates, {}, read, s.aux).front().result.status == LinkStatus::Updated);
        // One more would make all of them unreadable.
        CHECK_FALSE(CR::store_link(model, journal, entry("l_c", "c.stl").dump(), objects, error));
        CHECK(error == "A project cannot have more than 10000 links.");
        const bool same_after = CR::read_link_file(model) == text;
        CHECK(same_after);
        // A new entry for one of them is none more.
        CHECK(CR::store_link(model, journal, entry("x9999", "c.stl").dump(), objects, error));
        CHECK(CR::link_state(model, journal).without_part.size() == CR::MaxLinks - 3);
        CHECK_FALSE(log.has("The limit is"));
    }
    SECTION("one more")
    {
        data["links"].push_back({ { "id", "more" }, { "mesh_file", "more.stl" } });
        const std::string text = data.dump();
        REQUIRE(CR::write_link_file(model, text));
        const std::string before = s.look();
        const auto        stored = s.files(CR::LinkSources);
        const LogText log;
        for (int look = 0; look < 3; ++look) {
            const CR::LinkState state = CR::link_state(model, journal);
            CHECK_FALSE(state.readable);
            CHECK(state.links.empty());
            CHECK(state.without_part.empty());
        }
        const std::string said = log.text();
        CHECK(said.find("link.json has 10001 links. The limit is 10000") != std::string::npos);
        CHECK(said.find("The limit is") == said.rfind("The limit is")); // once, not at each look
        const CR::LinkResult result = CR::plan_links(model, s.p.project.recipe, text, updates, {}, read, s.aux).front().result;
        CHECK(result.status == LinkStatus::NotFound);
        CHECK(result.message == "The link data of this project cannot be read. No part was updated.");
        CHECK_FALSE(CR::store_link(model, journal, entry("l_c", "c.stl").dump(), objects, error));
        CHECK(error == "The link data of this project cannot be read.");
        CHECK(CR::remove_unneeded_files(model) == 0);
        CHECK(s.files(CR::LinkSources) == stored);
        const bool same_links = CR::read_link_file(model) == text, same = s.look() == before; // too long to print
        CHECK(same_links);
        CHECK(same);
    }
}

// Something of another program, so long that the shortest text of the project's links ends `left` bytes before the limit.
static std::string filled(json data, size_t left)
{
    data["other"] = "";
    data["other"] = std::string(CR::MaxJsonBytes - left - (data.dump().size() + 1), 'x');
    return data.dump() + "\n";
}

TEST_CASE("A link is stored only when the link data can be read again with it", "[recut][links][store]")
{
    Stored            s;
    Model &           model   = s.p.project.model;
    const CR::Journal journal = s.p.project.recipe.journal;
    json              data    = json::parse(CR::read_link_file(model).value()), fresh = entry("l_c", "c.stl");
    ModelObject *     part    = s.p.project.import("c.stl", { block(30.) });
    part->volumes[0]->name    = "c.stl";
    part->volumes[0]->ensure_part_guid();
    std::vector<size_t> objects { model.objects.size() - 1 };
    std::string         text;
    SECTION("it is almost too long") { text = filled(data, 100); }
    SECTION("it is almost too long, and the link is there already")
    {
        text                                         = filled(data, 100);
        fresh                                        = entry("l_a", "a.stl");
        fresh["note"]                                = std::string(200, 'n');
        objects                                      = { 0 };
        model.objects[0]->volumes[0]->source.input_file = s.write("a", block(44.));
        CR::note_opened(model.objects[0]->volumes[0]->source.input_file);
    }
    SECTION("the new link is as deep as a text can be")
    {
        const std::string deep(size_t(CR::MaxJsonDepth) - 1, '['), end(size_t(CR::MaxJsonDepth) - 1, ']');
        text           = data.dump(2);
        fresh["other"] = json::parse(deep + end);
        REQUIRE(CR::parse_json(fresh.dump()).is_object());
    }
    REQUIRE(CR::write_link_file(model, text));
    REQUIRE(CR::link_state(model, journal).readable);
    const std::string before = s.look();
    const auto        stored = s.files(CR::LinkSources);
    std::string       error;
    CHECK_FALSE(CR::store_link(model, journal, fresh.dump(), objects, error));
    CHECK(error == "This link was not stored. With it, the app could no longer read the link data of this project.");
    const bool same = s.look() == before; // too long to print
    CHECK(same);
    CHECK(s.files(CR::LinkSources) == stored);
    CHECK(CR::link_state(model, journal).readable);

    // With some room it is stored, and can be read again.
    data.erase("other");
    fresh.erase("other");
    REQUIRE(CR::write_link_file(model, filled(data, 10000)));
    CHECK(CR::store_link(model, journal, fresh.dump(), objects, error));
    const CR::LinkState state = CR::link_state(model, journal);
    CHECK(state.readable);
    CHECK(state.without_part.empty());
}

TEST_CASE("Link data that is too long with spaces is written without them", "[recut][links][store]")
{
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    json        data   = json::parse(CR::read_link_file(model).value());
    data["other"]      = std::vector<int>(3000000, 0);
    REQUIRE(data.dump().size() < CR::MaxJsonBytes / 2);
    REQUIRE(data.dump(2).size() > CR::MaxJsonBytes);
    REQUIRE(CR::write_link_file(model, data.dump()));
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    const auto lines = [](const std::string &text) { return std::count(text.begin(), text.end(), '\n'); };

    // An update.
    s.p.links = CR::read_link_file(model).value();
    std::set<ObjectID> changed;
    auto               plans = CR::plan_links(model, recipe, s.p.links, { { "l_a", s.write("a", block(44.)), entry("l_a", "a.stl", "m9").dump() } }, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    const CR::LinkResult done = CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux).front();
    CHECK(done.status == LinkStatus::Updated);
    CHECK(done.warnings.empty());
    CHECK(lines(s.p.links) == 1);
    s.store();
    CHECK(CR::link_state(model, recipe.journal).readable);
    CHECK(same(s.kept("l_a"), block(44.)));

    // A new link.
    ModelObject *part      = s.p.project.import("c.stl", { block(30.) });
    part->volumes[0]->name = "c.stl";
    part->volumes[0]->ensure_part_guid();
    std::string error;
    CHECK(CR::store_link(model, recipe.journal, entry("l_c", "c.stl").dump(), { model.objects.size() - 1 }, error));
    CHECK(error.empty());
    std::string text = CR::read_link_file(model).value();
    CHECK(lines(text) == 1);
    const CR::LinkState state = CR::link_state(model, recipe.journal);
    CHECK(state.readable);
    CHECK(state.without_part.empty());

    // With spaces again as soon as there is room for them.
    data = json::parse(text);
    data.erase("other");
    REQUIRE(CR::write_link_file(model, data.dump()));
    CHECK(CR::store_link(model, recipe.journal, entry("l_c", "c.stl", "m9").dump(), { model.objects.size() - 1 }, error));
    text = CR::read_link_file(model).value();
    CHECK(text == json::parse(text).dump(2) + "\n");
}

TEST_CASE("A new link gives no recorded id to a part that only looks like a piece while a link knows a part", "[recut][links][store][origins]")
{
    // b.stl was cut and its halves are gone. a.stl is linked, in one piece.
    const bool linked = GENERATE(true, false);
    INFO((linked ? "the linked part has its id" : "no part has an id that somebody knows"));
    Stored             s;
    Model &            model = s.p.project.model;
    Model              keep;
    const ModelVolume &half  = *keep.add_object(*model.objects.back())->volumes.front();
    while (model.objects.size() > 1)
        model.delete_object(model.objects.size() - 1);
    ModelObject *object = model.add_object();
    ModelVolume *alike  = object->add_volume(half);
    object->add_instance();
    alike->name = object->name = "thing";
    const std::string own = alike->ensure_part_guid(true);
    if (!linked)
        model.objects.front()->volumes.front()->ensure_part_guid(true);

    // As the program does it. The record is asked for before, and after a change of the links alone.
    const CR::Journal *journal = CR::journal_of(model);
    REQUIRE(journal);
    CHECK(CR::knows_a_part(model, *journal) == linked);
    const std::string links = CR::read_link_file(model).value();
    json              none  = json::parse(links);
    none["links"]           = json::array();
    REQUIRE(CR::write_link_file(model, none.dump()));
    REQUIRE(CR::journal_of(model));
    CHECK(CR::journal_of(model)->bound.empty());
    REQUIRE(CR::write_link_file(model, links));
    CHECK_FALSE(CR::journal_of(model)->bound.empty());

    ModelObject *part      = s.p.project.import("c.stl", { block(30.) });
    part->volumes[0]->name = "c.stl";
    std::string error;
    bool        lost       = false;
    REQUIRE(CR::store_link(model, *CR::journal_of(model), entry("l_c", "c.stl").dump(), { model.objects.size() - 1 }, error, &lost));
    CHECK(lost == !linked);
    CHECK(alike->part_guid() == own);
    // Without any known part the record takes over the id, and has done so together with the link.
    REQUIRE(CR::journal_of(model));
    CHECK(CR::piece_of(*CR::journal_of(model), *alike).found() == !linked);
}

TEST_CASE("An answer that changes no part is stored in the record and in the links, or in none of them", "[recut][links][store][answer]")
{
    const std::string fails = GENERATE(as<std::string> {}, "", "the record is full", "the record", "the links");
    const bool        both  = GENERATE(true, false); // else only the links change
    INFO("cannot be stored: " << fails << ", the record changes " << both);
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe  recipe = s.p.project.recipe;
    json        data   = json::parse(CR::read_link_file(model).value());
    data["links"][0]["bind"]["not_this"] = json::array({ "guid-of-another" });
    const std::string text = data.dump(2) + "\n", links = CR::read_link_file(model).value();
    const std::string record = model.model_info->metadata_items.at(CR::MetadataKey);
    if (both) {
        recipe.journal.ops[0].outputs[0].by_shape = true;
        if (fails == "the record is full")
            almost_full(recipe.journal, 0), recipe.journal.ops[0].outputs[0].object_name += "xx";
        if (fails == "the record") { // a mesh that is new, and no place for it
            const indexed_triangle_set mesh = CR::normalized(block(77.));
            recipe.solids[CR::content_id(mesh)] = mesh;
            recipe.journal.solids[0].versions.push_back({ CR::content_id(mesh), Vec3d::Zero() });
            boost::filesystem::create_directories(boost::filesystem::path(s.aux) / CR::SidecarFolder / ("src-" + CR::content_id(mesh) + ".stl.part") / "x");
        }
    }
    const boost::filesystem::path file = boost::filesystem::path(s.aux) / "Onshape" / "link.json";
    REQUIRE(boost::filesystem::exists(file));
    if (fails == "the links")
        boost::filesystem::create_directories(file.string() + ".part/x");
    int        begun = 0;
    const bool ok    = fails.empty() || (!both && fails != "the links");
    const CR::AnswerStored done = CR::store_answer(model, recipe, text, [&] {
        ++begun;
        // What an undo step keeps is the project as it was.
        CHECK(CR::read_link_file(model).value() == links);
        CHECK(model.model_info->metadata_items.at(CR::MetadataKey) == record);
    });
    CHECK(done.ok == ok);
    CHECK(begun == int(ok));
    CHECK(done.full == (both && fails == "the record is full"));
    CHECK(done.links == (fails == "the links"));
    CHECK(CR::read_link_file(model).value() == (ok ? text : links));
    const bool new_record = model.model_info->metadata_items.at(CR::MetadataKey) == CR::to_json(recipe.journal); // can be too long to print
    CHECK(new_record == (ok || !both));
    // The same again: nothing is left to do, so no step begins.
    if (ok) {
        CHECK(CR::store_answer(model, recipe, text, [&] { ++begun; }).ok);
        CHECK(begun == 1);
    }
}

TEST_CASE("A new mesh file that cannot be read to its end is not kept", "[recut][links][store]")
{
    Stored            s;
    Model &           model  = s.p.project.model;
    CR::Recipe &      recipe = s.p.project.recipe;
    const std::string file   = s.write("a", block(44.));
    const auto        read   = [](const std::string &path) { return CR::read_source(path); };
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    s.p.links  = CR::read_link_file(model).value();
    auto plans = CR::plan_links(model, recipe, s.p.links, { { "l_a", file, "" } }, {}, read, s.aux);
    REQUIRE(plans.front().result.status == LinkStatus::Updated);
    // On a Mac and on Linux a folder can be opened like a file, and then there is nothing to read.
    boost::filesystem::remove(file);
    boost::filesystem::create_directory(file);
    std::set<ObjectID> changed;
    CHECK(CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux).front().status == LinkStatus::Updated);
    CHECK(s.p.link(0)["applied"]["src_entry"].is_null());
    CHECK(s.p.link(0)["applied"]["fp"].is_null());
    CHECK(s.files(CR::LinkSources) == std::set<std::string> { "l_b.stl" });
}

TEST_CASE("An update that the link data has no room for changes nothing", "[recut][links][store]")
{
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    const json  data   = json::parse(CR::read_link_file(model).value());
    const bool  fresh  = GENERATE(true, false); // with a new entry, or the new mesh alone
    const bool  asks   = GENERATE(false, true); // the part moved in its file, which is a question otherwise
    INFO("with a new entry: " << fresh << " with a question: " << asks);
    std::vector<CR::LinkUpdate> updates;
    for (const std::string name : { "a", "b" })
        updates.push_back({ "l_" + name, s.write(name, asks ? CR::translated(block(), Vec3d(3., 0., 0.)) : block(44.)), fresh ? entry("l_" + name, name + ".stl", "m9").dump() : "" });
    const CR::MeshReader read = [](const std::string &path) { return CR::read_source(path); };
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    for (const CR::LinkPlan &plan : CR::plan_links(model, recipe, data.dump(), updates, {}, read, s.aux)) // with room
        CHECK(plan.result.status == (asks ? LinkStatus::NeedsDecision : LinkStatus::Updated));
    REQUIRE(CR::write_link_file(model, filled(data, 100)));
    s.p.links                = CR::read_link_file(model).value();
    const std::string before = s.p.links;
    std::set<ObjectID> changed;
    auto               plans = CR::plan_links(model, recipe, s.p.links, updates, {}, read, s.aux);
    CHECK_FALSE(CR::changes_model(plans)); // no undo step
    for (const CR::LinkResult &r : CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux)) {
        CHECK(r.status == LinkStatus::Failed);
        CHECK(r.message == "The part was not updated. Its new version might not fit into the link data of this project.");
        CHECK(r.parts + r.pieces == 0);
        CHECK(r.warnings.empty());
    }
    CHECK(changed.empty());
    const bool same_links = s.p.links == before; // too long to print
    CHECK(same_links);
    CHECK(same(s.kept("l_a"), block()));
    CHECK(same(s.kept("l_b"), block()));
}

TEST_CASE("An update that finds its room taken by the one before it changes nothing", "[recut][links][store]")
{
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    REQUIRE(CR::write_link_file(model, filled(json::parse(CR::read_link_file(model).value()), 60000)));
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    s.p.links = CR::read_link_file(model).value();
    std::vector<CR::LinkUpdate> updates;
    for (const std::string name : { "a", "b" }) {
        json fresh    = entry("l_" + name, name + ".stl", "m9");
        fresh["note"] = std::string(40000, 'n');
        updates.push_back({ "l_" + name, s.write(name, block(44.)), fresh.dump() });
    }
    auto plans = CR::plan_links(model, recipe, s.p.links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    REQUIRE(plans.size() == 2);
    for (const CR::LinkPlan &plan : plans)
        CHECK(plan.result.status == LinkStatus::Updated); // each alone has room
    std::set<ObjectID>       changed;
    std::vector<std::string> started;
    const auto               out = CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux, [&](const CR::LinkPlan &plan) {
        started.push_back(plan.update.link);
        CHECK(changed.empty());
    });
    CHECK(started == std::vector<std::string>{ "l_a" });
    CHECK(out[0].status == LinkStatus::Updated);
    CHECK(out[0].warnings.empty());
    CHECK(out[1].status == LinkStatus::Failed);
    CHECK(out[1].message == "The part was not updated. Its new version might not fit into the link data of this project.");
    CHECK(changed == std::set<ObjectID>{ model.objects[0]->id() });
    s.store();
    CHECK(CR::link_state(model, recipe.journal).readable);
    CHECK(same(s.kept("l_a"), block(44.)));
    CHECK(same(s.kept("l_b"), block()));
}

TEST_CASE("An entry that nobody could read in the link data is not taken in", "[recut][links][store]")
{
    Stored            s;
    Model &           model = s.p.project.model;
    json              deep  = entry("l_a", "a.stl", "m9");
    const std::string open(size_t(CR::MaxJsonDepth) - 1, '['), close(size_t(CR::MaxJsonDepth) - 1, ']');
    deep["other"] = json::parse(open + close);
    REQUIRE(CR::parse_json(deep.dump()).is_object()); // alone it can be read
    const std::string links = CR::read_link_file(model).value();
    const auto        plans = CR::plan_links(model, s.p.project.recipe, links, { { "l_a", s.write("a", block(44.)), deep.dump() }, { "l_b", s.write("b", block(44.)), "" } }, {},
                                             [](const std::string &path) { return CR::read_source(path); }, s.aux);
    CHECK(plans[0].result.status == LinkStatus::Failed);
    CHECK(plans[0].result.message == "The part was not updated. The link data of this project cannot take in its new version.");
    CHECK(plans[0].swaps.empty());
    CHECK(plans[1].result.status == LinkStatus::Updated); // the others go on
}

TEST_CASE("The room for an update is never thought larger than it is", "[recut][links][store]")
{
    // A copy of the part whose names take much more room in the link data than they have letters.
    int updated = 0, failed = 0;
    for (size_t left = 0; left <= 40000; left += 4000) {
        Stored       s;
        Model &      model  = s.p.project.model;
        ModelVolume &copy   = *model.add_object(*model.objects.front())->volumes.front();
        copy.name           = std::string(1500, '\x01');
        copy.set_part_guid(std::string(3000, '\x02'));
        REQUIRE(CR::write_link_file(model, filled(json::parse(s.p.links), left)));
        s.p.links = CR::read_link_file(model).value();
        std::set<ObjectID> changed;
        auto               plans = CR::plan_links(model, s.p.project.recipe, s.p.links, { { "l_a", s.write("a", block(44.)), entry("l_a", "a.stl", "m9").dump() } }, {},
                                                  [](const std::string &path) { return CR::read_source(path); }, s.aux);
        const CR::LinkResult r = CR::apply_links(model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux).front();
        INFO(left << " bytes left: " << r.message);
        CHECK(r.warnings.empty()); // it was noted, or nothing was changed
        CHECK(changed.size() == (r.status == LinkStatus::Updated ? 2 : 0));
        CHECK(CR::is_within_json_limits(s.p.links));
        ++(r.status == LinkStatus::Updated ? updated : failed);
    }
    CHECK(updated > 0);
    CHECK(failed > 0);
}

// The room is looked at before. This is for what that did not foresee.
TEST_CASE("An update that could not be noted says so, and leaves the link as it was", "[recut][links][store]")
{
    Stored      s;
    Model &     model  = s.p.project.model;
    CR::Recipe &recipe = s.p.project.recipe;
    const json  data   = json::parse(CR::read_link_file(model).value());
    REQUIRE(CR::write_link_file(model, filled(data, 100)));
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    s.p.links                = CR::read_link_file(model).value();
    const std::string before = s.p.links;
    std::vector<CR::LinkUpdate> updates;
    for (const std::string name : { "a", "b" }) {
        json fresh    = entry("l_" + name, name + ".stl", "m9");
        fresh["note"] = std::string(200, 'n');
        updates.push_back({ "l_" + name, s.write(name, block(44.)), fresh.dump() });
    }
    std::set<ObjectID> changed;
    auto               plans = CR::plan_links(model, recipe, data.dump(), updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    for (CR::LinkPlan &plan : plans)
        plan.grows = 0; // too small
    const auto results = CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux);
    REQUIRE(results.size() == 2);
    for (const CR::LinkResult &r : results) {
        CHECK(r.status == LinkStatus::Updated);
        CHECK(std::count(r.warnings.begin(), r.warnings.end(), "This update was not noted in the project. With it, the app could no longer read the link data of this project.") == 1);
    }
    CHECK(changed.size() == 3);
    const bool same_links = s.p.links == before; // too long to print
    CHECK(same_links);
    s.store();
    CHECK(CR::link_state(model, recipe.journal).readable);
    // The kept meshes are those that the links tell about.
    CHECK(same(s.kept("l_a"), block()));
    CHECK(same(s.kept("l_b"), block()));

    // Nothing changed for a part that is up to date, so nothing is said that sounds like it.
    REQUIRE(CR::write_link_file(model, data.dump()));
    s.p.links                 = filled(json::parse(CR::read_link_file(model).value()), 100);
    const std::string    full = s.p.links;
    std::set<ObjectID>   none;
    for (const CR::LinkResult &r : CR::apply_links(model, recipe, s.p.links, CR::plan_links(model, recipe, s.p.links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux), none, s.aux)) {
        CHECK(r.status == LinkStatus::Unchanged);
        // The page shows warnings, but not the message of a part that is up to date.
        CHECK(r.warnings == std::vector<std::string> { "The part already has the shape of the new version, but that version was not noted in the project. With it, the app could no longer read the link data of this project." });
    }
    CHECK(none.empty());
    const bool same_text = s.p.links == full; // too long to print
    CHECK(same_text);

    // With room again, the next update is a normal one.
    s.update(47.);
    s.check(47.);
    CHECK(CR::link_state(model, recipe.journal).without_part.empty());
}

TEST_CASE("Link data that cannot be read is told from that of a newer version", "[recut][links][store]")
{
    Stored                    s;
    Model &                   model = s.p.project.model;
    const std::string         right = CR::read_link_file(model).value();
    const std::string         deep  = std::string(size_t(CR::MaxJsonDepth) + 1, '[') + std::string(size_t(CR::MaxJsonDepth) + 1, ']');
    ModelObject *             part  = s.p.project.import("c.stl", { block(30.) });
    part->volumes[0]->name          = "c.stl";
    const std::vector<size_t> objects { model.objects.size() - 1 };
    const std::string         file = s.write("a", block(44.));
    // The same rows as for the page, in tests/onslicer/shell/test_link_file.cpp.
    const std::vector<std::pair<std::string, bool>> rows {
        { R"({"schema":"onslicer.link/2","links":[]})", true },
        { R"({"schema":"onslicer.link/10"})", true },
        { right.substr(0, right.size() / 2), false },
        { "{ broken", false },
        { "[]", false },
        { "{}", false },
        { R"({"links":[]})", false },
        { R"({"schema":2})", false },
        { R"({"schema":"onslicer.link/1","links":{}})", false },
        { R"({"schema":"onslicer.link/"})", false },
        { R"({"schema":"onslicer.link/0"})", false },
        { R"({"schema":"onslicer.link/2b"})", false },
        { R"({"schema":"other/2"})", false },
        { R"({"schema":"onslicer.link/2","links":)" + deep + "}", false },
    };
    for (const auto &[text, newer] : rows) {
        INFO(text.substr(0, 60));
        REQUIRE(CR::write_link_file(model, text));
        const auto  stored = s.files(CR::LinkSources);
        std::string links, error;
        REQUIRE(CR::read_links(model, links, error));
        const std::vector<CR::LinkPlan> plans = CR::plan_links(model, s.p.project.recipe, links, { { "l_a", file, "" } }, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
        REQUIRE(plans.size() == 1);
        CHECK(plans[0].result.status == LinkStatus::NotFound);
        CHECK(plans[0].result.message == (newer ? "This project has no links that this version can read." : "The link data of this project cannot be read. No part was updated."));
        CHECK_FALSE(CR::store_link(model, s.p.project.recipe.journal, entry("l_c", "c.stl").dump(), objects, error));
        CHECK(error == (newer ? "The links of this project were made by another version." : "The link data of this project cannot be read."));
        CHECK(CR::read_link_file(model).value_or("") == text);
        CHECK(s.files(CR::LinkSources) == stored);
    }
}

TEST_CASE("The first link of a project gives it an id", "[recut][links][store]")
{
    const boost::filesystem::path folder = test_folder();
    {
        Project project;
        Model & model = project.model;
        model.set_backup_path(folder.string());
        project.import("a.stl", { block() })->volumes[0]->name = "a.stl";
        std::string error, links;
        CHECK_FALSE(CR::store_link(model, {}, entry("l_a", "other.stl").dump(), { 7 }, error));
        CHECK_FALSE(CR::read_link_file(model));
        REQUIRE(CR::store_link(model, {}, entry("l_a", "a.stl").dump(), { 0 }, error));
        REQUIRE(CR::read_links(model, links, error));
        const std::string id = json::parse(links)["project_id"];
        CHECK(id.size() == 18);
        CHECK(id.substr(0, 2) == "p_");
        CHECK(model.model_info->metadata_items.at("OnslicerProjectId") == id);
    }
    boost::system::error_code ec;
    boost::filesystem::remove_all(folder, ec);
}

TEST_CASE("Undo keeps a mesh that could not be read at that time", "[recut][links][store]")
{
    Stored                        s;
    Model &                       model = s.p.project.model;
    const boost::filesystem::path kept  = boost::filesystem::path(s.aux) / CR::LinkSources / "l_a.stl", away = s.folder / "away.stl";
    const auto                    good  = CR::project_state(model);
    boost::filesystem::rename(kept, away);
    boost::filesystem::create_directory(kept);
    const auto state = CR::project_state(model);
    REQUIRE(state);
    CHECK(state->files.count(std::string(CR::LinkSources) + "/l_a.stl") == 0);
    boost::filesystem::remove(kept);
    boost::filesystem::rename(away, kept);

    CHECK_FALSE(CR::restore_project_state(model, state.get()));
    REQUIRE(boost::filesystem::is_regular_file(kept));
    s.check(40.);
    // The next step knows it again.
    const auto next = CR::project_state(model);
    REQUIRE(next);
    CHECK(next->files.size() == good->files.size());
    CHECK(CR::restore_project_state(model, next.get()));
    s.check(40.);
    // One that was not there is no failure.
    boost::filesystem::remove(kept);
    const auto without = CR::project_state(model);
    CHECK(CR::restore_project_state(model, good.get()));
    s.check(40.);
    CHECK(CR::restore_project_state(model, without.get()));
    CHECK_FALSE(boost::filesystem::exists(kept));
}

TEST_CASE("Undo says so when the mesh of another version stays", "[recut][links][store]")
{
    Stored                        s;
    Model &                       model = s.p.project.model;
    const boost::filesystem::path kept  = boost::filesystem::path(s.aux) / CR::LinkSources / "l_a.stl";
    boost::filesystem::remove(kept);
    const auto without = CR::project_state(model); // its links name a mesh that is not there
    REQUIRE(without);
    REQUIRE(without->unread.empty());
    // What cannot be removed on any system: a folder with something in it.
    REQUIRE(CR::write_bytes((kept / "file").string(), "x"));
    CHECK_FALSE(CR::restore_project_state(model, without.get()));
    CHECK(boost::filesystem::exists(kept / "file"));
    boost::filesystem::remove_all(kept);
    CHECK(CR::restore_project_state(model, without.get()));
}

TEST_CASE("Undo to an unknown state leaves the record and the links", "[recut][links][store]")
{
    Stored       s;
    Model &      model = s.p.project.model;
    const auto   now   = CR::project_state(model);
    REQUIRE(now);
    CR::ProjectState unknown;
    unknown.known = false;
    CHECK_FALSE(CR::restore_project_state(model, &unknown));
    CHECK(CR::project_state(model) == now);
    s.check(40.);
}

static double seconds(const std::function<void()> &work)
{
    const auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

TEST_CASE("A project with thousands of links takes no time for each pair of them", "[recut][links][store]")
{
    // The time must not grow with each pair of links.
    constexpr int Count = 6000;
    Stored        s;
    Model &       model = s.p.project.model;
    json          data  = json::parse(s.p.links);
    for (int i = 0; i < Count; ++i)
        data["links"].push_back({ { "id", "x" + std::to_string(i) } });
    REQUIRE(CR::write_link_file(model, data.dump()));
    // A computer may hold a file that was just written, so the first read is not measured.
    REQUIRE(CR::read_link_file(model));
    size_t        removed = 0, gone = 0;
    const double  saving  = seconds([&] { removed = CR::remove_unneeded_files(model); });
    const double  looking = seconds([&] { gone = CR::link_state(model, s.p.project.recipe.journal).without_part.size(); });
    std::printf("%d links: %.2f s before saving, %.2f s for a look, limit 5 s\n", Count, saving, looking);
    CHECK(removed == 0);
    CHECK(gone == size_t(Count));
    CHECK(saving < 5.);
    CHECK(looking < 5.);
    CHECK(s.files(CR::LinkSources) == std::set<std::string> { "l_a.stl", "l_b.stl" });
}

// The parts and links of a large project. `linked`: each link has its part, else each part has another name and another id
// than its link says.
static void add_parts(Stored &s, int count, bool linked)
{
    Model &      model = s.p.project.model;
    json         data  = json::parse(s.p.links);
    ModelVolume *first = nullptr;
    for (int i = 0; i < count; ++i) {
        const std::string number = std::to_string(i), file = "part" + number + ".stl", guid = "guid-of-part-" + number;
        ModelObject *     object = model.add_object();
        ModelVolume *     volume = first ? object->add_volume(*first) : object->add_volume(TriangleMesh(its_make_cube(5., 5., 5.)));
        if (!first)
            first = volume; // they share its mesh
        object->add_instance();
        object->name = volume->name = linked ? file : "other" + number;
        volume->set_part_guid(linked ? guid : "other-" + number);
        data["links"].push_back({ { "id", "x" + number }, { "mesh_file", file }, { "bind", { { "guids", { guid } } } } });
    }
    REQUIRE(CR::write_link_file(model, data.dump()));
}

TEST_CASE("An update of many links does not write all link data for each of them", "[recut][links][store]")
{
    constexpr int Count = 60;
    Stored        s;
    add_parts(s, Count, true);
    Model &     model = s.p.project.model;
    const json  data  = [&] {
        json out = json::parse(CR::read_link_file(model).value());
        for (int i = 0; i < 1000; ++i)
            out["links"][0]["other"].push_back(std::string(1000, 'x')); // of a link that is not updated
        return out;
    }();
    s.p.links = data.dump();
    std::vector<CR::LinkUpdate> updates;
    for (int i = 0; i < Count; ++i)
        updates.push_back({ "x" + std::to_string(i), s.write("part" + std::to_string(i), its_make_cube(6., 6., 6.)), "" });
    CR::UpdateAnswers answers;
    answers.moved = CR::WhenMoved::Follow;
    auto                              plans = CR::plan_links(model, s.p.project.recipe, s.p.links, updates, answers, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    std::set<ObjectID>                changed;
    const size_t                      before  = CR::link_text_written();
    const std::vector<CR::LinkResult> results = CR::apply_links(model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux);
    const size_t                      written = CR::link_text_written() - before;
    for (const CR::LinkResult &r : results) {
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.warnings.empty());
    }
    // The whole is written twice: for its length, and at the end. The rest are the entries.
    std::printf("%d updates wrote %.1f times the link data, limit 10\n", Count, double(written) / double(s.p.links.size()));
    CHECK(written >= s.p.links.size());
    CHECK(written < 10 * s.p.links.size()); // not once for each update
    // Each of them is noted all the same.
    const json now = json::parse(s.p.links);
    for (int i = 0; i < Count; ++i) {
        const std::string id = "x" + std::to_string(i);
        CHECK(now["links"][i + 2]["applied"]["fp"] == json(CR::mesh_fingerprint((boost::filesystem::path(s.aux) / CR::LinkSources / (id + ".stl")).string())));
        CHECK(now["links"][i + 2]["applied"]["src_entry"] == "Auxiliaries/Onshape/src/" + id + ".stl");
    }
    const bool same_rest = now["links"][0].value("other", json()) == data["links"][0]["other"]; // too long to print
    CHECK(same_rest);
}

TEST_CASE("Many updates look at the links and parts of a project together", "[recut][links][store][count]")
{
    constexpr int Parts = 60;
    struct Counts { size_t looks, known, read; };
    const auto now = [] { return Counts { CR::looked_at(), CR::links_known(), CR::links_read() }; };
    const bool cut = GENERATE(false, true), fresh = GENERATE(false, true);
    const auto run = [&](int updates_of) {
        Stored s;
        if (!cut) { // l_b goes, with its two pieces
            while (s.p.project.model.objects.size() > 1)
                s.p.project.model.delete_object(s.p.project.model.objects.back());
            s.p.project.recipe = {};
        }
        add_parts(s, Parts, true);
        Model &model = s.p.project.model;
        s.p.links    = CR::read_link_file(model).value();
        std::vector<CR::LinkUpdate> updates;
        for (int i = 0; i < updates_of; ++i)
            updates.push_back({ "x" + std::to_string(i), s.write("part" + std::to_string(i), its_make_cube(6., 6., 6.)), fresh ? entry("x" + std::to_string(i), "part" + std::to_string(i) + ".stl", "m2").dump() : "" });
        CR::UpdateAnswers answers;
        answers.moved        = CR::WhenMoved::Follow;
        const Counts before  = now();
        auto         plans   = CR::plan_links(model, s.p.project.recipe, s.p.links, updates, answers, [](const std::string &path) { return CR::read_source(path); }, s.aux);
        const Counts planned = now();
        std::set<ObjectID> changed;
        for (const CR::LinkResult &r : CR::apply_links(model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux)) {
            INFO(r.message);
            CHECK(r.status == LinkStatus::Updated);
        }
        const Counts done = now();
        std::printf("%s, %d updates of %d parts: %zu looks and %zu links to plan, read %zu times; %zu looks and %zu links to apply, read %zu times\n", cut ? "with a cut" : "without a cut", updates_of, Parts, planned.looks - before.looks,
                    planned.known - before.known, planned.read - before.read, done.looks - planned.looks, done.known - planned.known, done.read - planned.read);
        return std::make_pair(Counts { planned.looks - before.looks, planned.known - before.known, planned.read - before.read }, Counts { done.looks - planned.looks, done.known - planned.known, done.read - planned.read });
    };
    const auto one = run(1), many = run(Parts);
    CHECK(many.first.looks <= one.first.looks + 10 * Parts);
    CHECK(many.first.known == one.first.known);
    CHECK(many.first.read == one.first.read);
    CHECK(many.second.looks <= one.second.looks + 10 * Parts);
    CHECK(many.second.known <= one.second.known + 2 * Parts);
    CHECK(many.second.read == one.second.read);
}

TEST_CASE("Many updates in one call end as with a call for each", "[recut][links][store][mix]")
{
    // The same project twice: links with a part in one piece, with copies of it, with a cut or split part, without a known part,
    // and two links that have the same part.
    const int  seed = GENERATE(range(0, 12));
    const bool cuts = seed % 3 != 0;
    INFO("seed " << seed);
    std::vector<int> kept_apart; // how many were updated, to see that the test does something
    const auto run = [&](bool together) {
        std::mt19937 random(seed + 1);
        const auto   one_of = [&random](int n) { return int(random() % unsigned(n)); };
        Linked       p;
        const auto   shape = [](int i, double y) { return block(y) + box({ 100., 0., 0. }, { 110. + i, y, 20. }); };
        std::vector<CR::LinkUpdate> updates;
        constexpr int               Count = 9;
        for (int i = 0; i < Count; ++i) {
            const std::string id = "l_" + std::to_string(i), file = "part" + std::to_string(i) + ".stl";
            ModelObject *     object = p.add(id, file, shape(i, 40.));
            const int         kind   = one_of(6);
            for (int n = kind == 1 ? 1 + one_of(2) : 0; n > 0; --n) { // with the id, with another one, or with none; and perhaps another shape
                ModelVolume &copy = *p.project.model.add_object(*object)->volumes[0];
                if (const int guid = one_of(3); guid > 0)
                    copy.set_part_guid(guid == 1 ? "copy-" + std::to_string(i) + "-" + std::to_string(n) : "");
                if (one_of(3) == 0)
                    copy.set_mesh(TriangleMesh(block(33.)));
            }
            if (kind == 2 && cuts)
                p.cut(object);
            if (kind == 3 && cuts)
                p.project.split(object);
            json data = json::parse(p.links);
            json &bind = data["links"][i]["bind"];
            if (kind == 4) // nobody knows its part any more
                bind.erase("guids");
            if (kind == 5 && i > 0 && data["links"][i - 1]["bind"].contains("guids"))
                for (const json guid : data["links"][i - 1]["bind"]["guids"])
                    bind["guids"].push_back(guid);
            if (one_of(4) == 0)
                bind["not_this"] = { "copy-" + std::to_string(i) + "-1" };
            p.links = data.dump();
            // Some have the new shape already, and some get no entry.
            const double      now = one_of(5) == 0 ? 40. : 44.; // one after the other: compilers differ in the order of arguments
            const std::string mid = one_of(3) == 0 ? "" : "m2";
            updates.push_back(p.update(id, file, shape(i, now), mid));
        }
        CR::name_links(p.project.recipe.journal, p.links);
        std::vector<CR::LinkPlan> plans = p.plan(updates, { WhenMoved::Stay, WhenUnsure::Apply });
        std::stable_partition(plans.begin(), plans.end(), [](const CR::LinkPlan &plan) { return plan.result.status == LinkStatus::Updated; });
        std::vector<CR::LinkResult> results;
        if (together)
            results = CR::apply_links(p.project.model, p.project.recipe, p.links, plans, p.changed);
        else
            for (const CR::LinkPlan &plan : plans)
                results.push_back(CR::apply_links(p.project.model, p.project.recipe, p.links, { plan }, p.changed).front());
        std::string text;
        int         updated = 0;
        for (const CR::LinkResult &r : results) {
            updated += r.status == LinkStatus::Updated;
            text += r.link + " " + std::to_string(int(r.status)) + " " + r.code + " " + r.message + " " + std::to_string(r.parts) + "/" + std::to_string(r.pieces) + "\n";
            for (const std::string &w : r.warnings)
                text += "  " + w + "\n";
        }
        kept_apart.push_back(updated);
        for (const ModelObject *o : p.project.model.objects)
            for (const ModelVolume *v : o->volumes)
                text += v->name + " " + v->part_guid() + " " + v->source.input_file + " " + CR::content_id(v->mesh().its) + "\n";
        json links = json::parse(p.links);
        for (json &link : links["links"])
            link["applied"].erase("applied_at");
        text += links.dump(1) + "\n" + CR::to_json(p.project.recipe.journal);
        // Each run makes other ids: each gets a number.
        static const std::regex            uuid("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}");
        std::map<std::string, std::string> numbers;
        std::string                        out;
        auto                               from = text.cbegin();
        for (std::sregex_iterator it(text.begin(), text.end(), uuid), end; it != end; ++it) {
            out.append(from, (*it)[0].first);
            out += numbers.try_emplace(it->str(), "id-" + std::to_string(numbers.size())).first->second;
            from = (*it)[0].second;
        }
        return out.append(from, text.cend());
    };
    const std::string together = run(true), apart = run(false);
    CHECK(kept_apart[0] > 0);
    const size_t at = size_t(std::mismatch(together.begin(), together.end(), apart.begin(), apart.end()).first - together.begin());
    INFO("together: " << together.substr(at < 200 ? 0 : at - 200, 400));
    const bool same = together == apart; // too long to print
    CHECK(same);
}

TEST_CASE("A part that one update binds to its link is not bound to the link of the next one, too", "[recut][links][store]")
{
    // Two links with the same file name, and nothing says yet whose part it is.
    Stored s;
    add_parts(s, 1, true);
    Model &model = s.p.project.model;
    json   data  = json::parse(CR::read_link_file(model).value());
    data["links"].back().erase("bind");
    json second  = data["links"].back();
    second["id"] = "y0";
    data["links"].push_back(second);
    s.p.links = data.dump();
    const std::string                 file = s.write("part0", its_make_cube(6., 6., 6.));
    const std::vector<CR::LinkUpdate> updates { { "x0", file, "" }, { "y0", file, "" } };
    CR::UpdateAnswers                 answers;
    answers.moved = CR::WhenMoved::Follow;
    auto               plans = CR::plan_links(model, s.p.project.recipe, s.p.links, updates, answers, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    std::set<ObjectID> changed;
    CR::apply_links(model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux);
    const json now = json::parse(s.p.links)["links"];
    REQUIRE(now.size() == data["links"].size());
    const json empty = json::array(), part = json::array({ "guid-of-part-0" });
    CHECK(now[now.size() - 2].value("bind", json::object()).value("guids", empty) == part);
    CHECK(now[now.size() - 1].value("bind", json::object()).value("guids", empty) == empty);
}

TEST_CASE("What is kept free for the updates of one call does not add up", "[recut][links][store]")
{
    constexpr int Count = 12, Left = 40000;
    Stored        s;
    add_parts(s, Count, true);
    Model &       model = s.p.project.model;
    s.p.links           = filled(json::parse(CR::read_link_file(model).value()), Left);
    REQUIRE(CR::write_link_file(model, s.p.links));
    std::vector<CR::LinkUpdate> updates;
    for (int i = 0; i < Count; ++i)
        updates.push_back({ "x" + std::to_string(i), s.write("part" + std::to_string(i), its_make_cube(6., 6., 6.)), "" });
    CR::UpdateAnswers answers;
    answers.moved = CR::WhenMoved::Follow;
    auto      plans = CR::plan_links(model, s.p.project.recipe, s.p.links, updates, answers, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    long long all   = 0;
    for (const CR::LinkPlan &plan : plans) {
        INFO(plan.result.message);
        CHECK(plan.result.status == LinkStatus::Updated);
        all += plan.grows.value_or(0);
    }
    REQUIRE(all > Left);
    std::set<ObjectID> changed;
    for (const CR::LinkResult &r : CR::apply_links(model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux))
        CHECK(r.status == LinkStatus::Updated);
    CHECK(changed.size() == size_t(Count));
    CHECK(CR::is_within_json_limits(s.p.links));
}

// Where all parts from the object `first` on are, and all their corners, as they are stored.
static std::vector<double> corners(const Model &model, size_t first = 0)
{
    std::vector<double> out;
    const auto          add = [&out](const Transform3d &t) { out.insert(out.end(), t.data(), t.data() + 16); };
    for (size_t i = first; i < model.objects.size(); ++i) {
        for (const ModelInstance *instance : model.objects[i]->instances)
            add(instance->get_matrix());
        for (const ModelVolume *volume : model.objects[i]->volumes) {
            add(volume->get_matrix());
            for (const stl_vertex &v : volume->mesh().its.vertices)
                out.insert(out.end(), { v.x(), v.y(), v.z() });
        }
    }
    return out;
}

TEST_CASE("What the program does right before an update is not done for one that changes nothing", "[recut][links][store]")
{
    Stored s;
    Model &model = s.p.project.model;
    s.p.cut(model.objects[0], 30.); // both are cut
    s.store();
    REQUIRE(CR::load_recipe(model, s.p.project.recipe) == CR::LoadStatus::Loaded);
    s.p.links  = CR::read_link_file(model).value();
    auto plans = CR::plan_links(model, s.p.project.recipe, s.p.links, { { "l_b", s.write("b", block(44.)), "" }, { "l_a", s.write("a", block(44.)), "" } }, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    REQUIRE(plans.size() == 2);
    REQUIRE(plans[0].has_refresh);
    REQUIRE(plans[1].has_refresh);
    // The second one is planned again after the first one. With this file it is a question then.
    const bool refused = GENERATE(false, true);
    INFO("refused " << refused);
    REQUIRE(plans[1].entries.size() == 1);
    if (refused)
        plans[1].entries.front().mesh = CR::translated(block(44.), Vec3d(60., 0., 0.));
    // How the parts are before the first update, and after it: that one alone, on a copy.
    const auto before = corners(model), first = [&] {
        Model              copy(model);
        copy.set_backup_path((s.folder / "copy").string()); // its record is stored there
        CR::Recipe         recipe = s.p.project.recipe;
        std::string        links  = s.p.links;
        std::set<ObjectID> ignored;
        const auto         state = CR::project_state(model);
        REQUIRE(CR::apply_links(copy, recipe, links, { plans[0] }, ignored, s.aux).front().status == LinkStatus::Updated);
        REQUIRE(CR::restore_kept_meshes(model, state.get()));
        return corners(copy);
    }();
    const bool other = first != before; // all of these are too long to print
    REQUIRE(other);
    std::vector<std::string> started;
    std::set<ObjectID>       changed;
    const auto results = CR::apply_links(model, s.p.project.recipe, s.p.links, plans, changed, s.aux, [&](const CR::LinkPlan &plan) {
        started.push_back(plan.update.link);
        const bool untouched = corners(model) == (started.size() == 1 ? before : first);
        CHECK(untouched); // nothing of this update is changed yet
        CHECK_FALSE(plan.refresh.pieces.empty());
        for (const CR::PiecePlan &piece : plan.refresh.pieces) // the plan is one for the parts as they are now
            CHECK(std::any_of(model.objects.begin(), model.objects.end(), [&piece](const ModelObject *o) { return o->id() == piece.object_id; }));
    });
    REQUIRE(results.size() == 2);
    CHECK(results[0].status == LinkStatus::Updated);
    CHECK(results[1].status == (refused ? LinkStatus::Failed : LinkStatus::Updated));
    CHECK(started == (refused ? std::vector<std::string> { "l_b" } : std::vector<std::string> { "l_b", "l_a" }));
    CHECK(changed.size() == (refused ? 2u : 4u));
    const bool only_first = corners(model) == first;
    CHECK(only_first == refused);
}

TEST_CASE("An update whose part an update before it has changed leaves its pieces as they are", "[recut][links][store]")
{
    // Two links with the guid of one part. The program makes no such links, but a project can have them.
    Stored      s;
    Model &     model = s.p.project.model;
    json        data  = json::parse(CR::read_link_file(model).value());
    data["links"][1]["bind"]["guids"].push_back(model.objects[0]->volumes[0]->part_guid());
    s.p.links = data.dump();
    REQUIRE(CR::load_recipe(model, s.p.project.recipe) == CR::LoadStatus::Loaded);
    auto plans = CR::plan_links(model, s.p.project.recipe, s.p.links, { { "l_a", s.write("a", block(44.)), "" }, { "l_b", s.write("b", block(44.)), "" } }, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    REQUIRE(plans.size() == 2);
    for (const CR::LinkPlan &plan : plans) {
        INFO(plan.result.message);
        REQUIRE(plan.result.status == LinkStatus::Updated);
        REQUIRE(plan.swaps.size() == 1); // the same part
    }
    REQUIRE(plans[1].has_refresh);
    const auto pieces = [&model] {
        std::vector<ObjectID> out;
        for (size_t i = 1; i < model.objects.size(); ++i)
            out.push_back(model.objects[i]->volumes[0]->id());
        return out;
    };
    const auto         before = pieces();
    const auto         places = corners(model, 1); // the first object has the part of both links
    const std::string  record = CR::to_json(s.p.project.recipe.journal);
    std::set<ObjectID> changed;
    size_t             started = 0;
    const auto results = CR::apply_links(model, s.p.project.recipe, s.p.links, plans, changed, s.aux, [&started](const CR::LinkPlan &) { ++started; });
    REQUIRE(results.size() == 2);
    CHECK(results[0].status == LinkStatus::Updated);
    CHECK(results[1].status == LinkStatus::Failed);
    CHECK(results[1].message == "The part could not be updated.");
    CHECK(pieces() == before);
    const bool untouched = corners(model, 1) == places; // too long to print
    CHECK(untouched);
    CHECK(changed.size() == 1);
    CHECK(started == 1);
    const bool same_record = CR::to_json(s.p.project.recipe.journal) == record; // too long to print
    CHECK(same_record);
}

TEST_CASE("A look at all links looks at each part a few times, and not once for each link", "[recut][links][store]")
{
    // Counted, not timed: once for each link would be 160000 and more.
    constexpr int Count  = 400;
    const bool    linked = GENERATE(true, false);
    INFO((linked ? "each link has its part" : "no link has a part"));
    Stored        s;
    add_parts(s, Count, linked);
    Model &       model   = s.p.project.model;
    size_t        gone    = 0, before = CR::looked_at();
    gone                  = CR::link_state(model, s.p.project.recipe.journal).without_part.size();
    const size_t  looking = CR::looked_at() - before;
    before                = CR::looked_at();
    CR::remove_unneeded_files(model);
    const size_t  saving  = CR::looked_at() - before;
    std::printf("%d links and parts, %s: %zu look-ups for a look, %zu before saving, limit %d\n", Count, linked ? "each link with its part" : "no link with a part", looking, saving, 10 * Count);
    CHECK(gone == size_t(linked ? 0 : Count));
    CHECK(looking < 10 * Count);
    CHECK(saving < 10 * Count);
}

TEST_CASE("A file beside the project that no link has the name of is known without a look at the parts", "[recut][links][reload]")
{
    constexpr int     Count = 50;
    Stored            s;
    add_parts(s, Count, true);
    Model &           model   = s.p.project.model;
    const CR::Journal journal = s.p.project.recipe.journal;
    const std::string project = (s.folder / "p.3mf").string();
    const auto        asked   = [&](const std::string &file, const ModelObject *part) { return CR::whose_files(model, journal, project, { { (s.folder / file).string(), { part->volumes.front() } } }).front().linked; };
    const size_t      before  = CR::looked_at();
    for (int i = 0; i < Count; ++i)
        CHECK_FALSE(asked("other" + std::to_string(i) + ".stl", model.objects.back()));
    CHECK(CR::looked_at() == before);
    CHECK_FALSE(asked("a.stl", model.objects.front()));
    CHECK(asked("a.stl", model.objects.back()) == std::optional<std::string>("a.stl"));
    CHECK(CR::looked_at() > before);
}

TEST_CASE("Nobody can say whose file is beside the project when the link data cannot be read", "[recut][links][reload]")
{
    Stored            s;
    Model &           model   = s.p.project.model;
    const CR::Journal journal = s.p.project.recipe.journal;
    const std::string links   = CR::read_link_file(model).value(), project = (s.folder / "p.3mf").string();
    ModelObject *     part    = s.p.project.import("c.stl", { block(30.) });
    boost::filesystem::create_directories(s.folder / "away");
    for (const char *file : { "a.stl", "c.stl", "away/a.stl" })
        REQUIRE(CR::write_solid((s.folder / file).string(), block()));
    bool       known = false;
    const auto asked = [&](const std::string &file) {
        const CR::WhoseFile whose = CR::whose_files(model, journal, project, { { (s.folder / file).string(), { part->volumes.front() } } }).front();
        known                     = whose.known;
        return whose.linked.value_or("-");
    };
    CHECK(asked("a.stl") == "a.stl");
    CHECK(known);
    CHECK(asked("c.stl") == "-");
    CHECK(known);
    std::string text;
    SECTION("more links than it can have")
    {
        json data = json::parse(links);
        while (data["links"].size() <= CR::MaxLinks)
            data["links"].push_back({ { "id", "x" + std::to_string(data["links"].size()) } });
        text = data.dump();
    }
    SECTION("too long") { text = links + std::string(CR::MaxJsonBytes, ' '); }
    SECTION("damaged") { text = links.substr(0, links.size() / 2); }
    SECTION("of a newer version") { text = "{ \"schema\": \"onslicer.link/2\", \"links\": [] }"; }
    REQUIRE(CR::write_link_file(model, text));
    CHECK(asked("a.stl") == "-");
    CHECK_FALSE(known);
    CHECK(asked("c.stl") == "-");
    CHECK_FALSE(known);
    CHECK(asked("away/a.stl") == "-"); // the user knows a file that is not beside the project
    CHECK(known);
    CHECK(asked("p.3mf") == "-"); // the name that lettering and connectors have after a project was opened
    CHECK(known);
    REQUIRE(CR::write_link_file(model, {}));
    CHECK(asked("a.stl") == "-");
    CHECK(known); // a project without links
}

TEST_CASE("The links are read once for all files of a reload", "[recut][links][reload]")
{
    constexpr int     Count = 50;
    const bool        damaged = GENERATE(false, true);
    INFO("damaged " << damaged);
    Stored            s;
    add_parts(s, Count, true);
    Model &           model   = s.p.project.model;
    const CR::Journal journal = s.p.project.recipe.journal;
    const std::string project = (s.folder / "p.3mf").string();
    if (damaged)
        REQUIRE(CR::write_link_file(model, CR::read_link_file(model).value() + "}"));
    // Each part has the name of its link: that one is its own. The first one gets the files of the others, too.
    std::vector<CR::FileOfParts> files;
    std::vector<std::string>     expected;
    const ModelVolume *          first = model.objects[model.objects.size() - Count]->volumes.front();
    for (int i = 0; i < Count; ++i) {
        const ModelVolume *part = model.objects[model.objects.size() - Count + i]->volumes.front();
        const std::string  file = (s.folder / ("part" + std::to_string(i) + ".stl")).string();
        files.push_back({ file, { part } });
        files.push_back({ file, { first } });
        expected.push_back("-");
        expected.push_back(i == 0 ? "-" : part->name);
    }
    files.push_back({ (s.folder / "elsewhere" / "part1.stl").string(), { first } });
    files.push_back({ project, { first } });
    files.push_back({ (s.folder / "part1.stl").string(), {} });
    const auto   run  = [&](const std::vector<CR::FileOfParts> &of) { return CR::whose_files(model, journal, project, of); };
    size_t       read = CR::links_read(), looks = CR::looked_at();
    run({ files.front() });
    const size_t one = CR::looked_at() - looks;
    CHECK(CR::links_read() - read == 1);
    read  = CR::links_read();
    looks = CR::looked_at();
    const std::vector<CR::WhoseFile> whose = run(files);
    CHECK(CR::links_read() - read == 1);
    std::printf("%zu files, damaged %d: %zu look-ups, for one file %zu, limit %zu\n", files.size(), int(damaged), CR::looked_at() - looks, one, one + 10 * Count);
    CHECK(CR::looked_at() - looks <= one + 10 * Count);
    REQUIRE(whose.size() == files.size());
    for (size_t i = 0; i < files.size(); ++i) {
        INFO(files[i].path << ", " << i);
        const bool beside = i < expected.size();
        CHECK(whose[i].known == (!damaged || !beside));
        CHECK(whose[i].linked.value_or("-") == (damaged || !beside ? "-" : expected[i]));
    }
    // Nothing is read when no file is beside the project.
    read = CR::links_read();
    run({ files[files.size() - 3], files[files.size() - 2], files.back() });
    CHECK(CR::links_read() == read);
}

// Only measures. Run with "[.measure]".
TEST_CASE("How long a look takes in a project with a part for each link", "[.measure]")
{
    const bool linked = GENERATE(true, false);
    for (const int count : { 50, 200, 1000, 3000, 6000 }) {
        Stored s;
        add_parts(s, count, linked);
        Model &      model = s.p.project.model;
        size_t       gone  = 0;
        const auto   look  = [&] { gone = CR::link_state(model, s.p.project.recipe.journal).without_part.size(); };
        const double once  = seconds(look), again = seconds(look), saving = seconds([&] { CR::remove_unneeded_files(model); });
        std::printf("%d links, %d parts, %s: %.3f s for the first look, %.3f s for the next one, %.3f s before saving\n", count, count, linked ? "each link with its part" : "no link with a part", once, again, saving);
        std::fflush(stdout);
        CHECK(gone == size_t(linked ? 0 : count));
        if (once > 30.)
            break; // four times as long for twice the count
    }
}

TEST_CASE("A saved project loses no mesh that something still needs", "[recut][links][store]")
{
    Stored s;
    Model &model = s.p.project.model;
    SECTION("a piece that still has the shape of an older version")
    {
        const Model before = model;
        s.update(44.);
        // Undone by a program that knows nothing about the record: the pieces are older than the record.
        model.delete_object(size_t(2));
        model.delete_object(size_t(1));
        for (size_t i : { 1, 2 })
            model.add_object(*before.objects[i]);
        CHECK(CR::remove_unneeded_files(model) == 0);
        CHECK(s.files(".recut").size() == 2);
    }
    SECTION("link.json or the record is from a newer version")
    {
        s.update(44.);
        REQUIRE(CR::write_link_file(model, std::string("{\"schema\": \"onslicer.link/2\"}")));
        model.model_info->metadata_items[CR::MetadataKey] = "{\"schema\":99}";
        CHECK(CR::remove_unneeded_files(model) == 0);
    }
    SECTION("other files in the project are not ours")
    {
        const std::string other = (boost::filesystem::path(s.aux) / "Onshape" / "notes.txt").string();
        REQUIRE(CR::write_bytes(other, "x"));
        json links = json::parse(s.p.links);
        links["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/../notes.txt";
        REQUIRE(CR::write_link_file(model, links.dump()));
        CHECK(CR::project_state(model)->files.count("Onshape/src/../notes.txt") == 0);
        CHECK(CR::remove_unneeded_files(model) == 1); // l_a.stl has no name any more
        CHECK(boost::filesystem::exists(other));
    }
    SECTION("the mesh file of a part without a link, which onslicer-cli stores by name")
    {
        ModelObject *free = s.p.project.import("Free.stl", { block(30.) });
        free->volumes[0]->name = "some name";
        free->volumes[0]->source.input_file = "/somewhere/Free.stl";
        ModelObject *named = s.p.project.import("named", { block(31.) });
        named->volumes[0]->name = "named.stl";
        named->volumes[0]->source.input_file.clear();
        // a.stl is the mesh file of a link, whose own copy is l_a.stl.
        for (const char *name : { "free.stl", "named.stl", "a.stl", "gone.stl", "l_a.0123456789abcdef.stl" })
            REQUIRE(CR::write_bytes((boost::filesystem::path(s.aux) / CR::LinkSources / name).string(), "x"));
        CHECK(CR::remove_unneeded_files(model) == 3);
        CHECK(s.files(CR::LinkSources) == std::set<std::string>{ "l_a.stl", "l_b.stl", "free.stl", "named.stl" });
        // Deleted, saved, and the deletion undone.
        const auto before = CR::project_state(model);
        CHECK(before->files.count("Onshape/src/free.stl") == 1);
        const Model kept_model = model;
        model.delete_object(free);
        CHECK(CR::remove_unneeded_files(model) == 1);
        model = kept_model;
        REQUIRE(CR::restore_project_state(model, before.get()));
        CHECK(s.files(CR::LinkSources) == std::set<std::string>{ "l_a.stl", "l_b.stl", "free.stl", "named.stl" });
        // Without any link nothing is known about links, but the parts are still there.
        REQUIRE(CR::write_link_file(model, {}));
        CR::remove_unneeded_files(model);
        CHECK(s.files(CR::LinkSources) == std::set<std::string>{ "free.stl", "named.stl" });
    }
    SECTION("the mesh of an undone version was missing")
    {
        boost::filesystem::remove(boost::filesystem::path(s.aux) / CR::LinkSources / "l_a.stl");
        const auto state = CR::project_state(model);
        s.update(44.);
        REQUIRE(CR::restore_project_state(model, state.get()));
        CHECK(s.files(CR::LinkSources) == std::set<std::string>{ "l_b.stl" });
    }
}

TEST_CASE("The mesh file of a part without a link stays when the part was cut", "[recut][links][store]")
{
    // A piece knows neither the name nor the file of its part. The record of cuts does.
    Stored       s;
    Model &      model  = s.p.project.model;
    ModelObject *object = s.p.project.import("Own.stl", { block(30.) });
    object->volumes[0]->name = object->volumes[0]->source.input_file = "Own.stl";
    s.p.project.files["Own.stl"] = block(30.);
    s.p.cut(object, 20.);
    for (ModelObject *o : model.objects)
        for (ModelVolume *v : o->volumes)
            if (v->name == "Own.stl") {
                v->name = "renamed";
                v->source.input_file.clear();
            }
    s.store();
    const auto file = boost::filesystem::path(s.aux) / CR::LinkSources / "own.stl", other = file.parent_path() / "other.stl";
    for (const auto &f : { file, other })
        REQUIRE(CR::write_solid(f.string(), block()));
    CR::remove_unneeded_files(model);
    CHECK(boost::filesystem::exists(file));
    CHECK_FALSE(boost::filesystem::exists(other));
}

TEST_CASE("The stored mesh file proves where a part was", "[recut][links][store]")
{
    Stored s;
    // The project has a wrong center everywhere.
    s.p.project.model.objects[0]->volumes[0]->source.mesh_offset = Vec3d(3., 3., 3.);
    s.update(48.);
    CHECK(same(in_world(*s.p.project.model.objects[0]), block(48.)));
}

TEST_CASE("A linked part that was split into its bodies", "[recut][links][split]")
{
    auto bodies = [](double z, double r) { return box({ 0., 0., 0. }, { 20., 30., z }) + moved(its_make_cylinder(r, 35., PI / 24.), Vec3d(60., 12., 0.)); };
    Linked       p;
    ModelObject *object = p.add("l_a", "a.stl", bodies(20., 6.));
    const CR::SourceFiles all = p.project.files;
    REQUIRE(p.project.split(object).size() == 2);
    REQUIRE(p.project.recorded.can_refresh);
    const auto found = CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_a");
    REQUIRE(found.size() == 2);
    CHECK(found[0].piece);

    auto r = p.run({ p.update("l_a", "a.stl", bodies(26., 7.)) });
    REQUIRE(r.size() == 1);
    INFO(r[0].message);
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(r[0].pieces == 2);
    CHECK(p.volume() == Approx(CR::mesh_volume(bodies(26., 7.))).epsilon(1e-4));
    CHECK(p.link(0)["bind"]["pieces"].size() == 2);

    // A new body becomes a part. The program has to hear of the object even when nothing else changed.
    const auto more = bodies(26., 7.) + box({ 100., 0., 0. }, { 110., 10., 10. });
    r               = p.run({ p.update("l_a", "a.stl", more) });
    INFO(r[0].message);
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(object->volumes.size() == 3);
    CHECK(p.changed == std::set<ObjectID> { object->id() });
    CHECK(p.volume() == Approx(CR::mesh_volume(more)).epsilon(1e-4));
    CHECK(CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_a").size() == 3);
}

namespace {

// A linked part of three bodies, split by a program that keeps no record, then saved and opened.
struct SplitElsewhere : Stored
{
    enum class How { Parts, Objects, OldObjects };
    Model &                    model;
    std::vector<ModelVolume *> parts;

    static indexed_triangle_set three(double h, double foot = 20.) { return box({ 0., 0., 0. }, { 60., 40., h }) + box({ 70., 0., 0. }, { 90., foot, 30. }) + box({ 70., 30., 0. }, { 82., 40., 9. }); }

    explicit SplitElsewhere(How how, const indexed_triangle_set &mesh = three(20.)) : model(p.project.model)
    {
        ModelObject *object = p.add("l_c", "c.stl", mesh);
        std::string  error;
        object->volumes[0]->source.input_file = write("c", mesh);
        CR::note_opened(object->volumes[0]->source.input_file);
        REQUIRE(CR::set_link(model, p.project.recipe.journal, p.links, entry("l_c", "c.stl").dump(), { model.objects.size() - 1 }, "p_1", error, aux));
        if (how != How::OldObjects) // before 1.10 the program did not split to parts first, and the parts kept the name
            object->volumes[0]->split(16, 1.f);
        if (how != How::Parts) {
            ModelObjectPtrs made;
            object->split(&made); // adds them to the model
            model.delete_object(object);
        }
        for (ModelObject *o : model.objects)
            for (ModelVolume *v : o->volumes)
                if (v->name.rfind("c.stl", 0) == 0) {
                    v->source            = ModelVolume::Source();
                    v->source.input_file = "old.3mf";
                    v->set_part_guid("");
                    parts.push_back(v);
                }
        REQUIRE(parts.size() == 3);
        CHECK(parts[2]->name == (how == How::OldObjects ? "c.stl" : "c.stl_3"));
        store();
    }
    CR::LinkResult update(const indexed_triangle_set &mesh, const std::string &folder = {}, const std::string &fresh = {}, const std::vector<CR::LinkUpdate> &more = {})
    {
        std::set<ObjectID>                changed;
        std::vector<CR::LinkUpdate>       updates { { "l_c", write("c", mesh), fresh, old_file, body_is_same } };
        updates.insert(updates.end(), more.begin(), more.end());
        CR::UpdateAnswers                 answers;
        answers.unsure = unsure;
        CR::Recipe                        recipe = p.project.recipe;
        const std::vector<ModelVolume *>  marked = CR::record_link_splits(model, recipe, p.links, updates, folder.empty() ? aux : folder);
        std::vector<CR::LinkPlan>         plans  = CR::plan_links(model, recipe, p.links, updates, answers, [](const std::string &path) { return CR::read_source(path); }, folder.empty() ? aux : folder);
        // As the program does it.
        const bool stores = CR::stores_recipe(plans, p.project.recipe.journal, recipe.journal);
        if (!stores) {
            recipe = p.project.recipe;
            for (ModelVolume *v : marked)
                v->set_part_guid("");
        }
        results          = CR::apply_links(model, recipe, p.links, std::move(plans), changed, aux);
        p.project.recipe = recipe;
        return results.front();
    }
    std::vector<CR::LinkResult> results;
    std::string                 old_file;
    CR::WhenUnsure              unsure { CR::WhenUnsure::Ask };
    bool                        body_is_same { false };
    std::string state() const
    {
        std::string out = p.links + CR::to_json(p.project.recipe.journal);
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                out += v->name + " " + v->part_guid() + " " + CR::content_id(v->mesh().its) + "\n";
        return out;
    }
};
double height(const ModelVolume &v) { return v.mesh().bounding_box().size().z(); }

} // namespace

TEST_CASE("Parts that were split without a record are updated again when their first record could not be stored", "[recut][links][split][store]")
{
    const auto how   = GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects);
    const bool fresh = GENERATE(false, true); // with a new entry, as the page sends it
    const bool again = GENERATE(true, false); // the same version once more, before a newer one
    INFO("way " << int(how) << ", new entry " << fresh << ", the same version again " << again);
    SplitElsewhere s(how);
    const auto     update = [&](double h) { return s.update(SplitElsewhere::three(h), {}, fresh ? entry("l_c", "c.stl", "m" + std::to_string(int(h))).dump() : ""); };
    const CR::Recipe none = s.p.project.recipe; // knows another part only
    CHECK(update(24.).status == LinkStatus::Updated);
    REQUIRE(s.p.project.recipe.journal.solids.size() == none.journal.solids.size() + 1);
    s.p.project.recipe = none; // it could not be stored
    if (again)
        CHECK(update(24.).status == LinkStatus::Unchanged);
    for (double h : { 27., 30. }) {
        const CR::LinkResult r = update(h);
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(height(*s.parts[0]) == Approx(h));
        CHECK(CR::find_pieces(s.p.project.recipe.journal, { s.parts[0], s.parts[1], s.parts[2] }).volumes.size() == 3);
    }
}

TEST_CASE("A linked part that was split without a record is updated", "[recut][links][split]")
{
    const auto how = GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects, SplitElsewhere::How::OldObjects);
    INFO("way " << int(how));
    SplitElsewhere s(how);

    SECTION("each part gets its own body")
    {
        const std::string before = s.state();
        CHECK(s.update(SplitElsewhere::three(20.)).status == LinkStatus::Unchanged);
        CHECK(s.state() == before);
        const CR::LinkResult r = s.update(SplitElsewhere::three(24.));
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.parts == 0);
        CHECK(r.pieces == 3);
        CHECK(height(*s.parts[0]) == Approx(24.));
        CHECK(height(*s.parts[1]) == Approx(30.));
        CHECK(height(*s.parts[2]) == Approx(9.));
        // From now on it is recorded.
        CHECK(CR::find_link(s.model, s.p.project.recipe.journal, s.p.links, "l_c").size() == 3);
        CHECK(s.update(SplitElsewhere::three(26.)).status == LinkStatus::Updated);
        CHECK(height(*s.parts[0]) == Approx(26.));
        for (const ModelVolume *v : s.parts)
            CHECK(v->mesh().its.indices.size() == 12);
    }
    SECTION("a body that the user deleted does not come back")
    {
        if (how == SplitElsewhere::How::Parts)
            s.parts[2]->get_object()->delete_volume(2);
        else
            s.model.delete_object(s.parts[2]->get_object());
        s.parts.pop_back();
        size_t volumes = 0, after = 0;
        for (const ModelObject *o : s.model.objects)
            volumes += o->volumes.size();
        const CR::LinkResult r = s.update(SplitElsewhere::three(24.));
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.pieces == 2);
        CHECK(height(*s.parts[0]) == Approx(24.));
        for (const ModelObject *o : s.model.objects)
            after += o->volumes.size();
        CHECK(after == volumes);
    }
    SECTION("a part that is no body of the kept mesh")
    {
        s.parts[1]->set_mesh(box({ -10., -10., -15. }, { 10., 9., 15. }));
        s.parts[1]->get_object()->name = how == SplitElsewhere::How::Parts ? "c.stl" : "c.stl_2";
        const std::string    before = s.state();
        const CR::LinkResult r      = s.update(SplitElsewhere::three(24.));
        INFO(r.message);
        CHECK(r.status == LinkStatus::Refused);
        CHECK(r.code == CR::SplitNotRecorded);
        CHECK(r.message.find("c.stl_2: The project has no record of how this part was split. It is not a part of the old c.stl that this project keeps. Right-click it, choose \"Reload from disk\", and pick the file as it was when the part was split. Then update it again.") == 0);
        CHECK(s.state() == before);

        // Split since the project was opened, by a step that left no name.
        for (ModelVolume *part : s.parts)
            part->source = ModelVolume::Source();
        const CR::LinkResult now = s.update(SplitElsewhere::three(24.));
        INFO(now.message);
        CHECK(now.code == CR::SplitNotRecorded);
        const bool open_again = now.message.find("c.stl_2: The project has no record of how this part was split. It is not a part of the old c.stl that this project keeps. Save and close the project, open it again, right-click the part, choose \"Reload from disk\", and pick the file as it was when the part was split. Then update it again.") == 0;
        CHECK(open_again);
    }
    SECTION("the project does not keep the old mesh")
    {
        const std::string    before = s.state();
        const CR::LinkResult r      = s.update(SplitElsewhere::three(24.), (s.folder / "none").string());
        INFO(r.message);
        // Without it only the names tell.
        if (how != SplitElsewhere::How::OldObjects)
            CHECK(r.status == LinkStatus::Refused);
        CHECK(r.code == CR::SplitNotRecorded);
        CHECK(s.state() == before);

        // Split since the project was opened: "Reload from disk" cannot take such a part yet.
        for (ModelVolume *part : s.parts)
            part->source = ModelVolume::Source();
        const CR::LinkResult now = s.update(SplitElsewhere::three(24.), (s.folder / "none").string());
        INFO(now.message);
        CHECK(now.code == CR::SplitNotRecorded);
        const bool open_again = now.message.find(", and it does not keep the old c.stl. Save and close the project, open it again, right-click the part, choose \"Reload from disk\", and pick the file as it was when the part was split. Then update it again.") != std::string::npos;
        CHECK(open_again);
    }
}

TEST_CASE("Links whose part is gone, and links whose part was split", "[recut][links][split][gone]")
{
    const auto how = GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects, SplitElsewhere::How::OldObjects);
    INFO("way " << int(how));
    SplitElsewhere s(how);
    const auto     gone = [&s](const std::string &folder) { return CR::links_without_part(s.model, s.p.project.recipe.journal, s.p.links, folder); };
    if (how != SplitElsewhere::How::OldObjects) // these still have the name of the file
        REQUIRE(CR::find_link(s.model, s.p.project.recipe.journal, s.p.links, "l_c", s.aux).empty());
    CHECK(gone(s.aux).empty());
    CHECK(gone((s.folder / "none").string()).empty()); // by the names alone
    CHECK(CR::links_without_part(s.model, s.p.project.recipe.journal, "no links", s.aux).empty());
    // With a record.
    REQUIRE(s.update(SplitElsewhere::three(24.)).status == LinkStatus::Updated);
    CHECK(gone(s.aux).empty());
    s.model.clear_objects();
    CHECK(gone(s.aux) == std::vector<std::string> { "l_a", "l_b", "l_c" });
}

TEST_CASE("A split part whose bodies all have other names is still there", "[recut][links][split][gone]")
{
    const auto how = GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects, SplitElsewhere::How::OldObjects);
    INFO("way " << int(how));
    SplitElsewhere s(how);
    const auto     gone = [&s](const std::string &folder) { return CR::links_without_part(s.model, s.p.project.recipe.journal, s.p.links, folder); };
    int            n    = 0;
    for (ModelVolume *v : s.parts) {
        v->name = "Leg " + std::to_string(++n);
        if (how != SplitElsewhere::How::Parts)
            v->get_object()->name = v->name;
    }
    CHECK(gone(s.aux).empty());
    // Nothing proves it without the kept file, and another shape is another part.
    CHECK(gone((s.folder / "none").string()) == std::vector<std::string> { "l_c" });
    for (ModelVolume *v : s.parts)
        v->set_mesh(TriangleMesh(box({ 0., 0., 0. }, { 11., 12., 13. })));
    CHECK(gone(s.aux) == std::vector<std::string> { "l_c" });
}

TEST_CASE("After the user picked the old file under another name, the link still has its part", "[recut][links][split][reload]")
{
    const auto how = GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects, SplitElsewhere::How::OldObjects);
    INFO("way " << int(how));
    SplitElsewhere    s(how);
    const std::string none = (s.folder / "none").string();
    REQUIRE(s.update(SplitElsewhere::three(24.), none).code == CR::SplitNotRecorded);
    // As its text says: "Reload from disk", and the file as it was.
    const indexed_triangle_set old   = SplitElsewhere::three(20.);
    const std::string          path  = s.write("from last week", old);
    const CR::OldPieces        found = CR::adopt_old_pieces(s.model, s.p.project.recipe, { s.parts[0] }, path, *CR::read_source(path), {}, {}, s.p.links);
    CHECK(found.found.size() == 3);
    CHECK(found.source == "c.stl");
    CHECK(CR::describe(found).find("Found in from last week.stl: ") == 0);
    CHECK(CR::find_link(s.model, s.p.project.recipe.journal, s.p.links, "l_c").size() == 3);
    // Nothing but the name says that they are of the link, so the user does.
    const auto plans = CR::plan_links(s.model, s.p.project.recipe, s.p.links, { { "l_c", "/new/c.stl", "" } }, {}, [](const std::string &) { return std::optional<indexed_triangle_set>(SplitElsewhere::three(24.)); }, none);
    REQUIRE(plans[0].result.code == CR::SameName);
    CHECK(plans[0].by_name.volumes.size() == 3);
    REQUIRE(CR::answer_name(s.model, s.p.links, "l_c", plans[0].by_name, true, s.p.project.recipe.journal));
    const CR::LinkResult r = s.update(SplitElsewhere::three(24.), none);
    INFO(r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.pieces == 3);
    CHECK(height(*s.parts[0]) == Approx(24.));
}

TEST_CASE("The mesh from before the change is used when the project keeps none", "[recut][links][split][given]")
{
    const auto how = GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects, SplitElsewhere::How::OldObjects);
    INFO("way " << int(how));
    SplitElsewhere    s(how);
    const std::string none = (s.folder / "none").string(), before = s.state();
    const auto        give = [&s](const indexed_triangle_set &mesh) { s.old_file = s.write("before", mesh); };
    SECTION("the right one")
    {
        const bool ids = GENERATE(false, true), taken = GENERATE(false, true); // the parts have one already; another part has the name in the record
        INFO("ids " << ids << ", name taken " << taken);
        for (ModelVolume *v : s.parts)
            if (ids)
                v->ensure_part_guid();
        if (taken) {
            CR::Solid other;
            other.file = "c.stl";
            other.versions.push_back({ "0123456789abcdef", Vec3d::Zero() });
            s.p.project.recipe.journal.solids.push_back(other);
        }
        give(SplitElsewhere::three(20.));
        const CR::LinkResult r = s.update(SplitElsewhere::three(24.), none);
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.pieces == 3);
        CHECK(height(*s.parts[0]) == Approx(24.));
        CHECK(height(*s.parts[1]) == Approx(30.));
        CHECK(height(*s.parts[2]) == Approx(9.));
    }
    SECTION("one that does not fit, or cannot be read")
    {
        const std::string what = GENERATE("changed", "whole", "missing", "text", "relative");
        INFO(what);
        if (what == "changed")
            give(SplitElsewhere::three(21.));
        else if (what == "whole")
            give(block(40.));
        else if (what == "missing")
            s.old_file = none + "/before.stl";
        else if (what == "relative")
            s.old_file = "before.stl";
        else {
            s.old_file = (s.folder / "before.stl").string();
            boost::nowide::ofstream(s.old_file) << "nothing";
        }
        const CR::LinkResult r = s.update(SplitElsewhere::three(24.), none);
        INFO(r.message);
        CHECK(r.status == LinkStatus::Refused);
        CHECK(r.code == CR::SplitNotRecorded);
        CHECK(r.message.find(": The project has no record of how this part was split, and it does not keep the old c.stl. Right-click the part, choose \"Reload from disk\", and pick the file as it was when the part was split. Then update it again.") != std::string::npos);
        CHECK(s.state() == before);
    }
    SECTION("the mesh in the project counts more")
    {
        give(SplitElsewhere::three(21.));
        const CR::LinkResult r = s.update(SplitElsewhere::three(24.));
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(height(*s.parts[0]) == Approx(24.));
    }
}

TEST_CASE("A body is gone and another one is new, by the link", "[recut][links][split][replaced]")
{
    SplitElsewhere    s(GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects));
    const bool        near_it = GENERATE(true, false); // where the old one was
    const std::string before  = s.state();
    const auto        now     = box({ 0., 0., 0. }, { 60., 40., 20. }) + box({ 70., 0., 0. }, { 90., 20., 30. }) + (near_it ? box({ 62., 21., 0. }, { 96., 55., 16. }) : box({ 0., 100., 0. }, { 34., 134., 16. }));
    CR::LinkResult    r       = s.update(now);
    INFO(r.message);
    CHECK(r.status == LinkStatus::NeedsDecision);
    CHECK(r.decision == "unsure");
    CHECK(r.message.find("c.stl_3: The new file has no body like this one, but another one: 12.0 x 10.0 x 9.0 mm before, 34.0 x 34.0 x 16.0 mm now") != std::string::npos);
    CHECK(r.message.find("delete the old one") != std::string::npos);
    CHECK(r.code == (near_it ? "" : CR::BodyUndecided)); // Apply needs one more answer
    CHECK(s.state() == before);
    s.unsure = CR::WhenUnsure::Skip;
    CHECK(s.update(now).status == LinkStatus::Declined);
    CHECK(s.state() == before);
    s.unsure = CR::WhenUnsure::Apply;
    r        = s.update(now);
    INFO(r.message);
    if (near_it) {
        CHECK(r.status == LinkStatus::Updated);
        CHECK(height(*s.parts[2]) == Approx(16.));
        CHECK(r.pieces == 3);
    } else {
        CHECK(r.status == LinkStatus::Declined);
        CHECK(r.code == CR::BodyUndecided);
        CHECK(r.message.find("Reload from disk") == std::string::npos); // it may find the old file there
        CHECK(r.message.find("delete the old one and update again") != std::string::npos);
        CHECK(s.state() == before);
        // The user said that it is the same part.
        s.body_is_same = true;
        s.unsure       = GENERATE(CR::WhenUnsure::Ask, CR::WhenUnsure::Apply);
        r              = s.update(now);
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.pieces == 3);
        CHECK(height(*s.parts[2]) == Approx(16.));
    }
}

TEST_CASE("Parts that are arranged as in an older version of the file are asked about, by the link", "[recut][links][split][copies]")
{
    CHECK(CR::UpdateAnswers().unsure == CR::WhenUnsure::Ask); // the caller has to say that the part may be moved
    SplitElsewhere s(SplitElsewhere::How::Parts);
    const Vec3d    by(0., 5., 0.);
    const auto     mesh = [](double h) { return box({ 0., 0., 0. }, { 60., 40., h }) + box({ 70., 0., 0. }, { 90., 20., 30. }) + box({ 70., 35., 0. }, { 82., 45., 9. }); };
    REQUIRE(s.update(mesh(20.)).status == LinkStatus::Updated);
    const Vec3d place = s.parts[2]->get_offset();
    // As a project from before the update has it, saved without the places.
    s.parts[2]->set_offset(place - by);
    for (ModelVolume *v : s.parts)
        v->source.mesh_offset = Vec3d::Zero();
    const std::string before   = s.state(), object = s.parts[2]->get_object()->name;
    const std::string arranged = "The parts of " + object + " are arranged as in an older version";
    CR::LinkResult    r        = s.update(mesh(24.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::NeedsDecision);
    CHECK(r.decision == "unsure");
    CHECK(r.message == arranged + ". c.stl_3 can be moved to its place in the newest version, or stay.");
    CHECK(s.state() == before);

    s.unsure = CR::WhenUnsure::Skip;
    r        = s.update(mesh(24.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Declined);
    CHECK(r.message == "c.stl_3 was left where it is. " + arranged + " of c.stl.");
    CHECK(s.state() == before);
    CHECK((s.parts[2]->get_offset() - (place - by)).norm() < 1e-9);

    s.unsure = CR::WhenUnsure::Apply;
    r        = s.update(mesh(24.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(height(*s.parts[0]) == Approx(24.));
    CHECK((s.parts[2]->get_offset() - place).norm() < 1e-3);
    CHECK(std::any_of(r.warnings.begin(), r.warnings.end(), [](const std::string &w) { return w.find("Its place in the file was 76.00, 35.00, 4.50 mm then and is 76.00, 40.00, 4.50 mm in the newest version loaded into this project.") != std::string::npos; }));
}

TEST_CASE("Equal bodies in the mesh from before the change", "[recut][links][split][given]")
{
    const auto     two = [](double h, double z = 20.) { return box({ 0., 0., 0. }, { 60., 40., z }) + box({ 70., 0., 0. }, { 80., 10., h }) + box({ 70., 30., 0. }, { 80., 40., 30. }); };
    SplitElsewhere s(SplitElsewhere::How::Objects, two(30.));
    for (size_t i : { 1, 2 }) {
        s.parts[i]->name = "c.stl_7";
        s.parts[i]->get_object()->instances.front()->set_offset(Vec3d(300. * double(i), 0., 0.));
    }
    // Only a file that has all the parts can say that two of them are equal.
    const bool right             = GENERATE(true, false);
    s.old_file                   = s.write("before", two(30., right ? 20. : 21.));
    const std::string    before  = s.state();
    const CR::LinkResult r       = s.update(two(34.), (s.folder / "none").string());
    INFO(r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.code == (right ? CR::SplitEqualBodies : CR::SplitNotRecorded));
    CHECK(s.state() == before);
}

TEST_CASE("The record of a split is kept when something needs it", "[recut][links][split]")
{
    SplitElsewhere    s(GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects));
    const std::string fresh = entry("l_c", "c.stl", "m9").dump();
    auto              pieces = [&s] { return json::parse(s.p.links)["links"].back()["bind"]["pieces"].size(); };
    SECTION("a newer revision with the same mesh names the parts")
    {
        const CR::LinkResult r = s.update(SplitElsewhere::three(20.), {}, fresh);
        CHECK(r.status == LinkStatus::Unchanged);
        CHECK(s.p.project.recipe.journal.ops.back().outputs.size() == 3);
        CHECK(pieces() == 3);
        const CR::LinkResult next = s.update(SplitElsewhere::three(24.));
        INFO(next.message);
        CHECK(next.status == LinkStatus::Updated);
        CHECK(height(*s.parts[0]) == Approx(24.));
    }
    SECTION("another link of the call is updated, this one is not")
    {
        const size_t         ops = s.p.project.recipe.journal.ops.size();
        const CR::LinkResult r   = s.update(SplitElsewhere::three(20.), {}, {}, { { "l_b", s.write("b", block(42.)), "" } });
        CHECK(r.status == LinkStatus::Unchanged);
        CHECK(s.results[1].status == LinkStatus::Updated);
        CHECK(s.p.project.recipe.journal.ops.size() == ops + 1);
        for (const ModelVolume *v : s.parts)
            CHECK_FALSE(v->part_guid().empty());
        CHECK(s.update(SplitElsewhere::three(24.)).status == LinkStatus::Updated);
        CHECK(height(*s.parts[0]) == Approx(24.));
    }
    SECTION("another link of the call is refused")
    {
        const std::string before = s.state();
        const CR::LinkResult r   = s.update(SplitElsewhere::three(20.), {}, {}, { { "l_b", "/nowhere/b.stl", "" } });
        CHECK(r.status == LinkStatus::Unchanged);
        CHECK(s.results[1].status == LinkStatus::Failed);
        CHECK(s.state() == before);
    }
}

TEST_CASE("Parts with other names next to a split without a record", "[recut][links][split]")
{
    SECTION("a renamed part of the same object")
    {
        SplitElsewhere s(SplitElsewhere::How::Parts);
        s.parts[0]->name       = "lid";
        const CR::LinkResult r = s.update(SplitElsewhere::three(24.));
        INFO(r.message);
        CHECK(r.pieces == 3);
        CHECK(height(*s.parts[0]) == Approx(24.));
    }
    SECTION("equal bodies with other names")
    {
        const auto     two = [](double h) { return box({ 0., 0., 0. }, { 60., 40., 20. }) + box({ 70., 0., 0. }, { 80., 10., h }) + box({ 70., 30., 0. }, { 80., 40., 30. }); };
        SplitElsewhere s(SplitElsewhere::How::Objects, two(30.));
        SECTION("the numbers tell")
        {
            const CR::LinkResult r = s.update(two(34.));
            INFO(r.message);
            CHECK(r.status == LinkStatus::Updated);
            CHECK(height(*s.parts[1]) == Approx(34.));
            CHECK(height(*s.parts[2]) == Approx(30.));
        }
        SECTION("nothing tells")
        {
            for (size_t i : { 1, 2 }) {
                s.parts[i]->name = "c.stl_7";
                s.parts[i]->get_object()->instances.front()->set_offset(Vec3d(300. * double(i), 0., 0.));
            }
            const std::string    before = s.state();
            const CR::LinkResult r      = s.update(two(34.));
            INFO(r.message);
            CHECK(r.status == LinkStatus::Refused);
            CHECK(r.code == CR::SplitEqualBodies);
            CHECK(r.message.find("equal to several parts") != std::string::npos);
            CHECK(s.state() == before);
        }
    }
    SECTION("a renamed part of the same object that is equal to another one")
    {
        const auto     two = [](double h) { return box({ 0., 0., 0. }, { 60., 40., 20. }) + box({ 70., 0., 0. }, { 80., 10., h }) + box({ 70., 30., 0. }, { 80., 40., h }); };
        SplitElsewhere s(SplitElsewhere::How::Parts, two(30.));
        s.parts[2]->name       = "clip";
        const CR::LinkResult r = s.update(two(34.));
        INFO(r.message);
        CHECK(height(*s.parts[1]) == Approx(34.));
        CHECK((height(*s.parts[2]) == Approx(34.) || r.status != LinkStatus::Updated || std::any_of(r.warnings.begin(), r.warnings.end(), [](const std::string &w) { return w.find("clip") != std::string::npos; })));
    }
    SECTION("a part of another file in the same object does not block the update")
    {
        const auto     two = [](double h) { return box({ 0., 0., 0. }, { 60., 40., 20. }) + box({ 70., 0., 0. }, { 80., 10., h }) + box({ 70., 30., 0. }, { 80., 40., h }); };
        SplitElsewhere s(SplitElsewhere::How::Parts, two(30.));
        s.parts[2]->name       = "other.stl_1"; // moved here from the parts of another file that has the same pin
        const CR::LinkResult r = s.update(two(34.));
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(height(*s.parts[1]) == Approx(34.));
        CHECK(height(*s.parts[2]) == Approx(30.));
        CHECK(std::any_of(r.warnings.begin(), r.warnings.end(), [](const std::string &w) { return w.find("other.stl_1") != std::string::npos; }));
    }
    SECTION("a renamed object is named")
    {
        SplitElsewhere s(SplitElsewhere::How::Objects);
        s.parts[0]->name = s.parts[0]->get_object()->name = "lid";
        const CR::LinkResult r = s.update(SplitElsewhere::three(24.));
        INFO(r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.pieces == 2);
        CHECK(height(*s.parts[0]) == Approx(20.));
        CHECK(std::any_of(r.warnings.begin(), r.warnings.end(), [](const std::string &w) { return w.rfind("lid", 0) == 0; }));
    }
    SECTION("the name of a split, but the file has one body")
    {
        Stored       s;
        ModelObject *other = s.p.add("l_x", "a.stl_1", block(33.));
        s.store();
        s.update(42.);
        CHECK(other->volumes[0]->mesh().bounding_box().size().x() == Approx(33.));
    }
    SECTION("cut after the split")
    {
        SplitElsewhere s(SplitElsewhere::How::Objects);
        s.parts[0]->get_object()->name = "c.stl_1_A";
        s.parts[0]->name               = "c.stl_1_A";
        s.parts[0]->set_mesh(box({ -30., -20., -5. }, { 30., 20., 5. }));
        const std::string    before = s.state();
        const CR::LinkResult r      = s.update(SplitElsewhere::three(24.));
        INFO(r.message);
        CHECK(r.status == LinkStatus::Refused);
        CHECK(r.code == CR::CutNotRecorded);
        CHECK(r.message.find(": The project has no record of this cut. Save and close the project, and update it under \"Projects\" in the Onshape tab.") != std::string::npos);
        CHECK(s.state() == before);
    }
}

TEST_CASE("A part that only has the name of a linked one follows only with the same shape", "[recut][links][names]")
{
    const auto   length = [](const ModelVolume &v) { return v.mesh().bounding_box().size().x(); };
    const bool   pieces = GENERATE(false, true), stored = GENERATE(false, true);
    INFO("the linked part was cut " << pieces << ", its mesh file is in the project " << stored);
    Linked       p;
    const auto   folder = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("onslicer-names-%%%%%%%%");
    boost::filesystem::create_directories(folder / "Onshape" / "src");
    const std::string aux = stored ? folder.string() : std::string();
    ModelObject *a = p.add("l_a", "a.stl", block());
    if (stored) {
        const std::string name = (folder / "Onshape" / "src" / "l_a.stl").string();
        REQUIRE(its_write_stl_binary(name.c_str(), "a", block()));
        auto data = nlohmann::json::parse(p.links);
        data["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_a.stl";
        p.links = data.dump();
    }
    auto &model = p.project.model;
    auto  other = [&](const indexed_triangle_set &mesh, bool guid, const std::string &object_name) {
        ModelObject *o = model.add_object();
        o->name        = object_name;
        ModelVolume *v = o->add_volume(TriangleMesh(CR::translated(mesh, -CR::used_bounding_box(mesh).center())));
        v->name        = "a.stl";
        o->add_instance();
        if (guid)
            v->ensure_part_guid();
        return v;
    };
    ModelVolume *twin   = other(moved(block(), { 7., 8., 9. }), true, "twin"); // the same, imported again from elsewhere
    ModelVolume *alien  = other(block(29.), true, "alien");
    ModelVolume *newer  = other(block(44.), true, "newer"); // reloaded in the program already
    twin->set_scaling_factor(Vec3d(2., 1., 1.));
    twin->set_mirror(Vec3d(1., -1., 1.));
    if (pieces)
        REQUIRE(p.cut(a).size() == 2);
    const bool   known = stored || !pieces; // else there is nothing to compare with
    const double was   = length(*alien);

    const auto found = CR::find_link(model, p.project.recipe.journal, p.links, "l_a", aux);
    CHECK(found.size() == (pieces ? 2u : 1u) + (known ? 1u : 0u));

    const auto plans = CR::plan_links(model, p.project.recipe, p.links, { p.update("l_a", "a.stl", block(44.)) }, {}, [&](const std::string &path) { return std::optional<indexed_triangle_set>(p.disk.at(path)); }, aux);
    std::set<ObjectID> changed;
    const auto r = CR::apply_links(model, p.project.recipe, p.links, plans, changed);
    REQUIRE(r.size() == 1);
    INFO(r[0].message);
    REQUIRE(r[0].status == LinkStatus::Updated);
    CHECK(length(*alien) == Approx(was));
    CHECK(length(*newer) == Approx(44.));
    CHECK(length(*twin) == Approx(known ? 44. : length(*twin)));
    int named = 0;
    for (const std::string &w : r[0].warnings) {
        INFO(w);
        named += w.rfind(known ? "Another part named a.stl has a different shape and was not updated: " : "Another part named a.stl was not updated, because nothing tells whether it is the same part: ", 0) == 0;
        CHECK(w.find("newer") == std::string::npos);
    }
    CHECK(named == 1); // one sentence, however many there are
    const auto guids = p.link(0)["bind"]["guids"];
    for (ModelVolume *v : { alien, newer })
        CHECK(std::count(guids.begin(), guids.end(), v->part_guid()) == 0);

    // Nothing that is bound is left: the name decides, as after an import into a new object.
    while (model.objects.size() > 0 && model.objects.front()->name != "twin")
        model.delete_object(size_t(0));
    for (size_t i = model.objects.size(); i > 0; --i)
        if (model.objects[i - 1]->name != "alien")
            model.delete_object(i - 1);
    REQUIRE(model.objects.size() == 1);
    CHECK(CR::find_link(model, p.project.recipe.journal, p.links, "l_a", aux).size() == 1);
    boost::filesystem::remove_all(folder);
}

TEST_CASE("Pieces whose record names the link instead of the file", "[recut][links][names]")
{
    // onslicer-cli writes the id of the link. A new cut gives new guids, so only the record still tells whose they are.
    const bool again = GENERATE(false, true), twin = GENERATE(false, true);
    INFO("cut again " << again << " another link of the same file name " << twin);
    Linked       p;
    ModelObject *a      = p.add("l_a", "a.stl", block());
    ModelObject *other  = twin ? p.add("l_b", "b.stl", block()) : nullptr;
    auto         pieces = p.cut(a);
    REQUIRE(pieces.size() == 2);
    REQUIRE(p.project.recipe.journal.solids.size() == 1);
    p.project.recipe.journal.solids[0].file = "l_a";
    std::string error;
    if (again) {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(20., 8., 10.), rotation_to(Vec3d::UnitY()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int        op   = -1;
        const auto more = p.project.cut(pieces[0], call, op);
        REQUIRE(more.size() == 2);
        pieces = { more[0], more[1], pieces[1] };
        for (ModelObject *piece : pieces)
            CHECK_FALSE(piece->volumes[0]->part_guid().empty());
    }
    std::vector<ModelObject *> theirs;
    if (other) { // the app does not make such a pair, but a project can hold one
        theirs = p.cut(other);
        json data = json::parse(p.links);
        data["links"][1]["mesh_file"] = "a.stl";
        p.links = data.dump();
        p.project.recipe.journal.solids[1].file = "a.stl";
        for (ModelObject *piece : theirs)
            piece->volumes[0]->set_part_guid("");
    }
    const std::string links = p.links;
    CHECK(CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_a").size() == pieces.size());
    CHECK(p.project.recipe.journal.link_files.empty());
    const std::vector<CR::LinkResult> r = p.run({ p.update("l_a", "a.stl", block(34.)) });
    REQUIRE(r.size() == 1);
    INFO(r[0].message);
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(r[0].pieces == int(pieces.size()));
    CHECK(r[0].message.find("Reloaded a.stl: " + std::to_string(pieces.size()) + " pieces updated. a.stl: 22%") == 0);
    CHECK(r[0].message.find("l_a") == std::string::npos);
    for (const ModelObject *piece : theirs) // may belong to either link, so they stay
        CHECK(p.changed.count(piece->id()) == 0);
    CR::name_links(p.project.recipe.journal, links);
    CHECK(CR::file_name_of(p.project.recipe.journal, "l_a") == "a.stl");
}

TEST_CASE("An update asks when a link has no known part and two parts of its name have different shapes", "[recut][links][names][nothing-bound]")
{
    // What the link and the project know: no ids and no old mesh, no ids but the old mesh, or ids that no part has.
    const std::string knows = GENERATE(as<std::string> {}, "nothing", "the old mesh", "lost ids");
    // The program gives each part an id when it opens a project.
    const bool ids = GENERATE(false, true);
    INFO("known: " << knows << ", the parts have ids: " << ids);
    const auto   length = [](const ModelObject *o) { return o->volumes.front()->mesh().bounding_box().size().x(); };
    const auto   folder = test_folder();
    boost::filesystem::create_directories(folder / "Onshape" / "src");
    Linked       p;
    ModelObject *a    = p.add("l_a", "a.stl", block());
    const double mine = length(a);
    ModelObject *b    = p.project.model.add_object();
    b->name           = "other";
    ModelVolume *v    = b->add_volume(TriangleMesh(CR::translated(block(29.), -CR::used_bounding_box(block(29.)).center())));
    v->name = v->source.input_file = "a.stl";
    b->add_instance();
    for (ModelObject *o : { a, b }) {
        o->volumes.front()->set_part_guid("");
        if (ids)
            o->volumes.front()->ensure_part_guid(true);
    }
    auto data = json::parse(p.links);
    if (knows != "lost ids")
        data["links"][0]["bind"]["guids"] = json::array();
    REQUIRE(data["links"][0]["bind"]["guids"].size() == (knows == "lost ids" ? 1u : 0u));
    if (knows == "the old mesh") {
        const std::string name = (folder / "Onshape" / "src" / "l_a.stl").string();
        REQUIRE(its_write_stl_binary(name.c_str(), "a", block()));
        data["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_a.stl";
    }
    p.links                  = data.dump();
    const std::string before = p.links;

    const std::string aux   = knows == "the old mesh" ? folder.string() : std::string();
    const auto        plans = CR::plan_links(p.project.model, p.project.recipe, p.links, { p.update("l_a", "a.stl", block(44.)) }, {}, [&](const std::string &path) { return std::optional<indexed_triangle_set>(p.disk.at(path)); }, aux);
    const auto        r     = CR::apply_links(p.project.model, p.project.recipe, p.links, plans, p.changed);
    REQUIRE(r.size() == 1);
    std::string said = r[0].message;
    for (const std::string &w : r[0].warnings)
        said += " | " + w;
    const json guids = p.link(0)["bind"]["guids"];
    INFO("status " << int(r[0].status) << ", lengths " << length(a) << " and " << length(b) << ", ids in the link " << guids.size() << ", said: " << said);
    CHECK(length(b) == Approx(29.)); // never without a question
    CHECK((v->part_guid().empty() || std::count(guids.begin(), guids.end(), v->part_guid()) == 0));
    // The part with the mesh that the link keeps is its part, and the other one is another part, with an id or without.
    if (knows == "the old mesh") {
        CHECK(r[0].status == LinkStatus::Updated);
        CHECK(length(a) == Approx(44.));
        const bool named = said.find("Another part named a.stl") != std::string::npos;
        CHECK(named);
    } else {
        CHECK(r[0].status == LinkStatus::Declined);
        CHECK(r[0].code == CR::SameName);
        CHECK(length(a) == Approx(mine));
        CHECK(v->part_guid().empty() == !ids);
        const bool untouched = p.links == before;
        CHECK(untouched);
    }
}

TEST_CASE("An update asks when all ids of a link are lost and another part has its name", "[recut][links][names][nothing-bound]")
{
    const bool   listed = GENERATE(false, true); // else the link never knew a part: the name decides
    INFO("the link lists an id " << listed);
    Linked       p;
    ModelObject *a = p.add("l_a", "a.stl", block());
    ModelVolume &v = *a->volumes.front();
    v.set_mesh(TriangleMesh(CR::translated(block(29.), -CR::used_bounding_box(block(29.)).center())));
    v.ensure_part_guid(true);
    if (!listed) {
        auto data = json::parse(p.links);
        data["links"][0]["bind"]["guids"] = json::array();
        p.links = data.dump();
    }
    const auto r = p.run({ p.update("l_a", "a.stl", block(44.)) });
    REQUIRE(r.size() == 1);
    INFO("status " << int(r[0].status) << ", length " << v.mesh().bounding_box().size().x() << ", said: " << r[0].message);
    CHECK(r[0].status == (listed ? LinkStatus::Declined : LinkStatus::Updated));
    CHECK(v.mesh().bounding_box().size().x() == Approx(listed ? 29. : 44.));
}

TEST_CASE("The answer whether a part with the name of a file is the linked one is kept", "[recut][links][names][nothing-bound][not_this]")
{
    // Three parts of the name, two of them with one shape. The link never listed an id, and keeps no mesh.
    Linked       p;
    Model &      model = p.project.model;
    ModelObject *a     = p.add("l_a", "a.stl", block());
    const auto   more  = [&](const indexed_triangle_set &its, const std::string &name) {
        ModelObject *o = model.add_object();
        ModelVolume *v = o->add_volume(TriangleMesh(CR::translated(its, -CR::used_bounding_box(its).center())));
        v->name = v->source.input_file = "a.stl";
        o->name = name;
        o->add_instance();
        v->ensure_part_guid(true);
        return o;
    };
    ModelObject *b = more(block(29.), "one"), *c = more(block(29.), "two");
    a->name        = "first";
    json data      = json::parse(p.links);
    data["links"][0]["bind"]["guids"] = json::array();
    p.links        = data.dump();
    const auto length = [](const ModelObject *o) { return o->volumes.front()->mesh().bounding_box().size().x(); };
    const auto ask    = [&](const std::string &names) {
        const auto plans = p.plan({ p.update("l_a", "a.stl", block(44.)) });
        INFO(plans[0].result.message);
        CHECK(plans[0].result.status == LinkStatus::Declined);
        CHECK(plans[0].result.code == CR::SameName);
        CHECK(plans[0].result.message == names + ": this has the name of the file a.stl, but the project does not know whether it is the linked part. Is it? Yes gives it the new shape.");
        return plans[0].by_name;
    };
    const double mine  = length(a);
    const bool   first = GENERATE(true, false);
    INFO("the first part is the linked one: " << first);
    const CR::NameOnly one = ask("first");
    REQUIRE(CR::answer_name(model, p.links, "l_a", one, first, p.project.recipe.journal));
    if (!first) {
        CHECK(CR::name_left(one) == "first: left as it is.");
        const CR::NameOnly two = ask("one, two"); // also when only one shape is left: somebody was asked about this name
        CHECK(two.volumes.size() == 2);
        CHECK(CR::name_no(two) == "They stay as they are and no longer belong to a.stl. You will not be asked about them again.");
        REQUIRE(CR::answer_name(model, p.links, "l_a", two, true, p.project.recipe.journal));
    }
    for (double x : { 44., 46. }) {
        const auto r = p.run({ p.update("l_a", "a.stl", block(x)) }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply });
        INFO(r[0].message);
        CHECK(r[0].status == LinkStatus::Updated);
        CHECK(length(a) == Approx(first ? x : mine));
        CHECK(length(b) == Approx(first ? 29. : x));
        CHECK(length(c) == Approx(first ? 29. : x));
    }
}

TEST_CASE("A part that has the new shape already is the linked one without a question", "[recut][links][names][nothing-bound]")
{
    Linked       p;
    ModelObject *a = p.add("l_a", "a.stl", block(44.));
    a->volumes.front()->ensure_part_guid(true); // the id that the link lists is gone
    const auto r = p.run({ p.update("l_a", "a.stl", block(44.)) });
    INFO(r[0].message);
    CHECK(r[0].status == LinkStatus::Unchanged);
    CHECK(p.link(0)["bind"]["guids"] == json::array({ a->volumes.front()->part_guid() }));
}

TEST_CASE("A part of the same name without a guid follows only when the link knows no part", "[recut][links][names]")
{
    const bool   known = GENERATE(true, false);
    INFO("the link knows a part " << known);
    Linked       p;
    p.add("l_a", "a.stl", block());
    if (!known) {
        p.project.model.delete_object(size_t(0));
        json data = json::parse(p.links);
        data["links"][0]["bind"]["guids"] = json::array();
        p.links = data.dump();
    }
    ModelObject *o = p.project.model.add_object();
    ModelVolume *v = o->add_volume(TriangleMesh(block(29.)));
    v->name        = "a.stl";
    o->name        = "other";
    o->add_instance();
    REQUIRE(v->part_guid().empty());
    const auto found = CR::find_link(p.project.model, p.project.recipe.journal, p.links, "l_a");
    CHECK(found.size() == 1);
    if (!known)
        return;
    const auto r = p.run({ p.update("l_a", "a.stl", block(44.)) });
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(r[0].parts == 1);
    CHECK(v->mesh().bounding_box().size().x() == Approx(29.));
    CHECK(std::count(r[0].warnings.begin(), r[0].warnings.end(), "Another part named a.stl has a different shape and was not updated: other.") == 1);
}

namespace {
// As "Reload from disk" and "Replace with STL" do it: a new volume in the place of the old one, without a guid.
ModelVolume *replace_volume(ModelObject &object, size_t i, const indexed_triangle_set &mesh)
{
    ModelVolume *old = object.volumes[i], *now = object.add_volume(TriangleMesh(CR::translated(mesh, -CR::used_bounding_box(mesh).center())));
    now->name = now->source.input_file = old->name;
    std::swap(object.volumes[i], object.volumes.back());
    object.delete_volume(object.volumes.size() - 1);
    REQUIRE(now->part_guid().empty());
    return now;
}
} // namespace

TEST_CASE("What a link says about a part follows it to a new volume", "[recut][links][names][not_this]")
{
    const bool together = GENERATE(false, true); // both parts in one object
    INFO("both in one object: " << together);
    Linked       p;
    Model &      model  = p.project.model;
    ModelObject *linked = p.add("l_a", "a.stl", block()), *object = together ? linked : model.add_object(*linked);
    ModelVolume *other  = together ? linked->add_volume(*linked->volumes.front()) : object->volumes.front();
    const size_t at     = together ? 1 : 0;
    other->set_part_guid("");
    const std::string guid = other->ensure_part_guid();
    json              data = json::parse(p.links);
    data["links"][0]["bind"]["not_this"] = json::array({ guid });
    p.links                              = data.dump();
    const std::string links              = p.links;

    CHECK_FALSE(CR::PartsInPlace(model).carry(model, p.links)); // nothing was replaced
    CHECK_FALSE(CR::PartsInPlace(model).replaced(model));
    const CR::PartsInPlace mine(model);
    replace_volume(*linked, 0, block());
    CHECK_FALSE(mine.carry(model, p.links)); // that is the linked one
    CHECK(p.links == links);

    const CR::PartsInPlace before(model);
    other = replace_volume(*object, at, block(41.));
    CHECK(before.replaced(model));
    // Not when nobody could read it again.
    const std::string full  = filled(data, 10);
    std::string       tried = full;
    bool              kept  = true;
    CHECK_FALSE(before.carry(model, tried, &kept));
    CHECK_FALSE(kept);
    const bool same_text = tried == full; // too long to print
    CHECK(same_text);
    CHECK(before.carry(model, p.links, &kept));
    CHECK(kept);
    REQUIRE_FALSE(other->part_guid().empty());
    CHECK(p.link(0)["bind"]["not_this"] == json::array({ guid, other->part_guid() }));
    CHECK_FALSE(before.carry(model, p.links));
}

TEST_CASE("Nobody can say what a link says about a new volume when the link data cannot be read", "[recut][links][names][not_this]")
{
    Linked       p;
    Model &      model  = p.project.model;
    ModelObject *object = p.add("l_a", "a.stl", block());
    const std::string guid = object->volumes.front()->ensure_part_guid();
    json              data = json::parse(p.links);
    data["links"][0]["bind"]["not_this"] = json::array({ guid });
    const std::string good = data.dump();
    while (data["links"].size() <= CR::MaxLinks)
        data["links"].push_back({ { "id", "x" + std::to_string(data["links"].size()) } });
    const std::string      many = data.dump();
    const CR::PartsInPlace before(model);
    replace_volume(*object, 0, block(41.));
    const auto known = [&](std::string text) {
        const std::string was   = text;
        bool              kept  = false, said = false;
        const bool        moved = before.carry(model, text, &kept, &said), same = text == was; // too long to print
        CHECK(kept);
        CHECK(moved != same);
        CHECK((said || !moved));
        return said;
    };
    CHECK(known(good));
    CHECK(known("")); // a project without links
    CHECK_FALSE(known(many));
    CHECK_FALSE(known("{ \"schema\" "));
    CHECK_FALSE(known("{ \"schema\": \"onslicer.link/2\", \"links\": [] }"));
}

TEST_CASE("A part that is read again from its file keeps its id", "[recut][links][names]")
{
    Linked            p;
    Model &           model  = p.project.model;
    ModelObject *     object = p.add("l_a", "a.stl", block());
    ModelVolume *     beside = object->add_volume(*object->volumes.front());
    const std::string guid   = object->volumes.front()->part_guid();
    beside->ensure_part_guid(true);
    const std::string      other = beside->part_guid();
    const CR::PartsInPlace before(model);
    ModelVolume *          now = replace_volume(*object, 0, block(41.));
    now->ensure_part_guid(true); // somebody asked for one meanwhile
    before.hand_on_ids(model);
    CHECK(now->part_guid() == guid);
    CHECK(beside->part_guid() == other);
}

TEST_CASE("A part that names no file keeps its id when the file of its name is read again", "[recut][links][names]")
{
    const bool        same = GENERATE(true, false);
    Linked            p;
    ModelObject *     object = p.add("l_a", "a.stl", block());
    const std::string guid   = object->volumes.front()->part_guid();
    object->volumes.front()->source.input_file.clear();
    const CR::PartsInPlace before(p.project.model);
    ModelVolume *          now = replace_volume(*object, 0, block(41.));
    now->source.input_file     = same ? "/new/a.stl" : "/new/other.stl";
    before.hand_on_ids(p.project.model);
    CHECK((now->part_guid() == guid) == same);
}

TEST_CASE("A part from another file does not get the id of the part whose place it takes", "[recut][links][names]")
{
    // What "Reload from disk" can put there: the same file, also from another folder, or another one that the user picked.
    const std::string file = GENERATE(as<std::string> {}, "/new/A.stl", "C:\\new\\a.stl", "/new/other.stl", "/new/ba.stl", "");
    INFO("the new file: " << file);
    const bool   same   = boost::algorithm::iends_with(file, "\\a.stl") || boost::algorithm::iends_with(file, "/a.stl");
    Linked       p;
    Model &      model  = p.project.model;
    ModelObject *object = p.add("l_a", "a.stl", block());
    object->volumes.front()->source.input_file = "/old/a.stl";
    const std::string      guid = object->volumes.front()->part_guid();
    const CR::PartsInPlace before(model);
    ModelVolume *          now = replace_volume(*object, 0, block(60.));
    now->source.input_file     = file;
    now->name                  = file.substr(file.find_last_of("/\\") + 1);
    before.hand_on_ids(model);
    CHECK((now->part_guid() == guid) == same);
    // An update puts the new shape of the link only in the place of its own part.
    const auto widest  = [&] { return bounding_box(object->volumes.front()->mesh().its).size().x(); };
    const double was   = widest();
    const auto results = p.run({ p.update("l_a", "a.stl", block(44.)) }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply });
    REQUIRE(results.size() == 1);
    INFO(results.front().message);
    CHECK((results.front().status == LinkStatus::Updated) == same);
    CHECK(widest() == Approx(same ? 44. : was));
}

TEST_CASE("What a link says about a part follows it when the parts are put in order by type", "[recut][links][names][not_this]")
{
    // [linked, modifier, other, third], and one of the last two gets a new volume. Then the program sorts by type.
    const size_t at = GENERATE(2, 3);
    INFO("new volume at " << at);
    Linked       p;
    Model &      model  = p.project.model;
    ModelObject *object = p.add("l_a", "a.stl", block());
    for (int i = 0; i < 3; ++i)
        object->add_volume(*object->volumes.front())->set_part_guid("");
    object->volumes[1]->set_type(ModelVolumeType::PARAMETER_MODIFIER);
    const std::string guid = object->volumes[2]->ensure_part_guid(), third = object->volumes[3]->ensure_part_guid();
    json              data = json::parse(p.links);
    data["links"][0]["bind"]["not_this"] = json::array({ guid });
    p.links                              = data.dump();
    const CR::PartsInPlace before(model);
    ModelVolume *          now = replace_volume(*object, at, block(41.));
    object->sort_volumes(true);
    REQUIRE(object->volumes[1]->type() == ModelVolumeType::MODEL_PART);
    CHECK(before.replaced(model));
    CHECK(before.carry(model, p.links) == (at == 2));
    const json said = p.link(0)["bind"]["not_this"];
    if (at == 2)
        CHECK(said == json::array({ guid, now->part_guid() }));
    else
        CHECK(said == json::array({ guid }));
}

TEST_CASE("A new link starts with what its entry says about other parts", "[recut][links][names][not_this]")
{
    Linked            p;
    ModelObject *     object = p.add("l_a", "a.stl", block());
    json              data   = json::parse(p.links);
    data["links"]            = json::array(); // the link before was removed
    p.links                  = data.dump();
    json fresh               = entry("l_b", "a.stl");
    fresh["bind"]["not_this"] = json::array({ "g-other" });
    fresh["bind"]["left"]     = json::array({ { { "guid", "g-1" }, { "name", "a.stl_2" } } });
    std::string error;
    REQUIRE(CR::set_link(p.project.model, p.project.recipe.journal, p.links, fresh.dump(), { 0 }, "p_1", error));
    const json bind = p.link(0)["bind"];
    CHECK(bind["not_this"] == fresh["bind"]["not_this"]);
    CHECK(bind["left"] == fresh["bind"]["left"]);
    CHECK(bind["guids"] == json::array({ object->volumes[0]->part_guid() }));
}

TEST_CASE("Keys of bind that the app does not know stay", "[recut][links]")
{
    const std::string what = GENERATE(as<std::string> {}, "nothing", "cut", "split", "new volume");
    INFO("before the update: " << what);
    Linked       p;
    Model &      model  = p.project.model;
    const auto   two    = [](double x) { return box({ 0., 0., 0. }, { x, 20., 20. }) + box({ x + 10., 0., 0. }, { x + 20., 10., 10. }); };
    ModelObject *object = p.add("l_a", "a.stl", two(20.));
    const json   left   = json::array({ { { "guid", "g-1" }, { "name", "a.stl_2" } } }), newer = json::array({ "newer" });
    const json   not_this = json::array({ object->volumes[0]->part_guid() + "-other" });
    auto         put    = [&](const char *key, const json &value) {
        json data = json::parse(p.links);
        data["links"][0]["bind"][key] = value;
        p.links = data.dump();
    };
    auto check = [&](const char *where) {
        INFO(where);
        const json bind = p.link(0)["bind"];
        CHECK(bind.value("left", json()) == left);
        CHECK(bind.value("later", json()) == json({ { "a", 1 } }));
        CHECK(bind.value("not_this", json()) == not_this);
        CHECK(bind["guids"].size() + bind["pieces"].size() > 0);
    };
    put("left", left);
    put("later", { { "a", 1 } });
    put("not_this", not_this);

    std::string error;
    REQUIRE(CR::set_link(model, p.project.recipe.journal, p.links, entry("l_a", "a.stl").dump(), { 0 }, "p_1", error));
    check("the entry was replaced");
    p.project.files["a.stl"] = two(20.);
    if (what == "cut")
        p.cut(object, 15.);
    else if (what == "split")
        p.project.split(object);
    if (what == "cut" || what == "split")
        REQUIRE(p.project.recorded.can_refresh);
    else if (what == "new volume") {
        const CR::PartsInPlace before(model);
        replace_volume(*object, 0, two(20.));
        before.carry(model, p.links);
        // The new volume has an id of its own, so somebody has to say that it is the linked part.
        const auto plans = p.plan({ p.update("l_a", "a.stl", two(21.)) });
        REQUIRE(plans[0].result.code == CR::SameName);
        REQUIRE(CR::answer_name(model, p.links, "l_a", plans[0].by_name, true, p.project.recipe.journal));
    }
    check("before the update");
    double x = 24.;
    for (const char *mid : { "m2", "" }) { // with a new entry, and without
        const auto r = p.run({ p.update("l_a", "a.stl", two(x += 2.), mid) }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply });
        REQUIRE(r.size() == 1);
        INFO(r[0].message);
        REQUIRE(r[0].status == LinkStatus::Updated);
        check(*mid ? "after an update with a new entry" : "after an update without one");
    }
    // What a new entry says itself stays.
    json fresh            = entry("l_a", "a.stl", "m3");
    fresh["bind"]["left"] = newer;
    CR::LinkUpdate update = p.update("l_a", "a.stl", two(31.));
    update.entry          = fresh.dump();
    const auto r          = p.run({ update }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply });
    REQUIRE(r.size() == 1);
    INFO(r[0].message);
    REQUIRE(r[0].status == LinkStatus::Updated);
    CHECK(p.link(0)["bind"]["left"] == newer);
    CHECK(p.link(0)["bind"]["later"] == json({ { "a", 1 } }));
}

TEST_CASE("The mesh file of a link beside the project is not the file of another part", "[recut][links][names]")
{
    const std::string other = GENERATE(as<std::string> {}, "none", "another shape", "another shape, no guid", "the same shape", "cut");
    INFO("the other part: " << other);
    Linked     p;
    Model &    model  = p.project.model;
    const auto folder = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("onslicer-beside-%%%%%%%%");
    boost::filesystem::create_directories(folder / "elsewhere");
    const std::string project = (folder / "one.3mf").string(), file = (folder / "a.stl").string(), away = (folder / "elsewhere" / "a.stl").string(), b = (folder / "b.stl").string();
    for (const std::string &path : { file, away, b })
        REQUIRE(its_write_stl_binary(path.c_str(), "a", block()));
    ModelObject *linked = p.add("l_a", "a.stl", block());
    linked->name        = "the lid";
    std::vector<const ModelVolume *> both { linked->volumes.front() };
    if (other != "none") {
        const bool   twin = other.find("the same") == 0;
        ModelObject *o    = model.add_object(*linked);
        ModelVolume *v    = o->volumes.front();
        o->name           = "another";
        if (!twin)
            v->set_mesh(TriangleMesh(CR::translated(block(41.), -CR::used_bounding_box(block(41.)).center())));
        v->set_part_guid("");
        if (other.find("no guid") == std::string::npos)
            v->ensure_part_guid();
        both.push_back(v);
        if (other == "cut") {
            p.project.files["a.stl"] = block(41.);
            both.pop_back();
            for (const ModelObject *piece : p.cut(o))
                both.push_back(piece->volumes.front());
            REQUIRE(p.project.recorded.can_refresh);
        }
    }
    model.set_backup_path((folder / "project").string());
    REQUIRE(CR::write_link_file(model, p.links));
    auto asked = [&](const std::string &path, const std::vector<const ModelVolume *> &parts, const std::string &of) {
        return CR::whose_files(model, p.project.recipe.journal, of, { { path, parts } }).front().linked.value_or("-");
    };
    const std::string expected = other == "none" || other == "the same shape" ? "-" : "the lid";
    CHECK(asked(file, { both.front() }, project) == "-");
    CHECK(asked(file, { both.back() }, project) == expected);
    CHECK(asked(file, both, project) == (expected == "-" ? "-" : "a.stl"));
    CHECK(asked(away, { both.back() }, project) == "-");
    CHECK(asked(b, { both.back() }, project) == "-");
    CHECK(asked(file, { both.back() }, "") == "-"); // a project that was never saved
    boost::filesystem::remove_all(folder);
}

TEST_CASE("A whole linked part is not updated alone next to old pieces of it without a record", "[recut][links][old]")
{
    const bool renamed = GENERATE(false, true), with_guid = GENERATE(true, false);
    INFO("objects renamed " << renamed << " guids " << with_guid);
    Linked       p;
    Model &      model  = p.project.model;
    ModelObject *whole  = p.add("l_a", "a.stl", block()), *second = model.add_object(*whole);
    second->instances[0]->set_offset(second->instances[0]->get_offset() + Vec3d(100., 0., 0.));
    second->volumes[0]->set_part_guid("");
    auto pieces = p.cut(second);
    REQUIRE(pieces.size() == 2);
    p.project.recipe = CR::Recipe(); // cut by the program alone
    for (ModelObject *o : pieces) {
        o->cut_id.init();
        for (ModelVolume *v : o->volumes) {
            v->set_part_guid("");
            if (with_guid)
                v->ensure_part_guid();
            v->source.input_file.clear();
        }
        if (renamed)
            o->name = "Bracket";
    }
    const double before = p.volume();
    const auto   r      = p.run({ p.update("l_a", "a.stl", block(34.)) }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply });
    REQUIRE(r.size() == 1);
    INFO("piece " << pieces[0]->volumes[0]->name << " status " << int(r[0].status) << " parts " << r[0].parts << " pieces " << r[0].pieces << " code " << r[0].code << " " << r[0].message);
    CHECK(r[0].status == LinkStatus::Refused);
    CHECK(r[0].code == CR::CutNotRecorded);
    CHECK(p.volume() == Approx(before));
}

TEST_CASE("The better reading of a part that moved or grew leads to the question and not to an update", "[recut][moved][flat][identity]")
{
    // Half of the plate is another one: only without the shift enough of it is near the old plate, or with neither.
    const bool   another = GENERATE(false, true);
    const auto   unsure  = GENERATE(CR::WhenUnsure::Ask, CR::WhenUnsure::Apply, CR::WhenUnsure::Skip);
    INFO("another part: " << another << ", when unsure " << int(unsure));
    const auto   old     = box({ 0., 0., 0. }, { 40., 40., 6.5 });
    const auto   now     = another ? box({ 0., 0., -1. }, { 14., 90., 7.5 }) : box({ 0., 0., -1. }, { 40., 40., 7.5 });
    Linked p;
    p.cut(p.add("l_a", "part.stl", old), 20.);
    REQUIRE(p.project.recorded.can_refresh);
    const double was = p.volume();
    if (!another) {
        const auto shift = CR::frame_shift(old, now);
        REQUIRE(shift);
        CHECK(CR::source_fit(moved(old, *shift), now) < CR::Options().min_fit);
        CHECK(CR::source_fit(old, now) > CR::Options().min_fit);
    }
    const auto r = p.run({ p.update("l_a", "part.stl", now) }, { CR::WhenMoved::Ask, unsure });
    REQUIRE(r.size() == 1);
    INFO("status " << int(r[0].status) << " code " << r[0].code << " decision " << r[0].decision << " " << r[0].message);
    CHECK(r[0].status != LinkStatus::Updated);
    CHECK(p.volume() == Approx(was)); // and that is how it stays after "No"
    CHECK(p.changed.empty());
    if (!another) {
        CHECK(r[0].status == LinkStatus::NeedsDecision);
        CHECK(r[0].decision == "moved");
    }
}

TEST_CASE("A linked part that moved and changed on another axis is asked about, and the answer decides where it is", "[recut][links][moved][across]")
{
    const Vec3d size(40., 30., 20.);
    const auto  block_at = [&](double x, double side, double top) { return box({ x, -side, 0. }, { x + size.x(), size.y() + side, size.z() + top }); };
    const double by = GENERATE(4., 13., 50.);
    const auto [side, top] = GENERATE(std::pair(1., 0.), std::pair(0., 1.), std::pair(0., 0.));
    const auto answer = GENERATE(CR::WhenMoved::Ask, CR::WhenMoved::Stay, CR::WhenMoved::Follow);
    INFO("by " << by << ", wider " << side << ", higher " << top << ", answer " << int(answer));
    Linked       p;
    ModelObject *object = p.add("l_a", "part.stl", block_at(0., 0., 0.));
    const auto   place  = [&] { return CR::used_bounding_box(in_world(*object)); };
    const auto   was    = place();
    const auto   r      = p.run({ p.update("l_a", "part.stl", block_at(by, side, top)) }, { answer, CR::WhenUnsure::Ask });
    REQUIRE(r.size() == 1);
    const auto   is     = place();
    if (answer == CR::WhenMoved::Ask) {
        CHECK(r[0].status == LinkStatus::NeedsDecision);
        CHECK(r[0].decision == "moved");
        CHECK((is.min - was.min).norm() < 1e-3);
        return;
    }
    REQUIRE(r[0].status == LinkStatus::Updated);
    // "Move along" is as in the file. "Stay" takes the whole shift back, also what the part grew by.
    const Vec3d back = answer == CR::WhenMoved::Stay ? Vec3d(by, -side, top) : Vec3d(0., 0., 0.);
    CHECK((is.min - was.min - Vec3d(by, -side, 0.) + back).norm() < 0.03);
    CHECK((is.max - was.max - Vec3d(by, side, top) + back).norm() < 0.03);
}

TEST_CASE("A linked part with paint of too many levels is not updated", "[recut][links][paint]")
{
    // The first half of the first triangle is split again and again.
    const auto   paint = [](int depth) { return std::string(size_t(depth) + 1, '4') + std::string(size_t(depth), '1'); };
    const int    layer = GENERATE(0, 1, 2, 3), depth = GENERATE(64, 65);
    INFO("layer " << layer << ", depth " << depth);
    Linked       p;
    ModelObject *object = p.add("l_a", "a.stl", block()), *other = p.add("l_b", "b.stl", block());
    ModelVolume *v      = object->volumes[0];
    FacetsAnnotation *const layers[] = { &v->supported_facets, &v->seam_facets, &v->mmu_segmentation_facets, &v->fuzzy_skin_facets };
    layers[layer]->set_triangle_from_string(0, paint(depth));
    const TriangleMesh *mesh = v->mesh_ptr();
    const auto          was  = layers[layer]->get_data();
    const json          link = p.link(0);
    const auto          r    = p.run({ p.update("l_a", "a.stl", block(44.)), p.update("l_b", "b.stl", block(44.)) });
    REQUIRE(r.size() == 2);
    INFO(r[0].message);
    // The other link is updated in any case.
    CHECK(r[1].status == LinkStatus::Updated);
    CHECK(same(other->volumes[0]->mesh().its, moved(block(44.), -CR::used_bounding_box(block(44.)).center())));
    if (depth == 65) {
        CHECK(r[0].status == LinkStatus::Refused);
        CHECK(r[0].code == "paint-too-deep");
        CHECK(v->mesh_ptr() == mesh);
        CHECK(layers[layer]->get_data() == was);
        CHECK(p.link(0) == link);
        // Without the paint it can be updated.
        layers[layer]->reset();
        CHECK(p.run({ p.update("l_a", "a.stl", block(44.)) })[0].status == LinkStatus::Updated);
    } else
        CHECK(r[0].status == LinkStatus::Updated);
    CHECK(same(v->mesh().its, moved(block(44.), -CR::used_bounding_box(block(44.)).center())));
}

TEST_CASE("A linked part of which a piece has paint of too many levels is not updated, and nobody is asked about it", "[recut][links][paint]")
{
    const auto   paint = [](int depth) { return std::string(size_t(depth) + 1, '4') + std::string(size_t(depth), '1'); };
    const bool   split = GENERATE(false, true), shifted = GENERATE(false, true);
    const int    layer = GENERATE(0, 1, 2, 3), depth = GENERATE(64, 65);
    INFO("split " << split << ", moved in its file " << shifted << ", layer " << layer << ", depth " << depth);
    const auto   shape = [&](double y) { return split ? block(y) + box({ 100., 0., 0. }, { 120., y, 20. }) : block(y); };
    const auto   by    = [&](double y) { return moved(shape(y), shifted ? Vec3d(0., 0., 5.) : Vec3d(0., 0., 0.)); };
    Linked       p;
    ModelObject *object = p.add("l_a", "a.stl", shape(40.)), *other = p.add("l_b", "b.stl", block());
    const std::vector<ModelVolume *> pieces = [&] {
        if (split)
            return p.project.split(object);
        std::vector<ModelVolume *> out;
        for (ModelObject *o : p.cut(object))
            out.push_back(o->volumes[0]);
        return out;
    }();
    REQUIRE(pieces.size() == 2);
    ModelVolume *            v        = pieces[1];
    FacetsAnnotation *const  layers[] = { &v->supported_facets, &v->seam_facets, &v->mmu_segmentation_facets, &v->fuzzy_skin_facets };
    layers[layer]->set_triangle_from_string(0, paint(depth));
    const TriangleMesh *const meshes[] = { pieces[0]->mesh_ptr(), pieces[1]->mesh_ptr() };
    const auto               was      = layers[layer]->get_data();
    const json               link     = p.link(0);
    const std::string        journal  = CR::to_json(p.project.recipe.journal);
    const CR::UpdateAnswers  asks { WhenMoved::Ask, WhenUnsure::Ask }, stays { WhenMoved::Stay, WhenUnsure::Ask };
    if (depth == 64) {
        const auto r = p.run({ p.update("l_a", "a.stl", by(44.)) }, stays);
        INFO(r[0].message);
        CHECK(r[0].status == LinkStatus::Updated);
        CHECK(r[0].pieces == 2);
        if (!shifted)
            CHECK_FALSE(layers[layer]->empty());
        return;
    }
    const auto r = p.run({ p.update("l_a", "a.stl", by(44.)), p.update("l_b", "b.stl", block(44.)) }, asks);
    REQUIRE(r.size() == 2);
    CHECK(r[0].status == LinkStatus::Refused);
    CHECK(r[0].code == "paint-too-deep");
    CHECK(r[0].message == (split ? v->name : v->get_object()->name) + ": The paint is too detailed to be kept on a new mesh. Remove it, then update again.");
    // The other link does not wait for it.
    CHECK(r[1].status == LinkStatus::Updated);
    CHECK(same(other->volumes[0]->mesh().its, moved(block(44.), -CR::used_bounding_box(block(44.)).center())));
    for (size_t i = 0; i < 2; ++i)
        CHECK(pieces[i]->mesh_ptr() == meshes[i]);
    CHECK(layers[layer]->get_data() == was);
    CHECK(p.link(0) == link);
    CHECK(CR::to_json(p.project.recipe.journal) == journal);
    // Without the paint it can be updated.
    layers[layer]->reset();
    CHECK(p.run({ p.update("l_a", "a.stl", by(44.)) }, stays)[0].status == LinkStatus::Updated);
    CHECK(v->mesh_ptr() != meshes[1]);
}

namespace {
double area_of(const indexed_triangle_set &its)
{
    double out = 0.;
    for (const stl_triangle_vertex_indices &t : its.indices)
        out += 0.5 * (its.vertices[t[1]] - its.vertices[t[0]]).cross(its.vertices[t[2]] - its.vertices[t[0]]).cast<double>().norm();
    return out;
}
void paint_all(ModelVolume &v)
{
    for (size_t f = 0; f < v.mesh().its.indices.size(); ++f)
        v.supported_facets.set_triangle_from_string(int(f), "4");
}
} // namespace

TEST_CASE("After a move in the file the user is told that paint may be missing, and where it is lost", "[recut][links][paint][moved]")
{
    enum class Kind { Whole, Cut, Split };
    const Kind      kind   = GENERATE(Kind::Whole, Kind::Cut, Kind::Split);
    const bool      edited = GENERATE(false, true);
    const WhenMoved answer = GENERATE(WhenMoved::Stay, WhenMoved::Follow);
    INFO("kind " << int(kind) << ", edited " << edited << ", stays " << (answer == WhenMoved::Stay));
    struct Result { double painted; std::string warnings, names; size_t told; };
    const auto run = [&](const Vec3d &by, bool paint) {
        const auto   shape = [&](double y) { return box({ 5., 5., 0. }, { 45., y, 20. }) + (kind == Kind::Split ? box({ 100., 0., 0. }, { 120., 40., 20. }) : box({ 5., 5., 20. }, { 15., 15., 30. })); };
        Linked       p;
        ModelObject *object = p.add("l_a", "a.stl", shape(35.));
        if (kind == Kind::Cut)
            p.cut(object);
        if (kind == Kind::Split)
            p.project.split(object);
        Result out { 0., {}, {}, 0 };
        for (const ModelObject *o : p.project.model.objects)
            for (ModelVolume *v : o->volumes) {
                if (paint)
                    paint_all(*v);
                out.names += (out.names.empty() ? "" : ", ") + (o->volumes.size() == 1 ? o->name : v->name);
            }
        const auto r = p.run({ p.update("l_a", "a.stl", moved(shape(edited ? 36. : 35.), by)) }, { answer, WhenUnsure::Apply });
        INFO(r[0].message);
        CHECK(r[0].status == (edited || by != Vec3d::Zero() ? LinkStatus::Updated : LinkStatus::Unchanged));
        double all = 0.;
        for (const ModelObject *o : p.project.model.objects)
            for (const ModelVolume *v : o->volumes) {
                out.painted += area_of(v->supported_facets.get_facets(*v, EnforcerBlockerType::ENFORCER));
                all += area_of(v->mesh().its);
            }
        out.painted /= all;
        for (const std::string &w : r[0].warnings) {
            out.warnings += w + " | ";
            out.told += w.find("aint") != std::string::npos;
        }
        return out;
    };
    const Result still = run(Vec3d::Zero(), true);
    CHECK(still.painted > (edited ? 0.85 : 0.9999)); // a new surface has none
    CHECK(still.told == 0);
    const Vec3d by = GENERATE(Vec3d(0., 0., 5.), Vec3d(0., 30., 0.));
    INFO("by " << by.transpose());
    CHECK(run(by, false).told == 0);
    const Result after = run(by, true);
    INFO(after.warnings);
    CHECK(after.told == 1);
    CHECK(after.warnings.find("Paint may be missing on " + after.names + ", as the part seems to have moved in its CAD file. Please check it.") != std::string::npos);
    // The paint is looked for where the old surface was on the plate, for a cut part where it was to the cut.
    const bool lost = (kind == Kind::Whole && answer == WhenMoved::Follow) || (kind == Kind::Cut && answer == WhenMoved::Stay);
    std::printf("kind %d, edited %d, %s, by %g %g: %.0f%% painted, without a move %.0f%%\n", int(kind), int(edited), answer == WhenMoved::Stay ? "stays" : "goes along", by.y(), by.z(), 100. * after.painted, 100. * still.painted);
    if (lost)
        CHECK(after.painted < 0.6);
    else
        CHECK(after.painted == Approx(still.painted).margin(0.005)); // where paint ends a triangle is split down to a part of a millimeter
}

TEST_CASE("Paint stays on a body of a split that did not move, whatever another body of its file did", "[recut][links][paint][moved]")
{
    const WhenMoved answer = GENERATE(WhenMoved::Stay, WhenMoved::Follow);
    INFO("stays " << (answer == WhenMoved::Stay));
    const auto   shape  = [](double by) { return box({ 0., 0., by }, { 40., 40., 20. + by }) + box({ 60., 0., 8. }, { 70., 10., 18. }); };
    Linked       p;
    ModelObject *object = p.add("l_a", "a.stl", shape(0.));
    REQUIRE(p.project.split(object).size() == 2);
    const std::vector<ModelObject *> made = p.project.split_to_objects(object);
    REQUIRE(made.size() == 2);
    const size_t small = made[0]->volumes[0]->mesh().bounding_box().size().x() < 20. ? 0 : 1;
    ModelVolume &v     = *made[small]->volumes[0];
    CR::CutCall  call;
    const Vec3d  on_plate = made[1 - small]->instances.front()->get_offset(); // a plane is told without it
    call.C          = plane_at(Vec3d(20. - on_plate.x(), 20. - on_plate.y(), 10.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op          = -1;
    REQUIRE(p.project.cut(made[1 - small], call, op).size() == 2);
    REQUIRE(p.project.recorded.can_refresh);
    paint_all(v);
    const auto r = p.run({ p.update("l_a", "a.stl", shape(5.)) }, { answer, WhenUnsure::Apply });
    INFO(r[0].message);
    REQUIRE(r[0].status == LinkStatus::Updated);
    CHECK(area_of(v.mesh().its) == Approx(600.));
    CHECK(area_of(v.supported_facets.get_facets(v, EnforcerBlockerType::ENFORCER)) == Approx(600.));
}

TEST_CASE("Paint stays on both sides of a cut plate that got thicker on both sides", "[recut][links][paint][moved]")
{
    const auto   plate  = [](double more) { return box({ 0., 0., -more }, { 100., 100., 2. + more }); };
    Linked       p;
    const auto   pieces = p.cut(p.add("l_a", "a.stl", plate(0.)), 50.);
    REQUIRE(pieces.size() == 2);
    // The area of the large face that looks up, or down.
    const auto   large  = [](const indexed_triangle_set &its, int side) {
        double out = 0.;
        for (const stl_triangle_vertex_indices &t : its.indices)
            out += std::max(0., side * 0.5 * double((its.vertices[t[1]] - its.vertices[t[0]]).cross(its.vertices[t[2]] - its.vertices[t[0]]).z()));
        return out;
    };
    for (ModelObject *o : pieces) {
        ModelVolume &               v   = *o->volumes[0];
        const indexed_triangle_set &its = v.mesh().its;
        for (size_t f = 0; f < its.indices.size(); ++f)
            if (const auto &t = its.indices[f]; its.vertices[t[0]].z() == its.vertices[t[1]].z() && its.vertices[t[0]].z() == its.vertices[t[2]].z())
                v.supported_facets.set_triangle_from_string(int(f), "4");
        REQUIRE(area_of(v.supported_facets.get_facets(v, EnforcerBlockerType::ENFORCER)) == Approx(10000.));
    }
    const auto r = p.run({ p.update("l_a", "a.stl", plate(1.)) }, { WhenMoved::Stay, WhenUnsure::Apply });
    INFO(r[0].message);
    REQUIRE(r[0].status == LinkStatus::Updated);
    for (const ModelObject *o : pieces)
        for (const int side : { -1, 1 }) {
            const ModelVolume &v = *o->volumes[0];
            INFO(o->name << (side > 0 ? " above" : " below"));
            CHECK(v.mesh().bounding_box().size().z() == Approx(4.));
            CHECK(large(v.supported_facets.get_facets(v, EnforcerBlockerType::ENFORCER), side) == Approx(5000.).epsilon(0.002));
        }
}

TEST_CASE("Of an update that was not done nobody is told that paint may be missing", "[recut][links][paint][moved][store]")
{
    const std::string why   = GENERATE(as<std::string> {}, "", "asked", "left as it is", "refused", "record full", "not stored", "links full");
    const std::string name  = GENERATE(as<std::string> {}, "a", "b"); // in one piece, and cut
    INFO(name << ": " << why);
    if (name == "a" && (why == "record full" || why == "not stored" || why == "left as it is"))
        return; // a part in one piece needs no record, and nobody is asked about its shape
    Stored            s;
    Model &           model  = s.p.project.model;
    CR::Recipe &      recipe = s.p.project.recipe;
    REQUIRE(model.objects.size() == 3); // a.stl, and the two pieces of b.stl
    ModelVolume *     v      = model.objects[name == "a" ? 0 : 1]->volumes[0];
    paint_all(*v);
    if (why == "refused")
        v->seam_facets.set_triangle_from_string(0, std::string(66, '4') + std::string(65, '1'));
    if (why == "record full")
        almost_full(recipe.journal, 300);
    s.store();
    if (why == "links full")
        s.p.links = filled(json::parse(s.p.links), 100);
    const CR::UpdateAnswers answers { why == "asked" ? WhenMoved::Ask : WhenMoved::Stay, why == "left as it is" ? WhenUnsure::Skip : WhenUnsure::Apply };
    // Another part is a question, and one that grew and moved is none.
    const auto shape = why == "left as it is" ? moved(box({ 0., 0., 0. }, { 90., 12., 70. }), Vec3d(0., 0., 5.)) : moved(block(44.), Vec3d(0., 0., 5.));
    auto       plans = CR::plan_links(model, recipe, s.p.links, { { "l_" + name, s.write(name, shape), "" } }, answers, [](const std::string &path) { return CR::read_source(path); }, s.aux);
    std::optional<NoNewRecord> blocked;
    if (why == "not stored")
        blocked.emplace(s.aux, plans);
    std::set<ObjectID> changed;
    const auto         r = CR::apply_links(model, recipe, s.p.links, std::move(plans), changed, s.aux);
    INFO(r[0].message);
    CHECK(r[0].status == (why.empty() ? LinkStatus::Updated : why == "asked" ? LinkStatus::NeedsDecision : why == "left as it is" ? LinkStatus::Declined : why == "refused" ? LinkStatus::Refused : LinkStatus::Failed));
    CHECK(changed.empty() == !why.empty());
    CHECK(std::count_if(r[0].warnings.begin(), r[0].warnings.end(), [](const std::string &w) { return w.find("Paint may be missing on ") == 0; }) == (why.empty() ? 1 : 0));
}

namespace {
double painted_share(const ModelVolume &v) { return area_of(v.supported_facets.get_facets(v, EnforcerBlockerType::ENFORCER)) / area_of(v.mesh().its); }
std::string about_paint(const CR::LinkResult &r)
{
    std::string out;
    for (const std::string &w : r.warnings)
        out += w.find("aint") == std::string::npos ? "" : w;
    return out;
}
std::string may_be_missing(const std::string &names) { return "Paint may be missing on " + names + ", as the part seems to have moved in its CAD file. Please check it."; }
} // namespace

TEST_CASE("A copy from before a move in the file loses paint when it gets the newest version, and the user is told", "[recut][links][paint][moved][copies]")
{
    const double    by     = GENERATE(0., 30.);
    const bool      paint  = GENERATE(true, false);
    const WhenMoved answer = GENERATE(WhenMoved::Stay, WhenMoved::Follow);
    INFO("by " << by << ", painted " << paint << ", stays " << (answer == WhenMoved::Stay));
    const auto shape  = [](double y) { return box({ 5., 5., 0. }, { 45., y, 20. }) + box({ 5., 5., 20. }, { 15., 15., 30. }); };
    Linked     p;
    Model &    model  = p.project.model;
    const auto pieces = p.cut(p.add("l_a", "a.stl", shape(35.)));
    REQUIRE(pieces.size() == 2);
    Model      before;
    if (paint)
        paint_all(*pieces[0]->volumes[0]);
    before.add_object(*pieces[0]);
    const auto file = p.update("l_a", "a.stl", moved(shape(36.), Vec3d(0., by, 0.)));
    REQUIRE(p.run({ file }, { answer, WhenUnsure::Apply })[0].status == LinkStatus::Updated);
    ModelObject *copy = model.add_object(*before.objects[0]);
    copy->name        = GENERATE("copy", "");
    const auto r      = p.run({ file }, { answer, WhenUnsure::Apply });
    INFO(r[0].message);
    REQUIRE(r[0].status == LinkStatus::Updated);
    CHECK(r[0].pieces == 1);
    CHECK(about_paint(r[0]) == (paint && by != 0. ? may_be_missing(copy->name.empty() ? "a part" : "copy") : ""));
    if (paint && answer == WhenMoved::Stay)
        CHECK((painted_share(*copy->volumes[0]) < 0.6) == (by != 0.));
}

TEST_CASE("A part without a name is called a part where paint may be missing", "[recut][links][paint][moved]")
{
    Linked       p;
    ModelObject *object = p.add("l_a", "a.stl", block());
    paint_all(*object->volumes[0]);
    object->name = "";
    const auto r = p.run({ p.update("l_a", "a.stl", moved(block(), Vec3d(0., 0., 5.))) }, { WhenMoved::Stay, WhenUnsure::Apply });
    REQUIRE(r[0].status == LinkStatus::Updated);
    CHECK(about_paint(r[0]) == may_be_missing("a part"));
    CHECK(CR::paint_may_be_missing({ "b", "" }) == may_be_missing("b, a part"));
    CHECK(CR::paint_may_be_missing({}).empty());
}

TEST_CASE("A piece of a newer version loses paint when the part goes back to where an older piece shows it, and the user is told", "[recut][links][paint][moved][copies]")
{
    const double back = GENERATE(0., 30.); // 30: the newer pieces stay where they are, and the older one moves
    INFO("the last file is at " << back);
    const auto shape  = [](double y) { return box({ 5., 5., 0. }, { 45., y, 20. }) + box({ 5., 5., 20. }, { 15., 15., 30. }); };
    Linked     p;
    Model &    model  = p.project.model;
    const auto pieces = p.cut(p.add("l_a", "a.stl", shape(35.)));
    REQUIRE(pieces.size() == 2);
    Model      before;
    paint_all(*pieces[0]->volumes[0]);
    before.add_object(*pieces[0]);
    REQUIRE(p.run({ p.update("l_a", "a.stl", moved(shape(36.), Vec3d(0., 30., 0.))) }, { WhenMoved::Stay, WhenUnsure::Apply })[0].status == LinkStatus::Updated);
    ModelObject *copy = model.add_object(*before.objects[0]);
    copy->name        = "copy";
    pieces[0]->name   = "newer";
    paint_all(*pieces[0]->volumes[0]);
    const auto r      = p.run({ p.update("l_a", "a.stl", moved(shape(37.), Vec3d(0., back, 0.))) }, { WhenMoved::Stay, WhenUnsure::Apply });
    INFO(r[0].message);
    REQUIRE(r[0].status == LinkStatus::Updated);
    CHECK(r[0].pieces == 3);
    const double newer = painted_share(*pieces[0]->volumes[0]), older = painted_share(*copy->volumes[0]);
    INFO("newer " << newer << ", older " << older);
    CHECK((back == 0. ? newer : older) < 0.6);
    CHECK((back == 0. ? older : newer) > 0.8);
    // Of a move from the oldest version each piece is told.
    CHECK(about_paint(r[0]) == may_be_missing(back == 0. ? "newer" : "newer, copy"));
}

TEST_CASE("A body of a split that slid a short way loses paint, and the user is told", "[recut][links][paint][moved][split]")
{
    // Most of its surface still lies on the old place, so it is taken as one that is where it was. It goes along on the plate.
    const double by     = GENERATE(7., 0.);
    const bool   edited = GENERATE(false, true), objects = GENERATE(false, true); // the other body; each body is an object of its own
    INFO("by " << by << ", the other body is edited " << edited << ", objects " << objects);
    const auto   shape  = [](double x, double y) { return box({ 0., 0., 0. }, { 80., y, 40. }) + box({ 100. + x, 0., 0. }, { 140. + x, 20., 20. }); };
    Linked       p;
    ModelObject *object = p.add("l_a", "a.stl", shape(0., 80.));
    REQUIRE(p.project.split(object).size() == 2);
    if (objects)
        REQUIRE(p.project.split_to_objects(object).size() == 2);
    ModelVolume *v = nullptr;
    for (ModelObject *o : p.project.model.objects)
        for (ModelVolume *w : o->volumes) {
            paint_all(*w);
            if (w->mesh().bounding_box().size().x() < 60.)
                v = w;
        }
    REQUIRE(v != nullptr);
    v->name = v->get_object()->name = "small";
    const Transform3d was = v->get_matrix();
    const auto        r   = p.run({ p.update("l_a", "a.stl", shape(by, edited ? 81. : 80.)) }, { WhenMoved::Stay, WhenUnsure::Apply });
    INFO(r[0].message);
    REQUIRE(r[0].status == (by == 0. && !edited ? LinkStatus::Unchanged : LinkStatus::Updated));
    CHECK((painted_share(*v) < 0.75) == (by != 0.));
    CHECK(about_paint(r[0]) == (by != 0. ? may_be_missing("small") : ""));
    CHECK((v->get_matrix().translation() - was.translation()).norm() == Approx(by).margin(1e-4));
}

TEST_CASE("Where the mesh of an older version is gone, nobody can say that a painted piece did not move", "[recut][links][paint][moved][copies]")
{
    const bool gone = GENERATE(true, false), copied = GENERATE(true, false); // the piece is a copy that shows the first version of two
    INFO("the mesh is gone " << gone << ", a copy " << copied);
    const auto shape  = [](double y) { return box({ 5., 5., 0. }, { 45., y, 20. }); };
    Linked     p;
    const auto pieces = p.cut(p.add("l_a", "a.stl", shape(35.)));
    REQUIRE(pieces.size() == 2);
    pieces[0]->name = "piece";
    paint_all(*pieces[0]->volumes[0]);
    if (copied) {
        Model before;
        before.add_object(*pieces[0]);
        REQUIRE(p.run({ p.update("l_a", "a.stl", shape(36.)) }, { WhenMoved::Stay, WhenUnsure::Apply })[0].status == LinkStatus::Updated);
        pieces[0]->volumes[0]->supported_facets.reset();
        p.project.model.add_object(*before.objects[0]);
    }
    const CR::Solid &solid = p.project.recipe.journal.solids[0];
    REQUIRE(solid.versions.size() == (copied ? 2 : 1));
    if (gone)
        REQUIRE(p.project.recipe.solids.erase(solid.versions.front().id) == 1);
    const CR::RefreshPlan plan = CR::plan_refresh(p.project.model, p.project.recipe, std::vector<CR::RefreshEntry> { { shape(36.), { 0 } } });
    CHECK(plan.pieces.size() == (copied ? 1 : 2));
    CHECK(CR::painted_and_moved(plan) == (gone ? std::vector<std::string> { "piece" } : std::vector<std::string>()));
}

TEST_CASE("Only some older versions are compared for the warning about paint, and for the others it comes without that", "[recut][links][paint][moved][copies][count]")
{
    // Nothing moves here, so what is compared has no warning. Each copy is painted and shows a version of its own.
    const int  versions = GENERATE(8, 11);
    const auto shape    = [](int i) { return box({ 5., 5., 0. }, { 45., 35. + 0.5 * i, 20. }); };
    Linked     p;
    const auto pieces   = p.cut(p.add("l_a", "a.stl", shape(0)));
    REQUIRE(pieces.size() == 2);
    paint_all(*pieces[0]->volumes[0]);
    Model      before;
    for (int i = 0; i < versions; ++i) {
        before.add_object(*pieces[0])->name = "copy " + std::to_string(i);
        REQUIRE(p.run({ p.update("l_a", "a.stl", shape(i + 1)) }, { WhenMoved::Stay, WhenUnsure::Apply })[0].status == LinkStatus::Updated);
    }
    for (const ModelObject *o : before.objects)
        p.project.model.add_object(*o);
    const std::vector<CR::RefreshEntry> file { { shape(versions), { 0 } } };
    CR::Options                         options;
    const CR::RefreshPlan               plan = CR::plan_refresh(p.project.model, p.project.recipe, file, options);
    INFO(versions << " versions");
    CHECK(plan.pieces.size() == size_t(versions));
    CHECK(plan.work.moves == CR::MaxMovesCompared);
    CHECK(plan.work.moves_triangles < CR::MaxMovesComparedTriangles);
    std::vector<std::string> rest;
    for (int i = int(CR::MaxMovesCompared); i < versions; ++i)
        rest.push_back("copy " + std::to_string(i));
    CHECK(CR::painted_and_moved(plan) == rest);
    const std::string said = CR::report(plan, p.project.recipe);
    CHECK((said.find("aint") == std::string::npos) == rest.empty());
    CHECK((rest.empty() || said.find(may_be_missing(boost::algorithm::join(rest, ", "))) != std::string::npos));
    // As onslicer-cli asks: it deals with paint by itself.
    options.keeps_paint            = false;
    const CR::RefreshPlan for_tool = CR::plan_refresh(p.project.model, p.project.recipe, file, options);
    CHECK(for_tool.pieces.size() == size_t(versions));
    CHECK(for_tool.work.moves == 0);
}

TEST_CASE("With very many triangles an older version is not compared, and the warning about paint comes", "[recut][links][paint][moved][copies][count]")
{
    // The piece shows the second version and the copy the first one, and the part never moves.
    const auto shape = [](double angle) { return moved(its_make_sphere(20., angle), Vec3d(25., 20., 20.)); };
    const auto large = shape(0.0062);
    REQUIRE(double(large.indices.size()) > CR::MaxMovesComparedTriangles);
    Linked     p;
    const auto pieces = p.cut(p.add("l_a", "a.stl", shape(0.3)));
    REQUIRE(pieces.size() == 2);
    Model      before;
    before.add_object(*pieces[0])->name = "copy";
    REQUIRE(p.run({ p.update("l_a", "a.stl", shape(0.2)) }, { WhenMoved::Stay, WhenUnsure::Apply })[0].status == LinkStatus::Updated);
    p.project.model.add_object(*before.objects[0]);
    pieces[0]->name = "piece";
    pieces[0]->volumes[0]->supported_facets.set_triangle_from_string(0, "4");
    const CR::RefreshPlan plan = CR::plan_refresh(p.project.model, p.project.recipe, std::vector<CR::RefreshEntry> { { large, { 0 } } });
    CHECK(plan.pieces.size() == 3);
    CHECK_FALSE(plan.has(CR::Reason::PartMoved));
    CHECK(plan.work.moves == 0);
    CHECK(CR::painted_and_moved(plan) == std::vector<std::string> { "piece" });
}

TEST_CASE("A body of a split that moved through its cut can lose paint, and the user is told", "[recut][links][paint][moved][split]")
{
    const bool is_cut = GENERATE(true, false);
    INFO("cut " << is_cut);
    // The large body stays. The other one is cut across x, and goes along x and off its place.
    const auto   shape  = [](const Vec3d &by) { return box({ 0., 0., 0. }, { 80., 80., 40. }) + moved(box({ 100., 0., 0. }, { 140., 20., 20. }), by); };
    Linked       p;
    ModelObject *object = p.add("l_a", "a.stl", shape(Vec3d::Zero()));
    REQUIRE(p.project.split(object).size() == 2);
    std::vector<ModelObject *> made = p.project.split_to_objects(object);
    REQUIRE(made.size() == 2);
    const size_t small = made[0]->volumes[0]->mesh().bounding_box().size().x() < 60. ? 0 : 1;
    std::vector<ModelObject *> pieces { made[small] };
    if (is_cut) {
        CR::CutCall call;
        const Vec3d on_plate = made[small]->instances.front()->get_offset();
        call.C          = plane_at(Vec3d(120. - on_plate.x(), 10. - on_plate.y(), 10.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op          = -1;
        pieces          = p.project.cut(made[small], call, op);
        REQUIRE(pieces.size() == 2);
        REQUIRE(p.project.recorded.can_refresh);
    }
    for (ModelObject *o : p.project.model.objects)
        for (ModelVolume *v : o->volumes)
            paint_all(*v);
    std::string names;
    for (const ModelObject *o : pieces)
        names += (names.empty() ? "" : ", ") + o->name;
    const auto r = p.run({ p.update("l_a", "a.stl", shape(Vec3d(15., 30., 0.))) }, { WhenMoved::Stay, WhenUnsure::Apply });
    INFO(r[0].message);
    REQUIRE(r[0].status == LinkStatus::Updated);
    double least = 1.;
    for (const ModelObject *o : pieces)
        least = std::min(least, painted_share(*o->volumes[0]));
    INFO("painted " << least);
    CHECK((least < 0.95) == is_cut);
    CHECK(about_paint(r[0]) == (is_cut ? may_be_missing(names) : ""));
}

TEST_CASE("Pieces of the linked part in a cut that cannot be repeated stay and are named, and the copy that was cut by a plane is updated", "[recut][links][names][not_this][contour]")
{
    // The linked part is there twice. One is cut by a plane. The other one is in an object with a part that is another one,
    // and this object gets a cut that cannot be repeated. The file has the shape of the first part in the object.
    const bool   linked_first = GENERATE(true, false), by_contour = GENERATE(true, false);
    Linked       p;
    Model &      model = p.project.model;
    ModelObject *first = p.add("l_a", "a.stl", block());
    ModelObject *other = p.project.import("a.stl", { block(41.) });
    ModelObject *both  = model.add_object(linked_first ? *first : *other);
    ModelVolume *end   = both->add_volume(*(linked_first ? other : first)->volumes[0]);
    model.delete_object(other);
    end->set_offset(end->get_offset() + Vec3d(0., 60., 0.));
    for (ModelVolume *v : both->volumes) {
        v->ensure_part_guid(true);
        v->name = v->source.input_file = "a.stl";
    }
    both->volumes[linked_first ? 0 : 1]->name = "copy";
    both->volumes[linked_first ? 1 : 0]->name = "marked";
    json data = json::parse(p.links);
    data["links"][0]["bind"]["not_this"] = json::array({ both->volumes[linked_first ? 1 : 0]->part_guid() });
    p.links                              = data.dump();
    CR::name_links(p.project.recipe.journal, p.links); // as load_recipe() does it
    p.project.files["a.stl"]             = block();
    p.cut(first);
    REQUIRE(p.project.recorded.can_refresh);

    CR::CutCall call;
    call.C          = plane_at(Vec3d(25., 20., 10.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    Cut             cut(both, 0, call.C, call.attributes);
    ModelObjectPtrs live;
    for (const ModelObject *r : cut.perform_with_plane())
        live.push_back(model.add_object(*r));
    // The pieces do not come from this plane.
    call.by_contour = by_contour;
    call.C          = plane_at(Vec3d(27., 20., 10.), rotation_to(Vec3d::UnitX()));
    const CR::RecordResult recorded = CR::record_cut(p.project.recipe, *both, call, live, { { "a.stl", linked_first ? block() : block(41.) } });
    REQUIRE_FALSE(recorded.can_refresh);
    REQUIRE(p.project.recipe.journal.ops.back().mode == CR::Mode::Unsupported);
    REQUIRE(p.project.recipe.journal.ops.back().inputs.size() == 2);
    model.delete_object(both);

    const double before = p.volume();
    CHECK(before == Approx(2. * CR::mesh_volume(block()) + CR::mesh_volume(block(41.))));
    // The mesh that the link keeps tells that the part in the object is the linked one, too.
    const auto folder = test_folder();
    boost::filesystem::create_directories(folder / "Onshape" / "src");
    REQUIRE(CR::write_solid((folder / "Onshape" / "src" / "l_a.stl").string(), block()));
    data = json::parse(p.links);
    data["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_a.stl";
    p.links                                  = data.dump();
    const auto plans = CR::plan_links(model, p.project.recipe, p.links, { p.update("l_a", "a.stl", block(38.)) }, { WhenMoved::Stay, WhenUnsure::Apply }, [&](const std::string &path) { return std::optional<indexed_triangle_set>(p.disk.at(path)); }, folder.string());
    const auto r     = CR::apply_links(model, p.project.recipe, p.links, plans, p.changed);
    REQUIRE(r.size() == 1);
    INFO("the linked part first " << linked_first << ", by contour " << by_contour << ", status " << int(r[0].status) << " parts " << r[0].parts << " pieces " << r[0].pieces << " " << r[0].code << " " << r[0].message);
    for (const std::string &w : r[0].warnings)
        UNSCOPED_INFO(w);
    // The file that the cut was recorded with can be that of the part which is none of the link. Then the record does not say where the
    // other one is from, and its id is none of the link. Else it is a copy of the linked part. It stays, and that is said.
    CHECK(r[0].status == LinkStatus::Updated);
    CHECK(r[0].pieces == 2);
    std::string said;
    for (const std::string &w : r[0].warnings)
        said += w + " | ";
    const std::string names_it = !linked_first ? "is the same part: copy" : by_contour ? "copy: This copy stays as it is: it was cut by its contours, and such a cut cannot be repeated." : "copy: This copy stays as it is: its cut could not be reproduced";
    CHECK(said.find(names_it) != std::string::npos);
    CHECK(said.find("marked") == std::string::npos);
    CHECK(p.volume() == Approx(before - CR::mesh_volume(block()) + CR::mesh_volume(block(38.))));
    // Again at the next update, when the project keeps the new mesh or none. The record has a note, which is about the text only.
    const auto read = CR::from_json(CR::to_json(p.project.recipe.journal));
    REQUIRE(read);
    p.project.recipe.journal = *read;
    const auto next = p.run({ p.update("l_a", "a.stl", block(39.)) }, { WhenMoved::Stay, WhenUnsure::Apply });
    said.clear();
    for (const std::string &w : next[0].warnings)
        said += w + " | ";
    INFO(said);
    CHECK(next[0].status == LinkStatus::Updated);
    CHECK(next[0].pieces == 2);
    CHECK(said.find(names_it) != std::string::npos);
    CHECK(said.find("marked") == std::string::npos);
}

// ---- What is remembered between two looks at the links ---------------------------------------

namespace {

// How many answers link_state() has to work out, and what it says.
struct Look
{
    size_t        work;
    CR::LinkState state;
    Look(Model &model, const CR::Journal &journal) : work(CR::worked_out()), state(CR::link_state(model, journal)) { work = CR::worked_out() - work; }
    bool gone(const std::string &link) const { return std::count(state.without_part.begin(), state.without_part.end(), link) > 0; }
};
using Names = std::vector<std::string>;

} // namespace

TEST_CASE("A second look at the links works nothing out again", "[recut][links][remember]")
{
    const auto how = GENERATE(SplitElsewhere::How::Parts, SplitElsewhere::How::Objects, SplitElsewhere::How::OldObjects);
    INFO("way " << int(how));
    SplitElsewhere     s(how);
    const CR::Journal &journal = s.p.project.recipe.journal;
    const auto         look    = [&] { return Look(s.model, journal); };
    const size_t       first   = look().work;
    CHECK((first > 0 || how == SplitElsewhere::How::OldObjects)); // these are found by their names
    CHECK(look().work == 0);
    CHECK(look().state.links == s.p.links);
    CHECK(look().state.without_part.empty());

    // Other parts come, go, move and get names.
    ModelObject *other = s.p.project.import("other.stl", { block(17.) });
    CHECK(look().work <= 3); // about the new mesh alone
    CHECK(look().work == 0);
    other->name = other->volumes[0]->name = "Name";
    other->instances[0]->set_offset(Vec3d(9., 9., 9.));
    CHECK(look().work == 0);
    s.model.delete_object(other);
    CHECK(look().work == 0);
    CHECK(look().state.without_part.empty());
    // A linked part goes. The others are not worked out again.
    s.model.delete_object(size_t(0));
    const Look without = look();
    CHECK(without.state.without_part == Names { "l_a" });
    CHECK(without.work <= 2); // is its kept file one of several bodies?
    CHECK(look().work == 0);
}

TEST_CASE("A look at the links leaves the project as it is", "[recut][links][remember]")
{
    SplitElsewhere    s(SplitElsewhere::How::Objects);
    const std::string kept = s.aux + "/" + CR::LinkSources + "/l_c.stl";
    bool readable = true, has_links = true;
    SECTION("a good project") {}
    SECTION("the kept file is gone") { fs::remove(kept); }
    SECTION("the kept file is broken") { boost::nowide::ofstream(kept, std::ios::binary | std::ios::trunc) << "solid no"; }
    // These have no links for the app. Nothing of them may be written again, or taken for empty and written over.
    const std::string links = CR::read_link_file(s.model).value();
    std::string bad; // what the app gets then, and it takes no link from it, see tests/onslicer/shell/test_link_file.cpp
    SECTION("the links are damaged") { REQUIRE(CR::write_link_file(s.model, bad = links.substr(0, links.size() / 2))); }
    SECTION("the links are too deep") { REQUIRE(CR::write_link_file(s.model, bad = "{\"schema\":\"" + std::string(CR::LinkSchema) + "\",\"links\":" + std::string(CR::MaxJsonDepth + 1, '[') + std::string(CR::MaxJsonDepth + 1, ']') + "}")); }
    SECTION("the links are too long")
    {
        REQUIRE(CR::write_link_file(s.model, links + std::string(CR::MaxJsonBytes, ' ')));
        readable = has_links = false;
    }
    SECTION("the links cannot be opened")
    {
        const fs::path file = fs::path(s.aux) / "Onshape" / "link.json";
        fs::remove(file);
        fs::create_directory(file);
        readable = has_links = false;
    }
    const auto all = [&] {
        std::string text;
        if (s.model.model_info)
            for (const auto &[key, value] : s.model.model_info->metadata_items)
                text += "\n" + key + " " + value;
        for (const ModelObject *o : s.model.objects) {
            text += "\n" + o->name + " " + std::to_string(o->id().id) + " " + std::to_string(o->timestamp()) + " " + std::to_string(o->instances.size());
            for (const ModelVolume *v : o->volumes)
                text += "\n  " + v->name + " " + std::to_string(v->id().id) + " " + std::to_string(size_t(v->mesh_ptr())) + " " + v->source.input_file + " " + v->part_guid();
        }
        for (auto entry = fs::recursive_directory_iterator(s.aux); entry != fs::recursive_directory_iterator(); ++entry)
            if (text += "\n" + entry->path().string(); fs::is_regular_file(entry->path())) {
                boost::nowide::ifstream file(entry->path().string(), std::ios::binary);
                text += std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            }
        return text;
    };
    const std::string before = all();
    for (int look = 0; look < 2; ++look) {
        const CR::LinkState state = CR::link_state(s.model, s.p.project.recipe.journal);
        CHECK(state.readable == readable);
        const bool as_expected = state.links == (!has_links ? "" : bad.empty() ? links : bad);
        CHECK(as_expected);
        CHECK((bad.empty() || state.without_part.empty()));
    }
    const bool same_as_before = all() == before; // too long to print
    CHECK(same_as_before);
}

TEST_CASE("A second look works nothing out again, also with many links without a part beside many other parts", "[recut][links][remember][count]")
{
    // Each link keeps a file with two bodies, so each part can be one of them: a question for each pair.
    constexpr int Links = 110, Parts = 110;
    const auto    folder = test_folder();
    Model         model;
    model.set_backup_path((folder / "project").string());
    const boost::filesystem::path aux = model.get_auxiliary_file_temp_path();
    boost::filesystem::create_directories(aux / CR::LinkSources);
    const std::string file = (aux / CR::LinkSources / "l_0.stl").string();
    REQUIRE(CR::write_solid(file, box({ 0., 0., 0. }, { 5., 5., 5. }) + box({ 20., 0., 0. }, { 26., 5., 5. })));
    json data = { { "schema", CR::LinkSchema }, { "links", json::array() } };
    for (int i = 0; i < Links; ++i) {
        const std::string name = "l_" + std::to_string(i) + ".stl";
        if (i > 0)
            boost::filesystem::copy_file(file, aux / CR::LinkSources / name);
        data["links"].push_back({ { "id", "l_" + std::to_string(i) }, { "mesh_file", "a" + std::to_string(i) + ".stl" }, { "applied", { { "src_entry", "Auxiliaries/Onshape/src/" + name } } } });
    }
    REQUIRE(CR::write_link_file(model, data.dump()));
    for (int i = 0; i < Parts; ++i) {
        ModelObject *object = model.add_object();
        ModelVolume *volume = object->add_volume(TriangleMesh(its_make_cube(7. + 0.1 * i, 9., 9.)));
        object->add_instance();
        object->name = volume->name = "Part " + std::to_string(i);
    }
    const CR::Journal journal;
    const Look        first(model, journal), second(model, journal);
    std::printf("%d links, %d parts: %zu answers for the first look, %zu for the second\n", Links, Parts, first.work, second.work);
    CHECK(first.state.without_part.size() == size_t(Links));
    CHECK(first.work >= size_t(Links) * size_t(Parts));
    CHECK(second.work == 0);
    CHECK(second.state.without_part == first.state.without_part);
    boost::system::error_code ec;
    boost::filesystem::remove_all(folder, ec);
}

TEST_CASE("A long list of parts that are not of a link is read a few times, and not once for each guid, part or link", "[recut][links][not_this][count]")
{
    constexpr int Guids = 3000, Links = 100, Parts = 100;
    Linked        p;
    Model &       model = p.project.model;
    ModelObject * object = p.add("l_a", "a.stl", block());
    json          data   = json::parse(p.links), &list = data["links"][0]["bind"]["not_this"] = json::array();
    for (int i = 0; i < Guids; ++i)
        list.push_back("No-" + std::to_string(i));
    list.push_back("NO-7"); // as it was
    list.push_back(5);
    const auto now = [&] { return json::parse(p.links)["links"][0]["bind"]["not_this"]; };
    p.links        = data.dump();
    const auto read = [&](const char *what, const auto &work) {
        const size_t before = CR::guids_read();
        work();
        const size_t times = CR::guids_read() - before;
        std::printf("%s: %zu guids read, the list has %zu, limit 10 times\n", what, times, list.size());
        INFO(what);
        CHECK(times > 0);
        CHECK(times <= 10 * list.size());
    };
    SECTION("an entry takes the place of another one")
    {
        std::string error;
        json        fresh = entry("l_a", "a.stl", "m2");
        SECTION("that has no list") {}
        SECTION("that has a list, too") { fresh["bind"]["not_this"] = { "no-1", "new" }; }
        const bool own = fresh.contains("bind") && fresh["bind"].contains("not_this");
        read("a new entry", [&] { REQUIRE(CR::set_link(model, p.project.recipe.journal, p.links, fresh.dump(), { 0 }, "p_1", error)); });
        json want = list;
        if (own) {
            want = json::array({ "no-1", "new" });
            for (int i = 0; i < Guids; ++i)
                if (i != 1)
                    want.push_back("No-" + std::to_string(i));
        }
        const bool as_wanted = now() == want; // too long to print
        CHECK(as_wanted);
    }
    SECTION("an update")
    {
        std::vector<CR::LinkResult> r;
        read("an update", [&] { r = p.run({ p.update("l_a", "a.stl", block(44.)) }); });
        CHECK(r[0].status == LinkStatus::Updated);
        const bool as_it_was = now() == list;
        CHECK(as_it_was);
    }
    SECTION("a look at many parts of the name, and many links")
    {
        for (int i = 1; i < Parts; ++i) {
            ModelObject *copy = model.add_object(*object);
            copy->volumes[0]->set_part_guid(i % 2 ? "no-" + std::to_string(i) : "other-" + std::to_string(i));
        }
        for (int i = 1; i < Links; ++i)
            data["links"].push_back({ { "id", "l_" + std::to_string(i) }, { "mesh_file", "b" + std::to_string(i) + ".stl" } });
        p.links = data.dump();
        std::vector<CR::LinkedVolume> found;
        read("a look", [&] { found = CR::find_all_links(model, p.project.recipe.journal, p.links); });
        CHECK(found.size() == size_t(1 + (Parts - 1) / 2)); // the copies have the same shape
    }
}

TEST_CASE("Of two links with one id the last one says what is not of it", "[recut][links][not_this]")
{
    const auto link = [](const char *id, const json &no, const json &yes) { return json { { "id", id }, { "mesh_file", "a.stl" }, { "bind", { { "not_this", no }, { "guids", yes } } } }; };
    json       data = { { "schema", CR::LinkSchema }, { "links", { link("x", { "A", "b" }, { "g1" }), link("y", { "a", "" }, { "g1" }), link("x", { "c", "B", 5 }, { "g2" }), link("x", { "B" }, { "g3" }) } } };
    CR::Journal journal;
    using Lists = std::map<std::string, std::set<std::string>>;
    for (int again = 0; again < 2; ++again) {
        CR::name_links(journal, data.dump());
        CHECK((journal.not_this == Lists { { "a", { "y" } }, { "b", { "x" } } }));
        CHECK((journal.bound == Lists { { "g1", { "x", "y" } }, { "g2", { "x" } }, { "g3", { "x" } } }));
    }
    // An update writes the first of them, and then that one says it.
    Linked p;
    p.add("l_a", "a.stl", block());
    json   twice = json::parse(p.links);
    twice["links"].push_back(twice["links"][0]);
    twice["links"][0]["bind"]["not_this"] = { "first", "both" };
    twice["links"][1]["bind"]["not_this"] = { "both", "second" };
    p.links = twice.dump();
    CR::name_links(p.project.recipe.journal, p.links);
    CHECK((p.project.recipe.journal.not_this == Lists { { "both", { "l_a" } }, { "second", { "l_a" } } }));
    REQUIRE(p.run({ p.update("l_a", "a.stl", block(44.)) })[0].status == LinkStatus::Updated);
    CHECK((p.project.recipe.journal.not_this == Lists { { "both", { "l_a" } }, { "first", { "l_a" } } }));
}

TEST_CASE("The splits of many updates are looked for in one list of the parts", "[recut][links][split][count]")
{
    // Each link has a file with two bodies and one part that was not split.
    constexpr int Parts = 40;
    const auto    looks = [&](int updates_of) {
        Linked                      p;
        std::vector<CR::LinkUpdate> updates;
        const auto                  folder = test_folder();
        boost::filesystem::create_directories(folder);
        for (int i = 0; i < Parts; ++i) {
            const indexed_triangle_set mesh = its_make_cube(5., 5., 5.);
            indexed_triangle_set       two  = mesh;
            its_merge(two, moved(its_make_cube(6. + 0.1 * i, 6., 6.), Vec3d(20., 0., 0.)));
            const std::string          id = "l_" + std::to_string(i), file = "a" + std::to_string(i) + ".stl";
            p.add(id, file, two);
            if (i < updates_of) {
                updates.push_back(p.update(id, file, two));
                updates.back().old_file = (folder / file).string();
                REQUIRE(CR::write_solid(updates.back().old_file, two));
            }
        }
        const size_t before = CR::looked_at();
        CHECK(CR::record_link_splits(p.project.model, p.project.recipe, p.links, updates, folder.string()).empty());
        const size_t out = CR::looked_at() - before;
        boost::system::error_code ec;
        boost::filesystem::remove_all(folder, ec);
        return out;
    };
    const size_t none = looks(0), one = looks(1), many = looks(Parts);
    std::printf("looks at %d parts for their splits: %zu for no update, %zu for one, %zu for all\n", Parts, none, one, many);
    CHECK(one >= size_t(Parts));
    // The list once. That each part can be a body of each file is asked for each update.
    CHECK(many <= one + size_t(Parts) * size_t(Parts));
}

TEST_CASE("What was asked for last is remembered, and no more than twice as much as wanted", "[recut][links][remember]")
{
    constexpr int         Most = 5;
    CR::Answers<int, int> known(Most);
    int                   worked = 0;
    const auto            ask    = [&](int key) {
        const int out = known.get(key, [&] { return ++worked, key * 10; });
        CHECK(out == key * 10);
        CHECK(known.size() <= size_t(2 * Most));
    };
    // The same ones again and again, wherever the room was used up before.
    for (int before = 0; before < 3 * Most; ++before) {
        INFO(before << " others before");
        for (int i = 0; i < before; ++i)
            ask(1000 * (before + 1) + i);
        for (int key = 1; key <= Most; ++key)
            ask(key);
        const int first = worked;
        for (int look = 0; look < 5; ++look)
            for (int key = 1; key <= Most; ++key)
                ask(key);
        CHECK(worked == first);
    }
    // One that is asked for in between stays, however many others come.
    ask(7);
    const int first = worked;
    for (int i = 0; i < 100; ++i) {
        ask(1000000 + i);
        ask(7);
    }
    CHECK(worked == first + 100);
}

TEST_CASE("What is remembered of the links follows each change", "[recut][links][remember]")
{
    SplitElsewhere     s(SplitElsewhere::How::Objects);
    const CR::Journal &journal = s.p.project.recipe.journal;
    const auto         gone    = [&] { return Look(s.model, journal).gone("l_c"); };
    const std::string  kept    = s.aux + "/" + CR::LinkSources + "/l_c.stl";
    int                n       = 0;
    // Only their shape says that they are of l_c.
    for (ModelVolume *v : s.parts)
        v->name = v->get_object()->name = "Leg " + std::to_string(++n);
    REQUIRE_FALSE(gone());
    REQUIRE_FALSE(gone());
    std::vector<indexed_triangle_set> shapes;
    for (const ModelVolume *v : s.parts)
        shapes.push_back(v->mesh().its);
    const indexed_triangle_set old = SplitElsewhere::three(20.), other = block(33.) + box({ 200., 0., 0. }, { 201., 1., 1. });

    SECTION("the mesh of a part changed, and came back")
    {
        for (ModelVolume *v : s.parts)
            v->set_mesh(TriangleMesh(block(33.)));
        CHECK(gone());
        for (size_t i = 0; i < s.parts.size(); ++i)
            s.parts[i]->set_mesh(TriangleMesh(shapes[i]));
        CHECK_FALSE(gone());
    }
    SECTION("the mesh of a part was changed in place")
    {
        const TriangleMesh *was = s.parts[0]->mesh_ptr();
        for (ModelVolume *v : s.parts)
            v->scale_geometry_after_creation(Vec3f(1.5f, 1.f, 1.f));
        REQUIRE(s.parts[0]->mesh_ptr() == was);
        CHECK(gone());
        for (ModelVolume *v : s.parts)
            v->scale_geometry_after_creation(Vec3f(1.f / 1.5f, 1.f, 1.f));
        CHECK_FALSE(gone());
    }
    SECTION("the parts were deleted, and came back")
    {
        const Model before = s.model;
        for (ModelVolume *v : s.parts)
            s.model.delete_object(v->get_object());
        CHECK(gone());
        s.model.assign_copy(before);
        CHECK_FALSE(gone());
    }
    SECTION("the kept file was written by the program, at the same size and at the same time")
    {
        const auto bytes_of = [](const std::string &path) {
            boost::nowide::ifstream file(path, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        };
        const std::time_t time  = boost::filesystem::last_write_time(kept);
        const auto        write = [&](const std::string &bytes) {
            REQUIRE(CR::write_bytes(kept, bytes));
            boost::filesystem::last_write_time(kept, time);
        };
        const std::string right = bytes_of(kept), wrong = bytes_of(s.write("wrong", box({ 0., 0., 0. }, { 33., 3., 3. }) + box({ 200., 0., 0. }, { 201., 1., 1. }) + box({ 210., 0., 0. }, { 212., 1., 1. })));
        REQUIRE(right.size() == wrong.size());
        write(right);
        CHECK_FALSE(gone());
        write(wrong);
        CHECK(gone());
        write(right);
        CHECK_FALSE(gone());
    }
    SECTION("the kept file was written by somebody else, or is gone")
    {
        REQUIRE(CR::write_solid(kept, other));
        CHECK(gone());
        REQUIRE(CR::write_solid(kept, old));
        CHECK_FALSE(gone());
        boost::filesystem::remove(kept);
        CHECK(gone());
        REQUIRE(CR::write_solid(kept, old));
        CHECK_FALSE(gone());
    }
    SECTION("the kept file could not be read for a while")
    {
        boost::filesystem::rename(kept, kept + ".away");
        boost::filesystem::create_directory(kept);
        CHECK(gone());
        boost::filesystem::remove(kept);
        boost::filesystem::rename(kept + ".away", kept);
        CHECK_FALSE(gone());
        // The same file, with the same size and time.
        REQUIRE(CR::write_bytes(kept, "")); // so that nothing is known
        REQUIRE(CR::write_solid(kept, old));
        boost::filesystem::permissions(kept, boost::filesystem::no_perms);
        if (!boost::nowide::ifstream(kept)) // not on every system
            CHECK(gone());
        boost::filesystem::permissions(kept, boost::filesystem::owner_read | boost::filesystem::owner_write);
        CHECK_FALSE(gone());
    }
    SECTION("the links changed")
    {
        json data = json::parse(s.p.links);
        for (json &entry : data["links"])
            if (entry["id"] == "l_c")
                entry["applied"]["src_entry"] = nullptr;
        REQUIRE(CR::write_link_file(s.model, data.dump()));
        CHECK(gone());
        REQUIRE(CR::write_link_file(s.model, std::nullopt));
        CHECK(Look(s.model, journal).state.links.empty());
        CHECK(Look(s.model, journal).state.readable);
        CHECK(Look(s.model, journal).state.without_part.empty());
        REQUIRE(CR::write_link_file(s.model, s.p.links));
        CHECK_FALSE(gone());
    }
    SECTION("the links cannot be read for a while")
    {
        const boost::filesystem::path link = boost::filesystem::path(s.aux) / "Onshape" / "link.json";
        const std::string             away = link.string() + ".away";
        boost::filesystem::rename(link, away);
        boost::filesystem::create_directory(link);
        const Look look(s.model, journal);
        CHECK_FALSE(look.state.readable);
        CHECK(look.state.links.empty());
        CHECK(look.state.without_part.empty());
        boost::filesystem::remove(link);
        boost::filesystem::rename(away, link);
        const Look next(s.model, journal);
        CHECK(next.state.readable);
        CHECK(next.state.without_part.empty());
        CHECK(next.work == 0);
    }
    SECTION("another project was opened, and this one again")
    {
        SplitElsewhere next(SplitElsewhere::How::Objects, SplitElsewhere::three(21., 21.));
        for (ModelVolume *v : next.parts) {
            v->name = v->get_object()->name = "Leg " + std::to_string(++n);
            v->set_mesh(TriangleMesh(shapes[0]));
        }
        CHECK(Look(next.model, next.p.project.recipe.journal).gone("l_c"));
        CHECK_FALSE(gone());
    }
}

TEST_CASE("The links are right after an update, undo and redo", "[recut][links][remember]")
{
    Stored       s;
    Model &      model = s.p.project.model;
    CR::Recipe & recipe = s.p.project.recipe;
    const auto   gone  = [&] { return Look(model, recipe.journal).state.without_part; };
    CHECK(gone().empty());
    const Model before = model;
    const auto  state  = CR::project_state(model);
    s.update(48.);
    s.store();
    CHECK(gone().empty());
    const Model after = model;
    const auto  next  = CR::project_state(model);
    // Undo and redo, with the cut part deleted and the whole one, too.
    for (const auto &[to, files] : { std::pair(&before, state), std::pair(&after, next) }) {
        model.assign_copy(*to);
        CR::restore_project_state(model, files.get());
        REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
        CHECK(gone().empty());
        model.delete_object(size_t(0));
        CHECK(gone() == Names { "l_a" });
        model.clear_objects();
        CHECK(gone() == Names { "l_a", "l_b" });
    }
}

// A part is a piece because of where it comes from. One that only has the shape of a piece stays what it is.
TEST_CASE("Neither an update nor a reload takes a part for a piece that only has its shape", "[recut][links][reload][origins]")
{
    struct Row { std::string how, shape; bool linked; };
    // "turned" and "mirrored" are controls: shapes are compared as they stand, so these two are other shapes.
    const Row row = GENERATE(Row { "parts", "same", true }, Row { "objects", "same", true }, Row { "cut", "same", true }, Row { "parts", "same", false }, Row { "objects", "same", false }, Row { "cut", "same", false },
                             Row { "parts", "elsewhere", true }, Row { "parts", "turned", true }, Row { "parts", "mirrored", true });
    INFO("c.stl: " << row.how << ", its body: " << row.shape << (row.linked ? ", with a link" : ", without a link"));
    Stored       s;
    Model &      model  = s.p.project.model;
    CR::Recipe & recipe = s.p.project.recipe;
    const auto   first  = [&](double x) {
        indexed_triangle_set out = block(x);
        for (stl_vertex &v : out.vertices)
            if (row.shape == "elsewhere")
                v += stl_vertex(100.f, 30.f, 0.f);
            else if (row.shape == "turned")
                v = stl_vertex(-v.y() + 60.f, v.x(), v.z());
            else if (row.shape == "mirrored")
                v.x() = 60.f - v.x();
        if (row.shape == "mirrored")
            for (auto &f : out.indices)
                std::swap(f[0], f[1]);
        return out;
    };
    const auto   mesh_c = [&](double x) { return row.how == "cut" ? block(x + 11.) : first(x) + CR::translated(block(x + 7.), Vec3d(0., 90., 0.)); };
    ModelObject *c      = nullptr;
    if (row.linked)
        c = s.p.add("l_c", "c.stl", mesh_c(40.));
    else {
        c                          = s.p.project.import("c.stl", { mesh_c(40.) });
        c->volumes.front()->name   = c->volumes.front()->source.input_file = "c.stl";
        s.p.project.files["c.stl"] = mesh_c(40.);
    }
    std::string          link = "l_a", name = "a.stl", file = "a";
    indexed_triangle_set next = block(44.);
    if (row.how == "parts")
        s.p.project.split(c);
    else if (row.how == "objects") {
        Model           copy = model; // as the program does it: of a copy, one record for the part before
        ModelObjectPtrs made;
        copy.objects[std::find(model.objects.begin(), model.objects.end(), c) - model.objects.begin()]->split(&made);
        std::vector<ModelVolume *> volumes;
        for (const ModelObject *one : made)
            volumes.push_back(model.add_object(*one)->volumes.front());
        CR::record_split(recipe, *c->volumes.front(), volumes, s.p.project.files);
        model.delete_object(c);
    } else {
        // The linked part has the shape of one half.
        indexed_triangle_set half = s.p.cut(c, 20.).front()->volumes.front()->mesh().its;
        s.p.add("l_d", "d.stl", half);
        link = "l_d", name = "d.stl", file = "d";
        for (stl_vertex &v : half.vertices)
            v.x() *= 1.1f;
        next = half;
    }
    REQUIRE_FALSE(recipe.journal.ops.empty());
    s.store();
    REQUIRE(CR::load_recipe(model, recipe) == CR::LoadStatus::Loaded);
    s.p.links = CR::read_link_file(model).value();
    ModelVolume *part = nullptr;
    for (const ModelObject *o : model.objects)
        for (ModelVolume *v : o->volumes)
            if (v->name == name)
                part = v;
    REQUIRE(part != nullptr);

    SECTION("a reload of the linked part, and of a part that no link knows")
    {
        CHECK(CR::find_pieces(recipe.journal, { part }).volumes.empty());
        ModelObject *free           = model.add_object("e.stl", "", TriangleMesh(part->mesh()));
        free->volumes.front()->name = free->volumes.front()->source.input_file = "e.stl";
        CHECK(CR::find_pieces(recipe.journal, { free->volumes.front() }).volumes.empty());
        // The control: the pieces themselves are found, two of b.stl and two of c.stl.
        size_t pieces = 0;
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                pieces += CR::find_pieces(recipe.journal, { v }).volumes.size();
        CHECK(pieces == 4);
    }
    SECTION("an update of the linked part")
    {
        std::map<const ModelVolume *, std::string> before;
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                before[v] = CR::content_id(v->mesh().its);
        std::set<ObjectID>                changed;
        const std::vector<CR::LinkUpdate> updates { { link, s.write(file, next), entry(link, name, "m44").dump() } };
        const std::vector<CR::LinkResult> results = CR::apply_links(model, recipe, s.p.links, CR::plan_links(model, recipe, s.p.links, updates, {}, [](const std::string &path) { return CR::read_source(path); }, s.aux), changed, s.aux);
        REQUIRE(results.size() == 1);
        INFO(results.front().message);
        CHECK(results.front().status == LinkStatus::Updated);
        CHECK(results.front().parts == 1);
        CHECK(results.front().pieces == 0);
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes) {
                INFO(v->name);
                CHECK((CR::content_id(v->mesh().its) != before[v]) == (v == part));
            }
    }
}

TEST_CASE("Two whole parts of a link are both changed or none, also without memory", "[recut][links][store][memory][whole]")
{
    for (size_t fails_at = 1; fails_at <= 6; ++fails_at) {
        INFO("no memory at request " << fails_at << " after the undo step has begun");
        Stored       s;
        ModelObject *part = s.p.add("l_d", "d.stl", block(50.));
        ModelObject *copy = s.p.project.model.add_object(*part);
        s.store();
        auto plans = plans_from_files(s, { { "l_d", s.write("d", block(54.)), entry("l_d", "d.stl", "m54").dump() } });
        REQUIRE(plans.front().swaps.size() == 2);
        std::set<ObjectID> changed;
        try {
            CR::apply_links(s.p.project.model, s.p.project.recipe, s.p.links, std::move(plans), changed, s.aux, [&](const CR::LinkPlan &) { Memory::start(fails_at); });
        } catch (const std::bad_alloc &) {
        }
        Memory::stop();
        const auto length = [](const ModelObject *o) { return o->volumes.front()->mesh().bounding_box().size().x(); };
        CHECK(length(part) == Approx(length(copy)));
    }
}
