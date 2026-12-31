// Parts that only have the name of a linked part: which of them belong to the link, and when somebody has to say it.
#include <catch2/catch.hpp>

#include <chrono>

#include "app_project.hpp"
#include "cli.hpp"

#include "onslicer/Centers.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/LinkData.hpp"
#include "onslicer/MeshLooks.hpp"
#include "onslicer/Owners.hpp"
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
    std::vector<std::string> guids;
    Is                       is;
};

indexed_triangle_set shape_of(Shape shape) { return bracket(shape == Shape::Stored ? 40.f : shape == Shape::Other ? 36.f : 48.f); }

Json link_of(const std::string &project) { return Json::parse(Project(project).zip().read(LinkDataEntry))["links"][0]; }

std::string link_json(const std::vector<std::string> &guids, bool kept, const std::string &revision = "e:1")
{
    Json link{ { "id", "l_a" }, { "mesh_file", File }, { "applied", { { "sig", revision } } }, { "bind", { { "guids", guids }, { "pieces", Json::array() } } } };
    if (kept)
        link["applied"]["src_entry"] = Kept;
    return Json{ { "schema", "onslicer.link/1" }, { "links", { link } } }.dump();
}

std::vector<SameName> leave_out_others(const Project &project, LinkData &links, const std::string &path)
{
    CutRecord record = read_cut_record(project);
    return Owners(path, project, record, links, {}).same_names();
}

// The object "linked" first, if it is there, then those in `others`.
std::string make(const Folder &folder, bool known, const std::vector<std::pair<Shape, bool>> &others, bool kept, const std::vector<std::string> &guids)
{
    std::vector<FixtureObject> objects;
    if (known)
        objects.push_back({ "linked", { { File, shape_of(Shape::Stored) } }, { place({ 40, 40, 5 }) } });
    for (size_t i = 0; i < others.size(); ++i)
        objects.push_back({ "other" + std::to_string(i), { { File, shape_of(others[i].first) } }, { place({ 40. + 60. * double(i), 120, 5 }) } });
    std::map<std::string, std::string> extra{ { LinkDataEntry, link_json(guids, kept) } };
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

// A linked part that was cut in the app with a record, where its file has the name `recorded`, and in the object "other" a part
// in one piece with its name. `guid`: the id of the part before it was cut, which is in the record then, as after a cut in the app.
std::string make_cut_beside(const Folder &folder, const indexed_triangle_set &beside, bool has_guid, std::string &piece, const std::string &recorded = File, const std::string &guid = {})
{
    const auto   mesh = RT::box({ 0., 0., 0. }, { 60., 20., 12. });
    RT::Project  project;
    ModelObject *object           = project.import(File, { mesh });
    object->volumes.front()->name = File;
    if (!guid.empty())
        object->volumes.front()->set_part_guid(guid);
    object->instances.front()->set_offset(Vec3d(60., 60., 6.));
    ModelObject *other = project.import("other", { beside });
    other->volumes.front()->name               = File;
    other->volumes.front()->source.input_file  = File;
    other->volumes.front()->source.mesh_offset = bounding_box(beside).center().cast<double>();
    other->instances.front()->set_offset(Vec3d(150., 150., 20.));
    project.files = { { recorded, mesh } };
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
    const std::string mine = "guid-other0-0", linked = "guid-linked-0";
    const Case        c    = GENERATE_REF(values<Case>({
        { "1a same", true, true, Shape::Stored, false, { linked }, Is::Linked },
        { "1a other", true, true, Shape::Other, true, { linked }, Is::Left },
        { "1b same", true, false, Shape::Stored, false, { linked }, Is::Linked },
        { "1b other", true, false, Shape::Other, true, { linked }, Is::Left },
        { "1b other, no file", true, false, Shape::Other, false, { linked }, Is::Left },
        { "2 never knew one", false, true, Shape::Stored, true, {}, Is::Linked },
        { "2 knew one", false, true, Shape::Stored, true, { Gone }, Is::Linked },
        { "2 without a guid", false, false, Shape::Stored, true, { Gone }, Is::Linked },
        { "3a knew one", false, true, Shape::Stored, false, { Gone }, Is::Asked },
        { "3b", false, true, Shape::Other, false, {}, Is::Linked },
        { "4 knew one", false, true, Shape::Other, true, { Gone }, Is::Asked },
        { "4 without a guid", false, false, Shape::Other, true, { Gone }, Is::Asked },
        { "5", false, true, Shape::Other, true, {}, Is::Asked },
        { "5 without a guid", false, false, Shape::Other, true, {}, Is::Asked },
    }));
    INFO("row " << c.row);
    const Folder      folder;
    const std::string project = make(folder, c.known, { { c.shape, c.guid } }, c.kept, c.guids);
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

    // The app takes the same parts, and those that it asks about.
    {
        LoadedProject app(project);
        Recut::Recipe recipe;
        Recut::load_recipe(app.model, recipe);
        std::set<std::pair<int, int>> in_app, here;
        for (const Recut::LinkedVolume &at : Recut::find_link(app.model, recipe.journal, Recut::read_link_file(app.model).value(), "l_a", app.model.get_auxiliary_file_temp_path()))
            in_app.emplace(int(at.object), int(at.volume));
        const Project is(project);
        for (const char *list : { "parts", "undecided" })
            // Beside the known part one without a guid and with another shape is left and named by the app. It is no question there.
            for (const Json &part : c.known && std::string(list) == "undecided" ? Json::array() : link[list])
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
        CHECK((*named)["level"] == "warn");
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
    options.same_names = { { "l_a", "0123456789abcdef" } };
    CHECK(update(project, options)["status"] == "needs-decision");
    options.policy.apply("unsure", "apply");
    CHECK(update(project, options)["status"] == "needs-decision");
    CHECK(sha256(read_file(project)) == hash);

    // An answer in advance settles it as little.
    options = longer(folder);
    options.policy.apply("unsure", "apply");
    CHECK(update(project, options)["status"] == "needs-decision");
    CHECK(sha256(read_file(project)) == hash);

    const int answer = GENERATE(0, 2); // yes, and nobody to ask
    options          = longer(folder);
    if (answer == 0)
        options.same_names = { { "l_a", id } };
    else
        options.policy.apply("unsure", "skip");
    const Json done   = update(project, options);
    INFO("answer " << answer << "\n" << done.dump(1));
    const bool writes = answer == 0 || c.known;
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
    CHECK((left != nullptr) == (answer > 0));
    if (left)
        CHECK((*left)["level"] == "warn");

    const Json        after = link_of(project);
    const std::string guid  = Project(project).objects()[other].parts[0].uuid;
    INFO(after.dump(1));
    if (answer == 0) {
        const Json &guids = after["bind"]["guids"];
        CHECK_FALSE(guid.empty());
        CHECK(std::find(guids.begin(), guids.end(), Json(guid)) != guids.end());
        CHECK(guids.size() == 1 + size_t(c.known));
    } else
        CHECK(after["bind"]["guids"] == Json(c.guids));

    // An answer of a person is kept.
    const Json next = update(project, longer(folder, 52));
    INFO(next.dump(1));
    CHECK((next["status"] == "needs-decision") == (answer > 0));
    if (answer == 0)
        CHECK(length_of(project, other) == 52);
    else {
        UpdateOptions given    = longer(folder, 56);
        given.extras.link_data = link_json(c.guids, c.kept, "e:2");
        given.policy.apply("unsure", "skip");
        const Json told        = update(project, given);
        INFO(told.dump(1));
        CHECK(told["status"] != "needs-decision");
        CHECK(length_of(project, other) == int(std::lround(box_of(shape_of(c.shape)).size().x())));
        CHECK((link_of(project)["applied"]["sig"] == "e:2") == c.known); // no part has the new revision
    }
}

TEST_CASE("Different parts with the name of a link that knows none of them are a question", "[onslicer][links][same-name]")
{
    // The link never had a part, or had one when parts had no uuid yet. If the project keeps its mesh file, no part has that mesh.
    const bool guid = GENERATE(false, true), kept = GENERATE(false, true);
    INFO("guid " << guid << ", kept " << kept);
    const Folder folder;
    const auto   make_with = [&](const std::vector<Shape> &shapes, const std::vector<std::string> &names) {
        std::vector<std::pair<Shape, bool>> parts;
        for (const Shape shape : shapes)
            parts.emplace_back(shape, guid);
        const std::string path = make(folder, false, parts, kept, {});
        Json              data = Json::parse(Project(path).zip().read(LinkDataEntry));
        data["links"][0]["bind"]["object_names"] = names;
        ZipChanges changes;
        changes.replace[LinkDataEntry] = data.dump();
        rewrite_zip(ZipReader(path), path + ".new", changes);
        boost::filesystem::rename(path + ".new", path);
        return path;
    };
    const auto uuid = [](const std::string &project, size_t object) { return Project(project).objects().at(object).parts[0].uuid; };

    SECTION("asked once")
    {
        const std::string project = make_with({ Shape::New, Shape::Other }, GENERATE(true, false) ? std::vector<std::string>{ File } : std::vector<std::string>{});
        const std::string hash    = sha256(read_file(project));
        const Json        link    = inspect(project, {})["links"][0];
        INFO(link.dump(1));
        CHECK(link["state"] == "undecided");
        CHECK(link["parts"].empty());
        CHECK(link["undecided"].size() == 2);

        UpdateOptions options = longer(folder, 52);
        const Json    asked   = update(project, options);
        INFO(asked.dump(1));
        CHECK(sha256(read_file(project)) == hash);
        REQUIRE(asked["status"] == "needs-decision");
        const Json question = asked["decision"]["unsure"][0];
        CHECK(question["bound"] == false);
        REQUIRE(question["same_name"].size() == 2);
        // To put it off is no answer: the parts get no uuid from it.
        UpdateOptions later = options;
        later.policy.apply("unsure", "skip");
        const Json put_off = update(project, later);
        INFO(put_off.dump(1));
        CHECK(put_off["status"] == "unchanged");
        CHECK(sha256(read_file(project)) == hash);
        CHECK(backups_in(folder) == 0);

        const bool both    = GENERATE(false, true);
        options.same_names = { { "l_a", question["same_name"][0]["id"] } };
        if (both)
            options.same_names.push_back({ "l_a", question["same_name"][1]["id"] });
        else
            options.policy.apply("unsure", "apply");
        const Json done = update(project, options);
        INFO("both " << both << "\n" << done.dump(1));
        REQUIRE(done["status"] == "written");
        CHECK(length_of(project, 0) == 52);
        CHECK(length_of(project, 1) == (both ? 52 : 36));
        const std::string first = uuid(project, 0), second = uuid(project, 1);
        CHECK_FALSE(first.empty());
        const Json guids = link_of(project)["bind"]["guids"];
        CHECK(guids == (both ? Json::array({ first, second }) : Json::array({ first })));
        CHECK(second.empty() == (!both && !guid));

        // The answer is kept.
        options            = longer(folder, 56);
        const Json next    = update(project, options);
        INFO(next.dump(1));
        CHECK(next["status"] == "written"); // the other one is beside a known part now
        CHECK(length_of(project, 1) == (both ? 56 : 36));
    }
    SECTION("not asked")
    {
        // Copies of one part, and only one part.
        const bool        copies  = GENERATE(true, false);
        const std::string project = make_with(std::vector<Shape>(copies ? 2 : 1, Shape::Other), { File });
        const Json        result  = update(project, longer(folder, 52));
        INFO("copies " << copies << "\n" << result.dump(1));
        if (kept) { // the mesh in the project says that it is another part
            CHECK(result["status"] == "needs-decision");
            return;
        }
        REQUIRE(result["status"] == "written");
        std::set<std::string> guids;
        const Project         is(project);
        for (size_t o = 0; o < is.objects().size(); ++o) {
            CHECK(length_of(project, o) == 52);
            guids.insert(uuid(project, o));
        }
        CHECK(guids.count("") == 0);
        CHECK(guids.size() == is.objects().size());
        CHECK(link_of(project)["bind"]["guids"].size() == guids.size());
    }
}

TEST_CASE("A linked part that was converted from another unit is refused, and nothing is written", "[onslicer][links][same-name]")
{
    const auto unit = GENERATE(std::pair<const char *, float>{ "source_in_inches", 25.4f }, std::pair<const char *, float>{ "source_in_meters", 1000.f });
    // The link knows the part by its uuid, or the part has a new one or none, or the link never knew one. The offset is that
    // of the mesh file, or zero.
    enum class Uuid { Same, New, None, NoneAndNeverKnown };
    const Uuid is        = GENERATE(Uuid::Same, Uuid::New, Uuid::None, Uuid::NoneAndNeverKnown);
    const bool has_uuid  = is == Uuid::Same || is == Uuid::New;
    const bool by_uuid   = has_uuid && GENERATE(true, false); // else by the name of the mesh file
    const bool kept      = GENERATE(true, false), has_offset = GENERATE(true, false);
    INFO(unit.first << ", uuid " << int(is) << ", by uuid " << by_uuid << ", kept " << kept << ", has offset " << has_offset);
    const Folder         folder;
    const Vec3d          center    = center_of(bracket());
    indexed_triangle_set converted = bracket();
    for (stl_vertex &v : converted.vertices)
        v = (v - center.cast<float>()) * unit.second;

    const std::string                  uuid = "guid-linked-0";
    std::map<std::string, std::string> extra{ { LinkDataEntry, link_json(is == Uuid::NoneAndNeverKnown ? std::vector<std::string>{} : std::vector<std::string>{ is == Uuid::Same ? uuid : Gone }, kept) } };
    if (kept)
        extra[Kept] = read_file(folder.stl("l_a.stl", bracket(), "kept"));
    const std::string path = make_project(folder, "p.3mf", { { "linked", { { File, converted } }, { place({ 100, 100, 5 }) } } }, extra, {}, has_offset ? center : Vec3d(Vec3d::Zero()));
    std::string       config = Project(path).config_text();
    const std::string before = "      <metadata key=\"wall_loops\"";
    REQUIRE(config.find(before) != std::string::npos);
    config.insert(config.find(before), std::string("      <metadata key=\"") + unit.first + "\" value=\"1\"/>\n");
    if (!has_uuid)
        config.erase(config.find(" uuid=\"" + uuid + "\""), uuid.size() + 8);
    ZipChanges changes;
    changes.replace[ModelSettingsEntry] = config;
    const std::string project           = folder.file("converted.3mf");
    rewrite_zip(ZipReader(path), project, changes);
    const Project was(project);
    REQUIRE(was.objects().at(0).parts.at(0).uuid == (has_uuid ? uuid : ""));
    REQUIRE(was.objects()[0].parts[0].setting(unit.first));
    REQUIRE(length_of(project, 0) == std::lround(40 * unit.second));
    const std::string hash = sha256(read_file(project));

    UpdateOptions options             = longer(folder);
    if (by_uuid)
        options.replacements.front().part = "guid:" + uuid;
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    const Json *why = entry_about(result, "findings", "converted-unit");
    REQUIRE(why);
    CHECK((*why)["level"] == "refuse");
    CHECK((*why)["text"] == "the part was converted from another unit, so its mesh cannot be replaced");
    CHECK(sha256(read_file(project)) == hash);
    CHECK(backups_in(folder) == 0);
}

TEST_CASE("The link keeps what its binding says about other parts, and fields that are not known here", "[onslicer][links][same-name]")
{
    // Somebody has said that the second part is none of the link, although it has its name and its mesh.
    const Json                     not_this = Json::array({ "guid-other0-0", "GUID-of-another-part" }), more = { { "x", 1 } };
    const Folder                   folder;
    const std::string              path = make(folder, true, { { Shape::Stored, true } }, true, { "guid-linked-0" });
    Json                           data = Json::parse(Project(path).zip().read(LinkDataEntry));
    data["links"][0]["bind"]["not_this"] = not_this;
    data["links"][0]["bind"]["more"]     = more;
    ZipChanges changes;
    changes.replace[LinkDataEntry] = data.dump();
    const std::string project      = folder.file("q.3mf");
    rewrite_zip(ZipReader(path), project, changes);
    CHECK(inspect(project, {})["links"][0]["parts"].size() == 1);

    const int     given   = GENERATE(0, 1, 2); // no link data, some with `bind`, some without
    INFO("given " << given);
    UpdateOptions options = longer(folder);
    if (given > 0) {
        Json passed = Json::parse(link_json({ "guid-linked-0" }, true, "e:2"));
        if (given == 2)
            passed["links"][0].erase("bind");
        options.extras.link_data = passed.dump();
    }
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK(length_of(project, 0) == 48);
    CHECK(length_of(project, 1) == 40);
    const Json *left = entry_about(result, "findings", "same-name-not-linked");
    REQUIRE(left);
    CHECK((*left)["guid"] == "guid-other0-0");
    CHECK((*left)["text"] == File + " was not updated: it was answered before that it is not the part from " + File + ".");
    const Json bind = link_of(project)["bind"];
    CHECK(bind["guids"] == Json::array({ "guid-linked-0" }));
    CHECK(bind.value("not_this", Json()) == not_this);
    CHECK(bind.value("more", Json()) == more);
}

TEST_CASE("The parts of a link that the caller passes are not mixed with those in the project", "[onslicer][links][same-name]")
{
    const Json bind{ { "guids", { "guid-of-before" } }, { "pieces", { { { "guid", "piece-of-before" } } } }, { "object_names", { "before.stl" } }, { "more", 1 } };
    const auto data = [](const Json &bind) { return LinkData(Json{ { "schema", "onslicer.link/1" }, { "links", { { { "id", "l_a" }, { "mesh_file", File }, { "bind", bind } } } } }.dump()); };
    LinkData   passed = data(Json::object());
    CHECK(passed.inherit_binding(data(bind)));
    CHECK(Json::parse(passed.dump())["links"][0]["bind"] == Json{ { "more", 1 } });
}

TEST_CASE("Pieces that somebody has said are none of the link stay as they are", "[onslicer][links][same-name][cuts][cli]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const std::string made = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece);
    Json              list = Json::array(), data = Json::parse(Project(made).zip().read(LinkDataEntry));
    const Project     was(made);
    for (const Object &o : was.objects())
        list.push_back(o.parts[0].uuid); // of the pieces, and of the other part with this name
    REQUIRE(list.size() == 3);
    data["links"][0]["bind"] = { { "guids", Json::array() }, { "pieces", Json::array() }, { "not_this", list } };
    ZipChanges changes;
    changes.replace[LinkDataEntry] = data.dump();
    const std::string path         = folder.file("listed.3mf");
    rewrite_zip(ZipReader(made), path, changes);
    CHECK(inspect(path, {})["links"][0]["pieces"].empty());

    const std::string hash = sha256(read_file(path)), mesh = folder.stl(File, RT::box({ 0., 0., 0. }, { 60., 20., 13. }));
    const bool        by_name = GENERATE(true, false); // of the file, or by the guid of a piece
    const Run         refused = by_name ? run({ "update", path, "--mesh", mesh }, folder) : run({ "update", path, "--part", "guid:" + piece + "=" + mesh }, folder);
    INFO(refused.json.dump(1));
    CHECK(sha256(read_file(path)) == hash);
    CHECK(refused.code == 1);
    size_t told = 0;
    for (const Json &finding : refused.json["findings"])
        if (finding["code"] == "same-name-not-linked" && std::count(list.begin(), list.end(), finding["guid"]) > 0) {
            ++told;
            CHECK(finding["level"] == "warn");
            CHECK(finding["text"] == File + " was not updated: it was answered before that it is not the part from " + File + ".");
        }
    CHECK(told == (by_name ? 3 : 1));
}

TEST_CASE("Only the pieces of a link are updated when somebody has said that another one is none of it", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const std::string made = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece);
    Json              data = Json::parse(Project(made).zip().read(LinkDataEntry));
    data["links"][0]["bind"] = { { "guids", Json::array() }, { "pieces", Json::array() }, { "not_this", Json::array({ piece }) } };
    ZipChanges changes;
    changes.replace[LinkDataEntry] = data.dump();
    const std::string path         = folder.file("listed.3mf");
    rewrite_zip(ZipReader(made), path, changes);
    CHECK(inspect(path, {})["links"][0]["pieces"].size() == 1);

    UpdateOptions options;
    options.replacements = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 60., 20., 13. })), {} } };
    const Json result    = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const Project now(path);
    for (const Object &o : now.objects())
        CHECK(box_of(to_its(now.mesh(o.parts[0].mesh))).size().z() == Approx(o.name == "other" ? 40. : o.parts[0].uuid == piece ? 12. : 13.));
    CHECK(link_of(path)["bind"]["pieces"].size() == 1);
    CHECK(link_of(path)["bind"]["not_this"] == Json::array({ piece }));
}

TEST_CASE("A part that has the new shape already is bound without a question", "[onslicer][links][same-name]")
{
    const bool        known = GENERATE(false, true), guid = known ? false : GENERATE(false, true), kept = GENERATE(false, true);
    INFO("the linked part is there " << known << ", guid " << guid << ", kept " << kept);
    const Folder      folder;
    const std::string project = make(folder, known, { { Shape::New, guid } }, kept, { known ? "guid-linked-0" : Gone });
    CHECK(inspect(project, {})["links"][0][known ? "same_name" : "undecided"].size() == 1); // beside a known part nobody asks
    const Json result = update(project, longer(folder));
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK(result["skipped"].empty());
    CHECK(link_of(project)["bind"]["guids"].size() == 1);
    CHECK(inspect(project, {})["links"][0]["state"] == "applied");
    CHECK(update(project, longer(folder))["status"] == "unchanged");
    CHECK(update(project, longer(folder, 52))["status"] == "written");
}

TEST_CASE("Each part with the name of a linked one gets its own answer", "[onslicer][links][same-name]")
{
    const Folder      folder;
    const std::string project = make(folder, false, { { Shape::Other, true }, { Shape::New, true }, { Shape::Other, false } }, true, { Gone });
    UpdateOptions     options = longer(folder, 52);
    const Json        result  = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    const Json parts = result["decision"]["unsure"][0]["same_name"];
    REQUIRE(parts.size() == 3);
    CHECK(parts[0]["id"] != parts[2]["id"]);
    options.same_names = { { "l_a", parts[0]["id"] }, { "l_a", parts[2]["id"] } };
    CHECK(update(project, options)["status"] == "needs-decision"); // one is missing
    const bool all = GENERATE(true, false);
    if (all)
        options.same_names.push_back({ "l_a", parts[1]["id"] });
    else
        options.policy.apply("unsure", "skip");
    SECTION("written")
    {
        const Json done = update(project, options);
        INFO(done.dump(1));
        CHECK(done["status"] == "written");
        CHECK(length_of(project, 0) == 52);
        CHECK(length_of(project, 1) == (all ? 52 : 48));
        CHECK(length_of(project, 2) == 52);
        CHECK(link_of(project)["bind"]["guids"].size() == (all ? 3 : 2));
    }
    SECTION("twice for one")
    {
        options.same_names.push_back({ "l_a", parts[2]["id"] });
        CHECK_THROWS_WITH(update(project, options), Catch::Contains("--same-name is there twice"));
    }
    SECTION("about another link")
    {
        options.same_names.push_back({ "l_b", parts[2]["id"] });
        CHECK_THROWS_WITH(update(project, options), Catch::Contains("--same-name is not about a link of this call"));
    }
}

