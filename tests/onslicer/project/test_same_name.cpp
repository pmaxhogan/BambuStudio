// Parts that only have the name of a linked part: which of them belong to the link, and when somebody has to say it.
#include <catch2/catch.hpp>

#include "app_project.hpp"
#include "cli.hpp"

#include "onslicer/Inspect.hpp"
#include "onslicer/LinkData.hpp"
#include "onslicer/Update.hpp"

using namespace Fixtures;

namespace {

const std::string File = "part.stl", Kept = "Auxiliaries/Onshape/src/l_a.stl", Gone = "guid-of-a-part-that-is-gone";

enum class Shape { Stored, Other, New };
enum class Is { Linked, Left, Asked };

struct Case
{
    const char              *row;
    bool                     known, guid; // the linked part is there as well; the other one has a guid
    Shape                    shape;       // of the other one
    bool                     kept;        // the project has the mesh file of the link
    std::vector<std::string> guids, not_this;
    Is                       is;
};

indexed_triangle_set shape_of(Shape shape) { return bracket(shape == Shape::Stored ? 40.f : shape == Shape::Other ? 36.f : 48.f); }

Json link_of(const std::string &project) { return Json::parse(Project(project).zip().read(LinkDataEntry))["links"][0]; }

std::string link_json(const std::vector<std::string> &guids, const std::vector<std::string> &not_this, bool kept, const std::string &revision = "e:1")
{
    Json link{ { "id", "l_a" }, { "mesh_file", File }, { "applied", { { "sig", revision } } }, { "bind", { { "guids", guids }, { "pieces", Json::array() } } } };
    if (!not_this.empty())
        link["bind"]["not_this"] = not_this;
    if (kept)
        link["applied"]["src_entry"] = Kept;
    return Json{ { "schema", "onslicer.link/1" }, { "links", { link } } }.dump();
}

// The object "linked" first, if it is there, then those in `others`.
std::string make(const Folder &folder, bool known, const std::vector<std::pair<Shape, bool>> &others, bool kept, const std::vector<std::string> &guids, const std::vector<std::string> &not_this)
{
    std::vector<FixtureObject> objects;
    if (known)
        objects.push_back({ "linked", { { File, shape_of(Shape::Stored) } }, { place({ 40, 40, 5 }) } });
    for (size_t i = 0; i < others.size(); ++i)
        objects.push_back({ "other" + std::to_string(i), { { File, shape_of(others[i].first) } }, { place({ 40. + 60. * double(i), 120, 5 }) } });
    std::map<std::string, std::string> extra{ { LinkDataEntry, link_json(guids, not_this, kept) } };
    if (kept)
        extra[Kept] = read_file(folder.stl("l_a.stl", shape_of(Shape::Stored), "kept"));
    const std::string path = make_project(folder, "p.3mf", objects, extra);
    ZipChanges        changes;
    std::string       config = Project(path).config_text();
    for (size_t i = 0; i < others.size(); ++i)
        if (!others[i].second) {
            const std::string uuid = " uuid=\"guid-other" + std::to_string(i) + "-0\"";
            const size_t      at   = config.find(uuid);
            REQUIRE(at != std::string::npos);
            config.erase(at, uuid.size());
        }
    changes.replace[ModelSettingsEntry] = config;
    rewrite_zip(ZipReader(path), path + ".new", changes);
    boost::filesystem::rename(path + ".new", path);
    return path;
}

int length_of(const std::string &project, size_t object)
{
    const Project now(project);
    return int(std::lround(box_of(to_its(now.mesh(now.objects().at(object).parts[0].mesh))).size().x()));
}

const Json *entry_about(const Json &result, const char *list, const std::string &code)
{
    for (const Json &entry : result.at(list))
        if (entry.value(std::string(list) == "findings" ? "code" : "reason", "") == code)
            return &entry;
    return nullptr;
}

size_t backups_in(const Folder &folder)
{
    const boost::filesystem::path at(folder.file("backups"));
    return boost::filesystem::exists(at) ? size_t(std::distance(boost::filesystem::directory_iterator(at), boost::filesystem::directory_iterator())) : 0;
}

UpdateOptions longer(const Folder &folder, float arm = 48)
{
    UpdateOptions options;
    options.replacements  = { { folder.stl(File, bracket(arm), "arm" + std::to_string(int(arm))), {} } };
    options.backup_folder = folder.file("backups");
    return options;
}

// A linked part that was cut in the app with a record, and in the object "other" a part in one piece with its name.
std::string make_cut_beside(const Folder &folder, const indexed_triangle_set &beside, bool has_guid, std::string &piece)
{
    const auto   mesh = RT::box({ 0., 0., 0. }, { 60., 20., 12. });
    RT::Project  project;
    ModelObject *object           = project.import(File, { mesh });
    object->volumes.front()->name = File;
    object->instances.front()->set_offset(Vec3d(60., 60., 6.));
    ModelObject *other = project.import("other", { beside });
    other->volumes.front()->name               = File;
    other->volumes.front()->source.input_file  = File;
    other->volumes.front()->source.mesh_offset = bounding_box(beside).center().cast<double>();
    other->instances.front()->set_offset(Vec3d(150., 150., 20.));
    project.files = { { File, mesh } };
    Recut::CutCall call;
    call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
    call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    int op          = -1;
    project.cut(object, call, op);
    REQUIRE(project.recorded.can_refresh);
    REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
    const std::string path = save(project.model, folder.file("p.3mf"));
    add_link(path, File, folder.stl(File, mesh, "old"));
    std::string config = Project(path).config_text();
    const Project was(path);
    for (const Object &o : was.objects())
        if (o.name == "other") {
            if (has_guid)
                continue;
            const std::string uuid = " uuid=\"" + o.parts[0].uuid + "\"";
            REQUIRE(config.find(uuid) != std::string::npos);
            config.erase(config.find(uuid), uuid.size());
        } else
            piece = o.parts[0].uuid;
    ZipChanges changes;
    changes.replace[ModelSettingsEntry] = config;
    const std::string ready             = folder.file("q.3mf");
    rewrite_zip(ZipReader(path), ready, changes);
    return ready;
}

} // namespace

