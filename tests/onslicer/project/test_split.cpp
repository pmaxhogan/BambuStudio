// Parts that the app split into their bodies, and that the record knows. Each one follows its own body of the file.
#include "app_project.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "cli.hpp"

#include "onslicer/CutRefresh.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/MeshLooks.hpp"
#include "onslicer/Strip.hpp"
#include "onslicer/Update.hpp"
#include "onslicer/Verify.hpp"

#include "libslic3r/onslicer/RecutStore.hpp"

#include <regex>

#ifndef _WIN32
#include <sys/resource.h>
#endif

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

std::string make_split_project(const Folder &folder, How how, const std::string &file_key = File, const indexed_triangle_set &mesh = all_of({ tall(), flat(), small() }), const std::string &paint = {})
{
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project project;
    ModelObject               *object = project.import(File, { mesh });
    object->volumes.front()->name     = File;
    project.files                     = { { file_key, mesh } };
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
    if (!paint.empty())
        project.model.objects.front()->volumes.front()->seam_facets.set_triangle_from_string(0, paint);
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

TEST_CASE("Paint on a part of a split follows the policy, and is refused deeper than 64 levels", "[onslicer][split]")
{
    const Folder      folder;
    const size_t      levels  = GENERATE(as<size_t>(), 64, 65);
    const bool        keep    = GENERATE(true, false);
    const std::string project = make_split_project(folder, How::Parts, File, all_of({ tall(), flat(), small() }), std::string(levels + 1, '4') + std::string(levels, '1')), hash = sha256(read_file(project));
    UpdateOptions     options = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small() })));
    options.policy.apply("paint", keep ? "keep" : "drop");
    INFO(levels << (keep ? " keep" : " drop"));
    if (keep && levels > 64) {
        CHECK_THROWS_WITH(update(project, options), Catch::Contains("the paint of ") && Catch::Contains("is split too deeply"));
        CHECK(sha256(read_file(project)) == hash);
        return;
    }
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK(finding(result, keep ? "paint-moved" : "paint-dropped"));
    CHECK(boxes(project)[0].size().z() == Approx(24.));
    CHECK(LoadedProject(project).model.objects.front()->volumes.front()->seam_facets.empty() == !keep);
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

TEST_CASE("A split part that moved in its file and got longer at one end stays where it is", "[onslicer][split]")
{
    // Towers on a base, and a small block next to them; all of it moved.
    const auto file = [](float dx, float longer) {
        indexed_triangle_set towers = block(Vec3f(dx - longer, 0, 0), Vec3f(40 + dx, 40, 5));
        for (int i = 0; i < 9; ++i) {
            const Vec3f low(dx + 2.f + 13.f * float(i % 3), 2.f + 13.f * float(i / 3), 5);
            its_merge(towers, block(low, low + Vec3f(10, 10, 20)));
        }
        return all_of({ towers, block(Vec3f(4 + dx, 60, 0), Vec3f(31 + dx, 75, 8)) });
    };
    const float              longer = GENERATE(0.f, 1.f, 2.2f);
    const Folder             folder;
    const std::string        project = make_split_project(folder, How::Parts, File, file(0, 0)), out = folder.file("out.3mf");
    const auto               before  = boxes(project);
    std::vector<std::string> args    = { "update", project, "--output", out };
    for (const auto &replacement : by_guid(project, folder.stl(File, file(4, longer))).replacements)
        args.insert(args.end(), { "--part", replacement.part + "=" + replacement.mesh_file });
    const Run result = run(args, folder);
    INFO("longer by " << longer);
    INFO(result.json.dump(1));
    CHECK(result.code == 0);
    REQUIRE(result.json["status"] == "written");
    const auto after = boxes(out);
    REQUIRE(after.size() == before.size());
    for (size_t i = 0; i < after.size(); ++i) {
        INFO("part " << i);
        CHECK(after[i].max.x() == Approx(before[i].max.x()).margin(1e-3));
        CHECK(after[i].min.x() == Approx(before[i].min.x() - (before[i].size().z() < 5.5 ? longer : 0.f)).margin(1e-3));
    }
}

TEST_CASE("A split part that got thicker on both sides keeps its middle", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts);
    const auto        before  = boxes(project);
    const bool        all     = GENERATE(true, false); // the parts of the file, or one of them
    const auto        thicker = [](indexed_triangle_set its) {
        const float middle = float(bounding_box(its).center().x());
        for (stl_vertex &v : its.vertices)
            v.x() += v.x() < middle ? -1.f : 1.f;
        return its;
    };
    const Json result = update(project, by_guid(project, folder.stl(File, all_of({ thicker(tall()), all ? thicker(flat()) : flat(), all ? thicker(small()) : small() }))));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written"); // and no question
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    for (size_t i = 0; i < after.size(); ++i) {
        const double by = all || i == 0 ? 1. : 0.;
        CHECK(after[i].min.x() == Approx(before[i].min.x() - by).margin(1e-3));
        CHECK(after[i].max.x() == Approx(before[i].max.x() + by).margin(1e-3));
    }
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
    REQUIRE(again.size() == 3); // in its old part
    CHECK_FALSE(finding(back, "cut-body-added"));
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

TEST_CASE("A new part gets no name that the tool refuses", "[onslicer][split]")
{
    // The new part has the beginning of the name of its neighbour with "_1".
    const size_t  length = GENERATE(1022, 1023, 1024);
    const Folder  folder;
    std::string   project = make_split_project(folder, How::Parts);
    {
        LoadedProject app(project);
        for (ModelVolume *volume : app.model.objects.front()->volumes)
            volume->name = std::string(length, 'x');
        project = save(app.model, folder.file("named.3mf"));
    }
    const Json result = update(project, by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small(), post() }))));
    REQUIRE(result["status"] == "written");
    const std::string name = result["new_parts"][0]["name"];
    CHECK(name.size() > 100);
    CHECK(name.size() <= 1024);
    CHECK(name == std::string(name.size() - 2, 'x') + "_1");
    CHECK_NOTHROW(Project(project));
}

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

// As the official app leaves it: no record, only the names.
static std::string make_old_split(const Folder &folder, How how)
{
    const std::string project = make_split_project(folder, how), out = folder.file("old.3mf");
    StripOptions      options;
    options.output = out;
    REQUIRE(strip(project, options)["status"] == "written");
    REQUIRE_FALSE(Project(out).zip().has("Auxiliaries/.recut"));
    return out;
}

// Opened and saved again. Then the app says that all parts without a source file come from the project.
static void save_again(const std::string &project)
{
    LoadedProject app(project);
    save(app.model, project + ".new");
    boost::filesystem::rename(project + ".new", project);
    REQUIRE(boost::algorithm::iends_with(Project(project).objects()[0].parts[0].setting("source_file")->value, ".3mf"));
}

TEST_CASE("A split without a record follows when the old mesh file is given", "[onslicer][split]")
{
    const Folder               folder;
    const How                  how     = GENERATE(How::Parts, How::Objects);
    const std::string          project = make_old_split(folder, how);
    if (GENERATE(false, true))
        save_again(project);
    const auto                 before  = boxes(project);
    const indexed_triangle_set was     = all_of({ tall(), flat(), small() });
    const std::string          old = folder.stl(File, was, "old"), stl = folder.stl(File, all_of({ flat(), tall(24.), small() }));
    UpdateOptions              options;
    SECTION("by the name of the file")
    {
        options.replacements = { { stl, {} } };
        options.old_meshes   = { { old, {} } };
    }
    SECTION("by one of the parts, and the others follow")
    {
        const std::string part = "guid:" + Project(project).objects().back().parts.back().uuid;
        options.replacements   = { { stl, part } };
        options.old_meshes     = { { old, part } };
    }
    SECTION("the old file is in the project")
    {
        options.replacements                               = { { stl, {} } };
        UpdateOptions given;
        given.extras.auxiliaries["Onshape/src/" + File]    = read_file(old);
        REQUIRE(update(project, given)["status"] == "written");
    }
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(finding_at(result, "cut-inferred-split", "warn"));
    CHECK_FALSE(finding(result, "split-part"));
    CHECK_FALSE(finding(result, "split-part-left"));
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    CHECK(after[0].size().z() == Approx(24.));
    CHECK(after[0].min.z() == Approx(before[0].min.z()));
    CHECK(same_box(after[1], before[1]));
    CHECK(same_box(after[2], before[2]));
    CHECK(update(project, by_guid(project, stl))["status"] == "unchanged");

    // There is a record now, so the next version needs no old file.
    const Json next = update(project, by_guid(project, folder.stl(File, all_of({ flat(66.), tall(24.), small() }))));
    INFO(next.dump(1));
    REQUIRE(next["status"] == "written");
    CHECK_FALSE(finding_at(next, "cut-inferred-split", "warn")); // said once
    CHECK(boxes(project)[1].size().x() == Approx(36.));
    CHECK(boxes(project).size() == 3);
}