TEST_CASE("Many parts with the name of a link can share a mesh", "[onslicer][links][same-name]")
{
    // 200 parts with one mesh, and a first part with an equal mesh of its own.
    enum class Link { KnowsNone, KnowsTheFirst, HasTheFile, HasAnotherFile };
    const Link link   = GENERATE(Link::KnowsNone, Link::KnowsTheFirst, Link::HasTheFile, Link::HasAnotherFile);
    const bool differ = GENERATE(false, true);
    INFO("link " << int(link) << ", the others differ " << differ);
    const Folder  folder;
    FixtureObject object{ "o", { { File, bracket(40) } }, { place({ 50, 50, 5 }) } };
    for (int i = 0; i < 200; ++i) {
        object.parts.push_back({ File, bracket(differ ? 36.f : 40.f) });
        object.parts.back().shares_mesh_of = i == 0 ? -1 : 1;
    }
    const bool                         kept = link == Link::HasTheFile || link == Link::HasAnotherFile;
    std::map<std::string, std::string> extra{ { LinkDataEntry, link_json(link == Link::KnowsTheFirst ? std::vector<std::string>{ "guid-o-0" } : std::vector<std::string>{}, kept) } };
    if (kept)
        extra[Kept] = read_file(folder.stl("l_a.stl", bracket(link == Link::HasTheFile ? 40.f : 52.f), "kept"));
    const Project project(make_project(folder, "p.3mf", { object }, extra));
    REQUIRE(project.objects()[0].parts.size() == 201);
    LinkData  links(project.zip().read(LinkDataEntry));
    const auto others = leave_out_others(project, links, folder.file("p.3mf"));
    CHECK(project.mesh_reads() == 0); // the app has them already
    // The answers are those from before: all are the linked one, or each of the 200 is another part, or nobody can tell.
    CHECK(others.size() == (!differ && link != Link::HasAnotherFile ? 0 : link == Link::KnowsTheFirst || link == Link::HasTheFile ? 200 : 201));
    for (const SameName &other : others)
        CHECK(other.undecided == (link != Link::KnowsTheFirst && link != Link::HasTheFile));
}

TEST_CASE("A model that components spell in upper and lower case is one model", "[onslicer][links][same-name]")
{
    const Folder  folder;
    FixtureObject object{ "o", { { File, bracket(40) }, { File, bracket(40) }, { File, bracket(40) } }, { place({ 50, 50, 5 }) } };
    object.parts[1].shares_mesh_of = object.parts[2].shares_mesh_of = 0;
    const std::string made = make_project(folder, "p.3mf", { object }, { { LinkDataEntry, link_json({}, true) }, { Kept, read_file(folder.stl("l_a.stl", bracket(40), "kept")) } });
    const std::string Entry = Project(made).objects().at(0).parts.at(0).mesh.entry;
    REQUIRE(Entry == "3D/Objects/object_1.model");
    std::string root = Project(made).root_text();
    for (const char *other : { "3d/objects/OBJECT_1.model", "3D/OBJECTS/object_1.MODEL" }) {
        const size_t at = root.rfind("/" + Entry);
        REQUIRE(at != std::string::npos);
        root.replace(at + 1, Entry.size(), other);
    }
    ZipChanges changes;
    changes.replace[Project(made).root_entry()] = root;
    const std::string path = folder.file("spelled.3mf");
    rewrite_zip(ZipReader(made), path, changes);
    const Project project(path);
    REQUIRE(project.root_text() == root);
    const std::vector<Part> &parts = project.objects().at(0).parts;
    REQUIRE(parts.size() == 3);
    for (const Part &part : parts)
        CHECK(part.mesh.entry == Entry);
    CHECK(project.users(parts[0].mesh) == 3);
    MeshLooks looks(project, Policy().mesh_tolerance);
    for (const Part &part : parts)
        CHECK(looks.is_in_file(part.mesh, project.kept_mesh(Kept)));
    CHECK(looks.counts().reads == 1);
}

// All of these have the same size and as many triangles. The notch is in another place each time, for i < 100.
indexed_triangle_set notched(int i)
{
    const float at = 5.f + float(i) * 0.7f;
    return prism({ { 0, 0 }, { 80, 0 }, { 80, 20 }, { at + 3, 20 }, { at, 10 }, { 0, 20 } }, { { 0, 1, 4 }, { 1, 2, 3 }, { 1, 3, 4 }, { 0, 4, 5 } }, 0.f, 6.f);
}

TEST_CASE("A link can have many parts with its name that all differ", "[onslicer][links][same-name]")
{
    // All parts have different meshes. The link knows the first 50 of them, or none and only has a mesh file.
    const bool knows = GENERATE(true, false), alike = GENERATE(false, true);
    INFO("the link knows 50 parts " << knows << ", all have the same size " << alike);
    const auto               shape = [alike](int i) { return alike ? notched(i) : bracket(20.f + float(i)); };
    const Folder             folder;
    FixtureObject            object{ "o", {}, { place({ 100, 100, 5 }) } };
    std::vector<std::string> guids;
    for (int i = 0; i < 100; ++i) {
        object.parts.push_back({ File, shape(i) });
        if (knows && i < 50)
            guids.push_back("guid-o-" + std::to_string(i));
    }
    std::map<std::string, std::string> extra{ { LinkDataEntry, link_json(guids, !knows) } };
    if (!knows)
        extra[Kept] = read_file(folder.stl("l_a.stl", shape(0), "kept"));
    const Project project(make_project(folder, "p.3mf", { object }, extra));
    LinkData      links(project.zip().read(LinkDataEntry));
    CHECK(leave_out_others(project, links, folder.file("p.3mf")).size() == (knows ? 50 : 99));
}

TEST_CASE("The size and the number of triangles only save comparisons", "[onslicer][links][same-name]")
{
    const indexed_triangle_set plain = block(Vec3f(0, 0, 0), Vec3f(20, 12, 8));
    indexed_triangle_set       stray = plain, flat = plain, tiny = plain, moved = plain, less = plain, wide = plain;
    stray.vertices.emplace_back(90.f, 0.f, 0.f); // no triangle uses it
    flat.indices.emplace_back(0, 0, 1);          // these are no real triangles
    flat.indices.emplace_back(1, 2, 2);
    const int base = int(tiny.vertices.size()); // one smaller than the tolerance, at a corner
    for (const Vec3f &by : { Vec3f(1e-4f, 0, 0), Vec3f(0, 1e-4f, 0), Vec3f(0, 0, 1e-4f) })
        tiny.vertices.push_back(tiny.vertices[0] + by);
    tiny.indices.emplace_back(base, base + 1, base + 2);
    for (stl_vertex &v : moved.vertices)
        v += Vec3f(5, 5, 5);
    less.indices.pop_back();
    // Each corner is within the tolerance, but the box is larger by nearly two of them. The center stays.
    const Vec3d middle = box_of(plain).center();
    for (stl_vertex &v : wide.vertices)
        for (int axis = 0; axis < 3; ++axis)
            v[axis] += float((v[axis] > middle[axis] ? 0.9 : -0.9) * Policy().mesh_tolerance);
    REQUIRE(same_mesh(plain, wide, Vec3d::Zero(), Policy().mesh_tolerance));
    const std::vector<indexed_triangle_set> shapes{ plain, stray, flat, tiny, moved, less, wide, block(Vec3f(0, 0, 0), Vec3f(20, 12, 9)) };

    const Folder  folder;
    FixtureObject object{ "o", {}, { place({ 50, 50, 5 }) } };
    for (const indexed_triangle_set &its : shapes)
        object.parts.push_back({ File, its });
    const Project             project(make_project(folder, "p.3mf", { object }));
    const double              tolerance = Policy().mesh_tolerance;
    const std::vector<Part>  &parts = project.objects().at(0).parts;
    REQUIRE(parts.size() == shapes.size());
    size_t in_file = 0, only_by_hint = 0;
    for (size_t b = 0; b < shapes.size(); ++b) {
        SourceMesh file;
        file.its = to_its(project.mesh(parts[b].mesh));
        for (size_t a = 0; a < shapes.size(); ++a) {
            INFO("part " << a << " and " << b);
            const indexed_triangle_set its      = to_its(project.mesh(parts[a].mesh));
            const bool                 is_there = center_in_file(its, file, {}, tolerance).has_value();
            MeshLooks                  one(project, tolerance); // the file has the same place in memory each time
            CHECK(one.is_in_file(parts[a].mesh, file) == is_there);
            // The same with a place that the project remembers. The project has each mesh with the middle of its box at zero, so the block
            // in `stray` is not in the middle, and only this place is right for it.
            for (const std::optional<Vec3d> &hint : { std::optional<Vec3d>(), std::optional<Vec3d>(Vec3d(-35, 0, 0)) }) {
                const std::optional<Vec3d> right = center_in_file(its, file, hint, tolerance), found = one.center_of(parts[a].mesh, its, file, hint);
                REQUIRE(right.has_value() == found.has_value());
                CHECK((!right || (*right - *found).norm() < 1e-9));
                only_by_hint += right.has_value() && !is_there;
            }
            in_file += is_there;
        }
    }
    CHECK(in_file > shapes.size() + 5); // so not only each with itself
    CHECK(only_by_hint > 0);
    CHECK(in_file < shapes.size() * shapes.size());
}

TEST_CASE("Copies with one remembered place are compared once with a mesh file", "[onslicer][links][same-name]")
{
    const indexed_triangle_set plain = block(Vec3f(0, 0, 0), Vec3f(20, 12, 8));
    const Folder               folder;
    const Project              project(make_project(folder, "p.3mf", { { "o", { { File, plain } }, { place({ 50, 50, 5 }) } } }));
    const MeshKey             &mesh = project.objects().at(0).parts.at(0).mesh;
    const indexed_triangle_set its  = to_its(project.mesh(mesh));
    MeshLooks                  looks(project, Policy().mesh_tolerance);

    // Another shape with the same box, so the size does not tell.
    SourceMesh other;
    other.its = its;
    other.its.vertices[0] += Vec3f(box_of(its).center().cast<float>() - other.its.vertices[0]) * 0.25f;
    REQUIRE((box_of(other.its).size() - box_of(its).size()).norm() < 1e-6);
    const Vec3d hint(-5, -5, -5);
    for (int i = 0; i < 50; ++i)
        CHECK_FALSE(looks.center_of(mesh, its, other, hint));
    CHECK(looks.counts().comparisons == 2); // without the place, and with it
    CHECK_FALSE(looks.center_of(mesh, its, other, Vec3d(-6, -5, -5)));
    CHECK(looks.counts().comparisons == 3);

    // The answer for one place is not the one for another.
    SourceMesh moved;
    moved.its = its;
    for (stl_vertex &v : moved.its.vertices)
        v += Vec3f(5, 5, 5);
    for (int i = 0; i < 2; ++i) {
        CHECK(looks.is_at(mesh, its, moved, Vec3d(5, 5, 5)));
        CHECK_FALSE(looks.is_at(mesh, its, moved, Vec3d::Zero()));
    }
}

TEST_CASE("Small parts are not the ones of a link with a large mesh file", "[onslicer][links][same-name]")
{
    // 40 different parts, and a mesh file with 400 blocks.
    const Folder         folder;
    FixtureObject        object{ "o", {}, { place({ 50, 50, 5 }) } };
    indexed_triangle_set large;
    for (int i = 0; i < 400; ++i)
        its_merge(large, block(Vec3f(float(i % 20) * 3.f, float(i / 20) * 3.f, 0.f), Vec3f(float(i % 20) * 3.f + 2.f, float(i / 20) * 3.f + 2.f, 5.f)));
    for (int i = 0; i < 40; ++i)
        object.parts.push_back({ File, bracket(20.f + float(i)) });
    const Project project(make_project(folder, "p.3mf", { object }, { { LinkDataEntry, link_json({}, true) }, { Kept, read_file(folder.stl("l_a.stl", large, "kept")) } }));
    LinkData      links(project.zip().read(LinkDataEntry));
    CHECK(leave_out_others(project, links, folder.file("p.3mf")).size() == 40);
}

TEST_CASE("Points that are near each other count as work", "[onslicer][links][same-name]")
{
    // Many vertices within one tolerance of each other.
    const int            points = 300;
    indexed_triangle_set mesh   = block(Vec3f(0, 0, 0), Vec3f(20, 20, 20));
    const int            base   = int(mesh.vertices.size());
    for (int i = 0; i < points; ++i)
        mesh.vertices.emplace_back(10.f + float(i) * 1e-5f, 10.f, 10.f);
    for (int i = 0; i + 1 < points; ++i)
        mesh.indices.emplace_back(base + i, base + i + 1, 0);
    Work work{ size_t(-1), "" };
    CHECK(same_mesh(mesh, mesh, Vec3d::Zero(), Policy().mesh_tolerance, &work));
    CHECK(work.done >= size_t(points * points / 2)); // and not only 3 for each vertex
    Work less{ size_t(points * points / 4), "too much" };
    CHECK_THROWS_WITH(same_mesh(mesh, mesh, Vec3d::Zero(), Policy().mesh_tolerance, &less), Catch::Equals("too much"));

    // Also when a part is compared with the mesh file of its link.
    const Folder  folder;
    const Project project(make_project(folder, "p.3mf", { FixtureObject{ "o", { { File, mesh } }, { place({ 50, 50, 5 }) } } }));
    SourceMesh    file;
    file.its = mesh;
    MeshLooks looks(project, Policy().mesh_tolerance);
    CHECK(looks.is_in_file(project.objects().at(0).parts.at(0).mesh, file));
    CHECK(looks.counts().comparisons == 1);
    CHECK(looks.counts().work >= size_t(points * points / 2));
}

TEST_CASE("A single comparison of very many points in one place is stopped at the limit", "[onslicer][links][same-name]")
{
    // All of these points are in one cell, so each one is compared with each.
    indexed_triangle_set mesh = block(Vec3f(0, 0, 0), Vec3f(20, 20, 20));
    const int            base = int(mesh.vertices.size());
    for (int i = 0; i < 32 * 32 * 31; ++i)
        mesh.vertices.emplace_back(float(i % 32) * 1e-4f, float(i / 32 % 32) * 1e-4f, 0.0005f + float(i / 1024) * 1e-4f);
    for (int i = 0; i + 40 < 32 * 32 * 31; ++i)
        mesh.indices.emplace_back(base + i, base + i + 40, 1);
    const size_t points = mesh.vertices.size();
    REQUIRE(points * points > MeshLooks::MaxWork);
    Work work{ MeshLooks::MaxWork, MeshLooks::TooMuch };
    CHECK_THROWS_WITH(same_mesh(mesh, mesh, Vec3d::Zero(), Policy().mesh_tolerance, &work), Catch::Equals("the parts with the name of a link are too many, too large or too dense to compare"));
}

TEST_CASE("The comparison of a part with its own mesh file has a limit", "[onslicer][links][cli]")
{
    // There is one part, and the link knows it. All its points but those of a block are in one cell.
    indexed_triangle_set mesh = block(Vec3f(0, 0, 0), Vec3f(20, 20, 20));
    const int            base = int(mesh.vertices.size()), points = 32 * 32 * 32;
    for (int i = 0; i < points; ++i)
        mesh.vertices.emplace_back(float(i % 32) * 1e-4f, float(i / 32 % 32) * 1e-4f, 0.0005f + float(i / 1024) * 1e-4f);
    for (int i = 0; i + 40 < points; ++i)
        mesh.indices.emplace_back(base + i, base + i + 40, 1);
    REQUIRE(size_t(points) * size_t(points) > MeshLooks::MaxWork + 2 * MeshLooks::WorkForEachRow * (mesh.vertices.size() + mesh.indices.size()));
    const Folder      folder;
    const std::string project = make_project(folder, "p.3mf", { FixtureObject{ "o", { { File, mesh } }, { place({ 50, 50, 5 }) } } },
                                             { { LinkDataEntry, link_json({ "guid-o-0" }, true) }, { Kept, read_file(folder.stl("l_a.stl", mesh, "kept")) } });
    const std::string hash = sha256(read_file(project)), text = "the meshes of this project are too many, too large or too dense to compare";
    CHECK_THROWS_WITH(inspect(project, {}), Catch::Equals(text));
    CHECK_THROWS_WITH(update(project, longer(folder)), Catch::Equals(text));
    CHECK(sha256(read_file(project)) == hash);
    Run seen = run({ "inspect", project }, folder);
    CHECK(seen.code == 1);
    CHECK(seen.json.erase("contract") == 1);
    CHECK(seen.json == Json{ { "status", "error" }, { "code", "error" }, { "error", text } });
}

TEST_CASE("A mesh that many parts share is compared once with an old mesh file", "[onslicer][links]")
{
    // None of the parts has a link. The old mesh file is the right one, or it is another one with the same box, and no cut makes the
    // part out of that one.
    const bool           is_right = GENERATE(true, false);
    indexed_triangle_set old      = bracket(40);
    if (!is_right)
        old.vertices[0] += Vec3f(box_of(old).center().cast<float>() - old.vertices[0]) * 0.25f;
    REQUIRE((box_of(old).size() - box_of(bracket(40)).size()).norm() < 1e-6);
    const auto looks    = [&](int parts) {
        const Folder  folder;
        FixtureObject object{ "o", {}, { place({ 50, 50, 5 }) } };
        for (int i = 0; i < parts; ++i) {
            object.parts.push_back({ File, bracket(40) });
            object.parts.back().shares_mesh_of = i == 0 ? -1 : 0;
        }
        MeshLooks::Counts out;
        UpdateOptions     options = longer(folder);
        options.old_meshes        = { { folder.stl(File, old, "old"), {} } };
        options.looks             = &out;
        const Json result         = update(make_project(folder, "p.3mf", { object }), options);
        CHECK(result["status"] == (is_right ? "written" : "refused"));
        return out;
    };
    const MeshLooks::Counts few = looks(3), many = looks(40);
    CHECK(few.all_reads > 0);
    CHECK(many.all_reads == few.all_reads);
    CHECK(many.comparisons == few.comparisons);
}

TEST_CASE("Each mesh that a file is put into counts, but the first one", "[onslicer][links]")
{
    const Folder  folder;
    const Project project(make_project(folder, "p.3mf", { { "o", { { File, bracket(40) } }, { place({ 50, 50, 5 }) } } }));
    SourceMesh    file;
    file.its = bracket(48);
    const size_t rows = file.its.vertices.size() + file.its.indices.size();
    indexed_triangle_set large = file.its; // twice as many rows as the file
    its_merge(large, file.its);
    {
        MeshLooks looks(project, Policy().mesh_tolerance);
        looks.count_change(bracket(40), file);
        CHECK(looks.counts().work == 0);
        looks.count_change(bracket(41), file);
        CHECK(looks.counts().work >= 2 * rows * MeshLooks::ChangeForEachRow);
    }
    {
        MeshLooks looks(project, Policy().mesh_tolerance);
        looks.count_change(large, file);
        CHECK(looks.counts().work == rows * MeshLooks::ChangeForEachRow);
    }

    // An update asks for it: three meshes of one link, or only one of them.
    const auto work = [&](int parts) {
        FixtureObject            object{ "o", {}, { place({ 50, 50, 5 }) } };
        std::vector<std::string> guids;
        for (int i = 0; i < parts; ++i) {
            object.parts.push_back({ File, bracket(40.f + float(i)) });
            guids.push_back("guid-o-" + std::to_string(i));
        }
        MeshLooks::Counts out;
        UpdateOptions     options = longer(folder);
        options.looks             = &out;
        const Json result         = update(make_project(folder, "q" + std::to_string(parts) + ".3mf", { object }, { { LinkDataEntry, link_json(guids, false) } }), options);
        INFO(result.dump(1));
        CHECK(result["status"] == "written");
        return out.work;
    };
    const size_t one = work(1), three = work(3);
    CHECK(three > one + 2 * 2 * rows * MeshLooks::ChangeForEachRow);
}

TEST_CASE("A mesh without triangles is not compared", "[onslicer][links][same-name]")
{
    const Folder  folder;
    FixtureObject object{ "o", {}, { place({ 50, 50, 5 }) } };
    for (int i = 0; i < 21; ++i)
        object.parts.push_back({ File, notched(i) });
    const std::string                  path    = make_project(folder, "p.3mf", { object });
    std::map<std::string, std::string> entries = contents(path);
    std::string                       &model   = entries.at("3D/Objects/object_1.model");
    const size_t                       begin   = model.find("<triangles>") + 11, end = model.find("</triangles>");
    REQUIRE(begin < end);
    REQUIRE(end != std::string::npos);
    model.erase(begin, end - begin);
    write_zip(path, entries);
    const Project            project(path);
    const std::vector<Part> &parts = project.objects().at(0).parts;
    REQUIRE(parts.size() == 21);
    size_t empty = 0;
    while (empty < parts.size() && !project.mesh(parts[empty].mesh).triangles.empty())
        ++empty;
    REQUIRE(empty < parts.size());
    REQUIRE(!project.mesh(parts[empty].mesh).vertices.empty());
    SourceMesh file;
    file.its = notched(0);
    file.its.indices.clear();
    MeshLooks looks(project, Policy().mesh_tolerance);
    for (const Part &part : parts)
        CHECK_FALSE(looks.is_in_file(part.mesh, file));
    SourceMesh whole;
    whole.its = notched(0);
    CHECK_FALSE(looks.is_in_file(parts[empty].mesh, whole));
    CHECK(looks.counts().comparisons == 0);
}

TEST_CASE("Each mesh adds enough to the limit for the comparisons that it needs", "[onslicer][links][same-name]")
{
    // Flat sheets of 14400 points with a bump. It is at another place in each, near the end of the list, so that nearly all points are
    // found and each part is compared with its file from two places.
    const auto sheet = [](int bump) {
        const int            points = 120;
        indexed_triangle_set out;
        for (int i = 0; i < points * points; ++i)
            out.vertices.emplace_back(float(i / points) + 0.002f, float(i % points) + 0.002f, i == points * points - 1 - bump ? 0.502f : 0.002f);
        for (int i = 0; i + 1 < points; ++i)
            for (int k = 0; k + 1 < points; ++k) {
                const int a = i * points + k;
                out.indices.emplace_back(a, a + points, a + points + 1);
                out.indices.emplace_back(a, a + points + 1, a + 1);
            }
        return out;
    };
    const Folder  folder;
    FixtureObject object{ "o", {}, { place({ 100, 100, 5 }) } };
    const int     others = 6;
    for (int i = 0; i <= others; ++i)
        object.parts.push_back({ File, sheet(5 + i) });
    const Project            project(make_project(folder, "p.3mf", { object }));
    const std::vector<Part> &parts = project.objects().at(0).parts;
    SourceMesh               file, own;
    file.its = sheet(20);
    MeshLooks looks(project, Policy().mesh_tolerance, 0);
    for (int i = 1; i <= others; ++i) {
        CHECK_FALSE(looks.is_in_file(parts[size_t(i)].mesh, file));
    }
    CHECK(looks.counts().comparisons == size_t(others));
    // And one part with its own file.
    own.its = to_its(project.mesh(parts[1].mesh));
    MeshLooks one(project, Policy().mesh_tolerance, 0);
    CHECK(one.is_in_file(parts[1].mesh, own));
}

TEST_CASE("An entry with many meshes is taken apart once for all of them", "[onslicer][project][count]")
{
    const Folder folder;
    const auto   object = [](const std::string &name, int parts, float first) {
        FixtureObject out{ name, {}, { place({ 50, 50, 5 }) } };
        for (int i = 0; i < parts; ++i)
            out.parts.push_back({ name + std::to_string(i), bracket(first + float(i)) });
        return out;
    };
    const std::string path = make_project(folder, "p.3mf", { object("a", 30, 20.f), object("b", 30, 60.f) }, {});
    const Project     project(path);
    std::set<std::string>      entries;
    std::vector<MeshKey>       keys;
    for (const Object &o : project.objects())
        for (const Part &part : o.parts) {
            keys.push_back(part.mesh);
            entries.insert(part.mesh.entry);
        }
    REQUIRE(keys.size() == 60);
    INFO(entries.size() << " entries");
    const auto read = [&project](const MeshKey &key) { return triangle_set_hash(to_its(project.mesh(key))); };
    std::vector<std::string> got;
    for (const MeshKey &key : keys)
        got.push_back(read(key));
    std::printf("%zu meshes in %zu entries, taken apart %zu times\n", keys.size(), entries.size(), project.entry_reads());
    CHECK(project.entry_reads() == entries.size());
    CHECK(project.mesh_reads() == keys.size());
    CHECK(std::set<std::string>(got.begin(), got.end()).size() == keys.size());
    // In any order each one is what a look at it alone gives.
    for (const size_t i : { 0, 59, 1, 58, 29, 30 }) {
        const Project alone(path);
        CHECK(triangle_set_hash(to_its(alone.mesh(keys[i]))) == got[i]);
        CHECK(read(keys[i]) == got[i]);
    }
    CHECK_THROWS_WITH(project.mesh({ keys[0].entry, 999999 }), Catch::Contains("a part has no mesh in the archive: object 999999 in "));
}

