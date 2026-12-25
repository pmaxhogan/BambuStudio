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
            if (part.type == "normal_part")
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
    // And back. The record needs the older mesh file to know the body again. Without it the body counts as a new one, and
    // the old part stays beside the new one.
    const Json back = update(project, by_guid(project, folder.stl(File, all_of({ tall(), flat(), small() }))));
    INFO(back.dump(1));
    REQUIRE(back["status"] == "written");
    const auto again = boxes(project);
    REQUIRE((again.size() == 3 || (again.size() == 4 && finding_at(back, "cut-body-added", "warn"))));
    CHECK(same_box(again[0], before[0]));
    CHECK(same_box(again.back(), before[2]));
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

namespace {

indexed_triangle_set post(double z = 0.) { return RT::box({ 0., 50., z }, { 12., 60., 9. }); }

// The same update by the code of the app, saved by it.
std::string update_in_app(const Folder &folder, const std::string &project, const indexed_triangle_set &mesh)
{
    LoadedProject app(project);
    Recut::Recipe recipe;
    REQUIRE(Recut::load_recipe(app.model, recipe) != Recut::LoadStatus::Unreadable);
    const Recut::RefreshPlan plan = Recut::plan_refresh(app.model, recipe, { { File, mesh } }, {});
    REQUIRE(plan.can_apply());
    REQUIRE(Recut::apply_refresh(app.model, recipe, plan).ok);
    REQUIRE(Recut::save_recipe(app.model, recipe).ok);
    return save(app.model, folder.file("app.3mf"));
}

// What matters of each part, without the guids of new ones.
std::vector<std::string> parts_in(const std::string &path)
{
    const LoadedProject      project(path);
    std::vector<std::string> out;
    const auto               numbers = [](const Transform3d &m) {
        std::string text;
        char        number[32];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) {
                std::snprintf(number, sizeof(number), "%.3f ", std::round(m(r, c) * 1000.) / 1000. + 0.);
                text += number;
            }
        return text;
    };
    for (const ModelObject *object : project.model.objects)
        for (const ModelVolume *volume : object->volumes) {
            std::string text = object->name + " " + volume->name + " " + ModelVolume::type_to_string(volume->type()) + " " + std::to_string(volume->mesh().its.indices.size()) + " places " +
                               numbers(object->instances.front()->get_matrix() * volume->get_matrix());
            for (const std::string &key : volume->config.keys())
                text += key + "=" + volume->config.opt_serialize(key) + " ";
            out.push_back(text);
        }
    return out;
}

} // namespace