TEST_CASE("A body with the name of a mesh file stays with its own link", "[onslicer][split][links]")
{
    const Folder             folder;
    const std::string        project = make_old_split(folder, How::Parts), Src = "Auxiliaries/Onshape/src/";
    std::vector<std::string> guids;
    const Project was(project);
    for (const Part &part : was.objects().at(0).parts)
        guids.push_back(part.uuid);
    REQUIRE(guids.size() == 3);
    // The first body belongs to a.stl.
    const auto link = [](const std::string &id, const std::string &file, const std::vector<std::string> &bound) {
        return Json{ { "id", id }, { "mesh_file", file }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", bound }, { "pieces", Json::array() } } } };
    };
    Json links{ { "schema", "onslicer.link/1" }, { "links", { link("l_a", "a.stl", { guids[0] }), link("l_b", File, { guids[1], guids[2] }) } } };
    links["links"][1]["applied"]["src_entry"]  = Src + "l_b.stl";
    std::map<std::string, std::string> entries = contents(project);
    entries[LinkDataEntry]                     = links.dump();
    entries[Src + "l_b.stl"]                   = read_file(folder.stl(File, all_of({ tall(), flat(), small() }), "old"));
    write_zip(project, entries);
    const auto before = boxes(project);

    UpdateOptions options;
    options.replacements = { { folder.stl(File, all_of({ tall(), flat(66.), small() })), {} } };
    const Json result    = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    CHECK(same_box(after[0], before[0]));
    CHECK(after[1].size().x() == Approx(36.));
    CHECK(same_box(after[2], before[2]));
    CHECK(Json::parse(Project(project).zip().read(LinkDataEntry))["links"][0] == links["links"][0]);
    const Json *left = finding_at(result, "same-name-not-linked", "warn");
    REQUIRE(left);
    CHECK((*left)["guid"] == guids[0]);
    CHECK((*left)["link"] == "l_b");
    CHECK(left->value("linked_to", Json()) == "l_a");
    CHECK((*left)["text"] == "a part has the name of a body of this mesh file, but it belongs to another link, so it was not updated");
}

TEST_CASE("A part that is one body of its mesh file does not get all of it, whatever its name", "[onslicer][split][links]")
{
    // Two boxes that share an edge, and one beside them. In the file the two stand one after the other, or their triangles take
    // turns. The part is the large box, or both that touch.
    const bool                 in_turns = GENERATE(false, true), both = GENERATE(false, true), linked = GENERATE(false, true);
    const indexed_triangle_set large = tall(), thin = RT::box({ 20., 30., 0. }, { 21., 31., 20. });
    indexed_triangle_set       touching = all_of({ large, thin });
    REQUIRE(large.indices.size() == thin.indices.size());
    if (in_turns)
        for (size_t i = 0; i < large.indices.size(); ++i) {
            const stl_triangle_vertex_indices &t = thin.indices[i];
            const int                          first = int(large.vertices.size());
            touching.indices[2 * i]     = large.indices[i];
            touching.indices[2 * i + 1] = stl_triangle_vertex_indices(t[0] + first, t[1] + first, t[2] + first);
        }
    const Folder      folder;
    const std::string kept = std::string("Auxiliaries/Onshape/src/") + (linked ? "l_a.stl" : File);
    FixturePart       part{ linked ? "lid" : File, both ? touching : large };
    part.has_source = false; // so it is after a split
    std::map<std::string, std::string> extra{ { kept, read_file(folder.stl(File, all_of({ touching, small() }), "old")) } };
    if (linked)
        extra[LinkDataEntry] = Json{ { "schema", "onslicer.link/1" },
                                     { "links", { Json{ { "id", "l_a" },
                                                        { "mesh_file", File },
                                                        { "applied", { { "sig", "e:1" }, { "src_entry", kept } } },
                                                        { "bind", { { "guids", Json::array({ "guid-one-0" }) }, { "pieces", Json::array() } } } } } } }
                                   .dump();
    const std::string project = make_project(folder, "p.3mf", { { "one", { part }, { place({ 50., 60., 10. }) } } }, extra), hash = sha256(read_file(project));

    // Only the box beside them has changed.
    UpdateOptions options;
    options.replacements = { { folder.stl(File, all_of({ touching, small(90.) })), "guid:guid-one-0" } };
    const Json result    = update(project, options);
    INFO("in turns " << in_turns << ", both " << both << ", linked " << linked << "\n" << result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(finding_at(result, "split-part", "refuse"));
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("Inspect says which bodies of a file a part is, also when they share an edge", "[onslicer][split][links]")
{
    // In the file are two boxes that share an edge, a small one, and another small one that is equal to it. All of a file is no body.
    enum class Is { One, Joined, OneOfTwo, All };
    const Is                   is       = GENERATE(Is::One, Is::Joined, Is::OneOfTwo, Is::All);
    const indexed_triangle_set large    = tall(), thin = RT::box({ 20., 30., 0. }, { 21., 31., 20. }), all = all_of({ large, thin, small(), small(100.) });
    const Folder               folder;
    FixturePart                part{ "x.stl_1", is == Is::One ? thin : is == Is::Joined ? all_of({ large, thin }) : is == Is::OneOfTwo ? small() : all };
    part.has_source = false;
    const std::string project = make_project(folder, "p.3mf", { { "one", { part }, { place({ 50., 60., 10. }) } } });
    InspectOptions    options;
    options.sources   = { folder.stl("x.stl", all) };
    const Json source = inspect(project, options)["objects"][0]["parts"][0]["source"];
    INFO(source.dump(1));
    if (is == Is::All) {
        CHECK(source["split_from"]["by"] == "name"); // it is all of the file
        CHECK(source["split_from"]["bodies"].empty());
        return;
    }
    CHECK(source["split_from"]["by"] == "mesh");
    CHECK(source["split_from"]["of"] == 4);
    CHECK(source["split_from"]["bodies"] == (is == Is::One ? Json::array({ 2 }) : is == Is::Joined ? Json::array({ 1, 2 }) : Json::array({ 3, 4 })));
    CHECK(source["computed_offset"].is_null() == (is == Is::OneOfTwo));
    if (is != Is::OneOfTwo) {
        const Vec3d center = center_of(part.its);
        for (int axis = 0; axis < 3; ++axis)
            CHECK(source["computed_offset"][size_t(axis)].get<double>() == Approx(center[axis]).margin(1e-3));
    }
}

TEST_CASE("The search for a part among the bodies of a file has a limit", "[onslicer][split]")
{
    // 40 different parts, and a file with 400 bodies. Two of the parts are in it.
    indexed_triangle_set many;
    for (int i = 0; i < 400; ++i)
        its_merge(many, block(Vec3f(float(i % 20) * 3.f, float(i / 20) * 3.f, 0.f), Vec3f(float(i % 20) * 3.f + 2.f, float(i / 20) * 3.f + 2.f, 5.f + float(i) * 0.01f)));
    const Folder  folder;
    FixtureObject object{ "o", {}, { place({ 50, 50, 5 }) } };
    for (int i = 0; i < 40; ++i)
        object.parts.push_back({ File, block(Vec3f(0, 0, 0), Vec3f(2.f, 2.f, i < 2 ? 5.f + float(i) : 20.f + float(i))) });
    const Project           project(make_project(folder, "p.3mf", { object }));
    const std::vector<Part> &parts = project.objects().at(0).parts;
    SourceMesh              file;
    file.its = many;
    const auto search = [&](MeshLooks &looks) {
        size_t found = 0;
        for (int twice = 0; twice < 2; ++twice)
            for (const Part &part : parts) {
                const SplitBodies &is = looks.bodies_in(part.mesh, to_its(project.mesh(part.mesh)), file);
                CHECK(is.count == 400);
                found += is.bodies.size();
            }
        return found;
    };
    MeshLooks looks(project, Policy().mesh_tolerance);
    CHECK(search(looks) == 4); // each of the two twice
    const MeshLooks::Counts counts = looks.counts();
    CHECK(counts.comparisons == 2);
    // The file is taken apart once: its 3200 points and three edges for each of the 4800 triangles, and each part is held against 400 bodies.
    CHECK(counts.work > 40 * 400 + 3200 + 3 * 4800);
    CHECK(counts.work < 40 * 400 + 2 * (3200 + 3 * 4800) + 10000);
    MeshLooks few(project, Policy().mesh_tolerance, 10000);
    CHECK_THROWS_WITH(few.bodies_in(parts[0].mesh, to_its(project.mesh(parts[0].mesh)), file), Catch::Equals("the meshes of this project are too many, too large or too dense to compare"));
}

TEST_CASE("Many triangles on one edge count for each two of them", "[onslicer][split]")
{
    const auto work = [](int faces, size_t limit) {
        Work out{ limit, "too much" };
        SourceMesh file;
        file.its = fan(faces);
        parts_of_file(file, out);
        return out.done;
    };
    const size_t some = work(400, size_t(-1)), more = work(800, size_t(-1));
    CHECK(some >= 200 * 200);
    CHECK(more > 3 * some);
    CHECK_THROWS_WITH(work(2000, 500000), Catch::Equals("too much")); // 1000 * 1000 pairs, and the rest is far below
    // This many are refused before anything is made for each two of them, whatever the limit of the work is.
#ifndef _WIN32
    const auto peak = [] {
        rusage used;
        getrusage(RUSAGE_SELF, &used);
#ifdef __APPLE__
        return used.ru_maxrss / 1024. / 1024.;
#else
        return used.ru_maxrss / 1024.;
#endif
    };
    const double before = peak();
#endif
    CHECK_THROWS_WITH(work(63000, size_t(-1)), Catch::Equals("too much"));
    CHECK_THROWS_WITH(work(6400, size_t(-1)), Catch::Equals("too much")); // 10.24 million pairs
    CHECK_NOTHROW(work(2000, size_t(-1)));
#ifndef _WIN32
    CHECK(peak() - before < 100.); // MB. The pairs of the 2000 take 24, and more while their list grows.
#endif
    // Two bodies that share an edge are no matter.
    Work two{ size_t(-1), "" };
    SourceMesh boxes;
    boxes.its = all_of({ tall(), RT::box({ 20., 30., 0. }, { 21., 31., 20. }) });
    CHECK(parts_of_file(boxes, two).bodies.size() == 2);
    CHECK(two.done < 2000);
}

TEST_CASE("A mesh file with very many triangles on one edge is refused wherever it is taken apart", "[onslicer][split][cuts]")
{
    const Folder      folder;
    const std::string stl = folder.stl(File, fan(TooMany), "fan");
    REQUIRE(load_source(stl).its.indices.size() == size_t(TooMany)); // the loader keeps them
    UpdateOptions options;
    std::string   project, words = "The file has too many triangles at one edge to be taken apart.";
    SECTION("the old mesh file of a split without a record")
    {
        project              = make_old_split(folder, GENERATE(How::Parts, How::Objects));
        options.old_meshes   = { { stl, {} } };
        options.replacements = { { folder.stl(File, all_of({ tall(24.), flat(), small() })), {} } };
    }
    SECTION("the old mesh file of a cut without a record")
    {
        const TempFolder scratch;
        set_temporary_dir(scratch.path());
        RT::Project  model;
        ModelObject *object           = model.import(File, { all_of({ tall(), flat() }) });
        object->volumes.front()->name = File;
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int  op         = -1;
        char side       = 'A';
        for (ModelObject *piece : model.cut(object, call, op)) {
            piece->name                  = File + '_' + side++; // as in the app
            piece->volumes.front()->name = File;
        }
        project              = save(model.model, folder.file("cut.3mf"));
        options.old_meshes   = { { stl, {} } };
        options.replacements = { { folder.stl(File, all_of({ tall(24.), flat() })), {} } };
    }
    SECTION("the new mesh file of a split with a record")
    {
        project              = make_split_project(folder, How::Parts);
        options.replacements = by_guid(project, stl).replacements;
        words                = "Repeating the cuts and splits of this part would take too much work. A file with fewer triangles may help."; // of the plan
    }
    SECTION("the mesh file that the project keeps")
    {
        project                                    = make_old_split(folder, How::Parts);
        std::map<std::string, std::string> entries = contents(project);
        entries["Auxiliaries/Onshape/src/" + File] = read_file(stl);
        write_zip(project, entries);
        options.replacements = { { folder.stl(File, all_of({ tall(24.), flat(), small() })), {} } };
    }
    const std::string hash   = sha256(read_file(project));
    const Json        result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    const Json *why = finding_at(result, "cut-too-large", "refuse");
    REQUIRE(why);
    CHECK((*why)["text"] == words);
    CHECK((*why)["file"] == File);
    CHECK(sha256(read_file(project)) == hash);

    // To name the parts does not get past it.
    options.replacements = by_guid(project, options.replacements.front().mesh_file).replacements;
    options.policy.apply("unsure", "apply");
    const Json named = update(project, options);
    INFO(named.dump(1));
    CHECK(named["status"] == "refused");
    CHECK(finding_at(named, "cut-too-large", "refuse"));
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("An update that the record of the cuts has no room for is refused, and says why", "[onslicer][split][cuts]")
{
    // The record can have 10000 pieces. These are of another file, and none of them is in the project.
    const auto fill = [](const std::string &project, size_t pieces) {
        const std::string key  = "OnslicerRecut", before = Project(project).metadata(key), row = "<metadata name=\"" + key + "\">", end = "</metadata>";
        Recut::Journal    journal = before.empty() ? Recut::Journal() : *Recut::from_json(before);
        size_t            count   = 0;
        for (const Recut::Op &op : journal.ops)
            count += op.outputs.size();
        journal.solids.emplace_back();
        journal.solids.back().file = "another.stl";
        // Without its mesh this would be the record of another project, or not complete.
        const Folder         scratch;
        const auto           mesh = RT::box({ 0., 0., 0. }, { 11., 12., 13. });
        const std::string    path = scratch.stl("another.stl", mesh), text = read_file(path), id = Recut::content_id(load_mesh_file(path).its);
        journal.solids.back().versions.push_back({ id });
        journal.ops.emplace_back();
        journal.ops.back().inputs.push_back({ int(journal.solids.size()) - 1 });
        while (count++ < pieces)
            journal.ops.back().outputs.push_back({ 0, true, "", "gone", { {} } });
        std::map<std::string, std::string> entries = contents(project);
        entries["Auxiliaries/.recut/src-" + id + ".stl"] = text;
        std::string                       &root    = entries.at("3D/3dmodel.model");
        if (const size_t at = root.find(row); at != std::string::npos)
            root.erase(at, root.find(end, at) + end.size() - at);
        root.insert(root.find("<resources>"), row + boost::algorithm::replace_all_copy(Recut::to_json(journal), "\"", "&quot;") + end);
        write_zip(project, entries);
        REQUIRE(read_cut_record(Project(project)).readable);
    };
    const Folder  folder;
    std::string   project;
    size_t        needs = 0; // so many more pieces
    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    SECTION("for a new body")
    {
        project              = make_split_project(folder, How::Parts);
        needs                = 1;
        options.replacements = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small(), post() }))).replacements;
    }
    SECTION("for the parts of a split that it does not have yet")
    {
        project              = make_old_split(folder, How::Parts);
        needs                = 3;
        options.old_meshes   = { { folder.stl(File, all_of({ tall(), flat(), small() }), "old"), {} } };
        options.replacements = { { folder.stl(File, all_of({ tall(24.), flat(), small() })), {} } };
    }
    SECTION("for the pieces of a cut that it does not have yet")
    {
        using RT::operator-;
        const TempFolder scratch;
        set_temporary_dir(scratch.path());
        const auto   part = [](double length) { return RT::box({ 0., 0., 0. }, { length, 20., 12. }) - RT::box({ 45., 12., -1. }, { 70., 21., 13. }) - RT::box({ -1., -1., 7. }, { 8., 5., 13. }); };
        RT::Project  model;
        ModelObject *object           = model.import(File, { part(60.) });
        object->volumes.front()->name = File;
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(10., 0., 0.), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int  op         = -1;
        char side       = 'A';
        for (ModelObject *piece : model.cut(object, call, op)) {
            piece->name                  = File + '_' + side++; // as in the app
            piece->volumes.front()->name = File;
        }
        project              = save(model.model, folder.file("cut.3mf"));
        needs                = 2;
        options.old_meshes   = { { folder.stl(File, part(60.), "old"), {} } };
        options.replacements = { { folder.stl(File, part(64.)), {} } };
    }
    const std::string saved = read_file(project);
    fill(project, 10000 - needs);
    CHECK(update(project, options)["status"] == "written"); // just enough
    write_file(project, saved);
    fill(project, 10001 - needs);
    const std::string hash   = sha256(read_file(project));
    const Json        result = update(project, options);
    INFO(result.dump(1).substr(0, 4000));
    CHECK(result["status"] == "refused");
    const Json *why = finding_at(result, "cut-record-full", "refuse");
    REQUIRE(why);
    CHECK((*why)["text"] == "The record of cuts and splits in this project is full.");
    CHECK(sha256(read_file(project)) == hash);

    // To name the parts does not get past it.
    options.replacements = by_guid(project, options.replacements.front().mesh_file).replacements;
    options.policy.apply("unsure", "apply");
    const Json again = update(project, options);
    INFO(again.dump(1).substr(0, 4000));
    CHECK(again["status"] == "refused");
    CHECK(finding_at(again, "cut-record-full", "refuse"));
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("A body of a split that somebody has said is none of the link stays as it is", "[onslicer][split][links]")
{
    const Folder             folder;
    const How                how     = GENERATE(How::Parts, How::Objects);
    const std::string        project = make_old_split(folder, how), Src = "Auxiliaries/Onshape/src/";
    std::vector<std::string> guids;
    {
        const Project was(project);
        for (const Object &object : was.objects())
            for (const Part &part : object.parts)
                guids.push_back(part.uuid);
    }
    REQUIRE(guids.size() == 3);
    enum class Call { File, Brother, Itself, All, NoOldFile }; // All: somebody has said it about each of them
    const Call call = GENERATE(Call::File, Call::Brother, Call::Itself, Call::All, Call::NoOldFile);
    Json       link{ { "id", "l_b" }, { "mesh_file", File }, { "applied", { { "sig", "e:1" } } },
                     { "bind", { { "guids", Json::array() }, { "pieces", Json::array() }, { "not_this", call == Call::All ? Json(guids) : Json::array({ guids[0] }) } } } };
    std::map<std::string, std::string> entries = contents(project);
    if (call != Call::NoOldFile) {
        link["applied"]["src_entry"] = Src + "l_b.stl";
        entries[Src + "l_b.stl"]     = read_file(folder.stl(File, all_of({ tall(), flat(), small() }), "old"));
    }
    entries[LinkDataEntry] = Json{ { "schema", "onslicer.link/1" }, { "links", { link } } }.dump();
    write_zip(project, entries);
    const auto        before = boxes(project);
    const std::string hash   = sha256(read_file(project)), stl = folder.stl(File, all_of({ tall(24.), flat(66.), small() }));
    INFO("call " << int(call));
    CHECK(inspect(project, {})["links"][0]["pieces"].size() == (call == Call::All ? 0 : 2));

    const auto is_told = [&](const Json &findings) {
        for (const Json &finding : findings)
            if (finding["code"] == "same-name-not-linked" && finding["guid"] == guids[0])
                return finding["text"].get<std::string>().find(" was not updated: it was answered before that it is not the part from " + File + ".") != std::string::npos;
        return false;
    };
    UpdateOptions options;
    options.replacements = { { stl, call == Call::Brother ? "guid:" + guids[1] : call == Call::Itself ? "guid:" + guids[0] : std::string() } };
    if (call == Call::Itself || call == Call::All) {
        try {
            update(project, options);
            CHECK(false);
        } catch (const NoPartError &e) {
            CHECK(is_told(e.findings));
        }
        CHECK(sha256(read_file(project)) == hash);
        return;
    }
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(is_told(result["findings"]));
    for (const Json &finding : result["findings"])
        if (const std::string code = finding["code"]; code.rfind("split-part", 0) == 0 && finding.contains("name"))
            CHECK_FALSE((finding["object_id"] == Project(project).objects()[0].id && finding["part"] == 0));
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    CHECK(same_box(after[0], before[0]));
    if (call == Call::NoOldFile) {
        CHECK(result["status"] == "refused"); // about the two others
        CHECK(sha256(read_file(project)) == hash);
        return;
    }
    REQUIRE(result["status"] == "written");
    CHECK(after[1].size().x() == Approx(36.));
    CHECK(Project(project).objects()[0].parts[0].uuid == guids[0]);
    const Json bind = Json::parse(Project(project).zip().read(LinkDataEntry))["links"][0]["bind"];
    CHECK(bind["not_this"] == Json::array({ guids[0] }));
    CHECK(bind["pieces"].dump().find(guids[0]) == std::string::npos);
    CHECK(bind.value("left", Json()).dump().find(guids[0]) == std::string::npos);
}

TEST_CASE("A split and then a cut, both without a record", "[onslicer][split]")
{
    using RT::operator+;
    const Folder folder;
    // Plain boxes fit too many places for a cut to be read off them, so the part that is cut is a bracket.
    const bool plain = GENERATE(false, true);
    const auto part  = [plain](double more) { return plain ? tall(20. + more) : RT::bracket() + RT::box({ 55., 8., 8. }, { 63., 18., 20. + more }); };
    const auto file  = [&part](double more, double x) { return all_of({ part(more), RT::moved(flat(x), Vec3d(60., 0., 0.)), RT::moved(small(), Vec3d(60., 0., 0.)) }); };

    const std::string project = folder.file("old.3mf");
    StripOptions      options;
    options.output = project;
    REQUIRE(strip(make_split_project(folder, How::PartsAndCut, File, file(0., 60.)), options)["status"] == "written");
    if (GENERATE(false, true))
        save_again(project);
    const Project old(project);
    REQUIRE(old.objects().size() == 4);
    REQUIRE(old.objects()[2].parts[0].name == old.objects()[3].parts[0].name); // the two pieces
    const auto    before = boxes(project);
    const size_t  named  = GENERATE(0, 2, 3, 4); // a whole body, a piece, or the file
    UpdateOptions change;
    change.replacements = { { folder.stl(File, file(4., 66.)), {} } };
    if (named < 4)
        change.replacements.front().part = "guid:" + old.objects()[named].parts[0].uuid;
    change.old_meshes = { { folder.stl(File, file(0., 60.), "old"), change.replacements.front().part } };
    const Json result = update(project, change);
    INFO(result.dump(1));
    const auto after = boxes(project);
    if (plain && (named == 2 || named == 3)) {
        CHECK(result["status"] == "refused");
        CHECK(finding_at(result, "cut-part", "refuse"));
        return;
    }
    REQUIRE(result["status"] == "written");
    CHECK(after[0].size().x() == Approx(36.));
    CHECK(same_box(after[1], before[1]));
    const Json *left = finding_at(result, "split-part-left", "warn");
    CHECK((left != nullptr) == plain);
    if (plain) {
        CHECK((*left)["reason"] == "not-in-old-file");
        CHECK(same_box(after[2], before[2]));
        CHECK(same_box(after[3], before[3]));
        return;
    }
    CHECK(finding_at(result, "cut-inferred-cut", "warn"));
    // Only the upper piece has the post that is longer now.
    CHECK(after[2].size().z() + after[3].size().z() == Approx(30.));
    const LoadedProject is(project);
    const auto          volume = [&is](size_t o) { return std::abs(fingerprint(is.model.objects[o]->volumes.front()->mesh().its).volume); };
    CHECK(volume(2) + volume(3) == Approx(std::abs(fingerprint(part(4.)).volume)).epsilon(2e-3));
    CHECK(update(project, by_guid(project, change.replacements.front().mesh_file))["status"] == "unchanged");
}

TEST_CASE("Copies of a part from a split without a record follow, too", "[onslicer][split]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project                project;
    const indexed_triangle_set mesh   = all_of({ tall(), flat(), small() });
    ModelObject               *object = project.import(File, { mesh });
    object->volumes.front()->name     = File;
    project.files                     = { { File, mesh } };
    project.split(object);
    const bool objects = GENERATE(true, false);
    if (objects)
        project.split_to_objects(object);
    ModelObject *copy = project.model.add_object(*project.model.objects.front());
    copy->instances.front()->set_offset(copy->instances.front()->get_offset() + Vec3d(0., 80., 0.));
    const std::string ids = GENERATE(as<std::string>(), "same", "different", "none"); // the last two are from older versions
    if (ids == "different")
        for (ModelVolume *volume : copy->volumes)
            volume->set_part_guid({});
    const std::string path = save(project.model, folder.file("p.3mf"));
    if (ids == "none") {
        ZipChanges changes;
        changes.replace["Metadata/model_settings.config"] = std::regex_replace(Project(path).zip().read("Metadata/model_settings.config"), std::regex(" uuid=\"[^\"]*\""), "");
        rewrite_zip(ZipReader(path), path + ".new", changes);
        boost::filesystem::rename(path + ".new", path);
        REQUIRE(Project(path).objects()[0].parts[0].uuid.empty());
    }
    const auto all_guids = [&path] {
        std::vector<std::string> out;
        const Project            project(path);
        for (const Object &o : project.objects())
            for (const Part &part : o.parts)
                out.push_back(part.uuid);
        return out;
    };
    const std::vector<std::string> guids = all_guids();
    UpdateOptions                  options;
    options.replacements = { { folder.stl(File, all_of({ tall(24.), flat(66.), small() })), {} } };
    options.old_meshes   = { { folder.stl(File, mesh, "old"), {} } };
    const Json result    = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK_FALSE(finding(result, "cut-body-added"));
    CHECK_FALSE(finding(result, "cut-body-gone"));
    CHECK_FALSE(finding(result, "split-part-left"));
    size_t taller = 0, longer = 0, same = 0;
    for (const BoundingBoxf3 &box : boxes(path)) {
        taller += std::abs(box.size().z() - 24.) < 1e-3;
        longer += std::abs(box.size().x() - 36.) < 1e-3;
        same += std::abs(box.size().x() - 9.) < 1e-3;
    }
    // The assembly view finds its parts by these ids.
    const std::vector<std::string> now = all_guids();
    REQUIRE(now.size() == guids.size());
    for (size_t i = 0; i < now.size(); ++i)
        CHECK((guids[i].empty() ? !now[i].empty() : now[i] == guids[i]));
    CHECK(taller == 2);
    CHECK(longer == (objects ? 1 : 2));
    CHECK(same == (objects ? 1 : 2));
    CHECK(update(path, by_guid(path, options.replacements.front().mesh_file))["status"] == "unchanged");
}

TEST_CASE("A body that was deleted after a split without a record does not come back", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_old_split(folder, How::OnlySmall);
    UpdateOptions     options = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small() })));
    options.old_meshes        = { { folder.stl(File, all_of({ tall(), flat() }), "other"), options.replacements.front().part } };
    const Json wrong = update(project, options);
    INFO(wrong.dump(1));
    CHECK(finding_at(wrong, "old-mesh-differs", "refuse")); // not what the part was made from
    options.old_meshes = { { folder.stl(File, all_of({ tall(), flat(), small() }), "old"), options.replacements.front().part } };
    const Json result  = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written"); // its own body is the same, but it has a record now
    CHECK(boxes(project).size() == 1);
    CHECK(update(project, by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), small() }))))["status"] == "unchanged");
}