TEST_CASE("An update looks once at a mesh that many parts with the name of a link share", "[onslicer][links][same-name]")
{
    // One part has a mesh of its own, all others share another one. They are a question, or are left alone.
    const bool knows = GENERATE(false, true), kept = GENERATE(false, true);
    INFO("the link knows the first part " << knows << ", it has a mesh file " << kept);
    const auto looks = [&](int others) {
        const Folder  folder;
        FixtureObject object{ "o", { { File, bracket(40) } }, { place({ 50, 50, 5 }) } };
        for (int i = 0; i < others; ++i) {
            object.parts.push_back({ File, bracket(36) });
            object.parts.back().shares_mesh_of = i == 0 ? -1 : 1;
        }
        std::map<std::string, std::string> extra{ { LinkDataEntry, link_json(knows ? std::vector<std::string>{ "guid-o-0" } : std::vector<std::string>{}, kept) } };
        if (kept)
            extra[Kept] = read_file(folder.stl("l_a.stl", bracket(knows ? 40.f : 52.f), "kept"));
        MeshLooks::Counts out;
        UpdateOptions     options = longer(folder);
        options.looks             = &out;
        const Json result = update(make_project(folder, "p.3mf", { object }, extra), options);
        INFO(result.dump(1));
        CHECK(result["status"] == (knows ? "written" : "needs-decision"));
        CHECK(std::count_if(result["findings"].begin(), result["findings"].end(), [&](const Json &f) { return f["code"] == (knows ? "same-name-not-linked" : "same-name-other-shape"); }) == others + (knows ? 0 : 1));
        return out;
    };
    const MeshLooks::Counts few = looks(3), many = looks(40);
    CHECK(few.reads > 0);
    CHECK(many.reads == few.reads);
    CHECK(few.all_reads >= few.reads);
    CHECK(many.all_reads == few.all_reads);
    CHECK(many.comparisons == few.comparisons);
    CHECK(many.kept == few.kept);
}

TEST_CASE("A mesh file is not for a part of another link that has its name", "[onslicer][links][same-name]")
{
    const std::string Src = "Auxiliaries/Onshape/src/";
    const Folder      folder;
    const auto        link = [](const std::string &id, const std::string &file, const std::string &guid) {
        return Json{ { "id", id }, { "mesh_file", file }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { guid } }, { "pieces", Json::array() } } } };
    };
    // The part "one" belongs to a.stl and was renamed to b.stl, or it only has b.stl as its source file.
    const auto make_it = [&](const std::vector<Json> &links, bool with_other, bool has_name, std::map<std::string, std::string> files = {}, const std::string &name = "renamed") {
        std::vector<FixtureObject> objects{ { "one", { { "b.stl", bracket(40) } }, { place({ 40, 40, 5 }) } } };
        if (with_other)
            objects.push_back({ "two", { { "b.stl", bracket(36) } }, { place({ 40, 120, 5 }) } });
        files[LinkDataEntry]   = Json{ { "schema", "onslicer.link/1" }, { "links", links } }.dump();
        const std::string path = make_project(folder, "p.3mf", objects, files);
        if (has_name)
            return path;
        const std::string was    = "<metadata key=\"name\" value=\"b.stl\"/>";
        std::string       config = Project(path).config_text();
        REQUIRE(config.find(was) != std::string::npos);
        config.replace(config.find(was), was.size(), "<metadata key=\"name\" value=\"" + name + "\"/>");
        ZipChanges changes;
        changes.replace[ModelSettingsEntry] = config;
        rewrite_zip(ZipReader(path), path + ".new", changes);
        boost::filesystem::rename(path + ".new", path);
        return path;
    };
    const auto        links_in = [](const std::string &project) { return Json::parse(Project(project).zip().read(LinkDataEntry))["links"]; };
    const std::string mesh     = folder.stl("b.stl", bracket(44));
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { mesh, {} } };
    const auto check_named = [](const Json &result, bool has_name, const std::string &belongs = "belongs") {
        const Json *left = entry_about(result, "findings", "same-name-not-linked");
        REQUIRE(left);
        CHECK((*left)["level"] == "warn");
        CHECK((*left)["guid"] == "guid-one-0");
        CHECK((*left)["link"] == "l_b");
        CHECK(left->value("linked_to", Json()) == "l_a");
        CHECK((*left)["text"] == (has_name ? "a part has the name of this mesh file, but it " : "a part that was loaded from a file with this name ") + belongs + " to another link, so it was not updated");
    };

    SECTION("only the part of its own link gets it")
    {
        const bool        has_name = GENERATE(true, false);
        const std::string project  = make_it({ link("l_a", "a.stl", "guid-one-0"), link("l_b", "b.stl", "guid-two-0") }, true, has_name);
        const Json        before   = links_in(project);
        const Json        result   = update(project, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK(result["parts"].size() == 1);
        CHECK(length_of(project, 0) == 40);
        CHECK(length_of(project, 1) == 44);
        CHECK(links_in(project)[0] == before[0]);
        CHECK(links_in(project)[1]["bind"]["guids"] == Json::array({ "guid-two-0" }));
        check_named(result, has_name);

        // Somebody who names the part gets it.
        options.replacements = { { folder.stl("b.stl", bracket(48), "named"), "guid:guid-one-0" } };
        const Json named     = update(project, options);
        INFO(named.dump(1));
        REQUIRE(named["status"] == "written");
        CHECK(length_of(project, 0) == 48);
        CHECK(length_of(project, 1) == 44);
    }
    SECTION("a part that may belong to another link")
    {
        // It has the name of a.stl and was loaded from b.stl. Also when it has the new shape of b.stl already.
        const bool        with_other = GENERATE(true, false);
        const float       arm        = GENERATE(44.f, 40.f);
        const std::string project    = make_it({ link("l_a", "a.stl", Gone), link("l_b", "b.stl", "guid-two-0") }, with_other, false, {}, "a.stl");
        const std::string hash       = sha256(read_file(project)), next = folder.stl("b.stl", bracket(arm), "next");
        const Json        before     = links_in(project);
        INFO("arm " << arm << ", with a part of b.stl " << with_other);
        REQUIRE(inspect(project, {})["links"][0]["undecided"].size() == 1);
        if (with_other) {
            options.replacements = { { next, {} } };
            const Json result    = update(project, options);
            INFO(result.dump(1));
            REQUIRE(result["status"] == "written");
            CHECK(length_of(project, 0) == 40);
            CHECK(length_of(project, 1) == int(arm));
            CHECK(links_in(project)[0] == before[0]);
            check_named(result, false, "may belong");
        } else {
            const Run result = run({ "update", project, "--mesh", next }, folder);
            INFO(result.json.dump(1));
            if (arm == 40.f) { // it has the new mesh of b.stl, so it is the part of that link and up to date
                CHECK(result.code == 0);
                CHECK(links_in(project)[1]["bind"]["guids"] == Json::array({ "guid-one-0" }));
                CHECK(links_in(project)[0] == before[0]);
                return;
            }
            REQUIRE(result.code == 1);
            CHECK(result.json["error"] == "the project has no part for b.stl");
            check_named(result.json, false, "may belong");
            CHECK(sha256(read_file(project)) == hash);
        }
    }
    SECTION("no other part is there")
    {
        const bool        has_name = GENERATE(true, false);
        const std::string project  = make_it({ link("l_a", "a.stl", "guid-one-0"), link("l_b", "b.stl", "guid-two-0") }, false, has_name);
        const std::string hash     = sha256(read_file(project));
        const Run         result   = run({ "update", project, "--mesh", mesh }, folder);
        INFO(result.json.dump(1));
        REQUIRE(result.code == 1);
        REQUIRE(result.json["status"] == "error");
        CHECK(result.json["code"] == "error");
        CHECK(result.json["error"] == "the project has no part for b.stl");
        check_named(result.json, has_name);
        CHECK(sha256(read_file(project)) == hash);
    }
    SECTION("a mesh file without a link is for parts without a link")
    {
        const bool        with_other = GENERATE(true, false), may = GENERATE(false, true), has_name = GENERATE(true, false);
        const std::string project    = make_it({ link("l_a", "a.stl", may ? Gone : "guid-one-0") }, with_other, has_name && !may, {}, may ? "a.stl" : "renamed");
        const std::string hash       = sha256(read_file(project));
        const Json        before     = links_in(project);
        const auto        check_it   = [&](const Json &result) {
            const Json *left = entry_about(result, "findings", "same-name-not-linked");
            REQUIRE(left);
            CHECK((*left)["level"] == "warn");
            CHECK((*left)["guid"] == "guid-one-0");
            CHECK((*left)["link"].is_null());
            CHECK(left->value("linked_to", Json()) == "l_a");
            CHECK((*left)["text"] == (has_name && !may ? "a part has the name of this mesh file, but it " : "a part that was loaded from a file with this name ") + std::string(may ? "may belong" : "belongs") + " to a link, so it was not updated");
        };
        INFO("with a part without a link " << with_other << ", the other one is a question " << may);
        if (with_other) {
            const Json result = update(project, options);
            INFO(result.dump(1));
            REQUIRE(result["status"] == "written");
            CHECK(length_of(project, 0) == 40);
            CHECK(length_of(project, 1) == 44);
            CHECK(links_in(project) == before);
            check_it(result);
        } else {
            const Run result = run({ "update", project, "--mesh", mesh }, folder);
            INFO(result.json.dump(1));
            REQUIRE(result.code == 1);
            CHECK(result.json["error"] == "the project has no part for b.stl");
            check_it(result.json);
            CHECK(sha256(read_file(project)) == hash);
        }
    }
    SECTION("a mesh file without a link goes to a part that the call names")
    {
        // The data of the link fits the part afterwards, but its `mesh_file` stays.
        Json of_a                          = link("l_a", "a.stl", "guid-one-0");
        of_a["applied"]["src_entry"]       = Src + "l_a.stl";
        const std::string project          = make_it({ of_a }, false, true, { { Src + "l_a.stl", read_file(folder.stl("a.stl", bracket(40), "old")) } });
        options.policy.embed_sources       = GENERATE(true, false);
        options.replacements               = { { mesh, "guid:guid-one-0" } };
        const Json result                  = update(project, options);
        INFO("embedded " << options.policy.embed_sources << "\n" << result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK_FALSE(entry_about(result, "findings", "same-name-not-linked"));
        CHECK(length_of(project, 0) == 44);
        const Json now = links_in(project)[0];
        INFO(now.dump(1));
        CHECK(now["mesh_file"] == "a.stl");
        CHECK(now["bind"]["guids"] == Json::array({ "guid-one-0" }));
        CHECK(now["applied"]["sig"].is_null()); // the revision that the part had
        CHECK(now["applied"]["fp"].is_object());
        const Project is(project);
        CHECK(is.zip().has(Src + "l_a.stl") == options.policy.embed_sources);
        if (options.policy.embed_sources) {
            CHECK(now["applied"]["src_entry"] == Src + "l_a.stl");
            CHECK(is.zip().read(Src + "l_a.stl") == read_file(mesh));
        }
        CHECK(inspect(project, {})["links"][0]["state"] == "applied");
    }
}

TEST_CASE("A mesh that parts of two links share is not replaced for one of them", "[onslicer][links][same-name][cli]")
{
    const Folder folder;
    const bool   two_links = GENERATE(true, false), swapped = GENERATE(false, true), by_guid = GENERATE(false, true);
    INFO("two links " << two_links << ", swapped " << swapped << ", by guid " << by_guid);
    FixtureObject object{ "o", { { swapped ? "b.stl" : "a.stl", bracket(40) }, { swapped ? "a.stl" : "b.stl", bracket(40), place({ 0, 60, 0 }) } }, { place({ 50, 50, 5 }) } };
    object.parts[1].shares_mesh_of = 0;
    const std::string of_a = swapped ? "guid-o-1" : "guid-o-0", of_b = swapped ? "guid-o-0" : "guid-o-1";
    const auto        link = [](const std::string &id, const std::string &file, const std::vector<std::string> &guids) {
        return Json{ { "id", id }, { "mesh_file", file }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", guids }, { "pieces", Json::array() } } } };
    };
    Json links = Json::array();
    if (two_links)
        links.push_back(link("l_a", "a.stl", { of_a }));
    links.push_back(link("l_b", "b.stl", two_links ? std::vector<std::string>{ of_b } : std::vector<std::string>{ of_b, of_a }));
    const std::string project = make_project(folder, "p.3mf", { object }, { { LinkDataEntry, Json{ { "schema", "onslicer.link/1" }, { "links", links } }.dump() } });
    REQUIRE(Project(project).users(Project(project).objects().at(0).parts.at(0).mesh) == 2);
    const std::string hash = sha256(read_file(project)), mesh = folder.stl("b.stl", bracket(44));
    const Run         result = by_guid ? run({ "update", project, "--part", "guid:" + of_b + "=" + mesh }, folder) : run({ "update", project, "--mesh", mesh }, folder);
    INFO(result.json.dump(1));
    const Json *shared = entry_about(result.json, "findings", "shared-mesh");
    REQUIRE(shared);
    CHECK((*shared)["count"] == 2);
    if (two_links) {
        CHECK(result.code == 3);
        CHECK(result.json["status"] == "refused");
        CHECK((*shared)["level"] == "refuse");
        CHECK((*shared)["text"] == "parts of two links share this mesh, so it cannot be replaced for one of them alone");
        CHECK(shared->value("links", Json()) == Json::array({ "l_a", "l_b" }));
        CHECK(sha256(read_file(project)) == hash);
    } else {
        CHECK(result.json["status"] == "written");
        CHECK((*shared)["level"] == "info");
        CHECK_FALSE(shared->contains("links"));
        CHECK(length_of(project, 0) == 44);
    }
}

TEST_CASE("A mesh that a part of a link has is not replaced for a part without a link", "[onslicer][links][same-name][cli]")
{
    const Folder folder;
    const bool   swapped = GENERATE(false, true), by_guid = GENERATE(false, true);
    enum class About { NotLinked, Linked, Both };
    const About about = GENERATE(About::NotLinked, About::Linked, About::Both);
    INFO("swapped " << swapped << ", by guid " << by_guid << ", about " << int(about));
    const std::string linked = swapped ? "guid-o-1" : "guid-o-0", other = swapped ? "guid-o-0" : "guid-o-1";
    FixtureObject     object{ "o", { { swapped ? "b.stl" : "a.stl", bracket(40) }, { swapped ? "a.stl" : "b.stl", bracket(40), place({ 0, 60, 0 }) } }, { place({ 50, 50, 5 }) } };
    object.parts[1].shares_mesh_of = 0;
    const Json        link{ { "id", "l_a" }, { "mesh_file", "a.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", std::vector<std::string>{ linked } }, { "pieces", Json::array() } } } };
    Json              links   = Json::array();
    links.push_back(link);
    const std::string project = make_project(folder, "p.3mf", { object }, { { LinkDataEntry, Json{ { "schema", "onslicer.link/1" }, { "links", links } }.dump() } });
    REQUIRE(Project(project).users(Project(project).objects().at(0).parts.at(0).mesh) == 2);
    const std::string        hash = sha256(read_file(project)), mesh = folder.stl(about == About::NotLinked ? "b.stl" : "a.stl", bracket(44));
    std::vector<std::string> args{ "update", project };
    if (about != About::Linked && (by_guid || about == About::Both))
        args.insert(args.end(), { "--part", "guid:" + other + "=" + mesh });
    if (about != About::NotLinked && by_guid)
        args.insert(args.end(), { "--part", "guid:" + linked + "=" + mesh });
    if (!by_guid)
        args.insert(args.end(), { "--mesh", mesh });
    const Run result = run(args, folder);
    INFO(result.json.dump(1));
    const Json *shared = entry_about(result.json, "findings", "shared-mesh");
    REQUIRE(shared);
    CHECK((*shared)["count"] == 2);
    if (about == About::NotLinked) {
        CHECK(result.code == 3);
        CHECK(result.json["status"] == "refused");
        CHECK((*shared)["level"] == "refuse");
        CHECK((*shared)["text"] == "a part without a link shares this mesh with a part of a link, so it cannot be replaced for one of them alone");
        CHECK(shared->value("links", Json()) == Json::array({ "l_a" }));
        CHECK_FALSE(shared->contains("not_linked"));
        CHECK(sha256(read_file(project)) == hash);
        return;
    }
    CHECK(result.json["status"] == "written");
    CHECK((*shared)["level"] == "info");
    CHECK_FALSE(shared->contains("links"));
    const Json named = shared->value("not_linked", Json::array());
    REQUIRE(named.size() == 1);
    CHECK(named[0].value("guid", "") == other);
    CHECK(named[0].value("name", "") == "b.stl");
    CHECK(named[0].value("part", -1) == (swapped ? 0 : 1));
    CHECK(length_of(project, 0) == 44);
}

// A part of l_a that was cut in the app and a whole part of l_b, which has the name now that the mesh file of l_a had then.
struct RenamedLink
{
    std::vector<std::string> pieces, others; // guids
    Json                     links;
    explicit RenamedLink(const std::string &project)
    {
        const Project was(project);
        for (const Object &o : was.objects())
            (o.name == "other" ? others : pieces).push_back(o.parts.at(0).uuid);
        REQUIRE(pieces.size() == 2);
        REQUIRE(others.size() == 1);
        std::map<std::string, std::string> entries = contents(project);
        links                                      = Json::parse(entries.at(LinkDataEntry));
        links["links"][0]["mesh_file"]             = "a.stl";
        links["links"][0]["bind"]                  = Json{ { "guids", pieces }, { "pieces", Json::array() } };
        links["links"].push_back(Json{ { "id", "l_b" }, { "mesh_file", File }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", others }, { "pieces", Json::array() } } } });
        entries[LinkDataEntry] = links.dump();
        write_zip(project, entries);
    }
};

std::map<std::string, Vec3d> sizes_of(const std::string &project) // by guid
{
    std::map<std::string, Vec3d> out;
    const Project                now(project);
    for (const Object &o : now.objects())
        out[o.parts.at(0).uuid] = box_of(to_its(now.mesh(o.parts.at(0).mesh))).size();
    return out;
}

TEST_CASE("The pieces of a cut stay with their link when another link has the name of their file now", "[onslicer][links][same-name][cuts]")
{
    const Folder                   folder;
    const TempFolder               scratch;
    set_temporary_dir(scratch.path());
    std::string                    piece;
    const std::string              project = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece);
    const RenamedLink              made(project);
    const std::vector<std::string> &pieces = made.pieces, &others = made.others;
    const Json                    &links = made.links;
    const std::map<std::string, Vec3d> before = sizes_of(project);

    UpdateOptions options;
    options.replacements  = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 16., 12., 40. }), "new"), {} } };
    options.backup_folder = folder.file("backups");
    const Json result     = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const std::map<std::string, Vec3d> after = sizes_of(project);
    for (const std::string &guid : pieces) {
        REQUIRE(after.count(guid));
        CHECK((after.at(guid) - before.at(guid)).norm() < 1e-3);
    }
    REQUIRE(after.count(others[0]));
    CHECK(after.at(others[0]).x() == Approx(16.));
    CHECK(Json::parse(Project(project).zip().read(LinkDataEntry))["links"][0] == links["links"][0]);
    std::vector<std::string> named;
    for (const Json &f : result["findings"])
        if (f["code"] == "same-name-not-linked") {
            named.push_back(f["guid"]);
            CHECK(f["text"] == "a part that was cut from a file with this name belongs to another link, so it was not updated");
            CHECK(f["link"] == "l_b");
            CHECK(f.value("linked_to", Json()) == links["links"][0]["id"]);
        }
    CHECK(named == pieces);
}

TEST_CASE("The pieces of a cut are updated with the link that knows them, not with the name in the record", "[onslicer][links][same-name][cuts]")
{
    const Folder      folder;
    const TempFolder  scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const std::string project = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece);
    const RenamedLink made(project);
    const std::map<std::string, Vec3d> before = sizes_of(project);
    const std::string longer  = folder.stl("a.stl", RT::box({ 0., 0., 0. }, { 70., 20., 12. }));
    const bool        by_file = GENERATE(true, false);
    INFO("by the mesh file " << by_file);
    UpdateOptions options;
    options.replacements  = { { longer, by_file ? std::string() : "guid:" + made.pieces[0] } };
    options.backup_folder = folder.file("backups");
    const Json result     = update(project, options);
    INFO(result.dump(1));

    // The other link has the name in the record, and its data stays as it is.
    const Project is(project);
    const Json    links = Json::parse(is.zip().read(LinkDataEntry))["links"];
    REQUIRE(links.size() == 2);
    CHECK(links[1] == made.links["links"][1]);
    const std::map<std::string, Vec3d> after = sizes_of(project);
    REQUIRE(after.size() == 3);
    REQUIRE(after.count(made.others[0]));
    CHECK((after.at(made.others[0]) - before.at(made.others[0])).norm() < 1e-3);

    REQUIRE(result["status"] == "written");
    double length = 0.;
    for (const auto &[guid, size] : after)
        if (guid != made.others[0])
            length += size.x();
    CHECK(length == Approx(70.));
    const Json applied = links[0].value("applied", Json::object()), bind = links[0].value("bind", Json::object());
    CHECK(applied.value("fp", Json()).is_object());
    CHECK(bind.value("pieces", Json::array()).size() == 2);
    const std::string kept = applied.value("src_entry", std::string());
    REQUIRE(is.zip().has(kept));
    CHECK(is.zip().read(kept) == read_file(longer));
    const Json cuts = result.value("cuts", Json::array());
    REQUIRE(cuts.size() == 1);
    CHECK(cuts[0].value("link", Json()) == made.links["links"][0]["id"]);
}

// The guids of the parts in a list of inspect, in alphabetical order.
std::vector<std::string> guids_in(const Json &seen, const Json &list)
{
    std::vector<std::string> out;
    for (const Json &at : list)
        for (const Json &object : seen.at("objects"))
            if (object.at("id") == at.at("object_id"))
                out.push_back(object.at("parts").at(at.at("part").get<size_t>()).at("guid"));
    std::sort(out.begin(), out.end());
    return out;
}

void change_links(const std::string &project, const std::function<void(Json &)> &change)
{
    std::map<std::string, std::string> entries = contents(project);
    Json                               data    = Json::parse(entries.at(LinkDataEntry));
    change(data["links"]);
    entries[LinkDataEntry] = data.dump();
    write_zip(project, entries);
}

