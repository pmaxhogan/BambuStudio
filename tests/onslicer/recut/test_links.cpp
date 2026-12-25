// New meshes for parts that are known by their link: found without a selection, whole or cut, and link.json kept in step.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"

#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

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
            CHECK(r[0].message.find("outside Onslicer") != std::string::npos);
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

TEST_CASE("Undo gets back the record and link.json of its time", "[recut][links][undo]")
{
    using Text = std::optional<std::string>;
    for (const Text &record : { Text(), Text(""), Text("{\"a\": 1}\n1 1 5\n") })
        for (const Text &link : { Text(), Text(""), Text("{\n  \"schema\": 1\n}\n") }) {
            Text r("x"), l("x");
            CR::unpack_from_undo(CR::pack_for_undo(record, link), r, l);
            CHECK(r == record);
            CHECK(l == link);
        }
    // Update, undo, something else, undo. Each snapshot takes the texts of its moment, as the program does it.
    Linked p;
    p.add("l_a", "a.stl", block());
    const std::string original = p.links;
    auto              snapshot = [&p] { return CR::pack_for_undo({}, p.links); };
    auto              undo_to  = [&p](const std::string &text) { Text record, link; CR::unpack_from_undo(text, record, link); p.links = link.value_or(""); };
    const std::string before_update = snapshot();
    p.run({ p.update("l_a", "a.stl", block(44.)) });
    CHECK(p.links != original);
    undo_to(before_update);
    const std::string before_move = snapshot();
    undo_to(before_move);
    CHECK(p.links == original);
}

TEST_CASE("link.json is a file of the project", "[recut][links]")
{
    const boost::filesystem::path folder = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("onslicer-links-%%%%%%%%");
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

TEST_CASE("The mesh file of a link is kept in the project, also over an undo", "[recut][links]")
{
    const boost::filesystem::path folder = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("onslicer-links-%%%%%%%%");
    const std::string             aux = (folder / "aux").string();
    boost::filesystem::create_directories(folder / "v2");
    auto write = [&](const std::string &dir, const indexed_triangle_set &mesh) {
        const std::string path = (folder / dir / "a.stl").string();
        REQUIRE(CR::write_solid(path, mesh));
        return path;
    };
    {
        Model              model;
        CR::Recipe         recipe;
        std::string        links, error;
        std::set<ObjectID> changed;
        auto               read = [](const std::string &path) { return CR::read_source(path); };
        ModelObject *      object = model.add_object();
        object->add_volume(TriangleMesh(block()));
        object->add_instance();
        object->volumes[0]->source.input_file = write("", block());
        REQUIRE(CR::set_link(model, recipe.journal, links, entry("l_a", "a.stl").dump(), { 0 }, "p_1", error, aux));
        const auto stored = [&] { return json::parse(links)["links"][0]["applied"]["src_entry"]; };
        const auto kept   = [&](const std::string &name) { return CR::read_source((folder / "aux" / name.substr(std::string("Auxiliaries/").size())).string()); };
        const std::string first = stored().get<std::string>(), before = links;
        CHECK(first.find("Auxiliaries/Onshape/src/l_a.") == 0);
        CHECK(same(*kept(first), block()));

        // The project has a wrong center everywhere; the stored file proves the right one.
        object->volumes[0]->source.mesh_offset = Vec3d(3., 3., 3.);
        const std::string path = write("v2", block(48., 23.));
        const auto        r    = CR::apply_links(model, recipe, links, CR::plan_links(model, recipe, links, { { "l_a", path, "" } }, {}, read, aux), changed, aux);
        CHECK(r[0].status == LinkStatus::Updated);
        CHECK(same(in_world(*object), block(48., 23.)));
        const std::string second = stored().get<std::string>();
        CHECK(second != first);
        CHECK(same(*kept(second), block(48., 23.)));
        // What link.json said before is still true after an undo.
        links = before;
        CHECK(same(*kept(stored().get<std::string>()), block()));
    }
    boost::system::error_code ec;
    boost::filesystem::remove_all(folder, ec);
}
