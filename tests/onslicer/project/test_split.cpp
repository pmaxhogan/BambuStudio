// Parts that the app split into their bodies, and that the record knows. Each one follows its own body of the file.
#include "app_project.hpp"
#include "cli.hpp"

#include "onslicer/CutRefresh.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/Strip.hpp"
#include "onslicer/Update.hpp"
#include "onslicer/Verify.hpp"

#include "libslic3r/onslicer/RecutStore.hpp"

using namespace Fixtures;

namespace {

const std::string File = "part.stl";

indexed_triangle_set tall(double z = 20.) { return RT::box({ 0., 0., 0. }, { 20., 30., z }); }
indexed_triangle_set flat(double x = 60.) { return RT::box({ 30., 0., 0. }, { x, 10., 15. }); }
indexed_triangle_set small(double x = 80.) { return RT::box({ x, 12., 0. }, { x + 9., 23., 7. }); }

indexed_triangle_set all_of(const std::vector<indexed_triangle_set> &bodies)
{
    indexed_triangle_set out;
    for (const indexed_triangle_set &b : bodies)
        its_merge(out, b);
    return out;
}

enum class How { Parts, Objects, PartsAndCut, OnlySmall };

std::string make_split_project(const Folder &folder, How how)
{
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const indexed_triangle_set mesh = all_of({ tall(), flat(), small() });
    RT::Project                project;
    ModelObject               *object = project.import(File, { mesh });
    object->volumes.front()->name     = File;
    project.files                     = { { File, mesh } };
    object->instances.front()->set_transformation(Geometry::Transformation(Transform3d(Eigen::Translation3d(Vec3d(50., 60., 0.)))));
    project.split(object);
    REQUIRE(project.recorded.can_refresh);
    if (how != How::Parts)
        project.split_to_objects(object);
    if (how == How::PartsAndCut) {
        Recut::CutCall call;
        call.C          = RT::plane_at(Vec3d(0., 0., 2.), Transform3d::Identity());
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int op          = -1;
        project.cut(project.model.objects.front(), call, op);
        REQUIRE(project.recorded.can_refresh);
    }
    if (how == How::OnlySmall)
        while (project.model.objects.size() > 1)
            project.model.delete_object(size_t(0));
    REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
    return save(project.model, folder.file("p.3mf"));
}

// The boxes of all parts in the frame of the plate.
std::vector<BoundingBoxf3> boxes(const std::string &path)
{
    const LoadedProject        project(path);
    std::vector<BoundingBoxf3> out;
    for (const ModelObject *object : project.model.objects)
        for (const ModelVolume *volume : object->volumes) {
            out.emplace_back();
            for (const Vec3d &p : RT::mapped_vertices(volume->mesh().its, object->instances.front()->get_matrix() * volume->get_matrix()))
                out.back().merge(p);
        }
    return out;
}
bool same_box(const BoundingBoxf3 &a, const BoundingBoxf3 &b) { return (a.min - b.min).norm() < 1e-3 && (a.max - b.max).norm() < 1e-3; }

UpdateOptions by_guid(const std::string &project, const std::string &stl)
{
    UpdateOptions out;
    const Project is(project);
    for (const Object &object : is.objects())
        for (const Part &part : object.parts)
            out.replacements.push_back({ stl, "guid:" + part.uuid });
    REQUIRE_FALSE(out.replacements.empty());
    return out;
}

const Json *finding_at(const Json &result, const std::string &code, const std::string &level)
{
    const Json *out = finding(result, code);
    return out && (*out)["level"] == level ? out : nullptr;
}

} // namespace

TEST_CASE("Each part of a split gets its own body", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts), stl = folder.stl(File, all_of({ small(), tall(24.), flat() })); // in another order
    const auto        before  = boxes(project);
    REQUIRE(before.size() == 3);
    const bool        by_name = GENERATE(false, true);
    UpdateOptions     options = by_guid(project, stl);
    if (by_name)
        options.replacements = { { stl, {} } };
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    CHECK(after[0].size().z() == Approx(24.));
    CHECK(after[0].size().x() == Approx(20.));
    CHECK(same_box(after[1], before[1]));
    CHECK(same_box(after[2], before[2]));
    CHECK(update(project, by_guid(project, stl))["status"] == "unchanged");
    CHECK(inspect(project, {})["cut_record"]["readable"] == true);
}

TEST_CASE("A part that was split and then cut follows, too", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::PartsAndCut);
    REQUIRE(boxes(project).size() == 4);
    const Json result = update(project, by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small() }))));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    double height = 0;
    int    halves = 0;
    for (const BoundingBoxf3 &box : boxes(project))
        if (std::abs(box.size().x() - 20.) < 1e-3) {
            height += box.size().z();
            ++halves;
        }
    CHECK(halves == 2);
    CHECK(height == Approx(24.));
}

TEST_CASE("A split part that moved in its file is no question", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts);
    const auto        before  = boxes(project);
    auto              moved   = all_of({ tall(24.), flat(), small() });
    its_transform(moved, Transform3d(Eigen::Translation3d(Vec3d(15., 0., 0.))));
    const Json result = update(project, by_guid(project, folder.stl(File, moved)));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written"); // there is no plane whose place could be in doubt
    CHECK(finding_at(result, "cut-part-moved", "info"));
    CHECK(same_box(boxes(project)[1], before[1]));
}