TEST_CASE("Inspect shows the pieces of a cut with the link that knows them, not with the name in the record", "[onslicer][links][same-name][cuts]")
{
    const Folder             folder;
    const TempFolder         scratch;
    set_temporary_dir(scratch.path());
    std::string              piece;
    const std::string        project = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece);
    const RenamedLink        made(project);
    std::vector<std::string> pieces = made.pieces;
    std::sort(pieces.begin(), pieces.end());
    // The other piece has the guid that a cut in the app gives it, and nobody has said yet which part l_b has.
    const bool all_known = GENERATE(true, false);
    if (!all_known)
        change_links(project, [&](Json &links) {
            links[0]["bind"]["guids"] = Json::array({ made.pieces[0] });
            links[1]["bind"]["guids"] = Json::array();
        });
    const Json seen = inspect(project, {});
    INFO("all are known " << all_known << "\n" << seen.dump(1));
    REQUIRE(seen["links"].size() == 2);
    const Json &link = seen["links"][0], &other = seen["links"][1];
    CHECK(guids_in(seen, link["pieces"]) == pieces);
    CHECK(link["parts"].empty());
    CHECK(link["state"] == "only-pieces");
    CHECK(other["pieces"].empty());
    // The record has pieces with the name of l_b. While l_b lists nothing, nobody knows whether its part is one of those that have the name.
    CHECK(guids_in(seen, other[all_known ? "parts" : "undecided"]) == made.others);
    CHECK(other["same_name"].empty());
    CHECK(other[all_known ? "undecided" : "parts"].empty());
    for (const Json &object : seen["objects"])
        for (const Json &part : object["parts"]) {
            const bool is_piece = std::count(pieces.begin(), pieces.end(), part["guid"].get<std::string>()) > 0;
            CHECK(part["source"]["link"] == (is_piece ? link["id"] : all_known ? other["id"] : Json()));
            CHECK(part["source"]["cut_from"] == (is_piece ? Json(File) : Json()));
        }
}

TEST_CASE("The number of a second file in the record is not the name of a link", "[onslicer][links][same-name][cuts]")
{
    // Its pieces are in no list. But the link may have them, so nobody knows whether another part with the name is its part.
    const Folder      folder;
    const TempFolder  scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const std::string project = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece, File + "~2");
    change_links(project, [](Json &links) { links[0]["applied"].erase("src_entry"); }); // this mesh would say so
    const Json        seen    = inspect(project, {});
    INFO(seen.dump(1));
    CHECK(seen["cut_record"]["files"] == Json::array({ File + "~2" }));
    REQUIRE(seen["links"].size() == 1);
    CHECK(seen["links"][0]["pieces"].empty());
    CHECK(seen["links"][0]["parts"].empty());
    CHECK(seen["links"][0]["undecided"].size() == 1);
}

TEST_CASE("An old mesh file is loaded once for all pieces that were cut from it without a record", "[onslicer][links][cuts]")
{
    const bool kept  = GENERATE(true, false); // by the project, or the call has it
    const auto loads = [kept](int parts) {
        const Folder     folder;
        const TempFolder scratch;
        set_temporary_dir(scratch.path());
        using RT::operator-;
        const auto part = [](double length) { return RT::box({ 0., 0., 0. }, { length, 20., 12. }) - RT::box({ 45., 12., -1. }, { 70., 21., 13. }) - RT::box({ -1., -1., 7. }, { 8., 5., 13. }); };
        const auto  mesh = part(60.);
        RT::Project project;
        for (int i = 0; i < parts; ++i) {
            ModelObject *object           = project.import(File, { mesh });
            object->volumes.front()->name = File;
            object->instances.front()->set_offset(Vec3d(60., 40. + 40. * i, 6.));
            Recut::CutCall call;
            call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(10., 0., 0.), RT::rotation_to(Vec3d::UnitX()));
            call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
            int  op         = -1;
            char side       = 'A';
            for (ModelObject *piece : project.cut(object, call, op)) {
                piece->name                  = File + '_' + side++; // as in the app
                piece->volumes.front()->name = File;
            }
        }
        const std::string                  path    = save(project.model, folder.file("p.3mf"));
        std::map<std::string, std::string> entries = contents(path);
        MeshLooks::Counts out;
        UpdateOptions     options;
        if (kept) {
            entries["Auxiliaries/Onshape/src/" + File] = read_file(folder.stl(File, mesh, "kept"));
            write_zip(path, entries);
        } else
            options.old_meshes = { { folder.stl(File, mesh, "old"), {} } };
        options.backup_folder = folder.file("backups");
        options.looks         = &out;
        options.replacements  = { { folder.stl(File, part(64.)), {} } };
        const Json result     = update(path, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        const std::map<std::string, Vec3d> sizes = sizes_of(path);
        CHECK(sizes.size() == size_t(2 * parts));
        double length = 0.;
        for (const auto &[guid, size] : sizes)
            length += size.x();
        CHECK(length == Approx(64. * parts));
        return out.old_loads;
    };
    const size_t one = loads(1);
    CHECK(one > 0);
    CHECK(one <= 2); // as it is in the file, and moved to the center
    CHECK(loads(4) == one);
}

TEST_CASE("Parts that only have the shape of pieces are asked about and never updated", "[onslicer][links][same-name][cuts][cli]")
{
    // The part of the link was cut with a record, and then the pieces got other ids. The project keeps the mesh file of the link.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       first;
    const std::string project = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, first);
    std::map<std::string, std::string> entries = contents(project);
    std::string                       &config  = entries.at(ModelSettingsEntry);
    std::vector<std::string>           names;
    {
        const Project was(project);
        for (const Object &o : was.objects())
            if (o.name != "other") {
                const std::string &uuid = o.parts.at(0).uuid;
                const size_t       at   = config.find(uuid);
                REQUIRE(at != std::string::npos);
                config.replace(at, uuid.size(), "somebody-else-" + std::to_string(names.size()));
                names.push_back(o.name);
            }
    }
    REQUIRE(names.size() == 2);
    write_zip(project, entries);
    const std::string hash = sha256(read_file(project)), mesh = folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. }));
    const std::string code = "cut-found-by-shape";
    const auto        call = [&](std::vector<std::string> more) {
        std::vector<std::string> args{ "update", project, "--part", "guid:somebody-else-0=" + mesh };
        args.insert(args.end(), more.begin(), more.end());
        return run(args, folder);
    };
    // Also the policy cannot say yes.
    for (const std::vector<std::string> &more : std::vector<std::vector<std::string>>{ {}, { "--set", "levels." + code + "=info" }, { "--set", "levels." + code + "=warn" } }) {
        const Run asked = call(more);
        INFO(asked.json.dump(1));
        CHECK(asked.code == 4);
        CHECK(asked.json.value("status", "") == "needs-decision");
        size_t count = 0;
        for (const Json &finding : asked.json["findings"])
            if (finding["code"] == code) {
                ++count;
                CHECK(finding["level"] == "ask");
                CHECK(finding["file"] == File);
                CHECK(finding["text"] == names[count - 1] + " has the shape of a piece of " + File + ", but the project does not know it as one, so it was not updated.");
            }
        CHECK(count == 2);
        const Json unsure = asked.json["decision"]["unsure"];
        REQUIRE(unsure.size() == 1);
        CHECK(unsure[0]["reasons"] == Json::array({ code }));
        REQUIRE(unsure[0]["parts"].size() == 2);
        for (const Json &part : unsure[0]["parts"])
            CHECK(part.value("by", "") == "shape");
        for (const char *choice : { "apply", "skip" })
            CHECK(asked.json["decision"]["choices"][choice]["skipped"][0]["reason"] == code);
        CHECK(sha256(read_file(project)) == hash);
    }
    for (const char *answer : { "apply", "skip" }) {
        const Run left = call({ "--when-unsure", answer });
        INFO(answer << " " << left.json.dump(1));
        CHECK(left.code == 6);
        CHECK(left.json.value("status", "") == "unchanged");
        REQUIRE(left.json["skipped"].size() == 1);
        CHECK(left.json["skipped"][0]["reason"] == code);
        const Json *skipped = entry_about(left.json, "findings", "cut-skipped");
        REQUIRE(skipped);
        CHECK((*skipped)["text"] == names[0] + ", " + names[1] + " have the shape of pieces of " + File + ", but the project does not know them as such, so nothing from this file was changed.");
        CHECK(sha256(read_file(project)) == hash);
    }
}

TEST_CASE("A link is left when a part that is none of it has the mesh of its part, and other links are updated", "[onslicer][links][same-name][cli]")
{
    const Folder  folder;
    const bool    alone = GENERATE(true, false), passed = GENERATE(false, true); // no other link; the caller has new data for the links
    FixtureObject object{ "o", { { File, bracket(40) }, { "copy", bracket(40) }, { "other.stl", bracket(30) } }, { place({ 50, 50, 5 }) } };
    object.parts[1].shares_mesh_of = 0;
    Json data = Json::parse(link_json({ "guid-o-0" }, false));
    data["links"][0]["bind"]["not_this"] = Json::array({ "guid-o-1" });
    data["links"].push_back(Json{ { "id", "l_other" }, { "mesh_file", "other.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { "guid-o-2" } }, { "pieces", Json::array() } } } });
    const std::string project = make_project(folder, "p.3mf", { object }, { { LinkDataEntry, data.dump() } }), hash = sha256(read_file(project));
    std::vector<std::string> args{ "update", project, "--mesh", folder.stl(File, bracket(48), "new") };
    if (!alone)
        args.insert(args.end(), { "--mesh", folder.stl("other.stl", bracket(35), "new") });
    if (passed) {
        Json newer = data;
        for (Json &link : newer["links"])
            link["applied"]["sig"] = "e:2";
        write_file(folder.file("l.json"), newer.dump());
        args.insert(args.end(), { "--link-data", folder.file("l.json") });
    }
    const Run result = run(args, folder);
    INFO(result.json.dump(1));
    CHECK(result.code == 6);
    CHECK(result.json["status"] == (alone && !passed ? "unchanged" : "written"));
    const Json *shared = entry_about(result.json, "findings", "shared-mesh");
    REQUIRE(shared);
    CHECK((*shared)["level"] == "warn");
    CHECK((*shared)["text"] == File + " shares its mesh with copy, and it was answered before that copy is not the part from " + File + ", so the mesh was not replaced.");
    REQUIRE(result.json["skipped"].size() == 1);
    CHECK(result.json["skipped"][0]["reason"] == "shared-mesh");
    CHECK(result.json["skipped"][0]["link"] == "l_a");
    const Project now(project);
    const auto    length = [&now](size_t part) { return box_of(to_its(now.mesh(now.objects()[0].parts[part].mesh))).size().x(); };
    CHECK(length(0) == Approx(40.));
    CHECK(length(1) == Approx(40.));
    CHECK(length(2) == Approx(alone ? 30. : 35.));
    const Json links = Json::parse(now.zip().read(LinkDataEntry))["links"];
    CHECK(links[0]["applied"]["sig"] == "e:1"); // it still speaks of the mesh that is there
    CHECK(links[0]["bind"] == data["links"][0]["bind"]);
    if (alone && !passed)
        CHECK(sha256(read_file(project)) == hash);
}

namespace {

// A linked part with halves of different shapes, and beside it a part of another link, "other.stl". The halves were cut in the app, and
// then they got ids that nobody knows. The record has them under the name of the file, or, when the tool made it, under the id of the
// link. With `copied` there is a copy of the first half. `equal`: both halves have the same shape. `known`: the other link knows its part.
// Without `named` the objects have other names than the app gives them, and stand elsewhere. `keep_first`: the first half still has its id.
// `whole`: there is an uncut copy, which the link knows. Without `kept` the project does not have the mesh file.
struct LostPieces
{
    std::string                        path, other, first, of_whole; // the guids of the other part, of a half that keeps its id, and of the uncut copy
    std::vector<std::string>           names;       // of the objects with the halves
    std::map<std::string, std::string> meshes;      // the entries with their meshes
    static indexed_triangle_set part(double length)
    {
        using RT::operator-;
        return RT::box({ 0., 0., 0. }, { length, 20., 12. }) - RT::box({ 45., 12., -1. }, { 70., 21., 13. }) - RT::box({ -1., -1., 7. }, { 8., 5., 13. });
    }
    LostPieces(const Folder &folder, bool by_link, bool copied = false, bool equal = false, bool known = true, bool named = true, bool keep_first = false, bool whole = false, bool kept = true)
    {
        const auto part = [equal](double length) { return equal ? RT::box({ 0., 0., 0. }, { length, 20., 12. }) : LostPieces::part(length); };
        RT::Project  project;
        ModelObject *object           = project.import(File, { part(60.) });
        object->volumes.front()->name = File;
        object->instances.front()->set_offset(Vec3d(60., 60., 6.));
        ModelObject *beside = project.import("other", { RT::box({ 0., 0., 0. }, { 15., 12., 40. }) });
        beside->volumes.front()->name = beside->volumes.front()->source.input_file = "other.stl";
        beside->instances.front()->set_offset(Vec3d(150., 150., 20.));
        if (whole) {
            ModelObject *copy           = project.import("whole", { part(60.) });
            copy->volumes.front()->name = copy->volumes.front()->source.input_file = File;
            copy->instances.front()->set_offset(Vec3d(60., 160., 6.));
        }
        project.files = { { File, part(60.) } };
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(equal ? 0. : 10., 0., 0.), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int  op         = -1;
        char side       = 'A';
        std::vector<ModelObject *> halves;
        for (ModelObject *piece : project.cut(object, call, op)) {
            piece->name                  = File + '_' + side++; // as in the app
            piece->volumes.front()->name = File;
            halves.push_back(piece);
        }
        REQUIRE(halves.size() == 2);
        if (!named)
            for (size_t i = 0; i < 2; ++i) {
                halves[i]->name = "thing " + std::to_string(i);
                halves[i]->instances.front()->set_offset(halves[i]->instances.front()->get_offset() + Vec3d(0., 40. + 30. * double(i), 0.));
                halves[i]->volumes.front()->source.mesh_offset = Vec3d::Zero(); // that says which half it is, too
            }
        if (copied) {
            ModelObject *copy = project.model.add_object(*halves[0]);
            copy->name        = "copy_A";
            copy->instances.front()->set_offset(copy->instances.front()->get_offset() + Vec3d(0., 60., 0.));
        }
        if (!by_link)
            REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
        path = save(project.model, folder.file("p.3mf"));
        add_link(path, File, folder.stl(File, part(60.), "old"));
        if (by_link) {
            UpdateOptions once;
            once.backup_folder = folder.file("backups");
            once.replacements  = { { folder.stl(File, part(62.), "once"), {} } };
            REQUIRE(update(path, once)["status"] == "written");
            REQUIRE(read_cut_record(Project(path)).files == std::set<std::string>{ "l_0" });
        }
        std::map<std::string, std::string> entries = contents(path);
        std::string                       &config  = entries.at(ModelSettingsEntry);
        const Project                      was(path);
        for (const Object &o : was.objects()) {
            const std::string uuid = o.parts.at(0).uuid;
            if (o.name == "other") {
                other = uuid;
                continue;
            }
            if (o.name == "whole") {
                of_whole = uuid;
                continue;
            }
            if (keep_first && first.empty()) {
                first = uuid;
                continue;
            }
            const size_t at = config.find(uuid);
            REQUIRE(at != std::string::npos);
            config.replace(at, uuid.size(), "somebody-else-" + std::to_string(names.size()));
            names.push_back(o.name);
            meshes[o.parts.at(0).mesh.entry] = was.zip().read(o.parts.at(0).mesh.entry);
        }
        Json data = Json::parse(entries.at(LinkDataEntry));
        data["links"][0]["bind"] = { { "guids", whole ? Json::array({ of_whole }) : Json::array() }, { "pieces", Json::array() } };
        if (!kept) {
            entries.erase(data["links"][0]["applied"]["src_entry"].get<std::string>());
            data["links"][0]["applied"].erase("src_entry");
        }
        data["links"].push_back(Json{ { "id", "l_other" }, { "mesh_file", "other.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", known ? Json::array({ other }) : Json::array() }, { "pieces", Json::array() } } } });
        entries[LinkDataEntry] = data.dump();
        write_zip(path, entries);
    }
};

} // namespace

// What the plan of the re-cut code says about the halves: "ask" and "left" have the names of the parts.
struct CorePlan
{
    std::multiset<std::string> ask, left;
    bool                       ambiguous = false;
    CorePlan(const std::string &path, const std::string &recorded, const indexed_triangle_set &now)
    {
        LoadedProject       loaded(path);
        Recut::Recipe       recipe;
        REQUIRE(Recut::load_recipe(loaded.model, recipe) != Recut::LoadStatus::Unreadable);
        const Recut::RefreshPlan plan = Recut::plan_refresh(loaded.model, recipe, { { recorded, now } }, Recut::Options());
        for (const Recut::ShapeOnly &part : plan.by_shape)
            ask.insert(part.name);
        for (const Recut::LeftPart &part : plan.left)
            left.insert(part.name);
        ambiguous = plan.has(Recut::Reason::PieceAmbiguous);
        CHECK(plan.has(Recut::Reason::FoundByShape) == !ask.empty());
    }
};

TEST_CASE("The tool does the same as the app with parts that only have the shape of pieces", "[onslicer][links][same-name][cuts][cli]")
{
    // The four corners: another part of the project is known or none is, and the halves are equal or not. Equal ones can be told apart by the
    // names of their objects, or by nothing.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool       known = GENERATE(false, true), equal = GENERATE(false, true), named = GENERATE(true, false), by_link = equal || !named ? false : GENERATE(false, true);
    const bool        kept = by_link ? true : GENERATE(true, false);
    const std::string by   = named ? GENERATE(std::string("guid"), std::string("mesh"), std::string("cut")) : std::string("guid");
    const LostPieces  made(folder, by_link, false, equal, known, named, false, false, kept);
    INFO("the mesh file is kept " << kept << ", called by " << by);
    INFO("another part is known " << known << ", equal halves " << equal << ", named as by the app " << named << ", the record has the id of the link " << by_link);
    const indexed_triangle_set now = equal ? RT::box({ 0., 0., 0. }, { 64., 20., 12. }) : LostPieces::part(64.);
    const CorePlan             core(made.path, by_link ? "l_0" : File, now);
    const std::multiset<std::string> both(made.names.begin(), made.names.end());
    // This is what is ruled. When the re-cut code changes, it shows here.
    CHECK(core.ask == (known || (equal && !named) ? std::multiset<std::string>() : both));
    CHECK(core.left == (known ? both : std::multiset<std::string>()));
    CHECK(core.ambiguous == (!known && equal && !named));

    const std::string hash = sha256(read_file(made.path)), stl = folder.stl(File, now);
    for (const std::vector<std::string> &answer : std::vector<std::vector<std::string>>{ {}, { "--when-unsure", "apply" }, { "--when-unsure", "skip" } }) {
        std::vector<std::string> args{ "update", made.path };
        if (by == "mesh")
            args.insert(args.end(), { "--mesh", stl });
        else if (by == "cut")
            args.insert(args.end(), { "--part", "cut:" + std::string(by_link ? "l_0" : "part.stl") + "=" + stl });
        else
            args.insert(args.end(), { "--part", "guid:somebody-else-0=" + stl, "--part", "guid:somebody-else-1=" + stl });
        args.insert(args.end(), answer.begin(), answer.end());
        const Run result = run(args, folder);
        INFO((answer.empty() ? "no answer" : answer.back()) << " " << result.json.dump(1));
        CHECK(sha256(read_file(made.path)) == hash);
        std::multiset<std::string> ask, left;
        for (const Json &finding : result.json["findings"])
            if (finding["code"] == "cut-found-by-shape") {
                (finding["level"] == "ask" ? ask : left).insert(finding["piece"].get<std::string>());
                const std::string text = finding["piece"].get<std::string>() + " has the shape of a piece of " + File + ", but the project does not know it as one";
                CHECK(finding["text"] == text + (finding["level"] == "ask" ? ", so it was not updated." : ". It stays as it is."));
            }
        CHECK(ask == (answer.empty() ? core.ask : std::multiset<std::string>()));
        CHECK(left == core.left);
        if (core.ambiguous) {
            CHECK(result.code == 3);
            CHECK(entry_about(result.json, "findings", "cut-piece-ambiguous"));
        } else
            CHECK(result.code == (known ? 1 : answer.empty() ? 4 : 6));
    }
}

TEST_CASE("Another link is updated while parts that only have the shape of pieces are left", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool       by_link = GENERATE(false, true), known = GENERATE(false, true), has_file = by_link ? true : GENERATE(true, false);
    const LostPieces made(folder, by_link, false, false, known, true, false, false, has_file);
    INFO("the record has the id of the link " << by_link << ", another part is known " << known);
    REQUIRE(made.names.size() == 2);
    const std::map<std::string, std::string> entries    = contents(made.path);
    const Json                               first_link = Json::parse(entries.at(LinkDataEntry))["links"][0];
    const std::string                        kept       = first_link["applied"].value("src_entry", "");

    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl(File, LostPieces::part(64.)), "guid:somebody-else-0" }, { folder.stl("other.stl", RT::box({ 0., 0., 0. }, { 15., 12., 44. })), "guid:" + made.other } };
    if (!known) {
        CHECK(update(made.path, options)["status"] == "needs-decision");
        options.policy.apply("unsure", GENERATE("apply", "skip"));
    }
    const Json result = update(made.path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    REQUIRE(result["skipped"].size() == 1);
    CHECK(result["skipped"][0]["reason"] == "cut-found-by-shape");
    CHECK(result["skipped"][0]["link"] == "l_0");
    if (!known) {
        const Json *skipped = entry_about(result, "findings", "cut-skipped");
        REQUIRE(skipped);
        CHECK((*skipped)["text"] == made.names[0] + ", " + made.names[1] + " have the shape of pieces of " + File + ", but the project does not know them as such, so nothing from this file was changed.");
    }
    const Project now(made.path);
    for (const Object &o : now.objects())
        if (o.name == "other")
            CHECK(box_of(to_its(now.mesh(o.parts[0].mesh))).size().z() == Approx(44.));
    for (const auto &[entry, text] : made.meshes)
        CHECK(now.zip().read(entry) == text);
    const Json links = Json::parse(now.zip().read(LinkDataEntry))["links"];
    CHECK(links[0] == first_link);
    if (has_file)
        CHECK(now.zip().read(kept) == entries.at(kept));
    CHECK(links[1]["applied"].contains("fp"));
}

TEST_CASE("No call writes parts of which only the shape says that they are pieces (item 44)", "[onslicer][links][same-name][cuts][cli]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool        by_link = GENERATE(false, true), known = GENERATE(false, true);
    const std::string by = GENERATE("guid", "mesh", "cut");
    const LostPieces  made(folder, by_link, false, false, known);
    const std::string stl = folder.stl(File, LostPieces::part(64.)), hash = sha256(read_file(made.path));
    std::vector<std::string> args{ "update", made.path };
    if (by == "guid")
        args.insert(args.end(), { "--part", "guid:somebody-else-0=" + stl, "--part", "guid:somebody-else-1=" + stl });
    else if (by == "mesh")
        args.insert(args.end(), { "--mesh", stl });
    else
        args.insert(args.end(), { "--part", "cut:" + std::string(by_link ? "l_0" : "part.stl") + "=" + stl });
    const Run result = run(args, folder);
    INFO("the record has the id of the link " << by_link << ", another part is known " << known << ", called by " << by << "\n" << result.json.dump(1));
    CHECK(result.code == (known ? 1 : 4));
    CHECK(entry_about(result.json, "findings", "cut-found-by-shape"));
    CHECK(sha256(read_file(made.path)) == hash);
}