TEST_CASE("Equal bodies of a split without a record are told apart by their place, then by their number", "[onslicer][split]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project                project;
    const indexed_triangle_set mesh   = all_of({ tall(), small(), small(100.) });
    ModelObject               *object = project.import(File, { mesh });
    object->volumes.front()->name     = File;
    project.files                     = { { File, mesh } };
    project.split(object);
    const std::string how = GENERATE(as<std::string>(), "place", "number", "nothing");
    if (how == "place")
        std::swap(object->volumes[1]->name, object->volumes[2]->name); // the place counts more
    else {
        project.split_to_objects(object);
        REQUIRE(project.model.objects.size() == 3);
        for (size_t o = 0; o < 3; ++o) // the user moved them, and in the other order
            project.model.objects[o]->instances.front()->set_offset(Vec3d(200. - 50. * double(o), 40., project.model.objects[o]->instances.front()->get_offset().z()));
    }
    if (how == "nothing") // a number that is wrong for the large one makes all of them worthless
        std::swap(project.model.objects[0]->volumes.front()->name, project.model.objects[1]->volumes.front()->name);
    const std::string path   = save(project.model, folder.file("p.3mf"));
    const auto        before = boxes(path);
    REQUIRE(before.size() == 3);
    // Only the last body is taller afterwards, and the large one.
    UpdateOptions options;
    options.old_meshes   = { { folder.stl(File, mesh, "old"), {} } };
    options.replacements = { { folder.stl(File, all_of({ tall(24.), small(), RT::box({ 100., 12., 0. }, { 109., 23., 8. }) })), {} } };
    const Json result    = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const auto after = boxes(path);
    REQUIRE(after.size() == 3);
    CHECK(after[0].size().z() == Approx(24.));
    CHECK(same_box(after[1], before[1]));
    const auto by_number = std::count_if(result["findings"].begin(), result["findings"].end(), [](const Json &f) { return f["code"] == "split-by-number"; });
    CHECK(by_number == (how == "number" ? 2 : 0));
    const Json *by_place = finding_at(result, "split-by-place", "info");
    REQUIRE((by_place != nullptr) == (how == "place"));
    if (by_place)
        CHECK((*by_place)["matched_by"] == "place");
    const Json *left = finding_at(result, "split-part-left", "warn");
    REQUIRE((left != nullptr) == (how == "nothing"));
    if (left) {
        CHECK((*left)["reason"] == "equal-bodies");
        CHECK((*left)["text"] == "the part was split off from its mesh file, which has several equal bodies, and nothing says which one it is, so it was not updated; delete it and split the updated part again, or leave it as it is");
        CHECK(same_box(after[2], before[2]));
        // Somebody who asks for these parts by name gets an answer and no guess.
        const Json named = update(save(project.model, folder.file("named.3mf")), [&] {
            UpdateOptions out = by_guid(path, options.replacements.front().mesh_file);
            out.old_meshes    = options.old_meshes;
            return out;
        }());
        INFO(named.dump(1));
        CHECK(named["status"] == "refused");
        CHECK((*finding(named, "split-part"))["reason"] == "equal-bodies");
        return;
    }
    CHECK(after[2].size().z() == Approx(8.));
    CHECK((after[2].center() - before[2].center()).head<2>().norm() < 1e-3);
    CHECK(update(path, by_guid(path, options.replacements.front().mesh_file))["status"] == "unchanged");
}