TEST_CASE("A part whose body is gone stays as it is, with a warning", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts), stl = folder.stl(File, all_of({ tall(24.), flat() }));
    const auto        before  = boxes(project);
    const Json        result  = update(project, by_guid(project, stl));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["level"] == "warn");
    REQUIRE(finding_at(result, "cut-body-gone", "warn"));
    CHECK((*finding(result, "cut-body-gone"))["part"] == File + "_3");
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    CHECK(after[0].size().z() == Approx(24.));
    CHECK(same_box(after[2], before[2]));
    CHECK(update(project, by_guid(project, stl))["status"] == "unchanged");
    // And back. The record needs the older mesh file to know the body again. Without it the body counts as a new one.
    const std::string hash = sha256(read_file(project));
    const Json        back = update(project, by_guid(project, folder.stl(File, all_of({ tall(), flat(), small() }))));
    INFO(back.dump(1));
    if (back["status"] == "refused") {
        CHECK(finding_at(back, "cut-body-added", "refuse"));
        CHECK(sha256(read_file(project)) == hash);
    } else {
        REQUIRE(back["status"] == "written");
        REQUIRE(boxes(project).size() == 3);
        CHECK(same_box(boxes(project)[0], before[0]));
        CHECK(same_box(boxes(project)[2], before[2]));
    }
}

TEST_CASE("Nothing is written when the only part left has no body any more", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::OnlySmall), hash = sha256(read_file(project));
    REQUIRE(boxes(project).size() == 1);
    const Json result = update(project, by_guid(project, folder.stl(File, all_of({ tall(24.), flat() }))));
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("A new body would be a new part, and that is refused", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts), hash = sha256(read_file(project));
    UpdateOptions     options = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small(), RT::box({ 0., 50., 0. }, { 12., 60., 9. }) })));
    const Json        result  = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    REQUIRE(finding_at(result, "cut-body-added", "refuse"));
    CHECK((*finding(result, "cut-body-added"))["text"].get<std::string>().find("update this project in the app") != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
    CHECK_THROWS_WITH(options.policy.apply("levels.cut-body-added", "warn"), Catch::Contains("has to stay at refuse"));
}

TEST_CASE("Objects of a split follow in their places, and a new body is only told", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Objects);
    const auto        before  = boxes(project);
    REQUIRE(Project(project).objects().size() == 3);
    // The small one moves in the file. Somebody put the object where it is.
    const Json result = update(project, by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small(100.), RT::box({ 0., 50., 0. }, { 12., 60., 9. }) }))));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(finding_at(result, "cut-body-moved", "warn"));
    CHECK(finding_at(result, "cut-body-left-out", "warn"));
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    CHECK(after[0].size().z() == Approx(24.));
    CHECK(same_box(after[1], before[1]));
    CHECK(same_box(after[2], before[2]));
}

// For a comparison of two computers, see "Make cut projects".
TEST_CASE("Make split projects", "[.kit]")
{
    const char *const keep = std::getenv("ONSLICER_KEEP");
    REQUIRE(keep);
    const std::string dir = std::string(keep) + "/";
    write_file(dir + "split-changed.stl", read_file(Folder().stl(File, all_of({ tall(24.), flat(), small() }))));
    write_file(dir + "split-old.stl", read_file(Folder().stl(File, all_of({ tall(), flat(), small() }))));
    write_file(dir + "split-gone.stl", read_file(Folder().stl(File, all_of({ tall(24.), flat() }))));
    write_file(dir + "split-added.stl", read_file(Folder().stl(File, all_of({ tall(24.), flat(), small(), RT::box({ 0., 50., 0. }, { 12., 60., 9. }) }))));
    for (const auto &[name, how] : { std::make_pair("split-parts", How::Parts), std::make_pair("split-objects", How::Objects), std::make_pair("split-and-cut", How::PartsAndCut) }) {
        const Folder folder;
        write_file(dir + name + ".3mf", read_file(make_split_project(folder, how)));
    }
}

TEST_CASE("Strip and the app remove the same from a project", "[onslicer][strip]")
{
    const Folder      folder;
    const std::string sample = GENERATE(as<std::string>(), "cut.3mf", "readings.3mf", "sample.3mf"), project = folder.file("p.3mf");
    // Also what no version writes today. Not in another case: some file systems make one folder of both.
    ZipChanges changes;
    changes.add = { { "Auxiliaries/Onshape/later/x.bin", "c" }, { "Auxiliaries/.recut/later.json", "d" }, { "Auxiliaries/Onshape notes.txt", "b" }, { "Auxiliaries/Others/onshape.txt", "a" } };
    if (GENERATE(false, true))
        changes.add.clear();
    rewrite_zip(ZipReader(std::string(ONSLICER_SAMPLE_DIR) + "/" + sample), project, changes);

    LoadedProject            app(project);
    const Recut::RemovedData removed = Recut::remove_own_data(app.model);
    CHECK(removed.failed.empty());

    StripOptions options;
    options.dry_run   = true;
    const Json result = strip(project, options);
    std::multiset<std::string> by_tool, by_app(removed.removed.begin(), removed.removed.end());
    for (const Json &entry : result["removed"]["entries"])
        by_tool.insert(entry["name"].get<std::string>());
    for (const Json &name : result["removed"]["metadata"])
        by_tool.insert(name.get<std::string>());
    INFO(result.dump(1));
    CHECK(by_tool == by_app);
}