TEST_CASE("A half that lost its id is no part of the link after an update of the other half either (item 44)", "[onslicer][links][same-name][cuts]")
{
    // The other half keeps its id, or there is an uncut copy that the link knows. Two updates, one after the other.
    enum class By { Known, All, Mesh };
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool       whole = GENERATE(false, true), half = whole ? GENERATE(false, true) : true, named = GENERATE(true, false);
    const By         by    = GENERATE(By::Known, By::All, By::Mesh);
    const LostPieces made(folder, false, false, false, true, named, half, whole);
    INFO("an uncut copy " << whole << ", one half is known " << half << ", named as by the app " << named << ", called by " << int(by));
    REQUIRE(made.names.size() == (half ? 1 : 2));
    if (half) // as after an update
        change_links(made.path, [&](Json &links) { links[0]["bind"]["pieces"] = Json::array({ Json{ { "guid", made.first } } }); });
    const auto size_of = [&](const std::string &guid) { return sizes_of(made.path).at(guid).x(); };
    const double before = size_of("somebody-else-0");
    for (const double length : { 64., 67. }) {
        INFO("length " << length);
        const std::string stl = folder.stl(File, LostPieces::part(length), std::to_string(int(length)));
        UpdateOptions     options;
        options.backup_folder = folder.file("backups");
        if (by == By::Mesh)
            options.replacements = { { stl, {} } };
        else {
            if (half)
                options.replacements.push_back({ stl, "guid:" + made.first });
            if (whole)
                options.replacements.push_back({ stl, "guid:" + made.of_whole });
            if (by == By::All)
                for (size_t i = 0; i < made.names.size(); ++i)
                    options.replacements.push_back({ stl, "guid:somebody-else-" + std::to_string(i) });
        }
        const Json result = update(made.path, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK(size_of("somebody-else-0") == Approx(before));
        if (whole)
            CHECK(size_of(made.of_whole) == Approx(length));
        if (half)
            CHECK(size_of(made.first) + before == Approx(length)); // it is the half at the end that gets longer
        const Json bind = Json::parse(Project(made.path).zip().read(LinkDataEntry))["links"][0]["bind"];
        CHECK(bind.dump().find("somebody-else") == std::string::npos);
        CHECK(bind["guids"] == (whole ? Json::array({ made.of_whole }) : Json::array()));
        CHECK(bind["pieces"].size() == size_t(half));
        if (half || by != By::Known) { // else the call has nothing to do with the cut
            size_t count = 0;
            for (const Json &finding : result["findings"])
                if (finding["code"] == "cut-found-by-shape") {
                    CHECK(finding["level"] == "warn");
                    CHECK(std::count(made.names.begin(), made.names.end(), finding["piece"].get<std::string>()) == 1);
                    ++count;
                }
            CHECK(count == made.names.size());
        }
    }
}

TEST_CASE("A part that only looks like a piece gets no new mesh with a whole part that has the same one (item 44)", "[onslicer][links][same-name][cuts][cli]")
{
    // The whole part "twin.stl" has exactly the shape of the first half of the cut, and both have one mesh in the project. The half lost its
    // id, and perhaps its name. The whole part has a link, or it has none; and there is a part of another link.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool        linked = GENERATE(true, false), alone = GENERATE(true, false), renamed = GENERATE(false, true);
    const std::string by     = linked ? GENERATE("guid", "mesh") : "guid";
    const LostPieces  made(folder, false);
    std::string       path = folder.file("twin.3mf"), half = made.names[0];
    {
        LoadedProject app(made.path);
        for (size_t i = 0; i < app.model.objects.size(); ++i)
            if (app.model.objects[i]->name == made.names[0]) {
                ModelObject *whole = app.model.add_object(*app.model.objects[i]); // it has the same mesh, and not only an equal one
                whole->name        = "twin";
                whole->volumes.front()->name = whole->volumes.front()->source.input_file = "twin.stl";
                whole->volumes.front()->set_part_guid("guid-of-twin");
                whole->instances.front()->set_offset(whole->instances.front()->get_offset() + Vec3d(0., 90., 0.));
                if (renamed) {
                    app.model.objects[i]->name = app.model.objects[i]->volumes.front()->name = half = "thing";
                    app.model.objects[i]->volumes.front()->source.input_file.clear();
                }
                break;
            }
        path = save(app.model, path);
    }
    size_t users = 0;
    {
        const Project now(path);
        for (const Object &o : now.objects())
            if (o.name == "twin")
                users = now.users(o.parts.at(0).mesh);
    }
    REQUIRE(users == 2);
    if (linked)
        change_links(path, [](Json &links) { links.push_back(Json{ { "id", "l_twin" }, { "mesh_file", "twin.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", Json::array({ "guid-of-twin" }) }, { "pieces", Json::array() } } } }); });
    const std::map<std::string, Vec3d> before = sizes_of(path);
    indexed_triangle_set               old, now;
    {
        const Project project(path);
        for (const Object &o : project.objects())
            if (o.name == "twin")
                old = now = to_its(project.mesh(o.parts.at(0).mesh));
    }
    its_merge(now, RT::box({ 0., 0., 20. }, { 5., 5., 25. })); // most of it is where it was
    const std::string        hash = sha256(read_file(path)), stl = folder.stl("twin.stl", now);
    std::vector<std::string> args{ "update", path, "--when-moved", "stay", "--old-part", "guid:guid-of-twin=" + folder.stl("twin.stl", old, "old"),
                                   "--old-part", "guid:somebody-else-0=" + folder.stl("twin.stl", old, "old") }; // one mesh is looked at once, by the first part that has it
    if (by == "mesh")
        args.insert(args.end(), { "--mesh", stl });
    else
        args.insert(args.end(), { "--part", "guid:guid-of-twin=" + stl });
    if (!alone)
        args.insert(args.end(), { "--part", "guid:" + made.other + "=" + folder.stl("other.stl", RT::box({ 0., 0., 0. }, { 15., 12., 44. })) });
    const Run result = run(args, folder);
    INFO("the whole part has a link " << linked << ", the half is renamed " << renamed << ", called by " << by << "\n" << result.json.dump(1));
    const std::map<std::string, Vec3d> after = sizes_of(path);
    CHECK((after.at("somebody-else-0") - before.at("somebody-else-0")).norm() < 1e-6);
    CHECK((after.at("guid-of-twin") - before.at("guid-of-twin")).norm() < 1e-6);
    CHECK(after.at(made.other).z() == Approx(alone ? 40. : 44.));
    CHECK(result.code == 6);
    CHECK(result.json["status"] == (alone ? "unchanged" : "written"));
    const Json *shared = entry_about(result.json, "findings", "shared-mesh");
    REQUIRE(shared);
    CHECK((*shared)["level"] == "warn");
    CHECK((*shared)["text"] == "twin shares its mesh with " + half + ", and " + half + " has the shape of a piece of " + File + ", but the project does not know it as one, so the mesh was not replaced.");
    REQUIRE(result.json["skipped"].size() == 1);
    CHECK(result.json["skipped"][0]["reason"] == "shared-mesh");
    CHECK(result.json["skipped"][0]["link"] == (linked ? Json("l_twin") : Json()));
    CHECK(result.json["skipped"][0]["mesh_file"] == "twin.stl");
    if (alone)
        CHECK(sha256(read_file(path)) == hash);
}

TEST_CASE("A link is left with all of its parts, also when a part without a link comes first", "[onslicer][links][same-name][cuts]")
{
    // Three parts have one mesh: a half that lost its id, a part without a link, and one of a link that has a second part with another
    // mesh. The call is about the last three, in both orders of the objects.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool       linked_first = GENERATE(false, true);
    const LostPieces made(folder, false);
    std::string      path = folder.file("three.3mf");
    {
        LoadedProject app(made.path);
        size_t        half = 0;
        while (app.model.objects.at(half)->name != made.names[0])
            ++half;
        const auto add = [&](const std::string &name, double y) {
            ModelObject *whole = app.model.add_object(*app.model.objects[half]);
            whole->name        = name;
            whole->volumes.front()->name = whole->volumes.front()->source.input_file = name + ".stl";
            whole->volumes.front()->set_part_guid("guid-of-" + name);
            whole->instances.front()->set_offset(whole->instances.front()->get_offset() + Vec3d(0., y, 0.));
            return whole;
        };
        if (linked_first)
            add("twin", 90.);
        add("plain", 120.);
        if (!linked_first)
            add("twin", 90.);
        add("second", 150.)->volumes.front()->set_mesh(TriangleMesh(RT::box({ 0., 0., 0. }, { 30., 20., 12. })));
        path = save(app.model, path);
    }
    REQUIRE(sizes_of(path).count("guid-of-second"));
    change_links(path, [](Json &links) {
        links.push_back(Json{ { "id", "l_twin" }, { "mesh_file", "twin.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { "guid-of-twin", "guid-of-second" } }, { "pieces", Json::array() } } } });
    });
    const std::string hash = sha256(read_file(path)), stl = folder.stl("twin.stl", RT::box({ 0., 0., 0. }, { 33., 20., 12. }));
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.policy.apply("old_center", "stored");
    for (const char *name : { "twin", "plain", "second" })
        options.replacements.push_back({ stl, std::string("guid:guid-of-") + name });
    const Json result = update(path, options);
    INFO("the linked part is first " << linked_first << "\n" << result.dump(1));
    CHECK(result["status"] == "unchanged");
    CHECK(sha256(read_file(path)) == hash);
    std::multiset<std::string> skipped;
    for (const Json &entry : result["skipped"]) {
        CHECK(entry["reason"] == "shared-mesh");
        skipped.insert(entry["link"].is_null() ? "none" : entry["link"].get<std::string>());
    }
    CHECK(skipped == std::multiset<std::string>{ "l_twin", "none" });
}

TEST_CASE("A cut is left when a part that is no known piece has the mesh of one, and other links are updated", "[onslicer][links][same-name][cuts][cli]")
{
    // A copy of the known half has the same mesh in the project, as the app saves it. It lost its id, or somebody has said that it is none
    // of the link.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool       answered = GENERATE(false, true), alone = GENERATE(true, false), linked = GENERATE(true, false);
    const LostPieces made(folder, false, false, false, true, true, true);
    std::string      path = folder.file("copy.3mf"), piece;
    {
        LoadedProject app(made.path);
        for (size_t i = 0; i < app.model.objects.size(); ++i)
            if (app.model.objects[i]->volumes.front()->part_guid() == made.first) {
                piece             = app.model.objects[i]->name;
                ModelObject *copy = app.model.add_object(*app.model.objects[i]);
                copy->name        = "copy";
                copy->volumes.front()->set_part_guid("guid-of-copy");
                copy->instances.front()->set_offset(copy->instances.front()->get_offset() + Vec3d(0., 90., 0.));
                break;
            }
        path = save(app.model, path);
    }
    change_links(path, [&](Json &links) {
        links[0]["bind"]["pieces"] = Json::array({ Json{ { "guid", made.first } } });
        if (answered)
            links[0]["bind"]["not_this"] = Json::array({ "guid-of-copy" });
        if (!linked)
            links.erase(0);
    });
    if (answered && !linked)
        return; // there is no link that it is none of
    const std::map<std::string, Vec3d> before = sizes_of(path);
    const std::string                  hash   = sha256(read_file(path));
    std::vector<std::string>           args{ "update", path, "--part", "guid:" + made.first + "=" + folder.stl(File, LostPieces::part(64.)) };
    if (!alone)
        args.insert(args.end(), { "--part", "guid:" + made.other + "=" + folder.stl("other.stl", RT::box({ 0., 0., 0. }, { 15., 12., 44. })) });
    const Run result = run(args, folder);
    INFO("answered " << answered << ", alone " << alone << ", linked " << linked << "\n" << result.json.dump(1));
    CHECK(result.code == 6);
    CHECK(result.json["status"] == (alone ? "unchanged" : "written"));
    const std::map<std::string, Vec3d> after = sizes_of(path);
    for (const std::string &guid : { made.first, std::string("guid-of-copy"), std::string("somebody-else-0") })
        CHECK((after.at(guid) - before.at(guid)).norm() < 1e-6);
    CHECK(after.at(made.other).z() == Approx(alone ? 40. : 44.));
    const Json *shared = entry_about(result.json, "findings", "shared-mesh");
    REQUIRE(shared);
    CHECK((*shared)["level"] == "warn");
    CHECK((*shared)["text"] == piece + " shares its mesh with copy, and " +
                                   (answered ? "it was answered before that copy is not the part from " + File : "copy has the shape of a piece of " + File + ", but the project does not know it as one") +
                                   ", so the mesh was not replaced.");
    REQUIRE(result.json["skipped"].size() == 1);
    CHECK(result.json["skipped"][0]["reason"] == "shared-mesh");
    CHECK(result.json["skipped"][0]["link"] == (linked ? Json("l_0") : Json()));
    if (alone)
        CHECK(sha256(read_file(path)) == hash);
}

TEST_CASE("Pieces of another part with the name of the mesh file are not the ones of a link whose own part is gone (item 44)", "[onslicer][links][same-name][cuts][cli]")
{
    // The link had a part in one piece, which is gone. Another part with the same name, which no link knew, was cut. The record has the id that
    // it had, or none: "Reload from disk" and a cut of a part without an id make such records, too.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool        with_id = GENERATE(true, false), kept = GENERATE(true, false), alike = GENERATE(true, false); // alike: the mesh of the link is nearly that of the other part
    const std::string by   = GENERATE("mesh", "cut", "both"), recorded = GENERATE(as<std::string>(), "part.stl", "part.stl~2"), answer = GENERATE("", "apply", "skip");
    std::string       piece;
    std::string       path = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece, recorded, with_id ? "guid-of-the-other-part" : "");
    {
        LoadedProject app(path);
        for (size_t i = app.model.objects.size(); i-- > 0;)
            if (app.model.objects[i]->name == "other")
                app.model.delete_object(i);
        path = save(app.model, folder.file("gone.3mf"));
    }
    std::map<std::string, std::string> entries = contents(path);
    Json                               data    = Json::parse(entries.at(LinkDataEntry));
    Json                              &link    = data["links"][0];
    const std::string                  entry   = link["applied"]["src_entry"];
    link["bind"] = { { "guids", { Gone } }, { "pieces", Json::array() } };
    if (kept)
        entries[entry] = read_file(folder.stl(File, alike ? RT::box({ 0., 0., 0. }, { 58., 20., 12. }) : RT::box({ 0., 0., 0. }, { 30., 31., 9. }), "kept"));
    else {
        entries.erase(entry);
        link["applied"].erase("src_entry");
    }
    entries[LinkDataEntry] = data.dump();
    write_zip(path, entries);
    const std::map<std::string, Vec3d> before = sizes_of(path);
    REQUIRE(before.size() == 2);
    const std::string        stl = folder.stl(File, alike ? RT::box({ 0., 0., 0. }, { 56., 20., 12. }) : RT::box({ 0., 0., 0. }, { 33., 31., 9. })), hash = sha256(read_file(path));
    std::vector<std::string> args{ "update", path };
    if (by == "cut" || by == "both")
        args.insert(args.end(), { "--part", "cut:" + recorded + "=" + stl });
    if (by == "mesh" || by == "both")
        args.insert(args.end(), { "--mesh", stl });
    if (!answer.empty())
        args.insert(args.end(), { "--when-unsure", answer });
    const Run result = run(args, folder);
    INFO("with an id in the record " << with_id << ", kept " << kept << ", alike " << alike << ", by " << by << ", in the record " << recorded << ", answer " << answer << "\n" << result.json.dump(1));
    CHECK(inspect(path, {})["links"][0]["pieces"].empty());
    const Json now = Json::parse(Project(path).zip().read(LinkDataEntry))["links"][0];
    CHECK(now == Json::parse(entries.at(LinkDataEntry))["links"][0]); // also when the call names the cut itself
    const bool in_question = !with_id && recorded == File; // else the record says that it is another part, or another file
    INFO("in question " << in_question);
    // To put the question off holds nothing back that the call names.
    if (alike && (by == "cut" || (by == "both" && in_question && answer == "skip"))) {
        CHECK(result.code == (by == "cut" ? 0 : 6));
        CHECK(result.json["status"] == "written");
        const std::map<std::string, Vec3d> after = sizes_of(path);
        double                             length = 0.;
        for (const auto &[guid, size] : after)
            length += size.x();
        CHECK(length == Approx(56.));
        const Json *said = entry_about(result.json, "findings", "same-name-not-linked");
        REQUIRE(said);
        CHECK((*said)["level"] == "info");
        CHECK((*said)["text"] == "the cut " + recorded + " is updated because the call names it; its pieces are not the ones of the link with this name, so the link stays as it was");
        return;
    }
    CHECK(sha256(read_file(path)) == hash);
    CHECK(result.code == (by == "cut" || (by == "both" && in_question && !alike) ? 3 : !in_question ? 1 : answer == "skip" ? 6 : 4));
    if (by == "mesh" && in_question)
        CHECK(entry_about(result.json, "findings", "same-name-other-shape"));
    else if (by == "mesh") {
        size_t told = 0;
        for (const Json &finding : result.json["findings"])
            told += finding["code"] == "same-name-not-linked" && finding["level"] == "warn";
        CHECK(told == 2);
    }
}

TEST_CASE("The name decides for a new link only when one candidate has it, whole parts and cut files together", "[onslicer][links][same-name][cuts][cli]")
{
    // The link never listed an id, and the project has no mesh file for it; or it listed one, or has the mesh of another part. Nobody knows
    // which part was cut. The app does the same.
    enum class Has { Pieces, PiecesAndWhole, Whole, PiecesListed, PiecesOtherMesh, TwoEqual, TwoDifferent }; // the last two: whole parts
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const Has         has = GENERATE(Has::Pieces, Has::PiecesAndWhole, Has::Whole, Has::PiecesListed, Has::PiecesOtherMesh, Has::TwoEqual, Has::TwoDifferent);
    const bool        no_pieces = has == Has::Whole || has == Has::TwoEqual || has == Has::TwoDifferent;
    std::string       piece;
    std::string       path = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 58., 20., 12. }), true, piece);
    {
        LoadedProject app(path);
        for (size_t i = app.model.objects.size(); i-- > 0;)
            if (const bool whole = app.model.objects[i]->name == "other"; has != Has::PiecesAndWhole && whole != no_pieces)
                app.model.delete_object(i);
        if (has == Has::TwoEqual || has == Has::TwoDifferent) {
            ModelObject *copy = app.model.add_object(*app.model.objects.at(0));
            copy->name        = "copy";
            copy->volumes.front()->set_part_guid("guid-of-copy");
            copy->instances.front()->set_offset(copy->instances.front()->get_offset() - Vec3d(0., 90., 0.));
            if (has == Has::TwoDifferent)
                copy->volumes.front()->set_mesh(TriangleMesh(RT::box({ 0., 0., 0. }, { 58., 26., 12. })));
        }
        path = save(app.model, folder.file("some.3mf"));
    }
    change_links(path, [has](Json &links) {
        if (has != Has::PiecesOtherMesh)
            links[0]["applied"].erase("src_entry");
        links[0]["bind"] = { { "guids", has == Has::PiecesListed ? Json::array({ Gone }) : Json::array() }, { "pieces", Json::array() } };
    });
    std::map<std::string, std::string> entries = contents(path);
    if (has == Has::PiecesOtherMesh)
        entries["Auxiliaries/Onshape/src/l_0.stl"] = read_file(folder.stl(File, RT::box({ 0., 0., 0. }, { 59., 21., 12. }), "kept"));
    else
        entries.erase("Auxiliaries/Onshape/src/l_0.stl");
    write_zip(path, entries);
    const std::map<std::string, Vec3d> before = sizes_of(path);
    const std::string                  hash = sha256(read_file(path)), stl = folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. })), saved = folder.file("app.3mf");
    const Recut::LinkResult            in_app = update_in_app(path, stl, saved);
    REQUIRE(sha256(read_file(path)) == hash);
    const Run result = run({ "update", path, "--mesh", stl }, folder);
    INFO("case " << int(has) << ", the app says: " << in_app.message << "\n" << result.json.dump(1));
    CHECK((in_app.status == Recut::LinkStatus::Updated) == (result.json["status"] == "written"));
    const auto same_sizes = [&before](const std::string &project) {
        const std::map<std::string, Vec3d> now = sizes_of(project);
        return now.size() == before.size() && std::all_of(now.begin(), now.end(), [&before](const auto &part) { return before.count(part.first) && (before.at(part.first) - part.second).norm() < 1e-3; });
    };
    CHECK(same_sizes(saved) == same_sizes(path));
    if (has == Has::Pieces || has == Has::Whole || has == Has::TwoEqual) {
        CHECK(result.json["status"] == "written");
        CHECK(link_of(path)["bind"][no_pieces ? "guids" : "pieces"].size() == (has == Has::Whole ? 1 : 2));
        return;
    }
    CHECK(sha256(read_file(path)) == hash);
    CHECK(result.code == 4);
    CHECK(entry_about(result.json, "findings", "same-name-other-shape"));
}

TEST_CASE("The pieces of a cut are the ones of the link that knew the part before it was cut", "[onslicer][links][same-name][cuts]")
{
    // The project does not keep the mesh file, and the record has another name for the pieces, or the same one.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const std::string recorded = GENERATE(as<std::string>(), "part.stl", "part.stl~2");
    std::string       piece;
    const std::string path = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece, recorded, "guid-of-the-own-part");
    change_links(path, [](Json &links) {
        links[0]["bind"] = { { "guids", { "guid-of-the-own-part" } }, { "pieces", Json::array() } };
        links[0]["applied"].erase("src_entry");
    });
    CHECK(inspect(path, {})["links"][0]["pieces"].size() == 2);
    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. })), {} } };
    const Json result     = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(link_of(path)["bind"]["pieces"].size() == 2);
}

TEST_CASE("A part with the name of the mesh file is not the one of a link whose pieces are gone (item 44)", "[onslicer][links][same-name][cuts][cli]")
{
    // The part of the link was cut and updated once, so the link knows its pieces. They are gone, and there is an unrelated part.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool        kept = GENERATE(true, false), has_guid = GENERATE(true, false);
    const std::string by   = GENERATE("mesh", "guid"), answer = GENERATE("", "apply", "skip");
    std::string       piece;
    std::string       path = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 29., 20., 12. }), true, piece);
    UpdateOptions     once;
    once.backup_folder = folder.file("backups");
    once.replacements  = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 62., 20., 12. }), "once"), "guid:" + piece } };
    REQUIRE(update(path, once)["status"] == "written");
    REQUIRE(link_of(path)["bind"]["pieces"].size() == 2);
    {
        LoadedProject app(path);
        for (size_t i = app.model.objects.size(); i-- > 0;)
            if (app.model.objects[i]->name != "other")
                app.model.delete_object(i);
        path = save(app.model, folder.file("gone.3mf"));
    }
    std::map<std::string, std::string> entries = contents(path);
    Json                               data    = Json::parse(entries.at(LinkDataEntry));
    if (!kept) {
        entries.erase(data["links"][0]["applied"]["src_entry"].get<std::string>());
        data["links"][0]["applied"].erase("src_entry");
        entries[LinkDataEntry] = data.dump();
    }
    const std::string guid = Project(path).objects().at(0).parts.at(0).uuid;
    if (!has_guid) {
        std::string      &config = entries.at(ModelSettingsEntry);
        const std::string uuid   = " uuid=\"" + guid + "\"";
        REQUIRE(config.find(uuid) != std::string::npos);
        config.erase(config.find(uuid), uuid.size());
    }
    write_zip(path, entries);
    if (by == "guid" && !has_guid)
        return;
    const std::string        stl = folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. })), hash = sha256(read_file(path));
    std::vector<std::string> args{ "update", path };
    if (by == "mesh")
        args.insert(args.end(), { "--mesh", stl });
    else
        args.insert(args.end(), { "--part", "guid:" + guid + "=" + stl });
    if (!answer.empty())
        args.insert(args.end(), { "--when-unsure", answer });
    const Run result = run(args, folder);
    INFO("kept " << kept << ", with a guid " << has_guid << ", by " << by << ", answer " << answer << "\n" << result.json.dump(1));
    CHECK(sha256(read_file(path)) == hash);
    CHECK(result.code == (answer == "skip" ? 6 : 4));
    CHECK(entry_about(result.json, "findings", "same-name-other-shape"));
}