TEST_CASE("Whether a new body is one that is gone is a question", "[onslicer][split]")
{
    const Folder      folder;
    const bool        parts   = GENERATE(true, false), recorded = GENERATE(true, false), likely = GENERATE(true, false);
    const How         how     = parts ? How::Parts : How::Objects;
    const std::string project = recorded ? make_split_project(folder, how) : make_old_split(folder, how), hash = sha256(read_file(project));
    const auto        before  = boxes(project);
    // The small one is five times as large, around its middle or beside its old place.
    const Vec3d at = box_of(small()).center() + Vec3d(likely ? 0. : 26., 0., 0.), half(22.5, 27.5, 17.5);
    const indexed_triangle_set large = RT::box(at - half, at + half);
    UpdateOptions              options = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), large })));
    for (const Replacement &r : options.replacements)
        options.old_meshes.push_back({ folder.stl(File, all_of({ tall(), flat(), small() }), "old"), r.part });
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    CHECK(sha256(read_file(project)) == hash);
    const Json *asked = finding_at(result, "cut-body-replaced", "ask");
    REQUIRE(asked);
    CHECK((*asked)["likely"] == likely);
    CHECK((*asked)["size_after"][0].get<double>() == Approx(45.));
    CHECK(result["decision"]["about"] == "unsure");
    const Json &unsure = result["decision"]["unsure"];
    REQUIRE(unsure.size() == 1);
    CHECK(unsure[0]["reasons"] == Json::array({ "cut-body-replaced" }));
    REQUIRE(unsure[0]["replaced"].size() == 1);
    CHECK(unsure[0]["replaced"][0]["size_before"][0].get<double>() == Approx(9.));
    const Json &choices = result["decision"]["choices"];
    CHECK(choices["apply"]["status"] == (likely ? "planned" : "unchanged"));
    CHECK(choices["skip"]["status"] == "unchanged");

    // The answer never guesses.
    options.policy.apply("unsure", "apply");
    UpdateOptions by_level = options;
    by_level.dry_run       = true;
    by_level.policy.apply("unsure", "ask");
    by_level.policy.apply("levels.cut-body-replaced", "warn");
    const Json level    = update(project, by_level);
    by_level.policy.apply("levels.cut-body-replaced", "info");
    const Json quiet    = update(project, by_level); // nobody has confirmed it, so somebody has to hear of it
    const Json answered = update(project, options);
    INFO(answered.dump(1));
    if (likely) {
        CHECK(answered["status"] == "written");
        CHECK(level["status"] == "planned");
        for (const Json &result : { answered, level, quiet }) {
            const Json *paired = finding_at(result, "cut-body-replaced", "warn");
            REQUIRE(paired);
            CHECK((*paired)["answered"] == false); // only a person makes it true
        }
    } else {
        CHECK(answered["status"] == "unchanged");
        CHECK(sha256(read_file(project)) == hash);
        REQUIRE(answered["skipped"].size() == 1);
        CHECK(answered["skipped"][0]["reason"] == "cut-body-replaced");
        CHECK(answered["skipped"][0]["replaced"].size() == 1);
        // The policy does not know more than that, only a person does.
        for (const char *unsure : { "ask", "apply", "skip" })
            for (const char *level : { "warn", "info" }) {
                options.policy.apply("unsure", unsure);
                options.policy.apply("levels.cut-body-replaced", level);
                const Json by_policy = update(project, options);
                INFO(by_policy.dump(1));
                CHECK(by_policy["status"] == "unchanged");
                CHECK(by_policy["skipped"].size() == 1);
                CHECK_FALSE(finding(by_policy, "cut-body-replaced"));
            }
        options.same_parts = { { unsure[0]["link"].is_null() ? File : unsure[0]["link"].get<std::string>(), unsure[0]["replaced_id"].get<std::string>() } };
        const Json same    = update(project, options);
        INFO(same.dump(1));
        CHECK(same["status"] == "written");
    }
    const auto after = boxes(project);
    REQUIRE(after.size() == before.size());
    CHECK(after[2].size().x() == Approx(45.));
    CHECK(update(project, by_guid(project, options.replacements.front().mesh_file))["status"] == "unchanged");
}

TEST_CASE("What the open app leaves because it may be another part is a question once the project is closed", "[onslicer][split][links]")
{
    const Folder      folder;
    const bool        parts = GENERATE(true, false), recorded = GENERATE(true, false), likely = GENERATE(true, false);
    const How         how   = parts ? How::Parts : How::Objects;
    const std::string open  = recorded ? make_split_project(folder, how) : make_old_split(folder, how), project = folder.file("saved.3mf");
    add_link(open, File, folder.stl(File, all_of({ tall(), flat(), small() }), "old"));
    const Vec3d       at   = box_of(small()).center() + Vec3d(likely ? 0. : 26., 0., 0.), half(22.5, 27.5, 17.5);
    const std::string mesh = folder.stl(File, all_of({ tall(24.), flat(), RT::box(at - half, at + half) }));

    const Recut::LinkResult app = update_in_app(open, mesh, project);
    INFO(app.message);
    UpdateOptions options;
    options.replacements = { { mesh, {} } };
    if (likely) { // then the app has done it, and nothing is left for the tool
        CHECK(app.status == Recut::LinkStatus::Updated);
        CHECK(boxes(project)[2].size().x() == Approx(45.));
        CHECK(update(project, options)["status"] == "unchanged");
        return;
    }
    CHECK(app.status == Recut::LinkStatus::Declined);
    CHECK(app.code == Recut::BodyUndecided);
    const auto before = boxes(project);
    REQUIRE(before.size() == 3);
    CHECK(before[0].size().z() == Approx(20.));
    const Json asked     = update(project, options);
    INFO(asked.dump(1));
    REQUIRE(asked["status"] == "needs-decision");
    REQUIRE(asked["decision"]["unsure"].size() == 1);
    const Json &unsure = asked["decision"]["unsure"][0];
    CHECK(unsure["link"] == "l_0");
    CHECK(unsure["reasons"] == Json::array({ "cut-body-replaced" }));
    CHECK(unsure["replaced"].size() == 1);
    CHECK(unsure["replaced"][0]["likely"] == false);

    options.same_parts = { { "l_0", unsure["replaced_id"].get<std::string>() } };
    const Json result  = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const auto after = boxes(project);
    REQUIRE(after.size() == 3);
    CHECK(after[0].size().z() == Approx(24.));
    CHECK(after[2].size().x() == Approx(45.));
}