TEST_CASE("Which parts with the name of a linked part belong to the link", "[onslicer][links][same-name]")
{
    const std::string mine = "guid-other0-0", linked = "guid-linked-0", foreign = "guid-of-another-part";
    const Case        c    = GENERATE_REF(values<Case>({
        { "0 said no", true, true, Shape::Stored, true, { linked }, { mine }, Is::Left },
        { "0 said no, nothing else there", false, true, Shape::Stored, true, {}, { mine }, Is::Left },
        { "0 said no, and still bound", false, true, Shape::Other, true, { mine }, { mine }, Is::Left },
        { "1a same", true, true, Shape::Stored, false, { linked }, {}, Is::Linked },
        { "1a other", true, true, Shape::Other, true, { linked }, {}, Is::Left },
        { "1b same", true, false, Shape::Stored, false, { linked }, {}, Is::Linked },
        { "1b other", true, false, Shape::Other, true, { linked }, {}, Is::Asked },
        { "1b other, no file", true, false, Shape::Other, false, { linked }, {}, Is::Asked },
        { "2 never knew one", false, true, Shape::Stored, true, {}, {}, Is::Linked },
        { "2 knew one", false, true, Shape::Stored, true, { Gone }, { foreign }, Is::Linked },
        { "2 without a guid", false, false, Shape::Stored, true, { Gone }, {}, Is::Linked },
        { "3a knew one", false, true, Shape::Stored, false, { Gone }, {}, Is::Asked },
        { "3a said no to another", false, true, Shape::Stored, false, {}, { foreign }, Is::Asked },
        { "3b", false, true, Shape::Other, false, {}, {}, Is::Linked },
        { "4 knew one", false, true, Shape::Other, true, { Gone }, {}, Is::Asked },
        { "4 without a guid", false, false, Shape::Other, true, { Gone }, {}, Is::Asked },
        { "4 said no to another", false, true, Shape::Other, true, {}, { foreign }, Is::Asked },
        { "5", false, true, Shape::Other, true, {}, {}, Is::Linked },
        { "5 without a guid", false, false, Shape::Other, true, {}, {}, Is::Linked },
    }));
    INFO("row " << c.row);
    const Folder      folder;
    const std::string project = make(folder, c.known, { { c.shape, c.guid } }, c.kept, c.guids, c.not_this);
    const size_t      other   = c.known ? 1 : 0;
    const std::string hash    = sha256(read_file(project));

    const Json link = inspect(project, {})["links"][0];
    INFO(link.dump(1));
    CHECK(link["parts"].size() == size_t(c.known) + size_t(c.is == Is::Linked));
    CHECK(link["same_name"].size() == size_t(c.is == Is::Left));
    REQUIRE(link["undecided"].size() == size_t(c.is == Is::Asked));
    if (c.is == Is::Asked)
        CHECK(link["undecided"][0] == Json{ { "object_id", Project(project).objects()[other].id }, { "part", 0 } });
    if (!c.known)
        CHECK((link["state"] == "undecided") == (c.is == Is::Asked));
    if (!c.known && c.is == Is::Left)
        CHECK(link["state"] == "no-part");

    // The app goes by the same rule. It does not tell the undecided ones apart here, but when it updates the link.
    {
        LoadedProject app(project);
        Recut::Recipe recipe;
        Recut::load_recipe(app.model, recipe);
        std::set<std::pair<int, int>> in_app, here;
        for (const Recut::LinkedVolume &at : Recut::find_link(app.model, recipe.journal, Recut::read_link_file(app.model).value(), "l_a", app.model.get_auxiliary_file_temp_path()))
            in_app.emplace(int(at.object), int(at.volume));
        const Project is(project);
        for (const char *list : { "parts", "undecided" })
            for (const Json &part : link[list])
                for (size_t o = 0; o < is.objects().size(); ++o)
                    if (Json(is.objects()[o].id) == part["object_id"])
                        here.emplace(int(o), part["part"].get<int>());
        CHECK(in_app == here);
    }

    UpdateOptions options = longer(folder);
    const Json    result  = update(project, options);
    INFO(result.dump(1));
    if (c.is == Is::Linked) {
        CHECK(result["status"] == "written");
        CHECK(length_of(project, other) == 48);
        CHECK(result["skipped"].empty());
        return;
    }
    if (c.is == Is::Left) {
        CHECK(result["status"] == (c.known ? "written" : "unchanged"));
        CHECK(length_of(project, other) == int(std::lround(box_of(shape_of(c.shape)).size().x())));
        const Json *named = entry_about(result, "findings", "same-name-not-linked");
        REQUIRE(named);
        CHECK((*named)["level"] == (c.not_this.empty() ? "warn" : "info")); // nobody has to hear again what somebody has said
        CHECK(result["skipped"].size() == size_t(!c.known));
        return;
    }

    REQUIRE(result["status"] == "needs-decision");
    CHECK(sha256(read_file(project)) == hash);
    const Json &decision = result["decision"];
    CHECK(decision["about"] == "unsure");
    REQUIRE(decision["unsure"].size() == 1);
    const Json &asked = decision["unsure"][0];
    CHECK(asked["link"] == "l_a");
    CHECK(asked["mesh_file"] == File);
    CHECK(asked["reasons"] == Json::array({ "same-name-other-shape" }));
    CHECK(asked["bound"] == c.known);
    REQUIRE(asked["same_name"].size() == 1);
    const Json &part = asked["same_name"][0];
    CHECK(part["name"] == File);
    CHECK(part["object_name"] == "other0");
    CHECK(part["object_id"] == Project(project).objects()[other].id);
    CHECK(part["part"] == 0);
    CHECK(part["guid"] == (c.guid ? Json(mine) : Json()));
    CHECK(part["size_here"][0].get<double>() == Approx(box_of(shape_of(c.shape)).size().x()));
    CHECK(part["size_stored"].is_null() != c.kept);
    if (c.kept)
        CHECK(part["size_stored"][0].get<double>() == Approx(40.));
    const std::string id = part["id"];

    // To name the part is not an answer.
    UpdateOptions named = options;
    named.replacements  = { { options.replacements[0].mesh_file, "part:" + std::to_string(Project(project).objects()[other].id) + "/0" } };
    CHECK(update(project, named)["status"] == "needs-decision");
    if (c.guid) {
        named.replacements[0].part = "guid:" + mine;
        CHECK(update(project, named)["status"] == "needs-decision");
    }
    // Neither is an answer to something else.
    options.same_names = { { "l_a", "0123456789abcdef", true } };
    CHECK(update(project, options)["status"] == "needs-decision");
    options.policy.apply("unsure", "apply");
    CHECK(update(project, options)["status"] == "needs-decision");
    CHECK(sha256(read_file(project)) == hash);

    const int answer = GENERATE(0, 1, 2, 3); // yes, no, nobody to ask twice
    options          = longer(folder);
    if (answer < 2)
        options.same_names = { { "l_a", id, answer == 0 } };
    else
        options.policy.apply("unsure", answer == 2 ? "apply" : "skip");
    const Json        done    = update(project, options);
    INFO("answer " << answer << "\n" << done.dump(1));
    const std::string choice  = answer == 2 ? "apply" : "skip";
    const bool        writes  = answer < 2 || c.known;
    CHECK(done["status"] == (writes ? "written" : "unchanged"));
    CHECK(backups_in(folder) == size_t(writes));
    CHECK((sha256(read_file(project)) == hash) != writes);
    CHECK(length_of(project, other) == (answer == 0 ? 48 : int(std::lround(box_of(shape_of(c.shape)).size().x()))));
    if (c.known)
        CHECK(length_of(project, 0) == 48);
    // Only a link that nothing was updated of counts as skipped.
    const Json *skipped = entry_about(done, "skipped", "same-name-other-shape");
    CHECK((skipped != nullptr) == (answer > 0 && !c.known));
    if (skipped)
        CHECK((*skipped)["link"] == "l_a");
    const Json *left = entry_about(done, "findings", "same-name-other-shape");
    CHECK((left != nullptr) == (answer > 1));
    if (left)
        CHECK((*left)["level"] == "warn");

    const Json        after = link_of(project);
    const std::string guid  = Project(project).objects()[other].parts[0].uuid;
    INFO(after.dump(1));
    const auto has = [&guid](const Json &list) { return std::find(list.begin(), list.end(), Json(guid)) != list.end(); };
    if (answer == 0) {
        CHECK_FALSE(guid.empty());
        CHECK(has(after["bind"]["guids"]));
        CHECK(after["bind"]["guids"].size() == 1 + size_t(c.known));
    } else if (answer == 1) {
        CHECK_FALSE(guid.empty());
        CHECK(has(after["bind"]["not_this"]));
        CHECK(after["bind"]["not_this"].size() == c.not_this.size() + 1);
        CHECK(after["bind"]["guids"].size() == size_t(c.known)); // a guid of a part that is gone says nothing any more
        const Json now = inspect(project, {})["links"][0];
        CHECK(now["same_name"].size() == 1);
        CHECK(now["undecided"].empty());
        const Json *told = entry_about(done, "findings", "same-name-not-linked");
        REQUIRE(told);
        CHECK((*told)["level"] == "info");
    } else
        CHECK((after["bind"].contains("not_this") ? after["bind"]["not_this"].size() : 0) == c.not_this.size());

    // An answer of a person is kept.
    const Json next = update(project, longer(folder, 52));
    INFO(next.dump(1));
    CHECK((next["status"] == "needs-decision") == (answer > 1));
    if (answer == 0)
        CHECK(length_of(project, other) == 52);
    // The caller does not have to know of it.
    if (answer == 1) {
        UpdateOptions given        = longer(folder, 56);
        given.extras.link_data     = link_json(c.known ? std::vector<std::string>{ linked } : std::vector<std::string>{}, {}, c.kept, "e:2");
        const Json    told         = update(project, given);
        INFO(told.dump(1));
        CHECK(told["status"] != "needs-decision");
        CHECK(has(link_of(project)["bind"]["not_this"]));
        CHECK((link_of(project)["applied"]["sig"] == "e:2") == c.known); // no part has the new revision
    }
}