TEST_CASE("Each copy of a piece that only its shape tells is named", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const LostPieces made(folder, false, true); // another part is known
    REQUIRE(made.names.size() == 3);
    UpdateOptions options;
    options.replacements = { { folder.stl(File, LostPieces::part(64.)), "guid:somebody-else-0" } };
    std::multiset<std::string> named;
    try {
        update(made.path, options);
        CHECK(false);
    } catch (const NoPartError &e) {
        for (const Json &finding : e.findings)
            if (finding["code"] == "cut-found-by-shape")
                named.insert(finding["piece"].get<std::string>());
    }
    CHECK(named == std::multiset<std::string>(made.names.begin(), made.names.end()));
}

TEST_CASE("A call for a whole cut leaves pieces that are none of the link, and says so", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       first;
    const std::string project = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, first);
    Json              list    = Json::array();
    {
        const Project was(project);
        for (const Object &o : was.objects())
            if (o.name != "other")
                list.push_back(o.parts[0].uuid);
    }
    change_links(project, [&list](Json &links) { links[0]["bind"] = { { "guids", Json::array() }, { "pieces", Json::array() }, { "not_this", list } }; });
    const std::string hash = sha256(read_file(project));
    UpdateOptions     options;
    options.replacements = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. })), "cut:" + File } };
    size_t told = 0;
    try {
        update(project, options);
        CHECK(false);
    } catch (const NoPartError &e) {
        for (const Json &finding : e.findings)
            told += finding["code"] == "same-name-not-linked" && finding["text"].get<std::string>().find("it was answered before") != std::string::npos;
    }
    CHECK(told == 2);
    CHECK(sha256(read_file(project)) == hash);
}

// Two different mesh files that were both called "part.stl" when a part from each was cut in the app. Now they are a.stl of l_a and
// part.stl of l_b.
struct CutsWithOneName
{
    enum class Kind {
        Same,           // both have this name in the record
        Third,          // and there is a part "c.stl" in one piece, too
        Numbered,       // b was cut first, and a is "part.stl~2" in the record
        NumberedAndCut, // and an object "c" from part.stl, whose part has another name now, was cut without a record
        NoRecord,       // the cut of b has no record, and its parts have no link
        Alone,          // there is no b
        Copy            // as Numbered, but b has the mesh of a
    };
    std::string              path;
    std::vector<std::string> of_a, of_b; // guids
    CutsWithOneName(const Folder &folder, bool a_first, Kind kind = Kind::Same, bool c_is_like_a = true)
    {
        const std::string          a_recorded = kind == Kind::Numbered || kind == Kind::NumberedAndCut || kind == Kind::Copy ? File + "~2" : File;
        const bool                 b_recorded = kind != Kind::NoRecord && kind != Kind::Alone;
        const indexed_triangle_set a = RT::box({ 0., 0., 0. }, { 60., 20., 12. }), b = kind == Kind::Copy ? a : RT::box({ 0., 0., 0. }, { 62., 24., 12. });
        RT::Project                project;
        const auto cut_without_record = [&project](ModelObject *object, const Recut::CutCall &call, const std::string &name) {
            const Recut::Recipe before = project.recipe;
            int                 op     = -1;
            char                side   = 'A';
            for (ModelObject *piece : project.cut(object, call, op)) {
                piece->name                               = name + '_' + side++; // as in the app: only this name shows that it was cut
                piece->volumes.front()->name              = name;
                piece->volumes.front()->source.input_file = File;
            }
            project.recipe = before;
        };
        for (const bool is_a : { a_first, !a_first }) { // the pieces are in the project in this order
            if (!is_a && kind == Kind::Alone)
                continue;
            const indexed_triangle_set &mesh = is_a ? a : b;
            ModelObject *object              = project.import(is_a ? "a" : "b", { mesh });
            object->volumes.front()->name    = File;
            object->instances.front()->set_offset(Vec3d(100., is_a ? 50. : 150., 6.));
            project.files = { { is_a ? a_recorded : File, mesh } };
            Recut::CutCall call;
            call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
            call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
            int op          = -1;
            if (is_a || b_recorded) {
                project.cut(object, call, op);
                REQUIRE(project.recorded.can_refresh);
            } else
                cut_without_record(object, call, File);
        }
        REQUIRE(project.recipe.journal.solids.size() == (b_recorded ? 2 : 1));
        if (kind == Kind::NumberedAndCut) {
            ModelObject *object = project.import("c", { c_is_like_a ? a : RT::box({ 0., 0., 0. }, { 60., 18., 14. }) });
            object->instances.front()->set_offset(Vec3d(220., 100., 6.));
            Recut::CutCall call;
            call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
            call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
            cut_without_record(object, call, "renamed");
        }
        if (kind == Kind::Third) {
            ModelObject *object           = project.import("c", { bracket(40) });
            object->volumes.front()->name = "c.stl";
            object->instances.front()->set_offset(Vec3d(200., 100., 5.));
        }
        std::vector<std::string> files;
        for (const Recut::Solid &solid : project.recipe.journal.solids)
            files.push_back(solid.file);
        REQUIRE(std::count(files.begin(), files.end(), a_recorded) >= 1);
        REQUIRE(std::count(files.begin(), files.end(), File) == (a_recorded == File && b_recorded ? 2 : 1));
        REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
        path = save(project.model, folder.file("p.3mf"));

        const Project was(path);
        for (const Object &o : was.objects())
            if (o.name.rfind("c", 0) != 0 && o.name.rfind("renamed", 0) != 0)
                ((kind == Kind::Copy ? o.name.rfind("a", 0) == 0 : box_of(to_its(was.mesh(o.parts.at(0).mesh))).size().y() < 22.) ? of_a : of_b).push_back(o.parts.at(0).uuid);
        REQUIRE(of_a.size() == 2);
        REQUIRE(of_b.size() == (kind == Kind::Alone ? 0 : 2));
        REQUIRE(was.objects()[0].parts.at(0).uuid == (a_first || of_b.empty() ? of_a : of_b)[0]);
        const auto link = [](const std::string &id, const std::string &file, const std::vector<std::string> &guids) {
            return Json{ { "id", id }, { "mesh_file", file }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", guids }, { "pieces", Json::array() } } } };
        };
        std::map<std::string, std::string> entries = contents(path);
        Json links             = Json::array();
        links.push_back(link("l_a", "a.stl", of_a));
        if (b_recorded)
            links.push_back(link("l_b", File, of_b));
        entries[LinkDataEntry] = Json{ { "schema", "onslicer.link/1" }, { "links", links } }.dump();
        write_zip(path, entries);
    }
};

TEST_CASE("Pieces with one name in the record are updated with the link that knows them", "[onslicer][links][same-name][cuts][cli]")
{
    // Both parts were cut from a file "part.stl", and two links know them.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool            a_first = GENERATE(true, false);
    const CutsWithOneName made(folder, a_first);
    const std::string     was = read_file(made.path), new_a = folder.stl("a.stl", RT::box({ 0., 0., 0. }, { 64., 20., 12. })), new_b = folder.stl(File, RT::box({ 0., 0., 0. }, { 66., 24., 12. }), "new");
    struct Call { std::string what; std::vector<std::string> options; bool a, b; };
    const std::vector<Call> calls{
        { "a.stl by its name", { "--mesh", new_a }, true, false },
        { "part.stl by its name", { "--mesh", new_b }, false, true },
        { "a piece of l_a", { "--part", "guid:" + made.of_a[0] + "=" + new_a }, true, false },
        { "a piece of l_b", { "--part", "guid:" + made.of_b[0] + "=" + new_b }, false, true },
        { "both", { "--part", "guid:" + made.of_a[0] + "=" + new_a, "--part", "guid:" + made.of_b[0] + "=" + new_b }, true, true },
        { "the cut", { "--part", "cut:" + File + "=" + new_b, "--when-unsure", "apply" }, false, false }, // that is both of them
    };
    for (const Call &call : calls) {
        write_file(made.path, was);
        const std::map<std::string, Vec3d> before = sizes_of(made.path);
        std::vector<std::string>           args{ "update", made.path };
        args.insert(args.end(), call.options.begin(), call.options.end());
        const Run result = run(args, folder);
        INFO("l_a first " << a_first << ", " << call.what << "\n" << result.json.dump(1));
        if (!call.a && !call.b) {
            CHECK(result.code == 3);
            CHECK(read_file(made.path) == was);
            const Json *shared = entry_about(result.json, "findings", "cut-record-shared");
            REQUIRE(shared);
            CHECK((*shared)["level"] == "refuse");
            CHECK((*shared)["text"] == "parts of more than one link were cut from files that have the same name in the record of the cuts; nothing was updated");
            CHECK(shared->value("file", "") == File);
            CHECK(shared->value("links", Json()) == Json::array({ "l_a", "l_b" }));
            continue;
        }
        CHECK(result.code == (call.what == "part.stl by its name" ? 6 : 0)); // the others have this name in the record, and are named
        const std::map<std::string, Vec3d> after = sizes_of(made.path);
        const auto length = [](const std::map<std::string, Vec3d> &sizes, const std::vector<std::string> &guids) { return sizes.at(guids[0]).x() + sizes.at(guids[1]).x(); };
        CHECK(length(after, made.of_a) == Approx(call.a ? 64. : 60.));
        CHECK(length(after, made.of_b) == Approx(call.b ? 66. : 62.));
        const Json links = Json::parse(Project(made.path).zip().read(LinkDataEntry))["links"];
        for (const bool is_a : { true, false })
            if (is_a ? call.a : call.b) {
                REQUIRE(links[is_a ? 0 : 1]["bind"]["pieces"].size() == 2);
                for (const Json &piece : links[is_a ? 0 : 1]["bind"]["pieces"])
                    CHECK(std::count((is_a ? made.of_a : made.of_b).begin(), (is_a ? made.of_a : made.of_b).end(), piece["guid"].get<std::string>()) == 1);
            }
    }
}

TEST_CASE("A third mesh file is not in the way of pieces that two links know", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const CutsWithOneName              made(folder, GENERATE(true, false), CutsWithOneName::Kind::Third);
    const std::map<std::string, Vec3d> before = sizes_of(made.path);
    UpdateOptions                      options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl("c.stl", bracket(44)), {} } };
    options.old_meshes    = { { folder.stl("c.stl", bracket(40), "old"), {} } };
    const Json result     = update(made.path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(entry_about(result, "findings", "cut-record-shared") == nullptr);
    const std::map<std::string, Vec3d> after = sizes_of(made.path);
    int                                changed = 0;
    for (const auto &[guid, size] : after) {
        REQUIRE(before.count(guid));
        changed += !size.isApprox(before.at(guid), 1e-6);
    }
    CHECK(changed == 1);
}

TEST_CASE("Pieces of another file with the name of a link are left alone", "[onslicer][links][same-name][cuts]")
{
    // b was cut first, so it has the name in the record and a has "part.stl~2". There is one link, it has part.stl, and it knows a.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const CutsWithOneName made(folder, GENERATE(true, false), CutsWithOneName::Kind::Numbered);
    change_links(made.path, [&](Json &links) {
        links.erase(1);
        links[0]["mesh_file"] = File;
    });
    const auto others = [&] { // all that inspect says about the objects with the pieces of b
        Json       out  = Json::array();
        const Json seen = inspect(made.path, {});
        for (const Json &object : seen["objects"])
            if (std::count(made.of_b.begin(), made.of_b.end(), object["parts"][0]["guid"].get<std::string>()) > 0)
                out.push_back(object);
        return out;
    };
    const Json before = others();
    REQUIRE(before.size() == 2);
    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. })), {} } };
    const Json result     = update(made.path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(others() == before);
    double of_a = 0.;
    for (const auto &[guid, size] : sizes_of(made.path))
        if (std::count(made.of_b.begin(), made.of_b.end(), guid) == 0)
            of_a += size.x();
    CHECK(of_a == Approx(64.));
    std::vector<std::string> named;
    for (const Json &finding : result["findings"])
        if (finding["code"] == "same-name-not-linked") {
            named.push_back(finding["guid"]);
            CHECK(finding["level"] == "warn");
            CHECK(finding["link"] == "l_a");
            CHECK_FALSE(finding.contains("linked_to"));
            CHECK(finding["text"] == "a part that was cut from a file with this name may be from another file than the parts of the link, so it was not updated");
        }
    std::sort(named.begin(), named.end());
    std::vector<std::string> of_b = made.of_b;
    std::sort(of_b.begin(), of_b.end());
    CHECK(named == of_b);
    // The link still knows its own pieces only.
    const Json bind = Json::parse(Project(made.path).zip().read(LinkDataEntry))["links"][0]["bind"];
    CHECK(bind["pieces"].size() == 2);
    for (const Json &piece : bind["pieces"])
        CHECK(std::count(of_b.begin(), of_b.end(), piece["guid"].get<std::string>()) == 0);
}

TEST_CASE("A link that knows no piece of several files with its name is a question", "[onslicer][links][same-name][cuts][cli]")
{
    // "part.stl" and "part.stl~2" are in the record, and the link of part.stl knows neither.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const CutsWithOneName made(folder, GENERATE(true, false), CutsWithOneName::Kind::Numbered);
    change_links(made.path, [&](Json &links) {
        links.erase(1);
        links[0]["mesh_file"]     = File;
        links[0]["bind"]["guids"] = Json::array();
    });
    const Json        before = link_of(made.path);
    const std::string was = read_file(made.path), mesh = folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 22., 12. }));
    const auto        length = [&](const std::vector<std::string> &guids) { const auto sizes = sizes_of(made.path); return sizes.at(guids[0]).x() + sizes.at(guids[1]).x(); };
    const std::map<std::string, std::vector<std::string>> calls{
        { "by its name", { "--mesh", mesh } },
        { "a piece of b", { "--part", "guid:" + made.of_b[0] + "=" + mesh } }, // this says which one, and not whose it is
        { "all pieces", { "--part", "guid:" + made.of_a[0] + "=" + mesh, "--part", "guid:" + made.of_b[0] + "=" + mesh } },
    };
    for (const auto &[what, options] : calls) {
        std::vector<std::string> args{ "update", made.path };
        args.insert(args.end(), options.begin(), options.end());
        const Run result = run(args, folder);
        INFO(what << "\n" << result.json.dump(1));
        CHECK(result.code == 4);
        CHECK(read_file(made.path) == was);
        // An answer in advance is no Yes.
        for (const char *answer : { "apply", "skip" }) {
            write_file(made.path, was);
            std::vector<std::string> with = args;
            with.insert(with.end(), { "--when-unsure", answer });
            const Run put_off = run(with, folder);
            INFO(answer << "\n" << put_off.json.dump(1));
            CHECK(put_off.code == (std::string(answer) == "skip" ? 6 : 4));
            CHECK(length(made.of_b) == Approx(62.));
            CHECK(link_of(made.path) == before);
        }
        write_file(made.path, was);
    }
    // The one that nobody asks about belongs to another file. It gets the mesh when the call names it, and the link stays as it was.
    const Run named = run({ "update", made.path, "--part", "guid:" + made.of_a[0] + "=" + mesh }, folder);
    INFO(named.json.dump(1));
    CHECK(named.code == 0);
    CHECK(length(made.of_a) == Approx(64.));
    CHECK(length(made.of_b) == Approx(62.));
    CHECK(link_of(made.path) == before);

    // A person says Yes.
    write_file(made.path, was);
    const Run asked = run({ "update", made.path, "--mesh", mesh }, folder);
    REQUIRE(asked.json["decision"]["unsure"][0]["same_name"].size() == 1);
    const std::string id  = asked.json["decision"]["unsure"][0]["same_name"][0]["id"];
    const Run         yes = run({ "update", made.path, "--mesh", mesh, "--same-name", "l_a=yes:" + id }, folder);
    INFO(yes.json.dump(1));
    CHECK(yes.json["status"] == "written");
    CHECK(length(made.of_b) == Approx(64.));
    CHECK(length(made.of_a) == Approx(60.));
    const Json bind = link_of(made.path)["bind"];
    REQUIRE(bind["pieces"].size() == 2);
    for (const Json &piece : bind["pieces"])
        CHECK(std::count(made.of_b.begin(), made.of_b.end(), piece["guid"].get<std::string>()) == 1);
}

TEST_CASE("Inspect shows the pieces with one name in the record with the link that knows each one", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool       a_first = GENERATE(true, false);
    CutsWithOneName  made(folder, a_first);
    change_links(made.path, [&](Json &links) { links[0]["bind"]["guids"] = Json::array({ made.of_a[0] }); });
    const Json seen = inspect(made.path, {});
    INFO("l_a first " << a_first << "\n" << seen.dump(1));
    std::sort(made.of_b.begin(), made.of_b.end());
    std::sort(made.of_a.begin(), made.of_a.end());
    CHECK(guids_in(seen, seen["links"][0]["pieces"]) == made.of_a); // also the one that the link does not list: it is of the same part
    CHECK(guids_in(seen, seen["links"][1]["pieces"]) == made.of_b);
    for (const Json &object : seen["objects"])
        if (const Json &part = object["parts"][0]; std::count(made.of_a.begin(), made.of_a.end(), part["guid"].get<std::string>()) > 0)
            CHECK(part["source"]["link"] == "l_a");
}

TEST_CASE("Inspect does not give the pieces of another file to a link with its name", "[onslicer][links][same-name][cuts]")
{
    // The link has part.stl. It knows the pieces of a, which is "part.stl~2" in the record, or none.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool            knows = GENERATE(true, false);
    const CutsWithOneName made(folder, GENERATE(true, false), CutsWithOneName::Kind::Numbered);
    change_links(made.path, [&](Json &links) {
        links.erase(1);
        links[0]["mesh_file"] = File;
        if (!knows)
            links[0]["bind"]["guids"] = Json::array();
    });
    const Json seen = inspect(made.path, {});
    INFO("the link knows its pieces " << knows << "\n" << seen.dump(1));
    std::vector<std::string> of_a = made.of_a, of_b = made.of_b;
    std::sort(of_a.begin(), of_a.end());
    std::sort(of_b.begin(), of_b.end());
    const Json &link = seen["links"].at(0);
    CHECK(link["parts"].empty());
    CHECK(guids_in(seen, link["pieces"]) == (knows ? of_a : std::vector<std::string>()));
    CHECK(guids_in(seen, link["undecided"]) == (knows ? std::vector<std::string>() : of_b)); // the others are of another file
    CHECK(link["state"] == (knows ? "only-pieces" : "undecided"));
    for (const Json &object : seen["objects"])
        for (const Json &part : object["parts"]) {
            const bool is_of_link = knows && std::count(of_a.begin(), of_a.end(), part["guid"].get<std::string>()) > 0;
            CHECK(part["source"]["link"] == (is_of_link ? Json("l_a") : Json()));
        }
}

TEST_CASE("A piece without a record is not updated when the pieces of a link have the name of its file in the record", "[onslicer][links][same-name][cuts][cli]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool            a_first = GENERATE(true, false), by_guid = GENERATE(true, false);
    const CutsWithOneName made(folder, a_first, CutsWithOneName::Kind::NoRecord);
    const std::string     hash = sha256(read_file(made.path)), mesh = folder.stl(File, RT::box({ 0., 0., 0. }, { 66., 24., 12. }), "new");
    const Run             result = by_guid ? run({ "update", made.path, "--part", "guid:" + made.of_b[0] + "=" + mesh }, folder) : run({ "update", made.path, "--mesh", mesh }, folder);
    INFO("l_a first " << a_first << ", by guid " << by_guid << "\n" << result.json.dump(1));
    CHECK(result.code == 3);
    CHECK(result.json.value("status", "") == "refused");
    CHECK(sha256(read_file(made.path)) == hash);
    const Json *shared = entry_about(result.json, "findings", "cut-record-shared");
    REQUIRE(shared);
    CHECK((*shared)["level"] == "refuse");
    CHECK((*shared)["text"] == "this part and the parts of a link were cut from files that have the same name in the record of the cuts; nothing was updated");
    CHECK(shared->value("file", "") == File);
    CHECK(shared->value("links", Json()) == Json::array({ "l_a" }));
    CHECK(shared->value("name", "") == File);

    // The pieces of the link are updated with their own file as before.
    UpdateOptions options;
    options.replacements  = { { folder.stl("a.stl", RT::box({ 0., 0., 0. }, { 64., 20., 12. })), {} } };
    options.backup_folder = folder.file("backups");
    options.policy.apply("unsure", "apply"); // the record has them under another name than a.stl
    const Json updated    = update(made.path, options);
    INFO(updated.dump(1));
    REQUIRE(updated["status"] == "written");
    const std::map<std::string, Vec3d> sizes = sizes_of(made.path);
    double                             of_a = 0., of_b = 0.;
    for (const std::string &guid : made.of_b) {
        REQUIRE(sizes.count(guid));
        of_b += sizes.at(guid).x();
    }
    for (const auto &[guid, size] : sizes)
        of_a += size.x();
    CHECK(of_b == Approx(62.));
    CHECK(of_a - of_b == Approx(64.));
}

TEST_CASE("A piece without a record does not bring its mesh file to recorded pieces of another file", "[onslicer][links][same-name][cuts]")
{
    // The link has part.stl and knows a, which is "part.stl~2" in the record. The pieces of b have "part.stl" there, and no link. The
    // object "c" was cut without a record, and only the source file of its parts has the name.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    // Its parts have the shape of the recorded pieces of a, or not.
    const bool            like_a = GENERATE(true, false);
    const CutsWithOneName made(folder, GENERATE(true, false), CutsWithOneName::Kind::NumberedAndCut, like_a);
    change_links(made.path, [&](Json &links) {
        links.erase(1);
        links[0]["mesh_file"] = File;
    });
    const std::string hash = sha256(read_file(made.path));
    UpdateOptions     options;
    options.replacements = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. })), {} } };
    const std::map<std::string, Vec3d> before = sizes_of(made.path);
    const Json                         result = update(made.path, options);
    INFO("like a " << like_a << "\n" << result.dump(1));
    if (like_a) { // they are never taken for the whole part, so only the pieces of the link are updated
        CHECK(result["status"] == "written");
        const std::map<std::string, Vec3d> after = sizes_of(made.path);
        CHECK(after.at(made.of_a[0]).x() + after.at(made.of_a[1]).x() == Approx(64.));
        size_t others = 0, named = 0;
        for (const auto &[guid, size] : before)
            if (std::count(made.of_a.begin(), made.of_a.end(), guid) == 0) {
                CHECK((after.at(guid) - size).norm() < 1e-6);
                ++others;
                for (const Json &f : result["findings"])
                    named += f["code"] == "same-name-not-linked" && f["guid"] == guid;
            }
        CHECK(named == others);
        const Json bind = link_of(made.path)["bind"];
        CHECK(bind["guids"].empty());
        REQUIRE(bind["pieces"].size() == 2);
        for (const Json &piece : bind["pieces"])
            CHECK(std::count(made.of_a.begin(), made.of_a.end(), piece["guid"].get<std::string>()) == 1);
        return;
    }
    REQUIRE(result["status"] == "refused");
    CHECK(sha256(read_file(made.path)) == hash);
    const Json *shared = entry_about(result, "findings", "cut-record-shared");
    REQUIRE(shared);
    CHECK((*shared)["text"] == "this part and other parts were cut from files that have the same name in the record of the cuts; nothing was updated");
    CHECK(shared->value("name", "") == "renamed");
    CHECK(shared->value("file", "") == File);
    CHECK(shared->value("links", Json()) == Json::array({ "l_a" }));
}