TEST_CASE("Each split part has its own answer whether a new body is the same part", "[onslicer][split]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project                    project;
    const std::vector<std::string> names{ "one.stl", "two.stl" };
    const auto                     mesh = all_of({ tall(), flat(), small() });
    for (const std::string &name : names) {
        ModelObject *object           = project.import(name, { mesh });
        object->volumes.front()->name = name;
        project.files[name]           = mesh;
        project.split(object);
        if (name == "two.stl")
            object->instances.front()->set_offset(object->instances.front()->get_offset() + Vec3d(0., 90., 0.));
    }
    const std::string path = save(project.model, folder.file("p.3mf"));
    const auto        before = boxes(path);
    REQUIRE(before.size() == 6);
    // The new body is beside the old place, so nobody would guess.
    const auto    now = all_of({ tall(24.), flat(), RT::box({ 80., 40., 0. }, { 125., 95., 35. }) });
    UpdateOptions options;
    for (const std::string &name : names) {
        options.replacements.push_back({ folder.stl(name, now), {} });
        options.old_meshes.push_back({ folder.stl(name, mesh, "old"), {} });
    }
    const auto asked = [](const Json &result) {
        std::set<std::string> out;
        if (result["status"] == "needs-decision")
            for (const Json &part : result["decision"]["unsure"]) {
                CHECK(part["reasons"] == Json::array({ "cut-body-replaced" }));
                CHECK(part["replaced"].size() == 1);
                CHECK(part["replaced"][0]["guid"].get<std::string>().size() == 36);
                CHECK(part["replaced"][0]["part"].get<std::string>() == part["mesh_file"].get<std::string>() + "_3");
                out.insert(part["mesh_file"].get<std::string>());
            }
        return out;
    };
    const Json first = update(path, options);
    CHECK(asked(first) == std::set<std::string>{ "one.stl", "two.stl" });
    const auto id_of = [](const Json &result, const std::string &file) {
        for (const Json &part : result["decision"]["unsure"])
            if (part["mesh_file"] == file)
                return part["replaced_id"].get<std::string>();
        return std::string();
    };
    CHECK(id_of(first, "one.stl").size() == 16);
    options.same_parts = { { "one.stl", id_of(first, "one.stl") } };
    const Json half    = update(path, options);
    INFO(half.dump(1));
    CHECK(asked(half) == std::set<std::string>{ "two.stl" });
    CHECK(half["findings"].size() == 1);

    // An answer counts more than --when-unsure.
    options.policy.apply("unsure", GENERATE(as<std::string>(), "ask", "apply", "skip"));
    options.same_parts.emplace_back("two.stl", "no");
    const Json result = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const Json *paired = finding_at(result, "cut-body-replaced", "warn");
    REQUIRE(paired);
    CHECK((*paired)["answered"] == true);
    CHECK((*paired)["size_before"][0].get<double>() == Approx(9.));
    CHECK((*paired)["size_after"][0].get<double>() == Approx(45.));
    CHECK(Project(result["backup"].get<std::string>()).objects().size() == 2); // the way back
    CHECK(boxes(result["backup"].get<std::string>())[2].size().x() == Approx(9.));
    REQUIRE(result["skipped"].size() == 1);
    CHECK(result["skipped"][0]["mesh_file"] == "two.stl");
    CHECK(result["skipped"][0]["reason"] == "cut-body-replaced");
    const auto after = boxes(path);
    REQUIRE(after.size() == 6);
    CHECK(after[0].size().z() == Approx(24.));
    CHECK(after[2].size().x() == Approx(45.));
    for (size_t i = 3; i < 6; ++i)
        CHECK(same_box(after[i], before[i]));

    // There is nothing to answer about the first one any more, and one part cannot have two answers.
    CHECK_THROWS(update(path, options));
    options.same_parts = { { "two.stl", "0123456789abcdef" }, { "two.stl", "no" } };
    CHECK_THROWS(update(path, options));
}

TEST_CASE("A yes is only good for the question that was asked", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts);
    // The first one would be paired without a question by --when-unsure apply.
    const bool        likely  = GENERATE(true, false);
    const auto        mesh    = [&](double more) {
        const Vec3d at = box_of(small()).center() + Vec3d(likely ? 0. : 26., 0., 0.), half(22.5, 27.5, 17.5 + more);
        return all_of({ tall(24.), flat(), RT::box(at - half, at + half) });
    };
    UpdateOptions options;
    options.replacements = { { folder.stl(File, mesh(0.)), {} } };
    const auto id_of     = [](const Json &result) { return result["decision"]["unsure"][0]["replaced_id"].get<std::string>(); };
    const Json asked     = update(project, options);
    REQUIRE(asked["status"] == "needs-decision");
    options.same_parts   = { { File, id_of(asked) } };
    options.dry_run      = true;
    CHECK(update(project, options)["status"] == "planned");
    options.dry_run      = false;

    const std::string change = GENERATE(as<std::string>(), "mesh", "project", "other id");
    options.policy.apply("unsure", GENERATE(as<std::string>(), "ask", "apply", "skip"));
    if (change == "mesh")
        options.replacements = { { folder.stl(File, mesh(0.5), "later"), {} } };
    else if (change == "project") {
        LoadedProject app(project);
        app.model.objects.front()->instances.front()->set_offset(Vec3d(70., 80., app.model.objects.front()->instances.front()->get_offset().z()));
        save(app.model, project);
    } else
        options.same_parts = { { File, "0123456789abcdef" } };
    const std::string before = read_file(project);
    const Json        again  = update(project, options);
    INFO(again.dump(1));
    REQUIRE(again["status"] == "needs-decision");
    CHECK(finding_at(again, "cut-body-replaced", "ask"));
    CHECK(read_file(project) == before);
    CHECK((id_of(again) == id_of(asked)) == (change == "other id"));
    CHECK(again["decision"]["choices"]["skip"]["status"] == "unchanged");
    options.same_parts = { { File, id_of(again) } };
    const Json result  = update(project, options);
    REQUIRE(result["status"] == "written");
    CHECK((*finding_at(result, "cut-body-replaced", "warn"))["answered"] == true);
}

TEST_CASE("A call that leaves its only part alone writes nothing", "[onslicer][split][links]")
{
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts);
    UpdateOptions     options;
    options.replacements = { { folder.stl(File, all_of({ tall(24.), flat(), RT::box({ 80., 40., 0. }, { 125., 95., 35. }) })), {} } };
    const Json asked     = update(project, options);
    REQUIRE(asked["status"] == "needs-decision");
    // The same link data with other line breaks, as a program sends it.
    add_link(project, File, folder.stl(File, all_of({ tall(20.), flat(), small() }), "old"));
    const Json data          = Json::parse(Project(project).zip().read(LinkDataEntry));
    options.extras.link_data = data.dump(3);
    UpdateOptions first; // the project gets the id of these links
    first.extras.link_data   = options.extras.link_data;
    REQUIRE(update(project, first)["status"] == "written");
    const std::string before = read_file(project);
    options.policy.apply("unsure", "skip");
    REQUIRE(nlohmann::json(data).dump() != data.dump());
    for (int i = 0; i < 2; ++i) {
        if (i == 1)
            options.extras.link_data = nlohmann::json(data).dump(); // the keys in alphabetical order
        const Json result = update(project, options);
        INFO(result.dump(1));
        CHECK(result["status"] == "unchanged");
        CHECK(result["level"] == "warn"); // exit code 6: a part was skipped
        CHECK(result["skipped"].size() == 1);
        CHECK_FALSE(result.contains("backup"));
        CHECK(read_file(project) == before);
    }
    // Something new in the link data is written.
    Json more                = data;
    more["links"][0]["name"] = "x";
    more["links"].push_back(Json{ { "id", "l_9" }, { "mesh_file", "other.stl" } });
    options.extras.link_data = more.dump();
    CHECK(update(project, options)["status"] == "written");
    CHECK(Json::parse(Project(project).zip().read(LinkDataEntry))["links"].size() == 2);
}

TEST_CASE("The same mesh from another file is no other question", "[onslicer][split]")
{
    const Folder               folder;
    const std::string          project = make_split_project(folder, How::Parts);
    const indexed_triangle_set mesh    = all_of({ tall(24.), flat(), RT::box({ 80., 40., 0. }, { 125., 95., 35. }) });
    indexed_triangle_set       turned  = mesh;
    std::reverse(turned.indices.begin(), turned.indices.end());
    std::vector<std::string> ids;
    for (const indexed_triangle_set &m : { mesh, turned }) {
        UpdateOptions options;
        options.replacements = { { folder.stl(File, m, "d" + std::to_string(ids.size())), {} } };
        ids.push_back(update(project, options)["decision"]["unsure"][0]["replaced_id"].get<std::string>());
    }
    CHECK(ids[0] == ids[1]);
}

TEST_CASE("Somebody can say that a new body is another part", "[onslicer][split]")
{
    const Folder               folder;
    const bool                 parts   = GENERATE(true, false);
    const std::string          project = make_split_project(folder, parts ? How::Parts : How::Objects);
    const auto                 before  = boxes(project);
    const indexed_triangle_set large   = RT::box({ 80., 12., 0. }, { 125., 67., 35. });
    UpdateOptions              options = by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), large })));
    options.policy.apply("cut_pair_bodies", "false");
    const Json both = update(project, options);
    INFO(both.dump(1));
    REQUIRE(both["status"] == "written");
    CHECK_FALSE(finding(both, "cut-body-replaced"));
    CHECK(finding_at(both, "cut-body-gone", "warn"));
    CHECK(finding_at(both, parts ? "cut-body-added" : "cut-body-left-out", "warn"));
    REQUIRE(boxes(project).size() == (parts ? 4 : 3));
    CHECK(same_box(boxes(project)[2], before[2]));
    // The part that stayed is known now, and does not stand in the way of the next body.
    const Json next = update(project, by_guid(project, folder.stl(File, all_of({ tall(24.), flat(), large, RT::box({ 0., 50., 0. }, { 12., 60., 9. }) }))));
    INFO(next.dump(1));
    CHECK(next["status"] == "written");
    CHECK_FALSE(finding(next, "cut-body-replaced"));
    CHECK_THROWS(options.policy.apply("cut_pair_bodies", "maybe"));
}