TEST_CASE("A part that has the new shape already is bound without a question", "[onslicer][links][same-name]")
{
    const bool        known = GENERATE(false, true), guid = known ? false : GENERATE(false, true), kept = GENERATE(false, true);
    INFO("the linked part is there " << known << ", guid " << guid << ", kept " << kept);
    const Folder      folder;
    const std::string project = make(folder, known, { { Shape::New, guid } }, kept, { known ? "guid-linked-0" : Gone }, {});
    CHECK(inspect(project, {})["links"][0]["undecided"].size() == 1);
    const Json result = update(project, longer(folder));
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK(result["skipped"].empty());
    CHECK(link_of(project)["bind"]["guids"].size() == 1 + size_t(known));
    CHECK(inspect(project, {})["links"][0]["state"] == "applied");
    CHECK(update(project, longer(folder))["status"] == "unchanged");
    CHECK(update(project, longer(folder, 52))["status"] == "written");
}

TEST_CASE("Each part with the name of a linked one gets its own answer", "[onslicer][links][same-name]")
{
    const Folder      folder;
    const std::string project = make(folder, false, { { Shape::Other, true }, { Shape::New, true }, { Shape::Other, false } }, true, { Gone }, {});
    UpdateOptions     options = longer(folder, 52);
    const Json        result  = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    const Json parts = result["decision"]["unsure"][0]["same_name"];
    REQUIRE(parts.size() == 3);
    CHECK(parts[0]["id"] != parts[2]["id"]);
    options.same_names = { { "l_a", parts[0]["id"], true }, { "l_a", parts[1]["id"], false } };
    CHECK(update(project, options)["status"] == "needs-decision"); // one is missing
    options.same_names.push_back({ "l_a", parts[2]["id"], true });
    SECTION("all")
    {
        const Json done = update(project, options);
        INFO(done.dump(1));
        CHECK(done["status"] == "written");
        CHECK(length_of(project, 0) == 52);
        CHECK(length_of(project, 1) == 48);
        CHECK(length_of(project, 2) == 52);
        CHECK(link_of(project)["bind"]["guids"].size() == 2);
        CHECK(link_of(project)["bind"]["not_this"].size() == 1);
    }
    SECTION("twice for one")
    {
        options.same_names.push_back({ "l_a", parts[2]["id"], false });
        CHECK_THROWS_WITH(update(project, options), Catch::Contains("--same-name is there twice"));
    }
    SECTION("about another link")
    {
        options.same_names.push_back({ "l_b", parts[2]["id"], false });
        CHECK_THROWS_WITH(update(project, options), Catch::Contains("--same-name is not about a link of this call"));
    }
}