TEST_CASE("The mesh that is kept for a link tells which pieces with its name are its own", "[onslicer][links][same-name][cuts]")
{
    // The link has part.stl and knows no piece, as after a cut in the app. b has this name in the record, and a is "part.stl~2"; or there
    // are the pieces of a only, and they have the name part.stl. The record does not say which parts were cut.
    enum class Has { MeshOfA, MeshOfB, Another };
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const Has             has     = GENERATE(Has::MeshOfA, Has::MeshOfB, Has::Another);
    const bool            alone   = GENERATE(false, true);
    const CutsWithOneName made(folder, GENERATE(true, false), alone ? CutsWithOneName::Kind::Alone : CutsWithOneName::Kind::Numbered);
    const auto            a = RT::box({ 0., 0., 0. }, { 60., 20., 12. }), b = RT::box({ 0., 0., 0. }, { 62., 24., 12. }), c = RT::box({ 0., 0., 0. }, { 60., 20., 13. });
    change_links(made.path, [](Json &links) {
        while (links.size() > 1)
            links.erase(links.size() - 1);
        links[0]["mesh_file"]            = File;
        links[0]["bind"]["guids"]        = Json::array();
        links[0]["applied"]["src_entry"] = Kept;
    });
    std::map<std::string, std::string> entries = contents(made.path);
    entries[Kept] = read_file(folder.stl("l_a.stl", has == Has::MeshOfA ? a : has == Has::MeshOfB ? b : c, "kept"));
    write_zip(made.path, entries);
    const auto length = [&](const std::vector<std::string> &guids) {
        const std::map<std::string, Vec3d> sizes = sizes_of(made.path);
        double                             out   = 0.;
        for (const std::string &guid : guids)
            out += sizes.at(guid).x();
        return out;
    };
    const auto sorted = [](std::vector<std::string> guids) { std::sort(guids.begin(), guids.end()); return guids; };
    // With its name and its mesh the pieces are its own. With only one of the two somebody has to say it.
    const bool                      is_told = alone ? has == Has::MeshOfA : has == Has::MeshOfB;
    const std::vector<std::string> &named = alone ? made.of_a : made.of_b;
    const std::string               hash = sha256(read_file(made.path));
    UpdateOptions                   options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 22., 12. })), {} } };
    const Json seen       = inspect(made.path, {}), &link = seen["links"][0];
    INFO("has " << int(has) << ", alone " << alone << "\n" << link.dump(1));
    CHECK(guids_in(seen, link["pieces"]) == (is_told ? sorted(named) : std::vector<std::string>()));
    if (is_told)
        CHECK(link["undecided"].empty());
    else {
        std::vector<std::string> all = named;
        if (has == Has::MeshOfA) // "part.stl~2" has the mesh
            all.insert(all.end(), made.of_a.begin(), made.of_a.end());
        CHECK(guids_in(seen, link["undecided"]) == sorted(all));
        CHECK(link["state"] == "undecided");
    }
    const Json result = update(made.path, options);
    INFO(result.dump(1));
    if (!is_told) {
        CHECK(result["status"] == "needs-decision");
        CHECK(sha256(read_file(made.path)) == hash);
        return;
    }
    REQUIRE(result["status"] == "written");
    CHECK(length(named) == Approx(64.));
    if (!alone) {
        CHECK(length(made.of_a) == Approx(60.));
        const Json &findings = result["findings"];
        CHECK(std::count_if(findings.begin(), findings.end(), [](const Json &f) { return f["code"] == "same-name-not-linked"; }) == 2);
    }
    const Json bind = link_of(made.path)["bind"];
    REQUIRE(bind["pieces"].size() == 2);
    for (const Json &piece : bind["pieces"])
        CHECK(std::count(named.begin(), named.end(), piece["guid"].get<std::string>()) == 1);
}

TEST_CASE("A second copy that was cut is left and named beside the pieces that the link knows", "[onslicer][links][same-name][cuts]")
{
    // The link has part.stl and knows the pieces of b. The copy has the same mesh, and its name in the record is "part.stl~2". It stays.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const CutsWithOneName made(folder, GENERATE(true, false), CutsWithOneName::Kind::Copy);
    change_links(made.path, [](Json &links) {
        links.erase(0);
        links[0]["applied"]["src_entry"] = Kept;
    });
    std::map<std::string, std::string> entries = contents(made.path);
    entries[Kept] = read_file(folder.stl("l_a.stl", RT::box({ 0., 0., 0. }, { 60., 20., 12. }), "kept"));
    write_zip(made.path, entries);
    CHECK(inspect(made.path, {})["links"][0]["pieces"].size() == 2);
    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20., 12. })), {} } };
    const Json result     = update(made.path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(entry_about(result, "findings", "same-name-not-linked"));
    const std::map<std::string, Vec3d> sizes = sizes_of(made.path);
    CHECK(sizes.at(made.of_a[0]).x() + sizes.at(made.of_a[1]).x() == Approx(60.));
    CHECK(sizes.at(made.of_b[0]).x() + sizes.at(made.of_b[1]).x() == Approx(64.));
    CHECK(Json::parse(Project(made.path).zip().read(LinkDataEntry))["links"][0]["bind"]["pieces"].size() == 2);
}

TEST_CASE("An update of a link names the pieces with its name that it leaves alone", "[onslicer][links][same-name][cuts]")
{
    // The link knows a part in one piece and keeps its mesh. The pieces have the name of its file in the record, and another mesh.
    const bool                 by_part = GENERATE(true, false);
    const std::string          recorded = GENERATE(std::string("part.stl"), std::string("part.stl~2"));
    const Folder               folder;
    const TempFolder           scratch;
    set_temporary_dir(scratch.path());
    const indexed_triangle_set whole = RT::box({ 0., 0., 0. }, { 15., 12., 40. });
    std::string                piece, linked;
    const std::string          project = make_cut_beside(folder, whole, true, piece, recorded);
    std::vector<std::string>   pieces;
    {
        const Project was(project);
        for (const Object &o : was.objects())
            if (o.name == "other")
                linked = o.parts.at(0).uuid;
            else
                pieces.push_back(o.parts.at(0).uuid);
    }
    REQUIRE(pieces.size() == 2);
    change_links(project, [&](Json &links) {
        links[0]["applied"]["src_entry"] = Kept;
        links[0]["bind"]                 = { { "guids", std::vector<std::string>{ linked } }, { "pieces", Json::array() } };
    });
    std::map<std::string, std::string> entries = contents(project);
    entries[Kept]                              = read_file(folder.stl("l_a.stl", whole, "kept"));
    write_zip(project, entries);
    const std::map<std::string, Vec3d> before = sizes_of(project);
    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 15., 12., 42. })), by_part ? "guid:" + linked : std::string() } };
    const Json result     = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    std::vector<std::string> named;
    for (const Json &finding : result["findings"])
        if (finding["code"] == "same-name-not-linked") {
            CHECK(finding["level"] == "warn");
            CHECK_FALSE(finding["link"].is_null());
            CHECK_FALSE(finding.contains("linked_to"));
            named.push_back(finding["guid"]);
        }
    std::sort(named.begin(), named.end());
    std::sort(pieces.begin(), pieces.end());
    CHECK(named == pieces);
    const std::map<std::string, Vec3d> after = sizes_of(project);
    CHECK(after.at(linked).z() == Approx(42.));
    for (const std::string &guid : pieces)
        CHECK((after.at(guid) - before.at(guid)).norm() < 1e-6);
}

TEST_CASE("The mesh file of a cut stays until its link gets a new one", "[onslicer][links][same-name][cuts]")
{
    // The link of b was renamed and has no mesh file of its own. No part has the name of the file any more, only the record has it.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const CutsWithOneName made(folder, true, CutsWithOneName::Kind::Numbered);
    change_links(made.path, [](Json &links) { links[1]["mesh_file"] = "b.stl"; });
    const std::string                  file    = "Auxiliaries/Onshape/src/" + File, name = "value=\"" + File + "\"";
    std::map<std::string, std::string> entries = contents(made.path);
    entries[file]                              = read_file(folder.stl(File, RT::box({ 0., 0., 0. }, { 62., 24., 12. }), "kept"));
    std::string &config                        = entries.at(ModelSettingsEntry);
    REQUIRE(config.find(name) != std::string::npos);
    for (size_t at = config.find(name); at != std::string::npos; at = config.find(name, at))
        config.replace(at, name.size(), "value=\"renamed\"");
    write_zip(made.path, entries);

    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl("a.stl", RT::box({ 0., 0., 0. }, { 64., 20., 12. })), {} } };
    CHECK(update(made.path, options)["status"] == "needs-decision"); // the record has these pieces under the name part.stl
    options.policy.apply("unsure", "apply");
    REQUIRE(update(made.path, options)["status"] == "written");
    CHECK(Project(made.path).zip().read(file) == entries.at(file));
    options.replacements = { { folder.stl("b.stl", RT::box({ 0., 0., 0. }, { 66., 24., 12. })), {} } };
    REQUIRE(update(made.path, options)["status"] == "written");
    CHECK_FALSE(Project(made.path).zip().has(file));
}

TEST_CASE("A yes for one of two parts that share a mesh is not enough", "[onslicer][links][same-name]")
{
    const Folder folder;
    FixturePart  copy{ File, shape_of(Shape::Other) };
    copy.shares_mesh_of       = 0;
    const std::string project = make_project(folder, "p.3mf", { { "two", { { File, shape_of(Shape::Other) }, copy }, { place({ 40, 40, 5 }) } } },
                                             { { LinkDataEntry, link_json({ Gone }, true) }, { Kept, read_file(folder.stl("l_a.stl", shape_of(Shape::Stored), "kept")) } });
    const std::string before  = read_file(project);
    UpdateOptions     options = longer(folder, 52);
    const Json        parts   = update(project, options)["decision"]["unsure"][0]["same_name"];
    REQUIRE(parts.size() == 2);
    const size_t first = GENERATE(0, 1);
    options.same_names = { { "l_a", parts[first]["id"] } };
    options.policy.apply("unsure", GENERATE("ask", "skip", "apply"));
    const Json asked = update(project, options);
    INFO(asked.dump(1));
    CHECK(asked["status"] == "needs-decision");
    const Json left = asked["decision"]["unsure"][0]["same_name"];
    REQUIRE(left.size() == 1);
    CHECK(left[0]["id"] == parts[1 - first]["id"]);
    CHECK(read_file(project) == before);

    options.same_names.push_back({ "l_a", parts[1 - first]["id"] });
    CHECK(update(project, options)["status"] == "written");
    CHECK(link_of(project)["bind"]["guids"].size() == 2);
}

TEST_CASE("A part with the stored mesh stands for the linked one", "[onslicer][links][same-name]")
{
    const Folder      folder;
    const std::string project = make(folder, false, { { Shape::Stored, true }, { Shape::Other, true }, { Shape::Other, false } }, true, { Gone });
    const Json        link    = inspect(project, {})["links"][0];
    CHECK(link["parts"].size() == 1);
    CHECK(link["same_name"].size() == 2); // with an id or without: the link has its part
    CHECK(link["undecided"].empty());
    CHECK(link["state"] != "undecided");
    const Json result = update(project, longer(folder));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(length_of(project, 0) == 48);
    CHECK(length_of(project, 1) == 36);
    CHECK(length_of(project, 2) == 36);
    CHECK(link_of(project)["bind"]["guids"] == Json::array({ "guid-other0-0" }));
    const Json &findings = result["findings"];
    CHECK(std::count_if(findings.begin(), findings.end(), [](const Json &f) { return f["code"] == "same-name-not-linked"; }) == 2);
}

TEST_CASE("Beside a part with the stored mesh one without an id is left and named, and nobody is asked", "[onslicer][links][same-name][cli]")
{
    // The link lists a part that is gone, or never listed one.
    const std::vector<std::string> guids  = GENERATE(std::vector<std::string>{}, std::vector<std::string>{ Gone });
    const std::string              unsure = GENERATE("ask", "apply", "skip");
    INFO("the link listed a part " << !guids.empty() << ", when unsure " << unsure);
    const Folder             folder;
    const std::string        project = make(folder, false, { { Shape::Stored, true }, { Shape::Other, false } }, true, guids);
    std::vector<std::string> call{ "update", project, "--mesh", longer(folder).replacements[0].mesh_file };
    if (unsure != "ask")
        call.insert(call.end(), { "--when-unsure", unsure });
    const Run done = run(call, folder);
    INFO("exit code " << done.code << "\n" << done.json.dump(1));
    CHECK(done.code == 6);
    CHECK(done.json["status"] == "written");
    CHECK(done.json.value("decision", Json()).is_null());
    CHECK(done.json["skipped"].empty());
    CHECK(length_of(project, 0) == 48);
    CHECK(length_of(project, 1) == 36);
    CHECK_FALSE(entry_about(done.json, "findings", "same-name-other-shape"));
    const Json *left = entry_about(done.json, "findings", "same-name-not-linked");
    REQUIRE(left);
    CHECK((*left)["level"] == "warn");
    CHECK((*left)["link"] == "l_a");
    CHECK((*left)["object_id"] == Project(project).objects()[1].id);
    CHECK((*left)["text"].get<std::string>().find("another part has the same name as the linked one, but another shape, so it was not updated") != std::string::npos);
    CHECK(link_of(project)["bind"]["guids"] == Json::array({ "guid-other0-0" }));

    // From now on the link knows its part, and the next update says the same.
    const Json next = update(project, longer(folder, 52));
    INFO(next.dump(1));
    CHECK(next["status"] == "written");
    CHECK(length_of(project, 0) == 52);
    CHECK(length_of(project, 1) == 36);
}

// The projects for runs of other builds of the tool: set ONSLICER_KEEP to a folder.
static void keep_for_runs(const std::string &name, const std::string &project)
{
    if (const char *const keep = std::getenv("ONSLICER_KEEP"))
        write_file(std::string(keep) + "/" + name + ".3mf", read_file(project));
}
static void without_id(const std::string &project, const std::string &guid)
{
    std::map<std::string, std::string> entries = contents(project);
    std::string                       &config  = entries.at(ModelSettingsEntry);
    const std::string                  uuid    = " uuid=\"" + guid + "\"";
    REQUIRE(config.find(uuid) != std::string::npos);
    config.erase(config.find(uuid), uuid.size());
    write_zip(project, entries);
}