TEST_CASE("Parts of an old split that were turned get their body where the file has it", "[onslicer][split]")
{
    using RT::operator+;
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    // Two equal bodies without any symmetry. In the new file one of them is higher and further back.
    const auto file = [](double more) {
        const indexed_triangle_set one = RT::bracket(), two = RT::bracket() + RT::box({ 55., 8., 8. }, { 63., 18., 20. + more });
        return all_of({ RT::box({ 0., 60., 0. }, { 20., 90., 20. }), RT::moved(more > 0. ? two : one, Vec3d(0., -100., 0.)), RT::moved(one, Vec3d(90., more, 0.)) });
    };
    RT::Project  project;
    ModelObject *object = project.import(File, { file(0.) });
    object->volumes.front()->name = File;
    project.files                 = { { File, file(0.) } };
    project.split(object);
    REQUIRE(object->volumes.size() == 3);
    // Turned and put somewhere else, so only the number in the name tells which one is which.
    std::vector<Transform3d> to_plate; // from the old file
    for (size_t v = 0; v < 3; ++v) {
        ModelVolume &volume = *object->volumes[v];
        if (v > 0)
            volume.set_transformation(Geometry::Transformation(
                Transform3d(Eigen::Translation3d(Vec3d(-70. * double(v), 15., 40.)) * Eigen::AngleAxisd(PI / 2., Vec3d::UnitX()) * Eigen::AngleAxisd(0.4 * double(v), Vec3d::UnitZ()))));
        to_plate.push_back(object->instances.front()->get_matrix() * volume.get_matrix() * Eigen::Translation3d(box_of(volume.mesh().its).center() - box_of(its_split(file(0.))[v]).center()));
    }
    const std::string path = save(project.model, folder.file("p.3mf"));
    UpdateOptions     options;
    options.old_meshes   = { { folder.stl(File, file(0.), "old"), {} } };
    options.replacements = { { folder.stl(File, file(6.)), {} } };
    options.policy.bed   = "keep";
    const Json result    = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK_FALSE(finding(result, "split-part-left"));
    const LoadedProject                     is(path);
    const std::vector<indexed_triangle_set> bodies = its_split(file(6.));
    REQUIRE(is.model.objects.front()->volumes.size() == 3);
    double lift = 0.;
    for (size_t v = 1; v < 3; ++v) {
        const ModelObject       &now  = *is.model.objects.front();
        const std::vector<Vec3d> have = RT::mapped_vertices(now.volumes[v]->mesh().its, now.instances.front()->get_matrix() * now.volumes[v]->get_matrix());
        const std::vector<Vec3d> want = RT::mapped_vertices(bodies[v], to_plate[v]);
        double                   low_have = 1e9, low_want = 1e9;
        for (const Vec3d &p : have)
            low_have = std::min(low_have, p.z());
        for (const Vec3d &p : want)
            low_want = std::min(low_want, p.z());
        if (v == 1)
            lift = low_have - low_want;
        CHECK(low_have - low_want == Approx(lift).margin(1e-3)); // the whole object
        double off = 0.;
        for (const Vec3d &p : want) {
            double closest = 1e9;
            for (const Vec3d &q : have)
                closest = std::min(closest, (q - p - Vec3d(0., 0., lift)).norm());
            off = std::max(off, closest);
        }
        CHECK(off < 2e-3);
    }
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

TEST_CASE("A piece that an update leaves behind stays noted in its link", "[onslicer][split][links]")
{
    // The whole part, and one of its two equal bodies that was split off from a copy. Its number says nothing.
    const auto        both   = [](float height) { return all_of({ RT::box({ 0., 0., 0. }, { 20., 12., height }), RT::box({ 40., 0., 0. }, { 60., 12., height }) }); };
    const Folder      folder;
    const auto        make_it = [&](const std::string &name, bool piece, const std::string &links) {
        std::vector<FixtureObject> objects{ { "whole", { { File, both(8.f) } }, { place({ 60, 60, 4 }) } } };
        if (piece)
            objects.push_back({ "part.stl_7", { { "part.stl_7", RT::box({ 0., 0., 0. }, { 20., 12., 8. }), Transform3d::Identity(), "normal_part", "", -1, false } }, { place({ 60, 150, 4 }) } });
        std::map<std::string, std::string> extra{ { LinkDataEntry, links }, { "Auxiliaries/Onshape/src/l_0.stl", read_file(folder.stl("l_0.stl", both(8.f), "kept")) } };
        return make_project(folder, name, objects, extra);
    };
    Json links                                = Json::parse(links_of({ File }, "e:1"));
    links["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_0.stl";
    const std::string path                    = make_it("p.3mf", true, links.dump());
    const Project     was(path);
    const std::string whole = was.objects()[0].parts[0].uuid, piece = was.objects()[1].parts[0].uuid;
    const Json        noted = Json::array({ Json{ { "guid", piece }, { "name", "part.stl_7" } } });
    const auto        link  = [](const std::string &project) { return Json::parse(Project(project).zip().read(LinkDataEntry))["links"][0]; };
    CHECK(inspect(path, {})["links"][0]["left"].empty());

    const bool    by_guid = GENERATE(true, false); // as programs do it, which name only the parts that can follow
    UpdateOptions options;
    options.replacements = { { folder.stl(File, both(10.f)), by_guid ? "guid:" + whole : "" } };
    for (const char *revision : { "e:2", "e:3" }) {
        Json data                          = links;
        data["links"][0]["applied"]["sig"] = revision;
        options.extras.link_data           = data.dump(); // knows nothing of the note
        if (const char *const keep = std::getenv("ONSLICER_KEEP"); keep && by_guid && revision == std::string("e:2")) { // sample/piece-noted
            const std::string dir = std::string(keep) + "/piece-noted/";
            boost::filesystem::create_directories(dir + "new");
            write_file(dir + "piece-noted.3mf", read_file(path));
            write_file(dir + "new/" + File, read_file(options.replacements[0].mesh_file));
            write_file(dir + "new/link.json", data.dump());
        }
        const Json result                  = update(path, options);
        INFO(result.dump(1));
        CHECK(result["status"] == "written");
        const Json *left = finding_at(result, "split-part-left", "warn");
        REQUIRE(left);
        CHECK((*left)["name"] == "part.stl_7");
        CHECK((*left)["text"].get<std::string>().find("; delete it and split the updated part again, or leave it as it is") != std::string::npos);
        CHECK(link(path)["applied"]["sig"] == revision);
        CHECK(link(path)["bind"]["left"] == noted);
        const Json seen = inspect(path, {});
        CHECK(seen["links"][0]["left"] == Json::array({ Json{ { "object_id", was.objects()[1].id }, { "part", 0 } } }));
    }

    // The note goes away with the piece.
    const std::string without = make_it("q.3mf", false, Json{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", { link(path) } } }.dump());
    CHECK(inspect(without, {})["links"][0]["left"].empty());
    options.replacements[0].part = {};
    options.extras.link_data.clear();
    REQUIRE(update(without, options)["status"] == "written");
    CHECK_FALSE(link(without)["bind"].contains("left"));
}

TEST_CASE("The sample project with a piece that is left behind", "[onslicer][split][links]")
{
    const Folder      folder;
    const std::string dir = std::string(ONSLICER_SAMPLE_DIR) + "/piece-noted/", path = folder.file("p.3mf");
    write_file(path, read_file(dir + "piece-noted.3mf"));
    UpdateOptions options;
    options.replacements     = { { dir + "new/part.stl", "guid:" + Project(path).objects()[0].parts[0].uuid } };
    options.extras.link_data = read_file(dir + "new/link.json");
    REQUIRE(update(path, options)["status"] == "written");
    CHECK(inspect(path, {})["links"][0]["left"] == Json::array({ Json{ { "object_id", Project(path).objects()[1].id }, { "part", 0 } } }));
}

TEST_CASE("The note about a piece that was left behind stays when the app updates the link", "[onslicer][split][links]")
{
    const auto   both = [](float height) { return all_of({ RT::box({ 0., 0., 0. }, { 20., 12., height }), RT::box({ 40., 0., 0. }, { 60., 12., height }) }); };
    const Folder folder;
    // Under its old name the app would ask for the file that it is from before it updates the link.
    const Json   note                         = Json::array({ Json{ { "guid", "guid-renamed-0" }, { "name", "part.stl_7" } } });
    Json         links                        = Json::parse(links_of({ File }, "e:2"));
    links["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_0.stl";
    links["links"][0]["bind"]                 = { { "guids", { "guid-whole-0" } }, { "pieces", Json::array() }, { "left", note } };
    std::vector<FixtureObject> objects{ { "whole", { { File, both(8.f) } }, { place({ 60, 60, 4 }) } } };
    objects.push_back({ "renamed", { { "renamed", RT::box({ 0., 0., 0. }, { 20., 12., 7. }), Transform3d::Identity(), "normal_part", "", -1, false } }, { place({ 60, 150, 4 }) } });
    const std::string path  = make_project(folder, "p.3mf", objects, { { LinkDataEntry, links.dump() }, { "Auxiliaries/Onshape/src/l_0.stl", read_file(folder.stl("l_0.stl", both(8.f), "kept")) } });
    REQUIRE(inspect(path, {})["links"][0]["left"].size() == 1);
    Json entry = Json::parse(links_of({ File }, "e:3"))["links"][0]; // the page does not know of the note
    if (GENERATE(true, false))
        entry["bind"] = { { "guids", { "guid-whole-0" } }, { "pieces", Json::array() } };
    const std::string saved = folder.file("app.3mf");
    const auto        app   = update_in_app(path, folder.stl(File, both(10.f)), saved, GENERATE(true, false) ? entry.dump() : "");
    INFO(app.message);
    REQUIRE(app.status == Recut::LinkStatus::Updated);
    CHECK(Json::parse(Project(saved).zip().read(LinkDataEntry))["links"][0]["bind"]["left"] == note);
    CHECK(inspect(saved, {})["links"][0]["left"].size() == 1);
}

TEST_CASE("The halves of a piece that was left behind are named by the next update", "[onslicer][split][links]")
{
    // The app gives them new guids at the cut, so the note says nothing about them until then.
    const auto       both = [](float height) { return all_of({ RT::box({ 0., 0., 0. }, { 20., 12., height }), RT::box({ 40., 0., 0. }, { 60., 12., height }) }); };
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    Json links                                = Json::parse(links_of({ File }, "e:1"));
    links["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_0.stl";
    std::vector<FixtureObject> objects{ { "whole", { { File, both(8.f) } }, { place({ 60, 60, 4 }) } } };
    objects.push_back({ "part.stl_7", { { "part.stl_7", RT::box({ 0., 0., 0. }, { 20., 12., 8. }), Transform3d::Identity(), "normal_part", "", -1, false } }, { place({ 60, 150, 4 }) } });
    const std::string path  = make_project(folder, "p.3mf", objects, { { LinkDataEntry, links.dump() }, { "Auxiliaries/Onshape/src/l_0.stl", read_file(folder.stl("l_0.stl", both(8.f), "kept")) } });
    const std::string whole = "guid:" + Project(path).objects()[0].parts[0].uuid;
    UpdateOptions options;
    options.replacements = { { folder.stl(File, both(10.f)), whole } };
    REQUIRE(finding(update(path, options), "split-part-left"));
    REQUIRE(inspect(path, {})["links"][0]["left"].size() == 1);

    const std::string saved = folder.file("cut.3mf");
    {
        LoadedProject  app(path);
        ModelObject   *object = app.model.objects[1];
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        const Recut::CutSources sources = Recut::sources_at_cut(*object);
        Cut                     cut(object, call.instance, call.C, call.attributes);
        cut.set_offset_for_two_part = true;
        ModelObjectPtrs halves;
        for (const ModelObject *half : cut.perform_with_plane())
            halves.push_back(app.model.add_object(*half));
        Recut::Recipe recipe;
        CHECK_FALSE(Recut::record_cut(recipe, *object, call, halves, sources.files).can_refresh); // nothing says which file it is from
        app.model.delete_object(size_t(1));
        save(app.model, saved);
    }
    CHECK(inspect(saved, {})["links"][0]["left"].empty());

    options.replacements = { { folder.stl(File, both(12.f)), GENERATE(true, false) ? whole : "" } };
    const Json result    = update(saved, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK(std::count_if(result["findings"].begin(), result["findings"].end(), [](const Json &f) { return f["code"] == "split-part-left"; }) == 2);
    CHECK(inspect(saved, {})["links"][0]["left"].size() == 2);
}

TEST_CASE("Old pieces of a cut are not taken for new ones when the project has the new mesh file already", "[onslicer][split][cuts][links]")
{
    // Version 5 could leave such a project behind.
    const auto       hook = [](double z) { return RT::operator+(RT::box({ 0., 0., 0. }, { 40., 20., 10. }), RT::box({ 4., 4., 5. }, { 12., 12., z })); };
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project  project;
    ModelObject *object           = project.import(File, { hook(30.) });
    object->volumes.front()->name = File;
    object->instances.front()->set_offset(Vec3d(60., 60., 15.));
    Recut::CutCall call;
    call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() + Vec3d(0., 0., 2.), Transform3d::Identity());
    call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    int op          = -1;
    project.cut(object, call, op);
    const std::string path = save(project.model, folder.file("p.3mf"));
    const std::string now  = folder.stl(File, hook(36.));
    add_link(path, File, now);
    const auto    before = contents(path);
    UpdateOptions options;
    options.replacements = { { now, GENERATE(true, false) ? "guid:" + Project(path).objects()[0].parts[0].uuid : "" } };
    options.policy.apply("unsure", GENERATE("ask", "skip", "apply"));
    const Json result    = update(path, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(finding_at(result, "cut-part", "refuse"));
    CHECK(contents(path) == before);
}

// To make sample/split.3mf, sample/split-not-recorded.3mf, sample/split-no-source.3mf and their mesh files again: set
// ONSLICER_KEEP to the folder and run "[.sample]". The last two are as after a split in the official app, without a record.
// The first of them has the mesh file inside, the other one only the link.
TEST_CASE("Make the sample projects with a split", "[.sample]")
{
    const char *const keep = std::getenv("ONSLICER_KEEP");
    REQUIRE(keep);
    const std::string dir = std::string(keep) + "/", mesh = dir + "split/" + File;
    boost::filesystem::create_directories(dir + "split/added");
    REQUIRE(its_write_stl_binary(mesh.c_str(), "", all_of({ tall(), flat(), small() })));
    REQUIRE(its_write_stl_binary((dir + "split/added/" + File).c_str(), "", all_of({ tall(24.), flat(), small(), RT::box({ 0., 50., 0. }, { 12., 60., 9. }) })));
    const Folder      folder;
    const std::string project = make_split_project(folder, How::Parts, "l_0");
    UpdateOptions     options;
    options.replacements     = { { mesh, "cut:l_0" } };
    options.output           = dir + "split.3mf";
    options.extras.link_data = links_of({ File }, "e:1");
    REQUIRE(update(project, options)["status"] == "written");

    REQUIRE(strip(project, {})["status"] == "written");
    Json links                                = Json::parse(links_of({ File }, "e:1"));
    links["links"][0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_0.stl";
    links["links"][0]["applied"]["fp"]        = triangle_set(mesh);
    options.replacements.clear();
    options.output                                    = dir + "split-not-recorded.3mf";
    options.extras.link_data                          = links.dump();
    options.extras.auxiliaries["Onshape/src/l_0.stl"] = read_file(mesh);
    REQUIRE(update(project, options)["status"] == "written");
    options.output                                    = dir + "split-no-source.3mf";
    options.extras.link_data                          = links_of({ File }, "e:1");
    options.extras.auxiliaries.clear();
    REQUIRE(update(project, options)["status"] == "written");
}

TEST_CASE("An old mesh file is asked for only when the project has none, and a wrong one does no harm", "[onslicer][split]")
{
    const bool        inside = GENERATE(true, false);
    const Folder      folder;
    const std::string project = folder.file("p.3mf"), dir = std::string(ONSLICER_SAMPLE_DIR) + "/split/";
    write_file(project, read_file(std::string(ONSLICER_SAMPLE_DIR) + (inside ? "/split-not-recorded.3mf" : "/split-no-source.3mf")));
    // This is how a caller knows.
    const Json shown = inspect(project, {});
    for (const Json &part : shown["objects"][0]["parts"])
        CHECK(part["source"]["split_from"]["by"] == (inside ? "mesh" : "name"));
    UpdateOptions options = by_guid(project, dir + "added/" + File);
    options.dry_run       = true;
    Json result           = update(project, options);
    CHECK(result["status"] == (inside ? "planned" : "refused"));
    CHECK((finding_at(result, "split-part", "refuse") != nullptr) != inside);
    if (!inside)
        CHECK((*finding(result, "split-part"))["reason"] == "no-old-file");

    for (const bool right : { false, true }) {
        options.old_meshes = options.replacements;
        for (Replacement &old : options.old_meshes)
            old.mesh_file = right ? dir + File : folder.stl(File, all_of({ tall(33.), flat(44.) }), "wrong");
        result = update(project, options);
        INFO(result.dump(1));
        CHECK(result["status"] == (inside || right ? "planned" : "refused"));
        CHECK((finding_at(result, "old-mesh-differs", "refuse") != nullptr) == (!inside && !right));
    }
}

TEST_CASE("What a wrong old mesh file says about a part is forgotten when the project knows it", "[onslicer][split]")
{
    const Folder      folder;
    const std::string project = folder.file("p.3mf"), dir = std::string(ONSLICER_SAMPLE_DIR) + "/split/";
    write_file(project, read_file(std::string(ONSLICER_SAMPLE_DIR) + "/split-not-recorded.3mf"));
    // The last part is in it twice, and nothing there tells which one it is.
    const std::string wrong  = folder.stl(File, all_of({ small(), RT::moved(small(), { 60., 0., 0. }) }), "wrong"), stl = dir + "added/" + File;
    UpdateOptions     options = by_guid(project, stl);
    if (GENERATE(true, false)) {
        INFO("by the name of the file");
        options.replacements = { { stl, {} } };
    }
    options.dry_run     = true;
    const Json expected = update(project, options);
    REQUIRE(expected["status"] == "planned");
    options.old_meshes  = { { wrong, {} } };
    const Json result   = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "planned");
    CHECK_FALSE(finding(result, "split-part"));
    CHECK_FALSE(finding(result, "split-part-left"));
    CHECK(result["parts"].size() == expected["parts"].size());
}

TEST_CASE("The sample projects with a split get the new body", "[onslicer][split]")
{
    const bool        recorded = GENERATE(true, false);
    const Folder      folder;
    const std::string project = folder.file("p.3mf"), added = std::string(ONSLICER_SAMPLE_DIR) + "/split/added/" + File;
    write_file(project, read_file(std::string(ONSLICER_SAMPLE_DIR) + (recorded ? "/split.3mf" : "/split-not-recorded.3mf")));
    CHECK(inspect(project, {})["cut_record"].is_null() != recorded);
    const Json old    = Json::parse(Project(project).zip().read("Auxiliaries/Onshape/link.json"));
    const Json pieces = old["links"][0].value("bind", Json::object()).value("pieces", Json::array());
    CHECK(pieces.size() == (recorded ? 3 : 0));

    // One part is enough.
    const Json result = update(project, { { { added, "guid:" + Project(project).objects()[0].parts[1].uuid } } });
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK((finding_at(result, "cut-inferred-split", "warn") != nullptr) != recorded);
    const Json *said = finding_at(result, "cut-body-added", "warn");
    REQUIRE(said);
    CHECK((*said)["text"].get<std::string>().find("In the object: " + Project(project).objects()[0].name + ".") != std::string::npos);
    REQUIRE(result["new_parts"].size() == 1);
    CHECK(result["new_parts"][0]["part"] == 3);
    const std::vector<BoundingBoxf3> now = boxes(project);
    REQUIRE(now.size() == 4);
    CHECK(now[0].size().z() == Approx(24.));
    CHECK(now[3].size().z() == Approx(9.));

    const Json link = Json::parse(Project(project).zip().read("Auxiliaries/Onshape/link.json"))["links"][0];
    CHECK(link["bind"]["pieces"].size() == 4);
    CHECK(link["bind"]["pieces"].back()["guid"] == result["new_parts"][0]["guid"]);
    CHECK(Project(project).zip().read("Auxiliaries/Onshape/src/l_0.stl") == read_file(added));
    const std::vector<std::string> names = Project(project).zip().names();
    CHECK(std::count_if(names.begin(), names.end(), [](const std::string &name) { return name.rfind("Auxiliaries/.recut/", 0) == 0; }) == 1);
    CHECK(update(project, by_guid(project, added))["status"] == "unchanged");
}

TEST_CASE("Strip and the app remove the same from a project", "[onslicer][strip]")
{
    const Folder      folder;
    const std::string sample = GENERATE(as<std::string>(), "cut.3mf", "readings.3mf", "sample.3mf", "split.3mf", "split-not-recorded.3mf", "split-no-source.3mf"), project = folder.file("p.3mf");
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

TEST_CASE("A piece that can come from several equal bodies stays as it is", "[onslicer][split][cuts]")
{
    // Two of the bodies of a file, both cut in a program that recorded nothing. The file has one of them twice.
    const auto hook = [](double x, double z = 30.) {
        return RT::moved(RT::operator+(RT::operator+(RT::box({ 0., 0., 0. }, { 20., 12., 6. }), RT::box({ 0., 0., 3. }, { 5., 8., z })), RT::box({ 3., 0., 20. }, { 9., 4., 24. })), { x, 100., 0. });
    };
    const auto         file_of = [&](const indexed_triangle_set &bracket) { return all_of({ bracket, hook(0.), hook(40.) }); };
    const auto         longer  = RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 20. }));
    const Folder       folder;
    const bool         numbers = GENERATE(true, false); // in the names, as after "Split to parts"
    INFO("names with numbers " << numbers);
    const TempFolder   scratch;
    set_temporary_dir(scratch.path());
    RT::Project project;
    for (int i = 0; i < 2; ++i) {
        ModelObject *object           = project.import(File, { i == 0 ? RT::bracket() : hook(40.) });
        object->volumes.front()->name = numbers ? File + "_" + std::to_string(i == 0 ? 1 : 3) : File;
        object->name                  = object->volumes.front()->name;
        object->instances.front()->set_offset(Vec3d(60. + 90. * i, 60., 20.));
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(0., 0., 4.), Transform3d::Identity());
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int op          = -1;
        project.cut(object, call, op);
    }
    REQUIRE(project.model.objects.size() == 4);
    const std::string path   = save(project.model, folder.file("p.3mf"));
    const auto        before = boxes(path);
    UpdateOptions     options;
    options.old_meshes   = { { folder.stl(File, file_of(RT::bracket()), "old"), {} } };
    options.replacements = { { folder.stl(File, file_of(longer)), {} } };
    const Json result    = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    std::set<int> left;
    const Project is(path);
    for (const Json &f : result["findings"])
        if (f["code"] == "split-part-left") {
            CHECK(f["reason"] == "equal-bodies");
            left.insert(f["object_id"].get<int>());
        }
    REQUIRE(is.objects().size() == 4);
    CHECK((left.count(is.objects()[2].id) || left.count(is.objects()[3].id)));
    CHECK_FALSE((left.count(is.objects()[0].id) || left.count(is.objects()[1].id)));
    const auto after = boxes(path);
    for (size_t i = 2; i < 4; ++i)
        CHECK(same_box(after[i], before[i]));
    CHECK(result["objects"].size() == 2);

    // Alone, or asked for by guid, that is an answer and no guess.
    const std::string again = save(project.model, folder.file("again.3mf"));
    for (const Object &object : is.objects())
        if (left.count(object.id)) {
            options.replacements.front().part = "guid:" + object.parts.front().uuid;
            const Json named = update(again, options);
            INFO(named.dump(1));
            CHECK(named["status"] == "refused");
            REQUIRE(finding(named, "split-part"));
            CHECK((*finding(named, "split-part"))["reason"] == "equal-bodies");
        }
}

TEST_CASE("The link of a piece that stays as it is keeps its version when another file is updated", "[onslicer][split][cuts][links]")
{
    // a.stl has the same body twice, and the project has one half of one of them. b.stl is an ordinary part.
    const auto hook = [](double x, double z = 30.) {
        return RT::moved(RT::operator+(RT::operator+(RT::box({ 0., 0., 0. }, { 20., 12., 6. }), RT::box({ 0., 0., 3. }, { 5., 8., z })), RT::box({ 3., 0., 20. }, { 9., 4., 24. })), { x, 0., 0. });
    };
    const bool       linked = GENERATE(true, false), new_data = GENERATE(true, false); // new data without links: the first one of the project
    INFO("with links " << linked << ", with new link data " << new_data);
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project project;
    for (const auto &[name, mesh, x] : { std::make_tuple("a.stl", hook(40.), 60.), std::make_tuple("b.stl", RT::bracket(), 150.) }) {
        ModelObject *object           = project.import(name, { mesh });
        object->name                  = name;
        object->volumes.front()->name = name;
        object->instances.front()->set_offset(Vec3d(x, 60., 20.));
    }
    ModelObject   *object = project.model.objects.front();
    Recut::CutCall call;
    call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(0., 0., 4.), Transform3d::Identity());
    call.attributes = RT::Attrs(RT::Attr::KeepUpper);
    int op          = -1;
    project.cut(object, call, op);
    REQUIRE(project.model.objects.size() == 2);
    Json known = Json::array(); // the link lists the parts with the name of its file
    for (const ModelObject *o : project.model.objects)
        if (o->volumes.front()->name.rfind("a.stl", 0) == 0)
            known.push_back(o->volumes.front()->ensure_part_guid());

    const auto data = [&](const std::string &version) {
        Json out{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", Json::array() } };
        for (const char *id : { "a", "b" })
            out["links"].push_back(Json{ { "id", std::string("l_") + id }, { "mesh_file", std::string(id) + ".stl" }, { "applied", { { "sig", version } } } });
        out["links"][0]["bind"] = Json{ { "guids", known }, { "pieces", Json::array() } };
        return out;
    };
    const std::string kept = linked ? "Auxiliaries/Onshape/src/l_a.stl" : "Auxiliaries/Onshape/src/a.stl", old_a = read_file(folder.stl("a.stl", all_of({ hook(0.), hook(40.) }), "old"));
    ZipChanges        changes;
    changes.add[kept] = old_a;
    if (linked) {
        Json links                                 = data("e:1");
        links["links"][0]["applied"]["src_entry"] = kept;
        changes.add[LinkDataEntry]                 = links.dump();
    }
    const std::string path = folder.file("p.3mf");
    rewrite_zip(ZipReader(save(project.model, folder.file("app.3mf"))), path, changes);
    const auto before = boxes(path);

    UpdateOptions options;
    options.old_meshes   = { { folder.stl("a.stl", all_of({ hook(0.), hook(40.) }), "old"), {} } };
    options.replacements = { { folder.stl("a.stl", all_of({ hook(0., 36.), hook(40., 36.) })), {} }, { folder.stl("b.stl", RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 20. }))), {} } };
    if (new_data)
        options.extras.link_data = data("e:2").dump();
    if (const char *const keep = std::getenv("ONSLICER_KEEP"); keep && linked && new_data) { // sample/piece-left
        const std::string dir = std::string(keep) + "/piece-left/";
        boost::filesystem::create_directories(dir + "new");
        write_file(dir + "piece-left.3mf", read_file(path));
        for (const Replacement &r : options.replacements)
            write_file(dir + "new/" + boost::filesystem::path(r.mesh_file).filename().string(), read_file(r.mesh_file));
        write_file(dir + "new/link.json", options.extras.link_data);
    }
    const Json result = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    REQUIRE(finding_at(result, "split-part-left", "warn"));
    CHECK((*finding(result, "split-part-left"))["name"] == "a.stl");
    CHECK(result["objects"].size() == 1);
    const Json left = Json{ { "link", linked || new_data ? Json("l_a") : Json() }, { "mesh_file", "a.stl" }, { "reason", "split-part-left" }, { "readings", Json::array() }, { "replaced", Json::array() } };
    CHECK(result["skipped"] == Json::array({ left }));
    const Project is(path);
    REQUIRE(is.zip().has(kept));
    CHECK(is.zip().read(kept) == old_a);
    const auto after = boxes(path);
    size_t     same  = 0;
    for (const BoundingBoxf3 &b : before)
        same += std::any_of(after.begin(), after.end(), [&b](const BoundingBoxf3 &a) { return same_box(a, b); });
    CHECK(same >= 1);
    if (!linked && !new_data)
        return;
    const Json links = Json::parse(is.zip().read(LinkDataEntry))["links"];
    INFO(links.dump(1));
    CHECK(links[0]["applied"]["sig"] == (linked ? Json("e:1") : Json()));
    CHECK(links[0]["applied"]["src_entry"] == kept);
    CHECK_FALSE(links[0]["applied"].contains("fp"));
    CHECK(links[1]["applied"].contains("fp"));
    CHECK(links[1]["applied"]["src_entry"] == "Auxiliaries/Onshape/src/l_b.stl");
    if (new_data)
        CHECK(links[1]["applied"]["sig"] == "e:2");
}

TEST_CASE("A piece that stays does not hold back the link of parts that have the new shape already", "[onslicer][split][cuts][links]")
{
    // From a.stl the project has a recorded part, and both halves of a body that is in the file twice. Nobody recorded that cut.
    const auto hook = [](double x) {
        return RT::moved(RT::operator+(RT::operator+(RT::box({ 0., 0., 0. }, { 20., 12., 6. }), RT::box({ 0., 0., 3. }, { 5., 8., 30. })), RT::box({ 3., 0., 20. }, { 9., 4., 24. })), { x, 0., 0. });
    };
    const auto        file_of = [&](double height) { return all_of({ tall(height), hook(100.), hook(140.) }); };
    const std::string key     = GENERATE(as<std::string>{}, "a.stl", "l_a"); // both can be in the record
    const bool        newer   = GENERATE(false, true);                       // the recorded part changes as well
    INFO("recorded as " << key << ", the recorded part changes " << newer);
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project  project;
    ModelObject *object           = project.import("a.stl", { file_of(20.) });
    object->name                  = "a.stl";
    object->volumes.front()->name = "a.stl";
    object->instances.front()->set_offset(Vec3d(60., 60., 20.));
    project.files = { { key, file_of(20.) } };
    project.split(object);
    REQUIRE(project.recorded.can_refresh);
    while (object->volumes.size() > 1)
        object->delete_volume(object->volumes.size() - 1);
    REQUIRE(Recut::save_recipe(project.model, project.recipe).ok); // before the cut
    project.files.clear();
    for (const auto &[name, mesh, x] : { std::make_tuple("a.stl", hook(0.), 200.), std::make_tuple("b.stl", RT::bracket(), 130.) }) {
        ModelObject *other           = project.import(name, { mesh });
        other->name                  = name;
        other->volumes.front()->name = name;
        other->instances.front()->set_offset(Vec3d(x, 160., 20.));
    }
    Recut::CutCall call;
    ModelObject   *whole = project.model.objects[1];
    call.C               = RT::plane_at(whole->instance_bounding_box(0, true).center() - Vec3d(0., 0., 4.), Transform3d::Identity());
    call.attributes      = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    int op               = -1;
    project.cut(whole, call, op);
    REQUIRE(project.model.objects.size() == 4);
    Json known = Json::array(); // the link lists the parts with the name of its file
    for (const ModelObject *o : project.model.objects)
        if (o->volumes.front()->name.rfind("a.stl", 0) == 0)
            known.push_back(o->volumes.front()->ensure_part_guid());

    const auto data = [&known](const std::string &version) {
        Json out{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", Json::array() } };
        for (const char *id : { "a", "b" })
            out["links"].push_back(Json{ { "id", std::string("l_") + id }, { "mesh_file", std::string(id) + ".stl" }, { "applied", { { "sig", version } } } });
        out["links"][0]["bind"] = Json{ { "guids", known }, { "pieces", Json::array() } };
        return out;
    };
    const std::string kept = "Auxiliaries/Onshape/src/l_a.stl", old = folder.stl("a.stl", file_of(20.), "old");
    ZipChanges        changes;
    Json              links                    = data("e:1");
    links["links"][0]["applied"]["src_entry"] = kept;
    changes.add[kept]                          = read_file(old);
    changes.add[LinkDataEntry]                 = links.dump();
    const std::string path                     = folder.file("p.3mf");
    rewrite_zip(ZipReader(save(project.model, folder.file("app.3mf"))), path, changes);
    REQUIRE(read_cut_record(Project(path)).files.count(key));

    UpdateOptions     options;
    const std::string stl    = folder.stl("a.stl", file_of(newer ? 26. : 20.), "new");
    options.replacements     = { { stl, {} }, { folder.stl("b.stl", RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 20. }))), {} } };
    options.extras.link_data = data("e:2").dump();
    const Json result        = update(path, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    REQUIRE(finding_at(result, "split-part-left", "warn"));
    CHECK(result["skipped"].empty()); // the link has the new version
    const Project is(path);
    const Json    after = Json::parse(is.zip().read(LinkDataEntry))["links"];
    INFO(after.dump(1));
    CHECK(after[0]["applied"]["sig"] == "e:2");
    CHECK(after[0]["applied"].contains("fp"));
    CHECK(after[1]["applied"]["sig"] == "e:2");
    REQUIRE(is.zip().has(kept));
    CHECK(is.zip().read(kept) == read_file(stl));
}