TEST_CASE("A part with the stored mesh stands for the linked one", "[onslicer][links][same-name]")
{
    const Folder      folder;
    const std::string project = make(folder, false, { { Shape::Stored, true }, { Shape::Other, true }, { Shape::Other, false } }, true, { Gone }, {});
    const Json        link    = inspect(project, {})["links"][0];
    CHECK(link["parts"].size() == 1);
    CHECK(link["same_name"].size() == 1);
    CHECK(link["undecided"].size() == 1);
    CHECK(link["state"] != "undecided");
    const Json result = update(project, longer(folder));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    CHECK(result["decision"]["unsure"][0]["bound"] == true);
}

TEST_CASE("The question whether a part was moved comes before the one about a name", "[onslicer][links][same-name]")
{
    const Folder      folder;
    const std::string project = make(folder, true, { { Shape::Other, false } }, true, { "guid-linked-0" }, {});
    indexed_triangle_set moved = bracket(40);
    for (stl_vertex &v : moved.vertices)
        v.x() += 10.f;
    UpdateOptions options;
    options.replacements = { { folder.stl(File, moved), {} } };
    const Json first     = update(project, options);
    INFO(first.dump(1));
    REQUIRE(first["status"] == "needs-decision");
    CHECK(first["decision"]["about"] == "moved");
    options.policy.apply("moved", "follow");
    const Json second = update(project, options);
    INFO(second.dump(1));
    REQUIRE(second["status"] == "needs-decision");
    CHECK(second["decision"]["about"] == "unsure");
    CHECK(second["decision"]["choices"]["skip"]["status"] == "planned");
    options.same_names = { { "l_a", second["decision"]["unsure"][0]["same_name"][0]["id"], false } };
    const Json done    = update(project, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written");
    CHECK(length_of(project, 1) == 36);
}

TEST_CASE("One link can have a question about its cut and one about a name", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const std::string ready = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), false, piece);
    const auto        big   = RT::box({ 0., 0., 0. }, { 120., 40., 24. });

    UpdateOptions options;
    options.replacements = { { folder.stl(File, big), "guid:" + piece } };
    const Json asked     = update(ready, options);
    INFO(asked.dump(1));
    REQUIRE(asked["status"] == "needs-decision");
    REQUIRE(asked["decision"]["unsure"].size() == 1);
    const Json &unsure = asked["decision"]["unsure"][0];
    CHECK(unsure["reasons"] == Json::array({ "cut-large-change", "same-name-other-shape" }));
    CHECK(unsure["size_before"][0].get<double>() == Approx(60.));
    CHECK(unsure["bound"] == true);
    REQUIRE(unsure["same_name"].size() == 1);
    options.same_names = { { "l_0", unsure["same_name"][0]["id"], false } };
    const Json one     = update(ready, options);
    REQUIRE(one["status"] == "needs-decision"); // the cut is still open
    CHECK(one["decision"]["unsure"][0]["reasons"] == Json::array({ "cut-large-change" }));
    const bool apply = GENERATE(true, false);
    options.policy.apply("unsure", apply ? "apply" : "skip");
    const Json done = update(ready, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written");
    REQUIRE(done["skipped"].size() == (apply ? 0 : 1));
    if (!apply)
        CHECK(done["skipped"][0]["reason"] == "cut-large-change");
    CHECK(link_of(ready)["bind"]["not_this"].size() == 1);
    CHECK(inspect(ready, {})["links"][0]["pieces"].size() == 2);
}