TEST_CASE("Beside a part with the stored mesh one without an id is not updated through a part that shares its mesh", "[onslicer][links][same-name][cli]")
{
    // "z" has the mesh of "x" and another name, and belongs to another link or to none. `third`: "x" has an id, and a third part has none.
    const bool linked = GENERATE(true, false), third = GENERATE(false, true);
    INFO("z is linked " << linked << ", a third part has no id " << third);
    const Folder  folder;
    FixtureObject both{ "both", { { File, bracket(36) }, { "lid.stl", bracket(36), place({ 0, 60, 0 }) } }, { place({ 150, 50, 5 }) } };
    both.parts[1].shares_mesh_of = 0;
    std::vector<FixtureObject> objects{ { "n", { { File, bracket(40) } }, { place({ 40, 40, 5 }) } }, both };
    if (third)
        objects.push_back({ "third", { { File, bracket(30) } }, { place({ 40, 150, 5 }) } });
    Json data = Json::parse(link_json({ Gone }, true));
    if (linked)
        data["links"].push_back({ { "id", "l_b" }, { "mesh_file", "lid.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { "guid-both-1" } }, { "pieces", Json::array() } } } });
    const std::string project = make_project(folder, "p.3mf", objects, { { LinkDataEntry, data.dump() }, { Kept, read_file(folder.stl("l_a.stl", bracket(40), "kept")) } });
    without_id(project, third ? "guid-third-0" : "guid-both-0");
    REQUIRE(Project(project).users(Project(project).objects().at(1).parts.at(0).mesh) == 2);
    keep_for_runs(std::string("shared") + (linked ? "-linked" : "-free") + (third ? "-third" : ""), project);
    const std::string hash = sha256(read_file(project)), of_a = folder.stl(File, bracket(48)), of_b = folder.stl("lid.stl", bracket(48));
    const auto        is_refused = [&](std::vector<std::string> call) {
        call.insert(call.begin(), { "update", project });
        const Run done = run(call, folder);
        INFO("exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == 3);
        const Json *shared = entry_about(done.json, "findings", "shared-mesh");
        REQUIRE(shared);
        CHECK((*shared)["level"] == "refuse");
        CHECK(sha256(read_file(project)) == hash);
    };
    is_refused({ "--part", "guid:guid-both-1=" + of_a });
    is_refused({ "--part", "guid:guid-both-1=" + of_b });
    if (linked)
        is_refused({ "--mesh", of_b });
}

TEST_CASE("Beside a part with the stored mesh one without an id gets the new mesh when the call names it", "[onslicer][links][same-name][cli]")
{
    // `inspect` lists it as another part, so who names it means it. A name stands for all parts that have it, as when the link lists its part.
    const std::string how = GENERATE(as<std::string>{}, "place", "name", "name, and the linked part is renamed", "name, with another file");
    const std::string unsure = GENERATE("ask", "apply", "skip");
    INFO("by " << how << ", when unsure " << unsure);
    const Folder      folder;
    const bool        renamed = how == "name, and the linked part is renamed";
    const std::string project = make(folder, false, { { Shape::Stored, true }, { Shape::Other, false } }, true, { Gone });
    if (how == "place" && std::string(unsure) == "ask")
        keep_for_runs("named", project);
    if (renamed) { // its source file still has the name
        std::map<std::string, std::string> entries = contents(project);
        std::string                       &config  = entries.at(ModelSettingsEntry);
        const size_t                       at      = config.find("value=\"" + File + "\"", config.find("<part "));
        REQUIRE(at != std::string::npos);
        config.replace(at + 7, File.size(), "lid");
        write_zip(project, entries);
        REQUIRE(Project(project).objects()[0].parts[0].name == "lid");
    }
    const Json link = inspect(project, {})["links"][0];
    REQUIRE(link["parts"].size() == 1);
    REQUIRE(link["same_name"].size() == 1);
    const std::string        mesh = how == "name, with another file" ? folder.stl("lid.stl", bracket(48)) : longer(folder).replacements[0].mesh_file;
    std::vector<std::string> call{ "update", project, "--part", (how == "place" ? "part:" + std::to_string(Project(project).objects()[1].id) + "/0" : File) + "=" + mesh };
    if (unsure != "ask")
        call.insert(call.end(), { "--when-unsure", unsure });
    const Run done = run(call, folder);
    INFO("exit code " << done.code << "\n" << done.json["findings"].dump(1));
    const bool by_place = how == "place";
    CHECK(done.code == 0);
    CHECK(done.json["status"] == "written");
    CHECK(length_of(project, 0) == (by_place || renamed ? 40 : 48));
    CHECK(length_of(project, 1) == 48);
    CHECK_FALSE(entry_about(done.json, "findings", "same-name-not-linked"));
    const std::string guid  = Project(project).objects()[1].parts[0].uuid;
    const Json        guids = link_of(project)["bind"]["guids"];
    CHECK((guid.empty() || std::count(guids.begin(), guids.end(), Json(guid)) == 0)); // it is no part of the link by that
}

TEST_CASE("A part that only has the name of a link does not get a new mesh through a part that shares its mesh", "[onslicer][links][same-name][cli]")
{
    // "n" is the part of the link: listed, or it has the mesh that the link keeps. "x" only has its name. "z" has the mesh of "x" and another name.
    const bool        listed = GENERATE(true, false), id = GENERATE(true, false), linked = GENERATE(true, false);
    const std::string z_type = GENERATE(as<std::string>{}, "normal_part", "modifier_part", "modifier_part with the name");
    INFO("the link lists its part " << listed << ", x has an id " << id << ", z is linked " << linked << ", z is a " << z_type);
    if (linked && z_type != "normal_part")
        return;
    const Folder  folder;
    const bool    same_name = z_type.find("name") != std::string::npos; // it is no part of the link by that
    const std::string z_name = same_name ? File : "lid.stl";
    FixtureObject both{ "both", { { File, bracket(36) }, { z_name, bracket(36), place({ 0, 60, 0 }) } }, { place({ 150, 50, 5 }) } };
    both.parts[1].shares_mesh_of = 0;
    both.parts[1].type           = z_type.substr(0, z_type.find(' '));
    Json data = Json::parse(link_json({ listed ? "guid-n-0" : Gone }, true));
    if (linked)
        data["links"].push_back({ { "id", "l_b" }, { "mesh_file", "lid.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { "guid-both-1" } }, { "pieces", Json::array() } } } });
    const std::string project = make_project(folder, "p.3mf", { { "n", { { File, bracket(40) } }, { place({ 40, 40, 5 }) } }, both }, { { LinkDataEntry, data.dump() }, { Kept, read_file(folder.stl("l_a.stl", bracket(40), "kept")) } });
    if (!id)
        without_id(project, "guid-both-0");
    keep_for_runs(std::string("rule") + (listed ? "-listed" : "") + (id ? "-id" : "") + (linked ? "-linked" : "") + (z_type == "normal_part" ? "" : same_name ? "-modifier-name" : "-modifier"), project);
    const std::string before = read_file(project), hash = sha256(before), of_a = folder.stl(File, bracket(48)), of_b = folder.stl("lid.stl", bracket(48));
    const auto        at     = [&project](size_t part) { return "part:" + std::to_string(Project(project).objects()[1].id) + "/" + std::to_string(part) + "="; };
    const auto        call   = [&](std::vector<std::string> args) {
        write_file(project, before);
        args.insert(args.begin(), { "update", project });
        return run(args, folder);
    };
    {
        const Run done = call({ "--mesh", of_a });
        INFO("the update of the link, exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == 6);
        CHECK(length_of(project, 0) == 48);
        CHECK(length_of(project, 1) == 36);
        CHECK(entry_about(done.json, "findings", "same-name-not-linked"));
        // The link lists its part by now. It is the same then.
        const std::string now    = sha256(read_file(project));
        const Run         shared = run({ "update", project, "--part", at(1) + of_a }, folder);
        INFO("then the other one, exit code " << shared.code << "\n" << shared.json["findings"].dump(1));
        CHECK(shared.code == 3);
        CHECK(sha256(read_file(project)) == now);
    }
    // Not through the other part.
    std::vector<std::vector<std::string>> others{ { "--part", at(1) + of_a }, { "--part", at(1) + of_b }, { "--part", "guid:guid-both-1=" + of_a } };
    if (!same_name) // else the name stands for "x", too
        others.push_back({ "--part", "lid.stl=" + of_a });
    if (linked)
        others.push_back({ "--mesh", of_b });
    for (const std::vector<std::string> &args : others) {
        const Run done = call(args);
        INFO(args[0] << " " << args[1] << ", exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == 3);
        const Json *shared = entry_about(done.json, "findings", "shared-mesh");
        REQUIRE(shared);
        CHECK((*shared)["level"] == "refuse");
        CHECK((*shared)["text"] == "a part that only has the name of a link shares this mesh, and the call does not name it, so it cannot be replaced for one of them alone");
        CHECK(sha256(read_file(project)) == hash);
    }
    // The name of the file stands for all parts that have it.
    {
        const Run done = call({ "--part", File + "=" + of_a });
        INFO("by name, exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == (linked ? 3 : 0));
        CHECK(length_of(project, 0) == (linked ? 40 : 48));
        CHECK(length_of(project, 1) == (linked ? 36 : 48));
    }
    // By its place or its id. The other part has the same mesh, so it has to be free, or named, too. For this a modifier with the name of the file counts as a part of the link.
    const bool of_link = linked || same_name;
    std::vector<std::string> by{ at(0) };
    if (id)
        by.push_back("guid:guid-both-0=");
    for (const std::string &x : by) {
        const Run done = call({ "--part", x + of_a });
        INFO(x << ", exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == (of_link ? 3 : 0));
        CHECK(length_of(project, 0) == 40);
        CHECK(length_of(project, 1) == (of_link ? 36 : 48));
        const Run two = call({ "--part", x + of_b, "--part", at(1) + of_b });
        INFO("both, exit code " << two.code << "\n" << two.json["findings"].dump(1));
        CHECK(two.json["status"] == "written");
        CHECK(length_of(project, 1) == 48);
    }
}

TEST_CASE("The id of a part that only has the name of a link names this one part, and the name all that have it", "[onslicer][links][same-name][cli]")
{
    // "n" has the kept mesh, "x" has no id, "y" has one, and a modifier has the name, too.
    const bool listed = GENERATE(true, false);
    INFO("the link lists its part " << listed);
    const Folder  folder;
    FixtureObject with{ "n", { { File, bracket(40) }, { File, bracket(46) } }, { place({ 40, 40, 5 }) } };
    with.parts[1].type        = "modifier_part";
    const std::string project = make_project(folder, "p.3mf", { with, { "x", { { File, bracket(36) } }, { place({ 150, 50, 5 }) } }, { "y", { { File, bracket(44) } }, { place({ 40, 150, 5 }) } } },
                                             { { LinkDataEntry, link_json({ listed ? "guid-n-0" : Gone }, true) }, { Kept, read_file(folder.stl("l_a.stl", bracket(40), "kept")) } });
    without_id(project, "guid-x-0");
    keep_for_runs(std::string("modifier") + (listed ? "-listed" : ""), project);
    const std::string mesh = folder.stl(File, bracket(48));
    const auto        size = [&project](size_t part) { const Project is(project); return int(std::lround(box_of(to_its(is.mesh(is.objects()[0].parts[part].mesh))).size().x())); };
    SECTION("by its id")
    {
        const Run done = run({ "update", project, "--part", "guid:guid-y-0=" + mesh }, folder);
        INFO("exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == 0);
        CHECK(size(0) == 40);
        CHECK(length_of(project, 1) == 36);
        CHECK(length_of(project, 2) == 48);
    }
    SECTION("by the name")
    {
        const Run done = run({ "update", project, "--part", File + "=" + mesh }, folder);
        INFO("exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == 0);
        CHECK(size(0) == 48);
        CHECK(size(1) == 48);
        CHECK(length_of(project, 1) == 48);
        CHECK(length_of(project, 2) == 48);
    }
}

TEST_CASE("A part with a name of its own is not left because its object has the name of a link", "[onslicer][links][same-name][cli]")
{
    // The object keeps the name of its first file. "rib" is of no link; `shares`: it is a renamed copy, which has the mesh of the linked part. The
    // other name is one that a copy of the linked part can have.
    const std::string rib = GENERATE(as<std::string>{}, "rib.stl", File + "~2");
    const bool listed = GENERATE(true, false), shares = GENERATE(false, true);
    INFO(rib << ", the link lists its part " << listed << ", rib has the mesh of the linked part " << shares);
    const Folder  folder;
    FixtureObject object{ File, { { File, bracket(40) }, { rib, bracket(shares ? 40.f : 36.f), place({ 0, 60, 0 }) } }, { place({ 50, 50, 5 }) } };
    object.parts[1].shares_mesh_of = shares ? 0 : -1;
    const std::string project = make_project(folder, "p.3mf", { object }, { { LinkDataEntry, link_json({ listed ? "guid-" + File + "-0" : Gone }, true) }, { Kept, read_file(folder.stl("l_a.stl", bracket(40), "kept")) } });
    keep_for_runs(std::string(rib == "rib.stl" ? "rib" : "copy") + (listed ? "-listed" : "") + (shares ? "-shares" : ""), project);
    const auto size = [&project](size_t part) { const Project is(project); return int(std::lround(box_of(to_its(is.mesh(is.objects()[0].parts[part].mesh))).size().x())); };
    SECTION("its name")
    {
        const Run done = run({ "update", project, "--part", rib + "=" + folder.stl("rib.stl", bracket(48)) }, folder);
        INFO("exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == (shares ? 3 : 0)); // a part of a link has the same mesh, and the call is not about that one
        CHECK(size(0) == 40);
        CHECK(size(1) == (shares ? 40 : 48));
    }
    SECTION("the update of the link")
    {
        const Run done = run({ "update", project, "--mesh", folder.stl(File, bracket(48)) }, folder);
        INFO("exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.json["status"] == "written");
        CHECK(size(0) == 48);
        CHECK(size(1) == (shares ? 48 : 36));
    }
}

TEST_CASE("A name in a call stands for every part that has it, also when a link has left one of them", "[onslicer][links][same-name][cli]")
{
    const std::string how = GENERATE(as<std::string>{}, "both are renamed", "the only one of its name has a no", "it has the names of two links", "it has the names of two links, turned round");
    INFO(how);
    const Folder folder;
    const bool   two = how.find("two links") != std::string::npos;
    Json         data = Json::parse(link_json({ Gone }, true));
    if (how == "the only one of its name has a no")
        data["links"][0]["bind"]["not_this"] = { "guid-x-0" };
    FixtureObject third{ "z", { { two ? "lid.stl" : "z.stl", bracket(30) } }, { place({ 40, 150, 5 }) } }, x{ "x", { { File, bracket(36) }, { "w.stl", bracket(36), place({ 0, 60, 0 }) } }, { place({ 150, 50, 5 }) } };
    x.parts[1].shares_mesh_of = 0;
    if (!two)
        x.parts.pop_back();
    if (two)
        data["links"].push_back({ { "id", "l_b" }, { "mesh_file", "lid.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { "guid-z-0" } }, { "pieces", Json::array() } } } });
    if (how == "it has the names of two links, turned round")
        std::swap(data["links"][0], data["links"][1]);
    const std::string project = make_project(folder, "p.3mf", { { "n", { { how == "the only one of its name has a no" ? "n.stl" : File, bracket(40) } }, { place({ 40, 40, 5 }) } }, x, third },
                                             { { LinkDataEntry, data.dump() }, { Kept, read_file(folder.stl("l_a.stl", bracket(40), "kept")) } });
    std::map<std::string, std::string> entries = contents(project);
    std::string                       &config  = entries.at(ModelSettingsEntry);
    const auto                         change  = [&config](size_t from, const std::string &key, const std::string &value) {
        const size_t at = config.find("key=\"" + key + "\" value=\"", config.find("<part ", from)), start = config.find("value=\"", at) + 7;
        REQUIRE(at != std::string::npos);
        config.replace(start, config.find('"', start) - start, value);
    };
    const size_t of_x = config.find("guid-x-0");
    REQUIRE(of_x != std::string::npos);
    if (how == "both are renamed") {
        change(config.rfind("<part ", of_x), "name", "bracket");
        change(0, "name", "bracket");
    }
    if (two)
        change(config.rfind("<part ", of_x), "source_file", "lid.stl");
    write_zip(project, entries);
    if (how != "the only one of its name has a no")
        without_id(project, "guid-x-0");
    keep_for_runs(how == "both are renamed" ? "names-renamed" : two ? how.find("turned") != std::string::npos ? "names-two-turned" : "names-two" : "names-no", project);
    const Run done = run({ "update", project, "--part", (how == "both are renamed" ? "bracket=" : File + "=") + folder.stl("new.stl", bracket(48)) }, folder);
    INFO("exit code " << done.code << "\n" << done.json["findings"].dump(1));
    CHECK(done.code == 0);
    CHECK(length_of(project, 0) == (how == "the only one of its name has a no" ? 40 : 48));
    CHECK(length_of(project, 1) == 48);
    CHECK(length_of(project, 2) == 30);
    if (!two)
        return;
    // Whatever the order of the links is, it is not changed through the part that shares its mesh.
    write_zip(project, entries);
    without_id(project, "guid-x-0");
    const std::string hash   = sha256(read_file(project));
    const Run         shared = run({ "update", project, "--part", "w.stl=" + folder.stl("w.stl", bracket(48)) }, folder);
    INFO("exit code " << shared.code << "\n" << shared.json["findings"].dump(1));
    CHECK(shared.code == 3);
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("A part that was answered no does not get a new mesh through a part that shares its mesh", "[onslicer][links][same-name][cli]")
{
    // "z" has the mesh of "x" and another name, and belongs to another link or to none.
    const bool    linked = GENERATE(false, true);
    INFO("z is linked " << linked);
    const Folder  folder;
    FixtureObject both{ "both", { { File, bracket(36) }, { "lid.stl", bracket(36), place({ 0, 60, 0 }) } }, { place({ 150, 50, 5 }) } };
    both.parts[1].shares_mesh_of = 0;
    Json data = Json::parse(link_json({ "guid-n-0" }, true));
    data["links"][0]["bind"]["not_this"] = { "guid-both-0" };
    if (linked)
        data["links"].push_back({ { "id", "l_b" }, { "mesh_file", "lid.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { "guid-both-1" } }, { "pieces", Json::array() } } } });
    const std::string project = make_project(folder, "p.3mf", { { "n", { { File, bracket(40) } }, { place({ 40, 40, 5 }) } }, both }, { { LinkDataEntry, data.dump() }, { Kept, read_file(folder.stl("l_a.stl", bracket(40), "kept")) } });
    keep_for_runs(std::string("no") + (linked ? "-linked" : ""), project);
    const std::string before = read_file(project), hash = sha256(before), of_a = folder.stl(File, bracket(48)), of_b = folder.stl("lid.stl", bracket(48));
    const auto        call   = [&](std::vector<std::string> args) {
        write_file(project, before);
        args.insert(args.begin(), { "update", project });
        return run(args, folder);
    };
    {
        const Run done = call({ "--part", File + "=" + of_a });
        INFO("by name with the file of the link, exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == 6);
        CHECK(length_of(project, 0) == 48);
        CHECK(length_of(project, 1) == 36);
        const Json *left = entry_about(done.json, "findings", "same-name-not-linked");
        REQUIRE(left);
        CHECK((*left)["text"].get<std::string>().find("it was answered before that it is not the part from " + File) != std::string::npos);
        // The No is about the file of the link.
        const Run other = call({ "--part", File + "=" + of_b });
        INFO("with another file, exit code " << other.code << "\n" << other.json["findings"].dump(1));
        CHECK(other.code == (linked ? 3 : 0));
        CHECK(length_of(project, 0) == (linked ? 40 : 48));
        CHECK(length_of(project, 1) == (linked ? 36 : 48));
    }
    std::vector<std::vector<std::string>> others{ { "--part", "guid:guid-both-1=" + of_a }, { "--part", "guid:guid-both-1=" + of_b }, { "--part", "lid.stl=" + of_b } };
    if (linked)
        others.push_back({ "--mesh", of_b });
    for (const std::vector<std::string> &args : others) {
        const Run done = call(args);
        INFO(args[0] << " " << args[1] << ", exit code " << done.code << "\n" << done.json["findings"].dump(1));
        CHECK(done.code == 3);
        CHECK(entry_about(done.json, "findings", "shared-mesh"));
        CHECK(sha256(read_file(project)) == hash);
    }
    const Run done = call({ "--part", "guid:guid-both-0=" + of_b, "--part", "guid:guid-both-1=" + of_b });
    INFO("by its id, exit code " << done.code << "\n" << done.json["findings"].dump(1));
    CHECK(done.json["status"] == "written");
    CHECK(length_of(project, 1) == 48);
    CHECK(link_of(project)["bind"]["not_this"] == Json::array({ "guid-both-0" }));
}

TEST_CASE("That a part has the new mesh says nothing about the others with its name", "[onslicer][links][same-name][cli]")
{
    const bool        id   = GENERATE(true, false), kept = GENERATE(true, false);
    const std::string call = GENERATE(as<std::string>{}, "the mesh file", "both parts by place", "both parts by name", "only the other part", "the other part with another file");
    INFO("the other part has an id " << id << ", the link keeps a mesh " << kept << ", the call names " << call);
    const Folder folder;
    Json         data = Json::parse(link_json({ Gone }, kept));
    std::map<std::string, std::string> extra{ { LinkDataEntry, data.dump() } };
    if (kept)
        extra[Kept] = read_file(folder.stl("l_a.stl", bracket(40), "kept"));
    const std::string project = make_project(folder, "p.3mf", { { "n", { { File, bracket(48) } }, { place({ 40, 40, 5 }) } }, { "x", { { File, bracket(36) } }, { place({ 150, 50, 5 }) } }, { "z", { { "z.stl", bracket(30) } }, { place({ 40, 150, 5 }) } } }, extra);
    if (!id)
        without_id(project, "guid-x-0");
    keep_for_runs(std::string("new") + (id ? "-id" : "") + (kept ? "-kept" : ""), project);
    const std::string        hash = sha256(read_file(project)), mesh = folder.stl(File, bracket(48));
    const auto               at   = [&project](size_t o) { return "part:" + std::to_string(Project(project).objects()[o].id) + "/0="; };
    std::vector<std::string> args{ "update", project };
    if (call == "the mesh file")
        args.insert(args.end(), { "--mesh", mesh });
    else if (call == "both parts by name")
        args.insert(args.end(), { "--part", File + "=" + mesh });
    else if (call == "the other part with another file")
        args.insert(args.end(), { "--part", at(1) + folder.stl("lid.stl", bracket(52)), "--part", at(2) + mesh });
    else {
        args.insert(args.end(), { "--part", at(1) + mesh });
        if (call == "both parts by place")
            args.insert(args.end(), { "--part", at(0) + mesh });
    }
    for (const char *unsure : { "ask", "apply" }) {
        std::vector<std::string> with = args;
        if (std::string(unsure) != "ask")
            with.insert(with.end(), { "--when-unsure", unsure });
        const Run asked = run(with, folder);
        INFO(unsure << ", exit code " << asked.code << "\n" << asked.json["findings"].dump(1));
        CHECK(asked.code == 4);
        CHECK(entry_about(asked.json, "findings", "same-name-other-shape"));
        CHECK(sha256(read_file(project)) == hash);
    }
}

TEST_CASE("Pieces are a question beside a part with the new mesh, and when one of them equals the new mesh", "[onslicer][links][same-name][cuts][cli]")
{
    const bool       equals = GENERATE(false, true);
    INFO("a piece equals the new mesh " << equals);
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const auto        now   = RT::box({ 0., 0., 0. }, { 64., 20.5, 12. });
    const std::string ready = make_cut_beside(folder, equals ? RT::box({ 0., 0., 0. }, { 15., 12., 40. }) : now, true, piece);
    change_links(ready, [](Json &links) { links[0]["applied"].erase("src_entry"); });
    const Project        is(ready);
    indexed_triangle_set mesh = now;
    if (equals)
        for (const Object &o : is.objects())
            if (o.parts[0].uuid == piece)
                mesh = Recut::translated(to_its(is.mesh(o.parts[0].mesh)), Vec3d(15., 10., 6.));
    const std::string hash = sha256(read_file(ready)), file = folder.stl(File, mesh);
    for (const std::vector<std::string> &args : { std::vector<std::string>{ "--mesh", file }, std::vector<std::string>{ "--part", "guid:" + piece + "=" + file } }) {
        const Run asked = run({ "update", ready, args[0], args[1] }, folder);
        INFO(args[0] << ", exit code " << asked.code << "\n" << asked.json["findings"].dump(1));
        CHECK(asked.code == 4);
        CHECK(entry_about(asked.json, "findings", "same-name-other-shape"));
        CHECK(sha256(read_file(ready)) == hash);
    }
}

TEST_CASE("The question whether a part was moved comes before the one about a name", "[onslicer][links][same-name]")
{
    // Two links of one call: the part of one was moved in its file, and a part only has the name of the other.
    const Folder folder;
    Json         data = Json::parse(link_json({ "guid-linked-0" }, true));
    data["links"].push_back({ { "id", "l_b" }, { "mesh_file", "lid.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { Gone } }, { "pieces", Json::array() } } } });
    const std::string project = make_project(folder, "p.3mf", { { "linked", { { File, shape_of(Shape::Stored) } }, { place({ 40, 40, 5 }) } }, { "lid", { { "lid.stl", shape_of(Shape::Other) } }, { place({ 40, 120, 5 }) } } },
                                             { { LinkDataEntry, data.dump() }, { Kept, read_file(folder.stl("l_a.stl", shape_of(Shape::Stored), "kept")) } });
    indexed_triangle_set moved = bracket(40);
    for (stl_vertex &v : moved.vertices)
        v.x() += 10.f;
    UpdateOptions options;
    options.replacements = { { folder.stl(File, moved), {} }, { folder.stl("lid.stl", shape_of(Shape::New)), {} } };
    const Json first     = update(project, options);
    INFO(first.dump(1));
    REQUIRE(first["status"] == "needs-decision");
    CHECK(first["decision"]["about"] == "moved");
    options.policy.apply("moved", "follow");
    const Json second = update(project, options);
    INFO(second.dump(1));
    REQUIRE(second["status"] == "needs-decision");
    CHECK(second["decision"]["about"] == "unsure");
    CHECK(second["decision"]["unsure"].size() == 1);
    CHECK(second["decision"]["unsure"][0]["link"] == "l_b");
    options.backup_folder = folder.file("backups");
    options.policy.apply("unsure", "skip");
    const Json done = update(project, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written");
    REQUIRE(done["skipped"].size() == 1);
    CHECK(done["skipped"][0]["link"] == "l_b");
    CHECK(length_of(project, 1) == 36);
}

TEST_CASE("One link can have a question about its cut and one about a name", "[onslicer][links][same-name][cuts]")
{
    // A new link, a cut whose record does not say which part it was, and another part with the name. Somebody says Yes to the pieces.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const std::string ready = make_cut_beside(folder, RT::box({ 0., 0., 0. }, { 15., 12., 40. }), true, piece);
    change_links(ready, [](Json &links) { links[0]["applied"].erase("src_entry"); });

    UpdateOptions options;
    options.replacements = { { folder.stl(File, RT::box({ 0., 0., 0. }, { 120., 40., 24. })), {} } };
    const Json names     = update(ready, options);
    INFO(names.dump(1));
    REQUIRE(names["status"] == "needs-decision");
    const Json both = names["decision"]["unsure"][0]["same_name"];
    REQUIRE(both.size() == 2);
    const size_t of_cut = both[0]["object_name"] == "other" ? 1 : 0;
    options.same_names  = { { "l_0", both[of_cut]["id"] } };
    const Json asked    = update(ready, options);
    INFO(asked.dump(1));
    REQUIRE(asked["status"] == "needs-decision");
    REQUIRE(asked["decision"]["unsure"].size() == 1);
    const Json &unsure = asked["decision"]["unsure"][0];
    CHECK(unsure["reasons"] == Json::array({ "cut-large-change", "same-name-other-shape" }));
    CHECK(unsure["size_before"][0].get<double>() == Approx(60.));
    REQUIRE(unsure["same_name"].size() == 1);
    CHECK(unsure["same_name"][0]["object_name"] == "other");
    const bool yes = GENERATE(true, false), apply = GENERATE(true, false);
    INFO("yes " << yes << ", apply " << apply);
    if (yes) {
        options.same_names.push_back({ "l_0", unsure["same_name"][0]["id"] });
        const Json one = update(ready, options);
        REQUIRE(one["status"] == "needs-decision"); // the cut is still open
        CHECK(one["decision"]["unsure"][0]["reasons"] == Json::array({ "cut-large-change" }));
    }
    options.policy.apply("unsure", apply ? "apply" : "skip");
    const Json done = update(ready, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written"); // also when only the answers are kept
    if (!apply)
        CHECK(entry_about(done, "skipped", "cut-large-change"));
    CHECK((entry_about(done, "findings", "same-name-other-shape") != nullptr) == !yes);
    const Project now(ready);
    for (size_t o = 0; o < now.objects().size(); ++o)
        if (now.objects()[o].name == "other")
            CHECK(length_of(ready, o) == (yes && apply ? 120 : 15));
    CHECK(link_of(ready)["bind"]["guids"].size() == size_t(yes));
    CHECK(inspect(ready, {})["links"][0]["pieces"].size() == 2);
}

TEST_CASE("The parts of a link stay together when its cut is left alone", "[onslicer][links][same-name][cuts]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    std::string       piece;
    const bool        new_data = GENERATE(true, false);
    const auto        mesh = RT::box({ 0., 0., 0. }, { 60., 20., 12. }), big = RT::box({ 0., 0., 0. }, { 120., 40., 24. });
    const std::string project = make_cut_beside(folder, mesh, true, piece);
    INFO("new link data " << new_data);
    const Json   link   = link_of(project);
    const size_t others = [&] { const Project p(project); size_t i = 0; while (p.objects().at(i).name != "other") ++i; return i; }();
    const auto   length = length_of(project, others);

    UpdateOptions options;
    options.replacements  = { { folder.stl(File, big), "guid:" + piece } };
    options.backup_folder = folder.file("backups");
    options.replacements.push_back({ options.replacements[0].mesh_file, "guid:" + Project(project).objects().at(others).parts[0].uuid });
    if (new_data) {
        Json data                          = Json::parse(Project(project).zip().read(LinkDataEntry));
        data["links"][0]["applied"]["sig"] = "e:2";
        options.extras.link_data           = data.dump();
    }
    const std::string kept = Project(project).zip().read(link["applied"]["src_entry"].get<std::string>());
    options.policy.apply("unsure", "skip");
    auto       old  = contents(project);
    const Json left = update(project, options);
    INFO(left.dump(1));
    CHECK(left["status"] == (new_data ? "written" : "unchanged")); // for the id in the link data
    auto now = contents(project);
    old.erase("3D/3dmodel.model"), now.erase("3D/3dmodel.model");
    CHECK(now == old);
    CHECK(left["parts"].empty());
    CHECK(left["objects"].empty());
    REQUIRE(left["skipped"].size() == 1);
    CHECK(left["skipped"][0]["reason"] == "cut-large-change");
    CHECK(length_of(project, others) == length);
    CHECK(link_of(project)["applied"] == link["applied"]);
    CHECK(Project(project).zip().read(link["applied"]["src_entry"].get<std::string>()) == kept);
    CHECK(link_of(project) == link);

    // Then all of them get the new shape.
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
    const std::string project = make(folder, false, { { Shape::Other, true } }, true, { Gone });
    UpdateOptions     options;
    options.additions = { { folder.stl("new.stl", block({ 0, 0, 0 }, { 10, 10, 10 })), 1 } };
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK_FALSE(entry_about(result, "findings", "same-name-other-shape"));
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
        write_file(dir + name + ".3mf", read_file(make(folder, known, others, kept, { known ? "guid-linked-0" : Gone })));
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
    const std::string project = make(folder, false, { { Shape::Other, true } }, true, { Gone }), stl = longer(folder).replacements[0].mesh_file;
    const Run         asked   = run({ "update", project, "--mesh", stl }, folder);
    CHECK(asked.code == 4);
    const std::string id = asked.json["decision"]["unsure"][0]["same_name"][0]["id"];
    for (const std::string wrong : { std::string("l_a"), std::string("l_a=yes"), std::string("l_a=no"), "l_a=no:" + id, "l_a=maybe:" + id, "l_a=yes:" + id + "0", std::string("l_a=yes:zzzzzzzzzzzzzzzz") })
        CHECK(run({ "update", project, "--mesh", stl, "--same-name", wrong }, folder).code == 2);
    CHECK(run({ "update", project, "--mesh", stl, "--same-name", "l_a=yes:0000000000000000" }, folder).code == 4);
    CHECK(run_exactly({ "--supports", "same-name" }).code == 0);
    CHECK(length_of(project, 0) == 36);
    const Run done = run({ "update", project, "--mesh", stl, "--same-name", "l_a=yes:" + id }, folder);
    INFO(done.json.dump(1));
    CHECK((done.code == 0 || done.code == 6));
    CHECK(length_of(project, 0) == 48);
}