TEST_CASE("A new body becomes a new part, as in the app", "[onslicer][split]")
{
    const Folder folder;
    std::string  project = make_split_project(folder, How::Parts);
    if (GENERATE(false, true)) {
        // Turned, stretched, with settings and places of their own in the assembly view, two copies, and a modifier.
        LoadedProject app(project);
        ModelObject  &object = *app.model.objects.front();
        const auto    turned = Eigen::AngleAxisd(0.4, Vec3d::UnitZ());
        for (ModelVolume *volume : object.volumes) {
            volume->set_transformation(Transform3d(Eigen::Translation3d(3., 4., 0.) * turned * Eigen::Scaling(1.5)) * volume->get_matrix());
            volume->config.set("extruder", 2);
            volume->config.set("wall_loops", 5);
            volume->set_assemble_from_transform(Transform3d(Eigen::Translation3d(7., 8., 9.)) * volume->get_matrix());
        }
        object.add_volume(TriangleMesh(RT::box({ 0., 0., 0. }, { 5., 5., 5. })), ModelVolumeType::PARAMETER_MODIFIER)->name = "modifier";
        object.instances.front()->set_transformation(Geometry::Transformation(Transform3d(Eigen::Translation3d(60., 40., 0.) * Eigen::AngleAxisd(1.1, Vec3d::UnitZ()))));
        project = save(app.model, folder.file("turned.3mf"));
    }
    const indexed_triangle_set mesh = all_of({ tall(24.), flat(), small(), post() });
    const std::string          app  = update_in_app(folder, project, mesh), stl = folder.stl(File, mesh);
    const size_t               was  = boxes(project).size();
    const Json                 result = update(project, by_guid(project, stl));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(finding_at(result, "cut-body-added", "warn"));
    REQUIRE(result["new_parts"].size() == 1);
    CHECK(result["new_parts"][0]["part"] == was);
    CHECK(result["new_parts"][0]["name"] == File + "_4");
    CHECK(parts_in(project) == parts_in(app));

    {
        // In the assembly view the bodies of the file lie to each other as they do on the plate. The app does not do that yet.
        const LoadedProject   loaded(project);
        const ModelVolumePtrs &volumes = loaded.model.objects.front()->volumes;
        const auto             between = [](const Transform3d &a, const Transform3d &b) { return Transform3d(a.inverse() * b); };
        for (const ModelVolume *volume : { volumes[1], volumes[2], volumes.back() })
            CHECK(between(volumes[0]->get_matrix(), volume->get_matrix()).isApprox(between(volumes[0]->get_assemble_transformation().get_matrix(), volume->get_assemble_transformation().get_matrix()), 1e-4));
    }

    const Project is(project);
    REQUIRE(is.objects().front().parts.size() == was + 1);
    CHECK(is.objects().front().parts.back().uuid == result["new_parts"][0]["guid"]);
    CHECK(is.objects().front().parts.back().mesh.entry == result["new_parts"][0]["mesh_entry"]);

    // From now on it is a part like the others.
    CHECK(update(project, by_guid(project, stl))["status"] == "unchanged");
    const auto before = boxes(project);
    const Json next   = update(project, by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small(), post(-1.) }))));
    INFO(next.dump(1));
    REQUIRE(next["status"] == "written");
    CHECK(next["new_parts"].empty());
    CHECK(boxes(project).size() == was + 1);
    CHECK(boxes(project).back().size().z() == Approx(before.back().size().z() * 10. / 9.));
}

TEST_CASE("A new body that reaches lower lifts the object onto the bed", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts);
    const auto        before  = boxes(project);
    const Json        result  = update(project, by_guid(project, folder.stl(File, all_of({ tall(), flat(), small(), post(-4.) }))));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const auto after = boxes(project);
    REQUIRE(after.size() == 4);
    CHECK(after[3].min.z() == Approx(0.).margin(1e-3));
    CHECK(after[0].min.z() == Approx(before[0].min.z() + 4.));
    CHECK(result["objects"][0]["raised"][0].get<double>() == Approx(4.));
}

TEST_CASE("Two objects with the same split both get the new body, next to other new parts", "[onslicer][split]")
{
    const Folder folder;
    std::string  project = make_split_project(folder, How::Parts);
    {
        LoadedProject app(project);
        ModelObject  *copy = app.model.add_object(*app.model.objects.front());
        copy->instances.front()->set_offset(Vec3d(50., 130., 0.));
        project = save(app.model, folder.file("two.3mf"));
    }
    UpdateOptions options = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small(), post(), RT::box({ 40., 40., 0. }, { 50., 50., 5. }) })));
    options.additions.push_back({ folder.stl("other.stl", RT::box({ 0., 0., 0. }, { 10., 10., 10. })), 1 });
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["new_parts"].size() == 4);
    CHECK(result["added"].size() == 1);
    const Project is(project);
    REQUIRE(is.objects().size() == 3);
    std::set<std::string> guids;
    for (size_t o = 0; o < 2; ++o) {
        REQUIRE(is.objects()[o].parts.size() == 5);
        for (size_t p = 3; p < 5; ++p) {
            guids.insert(is.objects()[o].parts[p].uuid);
            CHECK(is.users(is.objects()[o].parts[p].mesh) == 2);
        }
    }
    CHECK(guids.size() == 2);
}

TEST_CASE("New bodies can be refused", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts), hash = sha256(read_file(project));
    UpdateOptions     options = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small(), post() })));
    options.policy.apply("levels.cut-body-added", "refuse");
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(finding_at(result, "cut-body-added", "refuse"));
    CHECK(result["new_parts"].empty());
    CHECK(sha256(read_file(project)) == hash);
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