TEST_CASE("The parts of a link stay together when its cut is left alone", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const bool        copy     = GENERATE(true, false); // of the linked part, else one that somebody says yes to
    const bool        new_data = GENERATE(true, false);
    const auto        mesh = RT::box({ 0., 0., 0. }, { 60., 20., 12. }), big = RT::box({ 0., 0., 0. }, { 120., 40., 24. });
    const std::string project = make_cut_beside(folder, copy ? mesh : RT::box({ 0., 0., 0. }, { 15., 12., 40. }), copy, piece);
    INFO("copy " << copy << ", new link data " << new_data);
    const Json   link   = link_of(project);
    const size_t others = [&] { const Project p(project); size_t i = 0; while (p.objects().at(i).name != "other") ++i; return i; }();
    const auto   length = length_of(project, others);

    UpdateOptions options;
    options.replacements  = { { folder.stl(File, big), "guid:" + piece } };
    options.backup_folder = folder.file("backups");
    const auto name_other = [&] { options.replacements.push_back({ options.replacements[0].mesh_file, "guid:" + Project(project).objects().at(others).parts[0].uuid }); };
    if (copy)
        name_other();
    if (new_data) {
        Json data                          = Json::parse(Project(project).zip().read(LinkDataEntry));
        data["links"][0]["applied"]["sig"] = "e:2";
        options.extras.link_data           = data.dump();
    }
    const std::string kept = Project(project).zip().read(link["applied"]["src_entry"].get<std::string>());
    if (!copy) {
        const Json asked   = update(project, options);
        options.same_names = { { "l_0", asked["decision"]["unsure"][0]["same_name"][0]["id"], true } };
    }
    options.policy.apply("unsure", "skip");
    auto       old  = contents(project);
    const Json left = update(project, options);
    INFO(left.dump(1));
    CHECK(left["status"] == (copy && !new_data ? "unchanged" : "written")); // for the answer, or for the id in the link data
    if (copy) {
        auto now = contents(project);
        old.erase("3D/3dmodel.model"), now.erase("3D/3dmodel.model");
        CHECK(now == old);
    }
    CHECK(left["parts"].empty());
    CHECK(left["objects"].empty());
    REQUIRE(left["skipped"].size() == 1);
    CHECK(left["skipped"][0]["reason"] == "cut-large-change");
    CHECK(length_of(project, others) == length);
    CHECK(link_of(project)["applied"] == link["applied"]);
    CHECK(Project(project).zip().read(link["applied"]["src_entry"].get<std::string>()) == kept);
    if (copy)
        CHECK(link_of(project) == link);
    else
        CHECK(link_of(project)["bind"]["guids"].size() == 1);

    // Nobody is asked about the name again, and then all of them get the new shape.
    options.same_names.clear();
    if (!copy)
        name_other();
    options.policy.apply("unsure", "ask");
    const Json again = update(project, options);
    INFO(again.dump(1));
    REQUIRE(again["status"] == "needs-decision");
    CHECK(again["decision"]["unsure"][0]["reasons"] == Json::array({ "cut-large-change" }));
    options.policy.apply("unsure", "apply");
    const Json done = update(project, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written");
    CHECK(done["objects"].size() == 3);
    CHECK(length_of(project, others) == 120);
    if (new_data)
        CHECK(link_of(project)["applied"]["sig"] == "e:2");
}

TEST_CASE("A call that is not about a link does not ask about its name", "[onslicer][links][same-name]")
{
    const Folder      folder;
    const std::string project = make(folder, false, { { Shape::Other, true } }, true, { Gone }, {});
    UpdateOptions     options;
    options.additions = { { folder.stl("new.stl", block({ 0, 0, 0 }, { 10, 10, 10 })), 1 } };
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK_FALSE(entry_about(result, "findings", "same-name-other-shape"));
}

TEST_CASE("The pieces of a part that is not the linked one are left out like the part itself", "[onslicer][links][same-name][cuts]")
{
    const std::string cut = GENERATE(as<std::string>{}, "both, from two folders", "the other one", "both, from one folder", "together", "together, and a copy alone");
    INFO("cut: " << cut);
    const bool       alone = cut == "together, and a copy alone", together = alone || cut == "together", one_name = together || cut == "both, from one folder";
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const auto   mesh = RT::box({ 0., 0., 0. }, { 60., 20., 12. }), beside = RT::box({ 0., 0., 0. }, { 60., 20., 16. });
    RT::Project  project;
    ModelObject *linked            = project.import(File, { mesh });
    linked->volumes.front()->name  = linked->volumes.front()->source.input_file = File;
    linked->name                   = "linked";
    linked->instances.front()->set_offset(Vec3d(60., 60., 6.));
    ModelVolume *other = nullptr;
    if (together) {
        other = linked->add_volume(*linked->volumes.front());
        other->set_offset(other->get_offset() + Vec3d(0., 40., 0.));
    } else {
        ModelObject *object = project.import("other", { beside });
        object->instances.front()->set_offset(Vec3d(60., 150., 8.));
        other                    = object->volumes.front();
        other->name              = File;
        other->source.input_file = File;
    }
    other->set_part_guid("");
    std::vector<std::string> are_linked{ linked->volumes.front()->ensure_part_guid() };
    const std::string        is_other = other->ensure_part_guid();
    ModelObject             *copy     = alone ? project.import(File, { mesh }) : nullptr;
    if (copy) {
        copy->volumes.front()->name = copy->volumes.front()->source.input_file = File;
        copy->instances.front()->set_offset(Vec3d(60., 200., 6.));
        copy->volumes.front()->set_part_guid("");
        are_linked.push_back(copy->volumes.front()->ensure_part_guid());
    }
    std::string links = link_json(are_linked, { is_other }, true);
    ModelObject *others = other->get_object();
    // As the app does it: a file of the same name from another folder gets a name of its own, "part.stl~2".
    const std::string                  ours = folder.stl(File, mesh, "linked"), theirs = one_name ? ours : folder.stl(File, beside, "other");
    std::map<std::string, std::string> known;
    const auto                         halve = [&](ModelObject *object, const std::string &path) {
        const Recut::CutSources sources = Recut::sources_at_cut(*object, [&path](const std::string &) { return path; }, known);
        known.insert(sources.paths.begin(), sources.paths.end());
        project.files = sources.files;
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int op          = -1;
        project.cut(object, call, op);
        REQUIRE(project.recorded.can_refresh);
        CHECK(Recut::carry_not_this(links, { project.recorded }) == (object == others));
    };
    if (copy)
        halve(copy, ours);
    if (cut != "the other one")
        halve(linked, ours);
    if (!together)
        halve(others, theirs);
    REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
    const std::string path = folder.file("p.3mf");
    ZipChanges        changes;
    changes.add[LinkDataEntry] = links;
    changes.add[Kept]          = read_file(folder.stl("l_a.stl", mesh, "kept"));
    rewrite_zip(ZipReader(save(project.model, folder.file("app.3mf"))), path, changes);

    const Json seen = inspect(path, {})["links"][0];
    INFO(seen.dump(1));
    CHECK(seen["state"] == (cut == "the other one" ? "unverified" : "only-pieces"));
    CHECK(seen["parts"].size() == (cut == "the other one" ? 1 : 0));
    CHECK(seen["pieces"].size() == (cut == "the other one" ? 0 : alone ? 4 : 2));
    CHECK(seen["same_name"].size() == 2);
    CHECK(seen["undecided"].empty());

    // By the name of the file, and as programs do it, by the guids of the parts of the link.
    const bool    by_guid = GENERATE(true, false);
    UpdateOptions options;
    options.policy.apply("moved", "stay");
    options.policy.apply("unsure", "apply");
    options.replacements = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 60., 20., 13. })), {} } };
    if (by_guid) {
        const std::string file = options.replacements[0].mesh_file;
        options.replacements.clear();
        const Project was(path);
        for (const char *list : { "parts", "pieces" })
            for (const Json &at : seen[list])
                for (const Object &o : was.objects())
                    if (at["object_id"] == o.id)
                        options.replacements.push_back({ file, "guid:" + o.parts[at["part"].get<size_t>()].uuid });
        REQUIRE(options.replacements.size() == (cut == "the other one" ? 1 : alone ? 4 : 2));
    }
    // One name in the record: nobody can tell which of the two the file is meant for.
    const bool refused = one_name || (cut == "the other one" && !by_guid);
    const auto old     = contents(path);
    const Json result  = update(path, options);
    INFO("by guid " << by_guid << " " << result.dump(1));
    if (refused) {
        CHECK(result["status"] == "refused");
        REQUIRE(entry_about(result, "findings", "cut-with-another-part"));
        CHECK((*entry_about(result, "findings", "cut-with-another-part"))["level"] == "refuse");
        CHECK(contents(path) == old);
        return;
    }
    REQUIRE(result["status"] == "written");
    std::multiset<int> heights; // of the parts, in mm
    const Project      now(path);
    for (const Object &o : now.objects())
        for (const Part &part : o.parts) {
            const Vec3d size = box_of(to_its(now.mesh(part.mesh))).size();
            heights.insert(int(std::lround(size.minCoeff())));
        }
    CHECK(heights.count(13) == (cut == "the other one" ? 1 : 2));
    CHECK(heights.count(16) == 2);
    CHECK(link_of(path)["bind"]["not_this"].size() == 3); // the part and both pieces
    const Json again = inspect(path, {})["links"][0];
    CHECK(again["same_name"].size() == 2);
    CHECK(again["pieces"].size() == seen["pieces"].size());
}