TEST_CASE("The first link data of a project does not cost it the old mesh of a cut part", "[onslicer][split][cuts][links]")
{
    // a.stl was cut outside of Onslicer, and only its old mesh shows how. b.stl is an ordinary part.
    const auto       longer = RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 20. }));
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project project;
    for (const auto &[name, mesh, x] : { std::make_tuple("a.stl", RT::bracket(), 60.), std::make_tuple("b.stl", tall(), 200.) }) {
        ModelObject *object           = project.import(name, { mesh });
        object->name                  = name;
        object->volumes.front()->name = name;
        object->instances.front()->set_offset(Vec3d(x, 60., 20.));
    }
    ModelObject   *object = project.model.objects.front();
    Recut::CutCall call;
    call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(0., 0., 4.), Transform3d::Identity());
    call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    int op          = -1;
    project.cut(object, call, op);
    REQUIRE(project.model.objects.size() == 3);
    const std::string kept = GENERATE(as<std::string>{}, "a.stl", "A.STL"), old = folder.stl("a.stl", RT::bracket(), "old"), path = folder.file("p.3mf");
    ZipChanges        changes;
    changes.add["Auxiliaries/Onshape/src/" + kept] = read_file(old);
    rewrite_zip(ZipReader(save(project.model, folder.file("app.3mf"))), path, changes);

    Json data{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", Json::array() } };
    for (const char *id : { "a", "b" })
        data["links"].push_back(Json{ { "id", std::string("l_") + id }, { "mesh_file", std::string(id) + ".stl" } });
    UpdateOptions options;
    options.replacements     = { { folder.stl("b.stl", tall(26.)), {} } };
    options.old_meshes       = { { folder.stl("b.stl", tall(), "old"), {} } };
    options.extras.link_data = data.dump();
    const Json first         = update(path, options);
    INFO(first.dump(1));
    REQUIRE(first["status"] == "written");
    Json links = Json::parse(Project(path).zip().read(LinkDataEntry))["links"];
    INFO(links.dump(1));
    CHECK(links[0]["applied"]["src_entry"] == "Auxiliaries/Onshape/src/" + kept);
    CHECK(Project(path).zip().has("Auxiliaries/Onshape/src/" + kept));

    // Now the cut part, and nobody gives its old mesh.
    options                  = UpdateOptions();
    options.replacements     = { { folder.stl("a.stl", longer), {} } };
    const Json second        = update(path, options);
    INFO(second.dump(1));
    REQUIRE(second["status"] == "written");
    CHECK(second["cuts"].size() == 1);
    const Project is(path);
    CHECK_FALSE(is.zip().has("Auxiliaries/Onshape/src/" + kept));
    CHECK(is.zip().read("Auxiliaries/Onshape/src/l_a.stl") == read_file(options.replacements.front().mesh_file));
}