// For programs that show the question: set ONSLICER_KEEP to a folder and run "[.sample]".
TEST_CASE("Make the sample projects with the name of a linked part", "[.sample]")
{
    const char *const keep = std::getenv("ONSLICER_KEEP");
    REQUIRE(keep);
    const std::string dir = std::string(keep) + "/same-name/";
    boost::filesystem::create_directories(dir + "longer");
    const auto write = [&dir](const std::string &name, bool known, const std::vector<std::pair<Shape, bool>> &others, bool kept) {
        const Folder folder;
        write_file(dir + name + ".3mf", read_file(make(folder, known, others, kept, { known ? "guid-linked-0" : Gone }, {})));
    };
    write("beside-the-linked-part", true, { { Shape::Other, false } }, true);
    write("linked-part-gone", false, { { Shape::Other, true } }, true);
    write("linked-part-gone-two", false, { { Shape::Other, true }, { Shape::New, true } }, true);
    write("linked-part-gone-no-mesh-file", false, { { Shape::Other, true } }, false);
    REQUIRE(its_write_stl_binary((dir + "longer/" + File).c_str(), "", bracket(52)));
}

TEST_CASE("The answer about a name on the command line", "[onslicer][links][same-name][cli]")
{
    const Folder      folder;
    const std::string project = make(folder, false, { { Shape::Other, true } }, true, { Gone }, {}), stl = longer(folder).replacements[0].mesh_file;
    const Run         asked   = run({ "update", project, "--mesh", stl }, folder);
    CHECK(asked.code == 4);
    const std::string id = asked.json["decision"]["unsure"][0]["same_name"][0]["id"];
    for (const std::string wrong : { std::string("l_a"), std::string("l_a=yes"), std::string("l_a=no"), "l_a=maybe:" + id, "l_a=yes:" + id + "0", std::string("l_a=yes:zzzzzzzzzzzzzzzz") })
        CHECK(run({ "update", project, "--mesh", stl, "--same-name", wrong }, folder).code == 2);
    CHECK(run({ "update", project, "--mesh", stl, "--same-name", "l_a=yes:0000000000000000" }, folder).code == 4);
    CHECK(run_exactly({ "--supports", "same-name" }).code == 0);
    const bool yes  = GENERATE(true, false);
    const Run  done = run({ "update", project, "--mesh", stl, "--same-name", std::string("l_a=") + (yes ? "yes:" : "no:") + id }, folder);
    INFO(done.json.dump(1));
    CHECK((done.code == 0 || done.code == 6));
    CHECK(length_of(project, 0) == (yes ? 48 : 36));
}
