// Pieces that the cut of the app made, in projects that the app wrote.
#include "app_project.hpp"
#include "cli.hpp"

#include "../changed_part_cases.hpp"

#include "onslicer/CutRefresh.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/LinkData.hpp"
#include "onslicer/Update.hpp"
#include "onslicer/Zip.hpp"

#include "libslic3r/QuadricEdgeCollapse.hpp"
#include "libslic3r/onslicer/RecutLinks.hpp"

#include <chrono>
#include <regex>

using namespace Fixtures;

namespace {

const std::string File = "part.stl";

struct Cut2
{
    bool recorded = true;
    std::string file_key = File;
    bool paint = false;
    bool dowel = true;
    Vec3d at = { 42., 25., 6. }; // in the file
    bool turned = true; // on the plate, before the cut
    bool groove    = false; // tongue and groove, without a dowel
    bool as_in_app = false; // the dialog gives a cut with connectors a number
    bool whole = false; // with a copy that is not cut
    std::string deep_paint; // of one triangle of the first piece
    double lost = 0; // mm between the cut and its connectors, as after somebody moved them by hand
};

// Cuts a bracket that lies turned on the plate, and saves the two pieces.
// Written out and not drawn: where the pieces lie decides whether their boxes overlap, and that must not depend on the compiler.
Transform3d turned(const Vec3d &axis, double angle) { return Transform3d(Eigen::AngleAxisd(angle, axis.normalized())); }

std::string make_cut_project(const Folder &folder, const std::string &name, const indexed_triangle_set &mesh, const Cut2 &how = {})
{
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project  project;
    ModelObject *object            = project.import(File, { mesh });
    object->volumes.front()->name  = File;
    project.files                  = { { how.file_key, mesh } };
    Transform3d pose               = how.turned ? turned({ 0.50977, 0.89860, -0.76517 }, 2.46246) : Transform3d::Identity();
    pose.translation()             = Vec3d(100., 90., 40.);
    object->instances.front()->set_transformation(Geometry::Transformation(pose));
    Recut::CutCall call;
    call.C          = RT::plane_at(pose.linear() * how.at, RT::without_offset(pose) * RT::rotation_to(Vec3d(1., 0.1, 0.2).normalized()));
    call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower | RT::Attr::CreateDowels;
    if (how.dowel) {
        call.connectors = { RT::connector(CutConnectorType::Dowel, call.C * Vec3d(0., 0., 0.), 1., 3., 0.1) };
        Recut::add_connector_volumes(*object, call.connectors, call.C);
    }
    Groove groove;
    if (how.groove) {
        groove.depth       = 4.f;
        groove.width       = 8.f;
        groove.flaps_angle = float(PI / 3.);
        call.groove        = &groove;
        call.rotation_m    = RT::without_offset(call.C);
        call.attributes    = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    }
    if (how.as_in_app)
        object->apply_cut_attributes(call.attributes);
    if (how.whole) {
        ModelObject *copy           = project.import(File, { mesh });
        copy->volumes.front()->name = File;
        copy->instances.front()->set_offset(Vec3d(100., 200., -bounding_box(mesh).min.z()));
    }
    int op = -1;
    project.cut(object, call, op);
    REQUIRE(project.recorded.can_refresh);
    if (how.recorded)
        REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
    if (how.paint)
        for (ModelObject *o : project.model.objects)
            for (int i = 0; i < int(o->volumes.front()->mesh().its.indices.size()); ++i)
                o->volumes.front()->supported_facets.set_triangle_from_string(i, "4");
    if (!how.deep_paint.empty())
        project.model.objects.front()->volumes.front()->seam_facets.set_triangle_from_string(0, how.deep_paint);

    for (ModelObject *o : project.model.objects)
        for (ModelVolume *v : o->volumes)
            if (v->cut_info.is_connector && how.lost != 0)
                v->translate(Vec3d(how.lost, how.lost, how.lost));
    return save(project.model, folder.file(name));
}

// Changes the side of the bracket with the boss only.
indexed_triangle_set changed_part() { return RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 20. })); }

UpdateOptions replace(const std::string &file, const std::string &part = {})
{
    UpdateOptions out;
    out.replacements.push_back({ file, part });
    return out;
}

const ModelVolume &solid_of(const Loaded &project, size_t object)
{
    for (const ModelVolume *v : project.model.objects[object]->volumes)
        if (Recut::is_solid(*v))
            return *v;
    throw Error("no solid");
}

std::vector<Vec3d> world(const Loaded &project, size_t object, double raise = 0)
{
    const ModelVolume &v = solid_of(project, object);
    std::vector<Vec3d> out = RT::mapped_vertices(v.mesh().its, project.model.objects[object]->instances.front()->get_matrix() * v.get_matrix());
    for (Vec3d &p : out)
        p.z() += raise;
    return out;
}

double volume_of(const Loaded &project, size_t object) { return std::abs(fingerprint(solid_of(project, object).mesh().its).volume); }

// Share of the points of a that are in b, too.
double kept(const std::vector<Vec3d> &a, const std::vector<Vec3d> &b)
{
    const RT::PointSet set(b);
    return double(std::count_if(a.begin(), a.end(), [&set](const Vec3d &p) { return set.distance(p) < 2e-3; })) / double(a.size());
}

// Compares with the project that the new mesh gives when it is cut from the start.
void check_pieces(const Folder &folder, const std::string &before, const std::string &after, const Json &result, const Cut2 &how = {})
{
    const Loaded was(before), is(after), fresh(make_cut_project(folder, "fresh.3mf", changed_part(), how));
    REQUIRE(is.model.objects.size() == was.model.objects.size());
    REQUIRE(is.model.objects.size() == fresh.model.objects.size());
    std::map<int, double> raised;
    const Project         project(after);
    for (const Json &o : result["objects"])
        raised[o["object_id"].get<int>()] = o["raised"][0].get<double>();
    size_t grown = 0;
    for (size_t o = 0; o < 2; ++o) {
        INFO("piece " << o);
        CHECK(volume_of(is, o) == Approx(volume_of(fresh, o)).epsilon(1e-4));
        CHECK(solid_of(is, o).mesh().its.indices.size() == solid_of(fresh, o).mesh().its.indices.size());
        const double raise = raised.count(project.objects()[o].id) ? raised[project.objects()[o].id] : 0.;
        CHECK(kept(world(was, o, raise), world(is, o)) > 0.9);
        grown += volume_of(is, o) > volume_of(was, o) + 1.;
        // Connectors stay where they were in relation to the piece.
        const ModelObject &a = *was.model.objects[o], &b = *is.model.objects[o];
        REQUIRE(a.volumes.size() == b.volumes.size());
        for (size_t v = 0; v < a.volumes.size(); ++v)
            if (!Recut::is_solid(*a.volumes[v])) {
                const Vec3d p = a.instances[0]->get_matrix() * (a.volumes[v]->get_matrix() * Vec3d::Zero()), q = b.instances[0]->get_matrix() * (b.volumes[v]->get_matrix() * Vec3d::Zero());
                CHECK((p + Vec3d(0, 0, raise) - q).norm() < 1e-3);
                CHECK(b.volumes[v]->cut_info.is_connector == a.volumes[v]->cut_info.is_connector);
            }
    }
    CHECK(grown == 1);
}

} // namespace

TEST_CASE("Pieces of a recorded cut are cut again", "[onslicer][cuts]")
{
    const Folder      folder;
    Cut2              how;
    how.file_key              = GENERATE(as<std::string>{}, File, "link-42");
    how.dowel                 = GENERATE(true, false);
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    const std::string mesh = folder.stl(File, changed_part());
    const auto        old  = contents(project);

    const Json shown = inspect(project, {});
    CHECK(shown["cut_record"]["readable"] == true);
    CHECK(shown["cut_record"]["files"] == Json::array({ how.file_key }));

    const std::string part = how.file_key == File ? "" : "cut:" + how.file_key;
    UpdateOptions options = replace(mesh, part);
    options.dry_run       = true;
    CHECK(update(project, options)["status"] == "planned");
    CHECK(contents(project) == old);
    options.dry_run   = false;
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"][0]["action"] == "cut");
    CHECK(result["parts"][0]["mesh_file"] == how.file_key);
    check_pieces(folder, result["backup"], project, result, how);
    CHECK_FALSE(finding(result, "connectors-unchecked"));

    // Only the pieces, the record and the new solid.
    const std::vector<std::string> touched = changed_entries(result["backup"], project);
    // The new solid takes the place of the old one.
    const auto solids = [&](char sign) { return std::count_if(touched.begin(), touched.end(), [sign](const std::string &e) { return e[0] == sign; }); };
    CHECK(solids('+') == 1);
    CHECK(solids('-') == 1);
    for (const std::string &entry : touched) {
        INFO(entry);
        CHECK((entry == "3D/3dmodel.model" || entry == "Metadata/model_settings.config" || entry.rfind("3D/Objects/", 0) == 0 || entry.rfind("+Auxiliaries/.recut/src-", 0) == 0 || entry.rfind("-Auxiliaries/.recut/src-", 0) == 0));
    }
    // Again: nothing to do. Back to the old mesh: the old pieces.
    CHECK(update(project, options)["status"] == "unchanged");
    const Json back = update(project, replace(folder.stl(File, RT::bracket(), "old"), part));
    REQUIRE(back["status"] == "written");
    const Loaded was(result["backup"].get<std::string>()), is(project);
    for (size_t o = 0; o < 2; ++o)
        CHECK(volume_of(is, o) == Approx(volume_of(was, o)).epsilon(1e-5));
}

TEST_CASE("The guid of a piece is enough to make its cut again", "[onslicer][cuts]")
{
    const Folder      folder;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket());
    const std::string mesh    = folder.stl(File, changed_part());
    UpdateOptions     options;
    const size_t      given = GENERATE(1, 2);
    for (size_t o = 0; o < given; ++o)
        options.replacements.push_back({ mesh, "guid:" + Project(project).objects()[o].parts[0].uuid });
    const Json result = update(project, options);
    REQUIRE(result["status"] == "written");
    CHECK(result["parts"].size() == 2);
    check_pieces(folder, result["backup"], project, result);
    options.replacements.front().part = "guid:gone";
    CHECK_THROWS_AS(update(project, options), Error);
}

TEST_CASE("An old mesh that is wrong, for a project that keeps the right one", "[onslicer][cuts][links]")
{
    const Folder folder;
    Cut2         how;
    how.recorded              = GENERATE(true, false);
    const std::string cut     = make_cut_project(folder, "cut.3mf", RT::bracket(), how);
    const std::string whole   = make_project(folder, "whole.3mf", { { "o", { { File, RT::bracket() } }, { place({ 50, 50, 5 }) } } });
    const std::string old     = folder.stl(File, RT::bracket(), "old"), wrong = folder.stl(File, RT::box({ 0., 0., 0. }, { 20., 31., 9. }), "wrong");
    UpdateOptions     options = replace(folder.stl(File, changed_part()));
    options.dry_run           = true;
    for (const std::string &project : { cut, whole }) {
        add_link(project, File, old);
        options.old_meshes.clear();
        CHECK(update(project, options)["status"] == "planned");
        options.old_meshes = { { wrong, {} } };
        const Json result  = update(project, options);
        INFO(result.dump(1));
        if (project == cut && how.recorded)
            CHECK(result["status"] == "planned"); // the record is enough
        else {
            CHECK(result["status"] == "refused"); // no guess which of the two files is right
            const Json *why = finding(result, project == cut ? "cut-part" : "old-mesh-differs");
            REQUIRE(why);
            CHECK((*why)["level"] == "refuse");
        }
    }
}

TEST_CASE("An old cut that the open app leaves undecided has its readings once the project is closed", "[onslicer][cuts][links]")
{
    using RT::operator-;
    const auto   bar = [](double y) { return RT::box({ -30., 0., 0. }, { 30., y, 12. }) - RT::box({ -31., 0.5 * y - 3., 8. }, { 31., 0.5 * y + 3., 13. }); };
    const Folder folder;
    Cut2         how;
    how.recorded           = false;
    how.dowel              = false;
    how.turned             = true;
    how.at                 = { 15., 10., 6. };
    const std::string open = make_cut_project(folder, "open.3mf", bar(20.), how), project = folder.file("saved.3mf"), mesh = folder.stl(File, bar(21.));
    add_link(open, File, folder.stl(File, bar(20.), "old"));
    const bool        known = GENERATE(true, false); // whether a "Reload from disk" has given the old cut a record before
    if (known) {
        LoadedProject app(open);
        Recut::Recipe recipe;
        for (ModelObject *object : app.model.objects) {
            const std::optional<Recut::Inferred> is = Recut::infer_view(object->volumes.front()->mesh().its, bar(20.));
            REQUIRE((is && is->reproduced));
            REQUIRE(Recut::adopt_piece(recipe, *object->volumes.front(), *is, File));
        }
        REQUIRE(Recut::save_recipe(app.model, recipe).ok);
        save(app.model, open);
    }

    const Recut::LinkResult app = update_in_app(open, mesh, project);
    INFO(app.message);
    CHECK(app.status == (known ? Recut::LinkStatus::Declined : Recut::LinkStatus::Refused));
    CHECK(app.code == (known ? Recut::CutReadingUndecided : Recut::CutNotRecorded));

    UpdateOptions options = replace(mesh);
    const Json    asked   = update(project, options);
    INFO(asked.dump(1));
    REQUIRE(asked["status"] == "needs-decision");
    REQUIRE(asked["decision"]["unsure"].size() == 1);
    CHECK(asked["decision"]["unsure"][0]["link"] == "l_0");
    CHECK(asked["decision"]["unsure"][0]["reasons"] == Json::array({ "cut-inferred-ambiguous" }));
    REQUIRE(asked["decision"]["unsure"][0]["readings"].size() == 2);
    CHECK(asked["decision"]["unsure"][0]["readings"][1]["selectable"] == true);
    options.readings  = { { "l_0", 2 } };
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    CHECK(finding(result, "cut-reading-chosen"));
}

TEST_CASE("An old cut with several readings is a question that lists them", "[onslicer][cuts]")
{
    using RT::operator-;
    // Turned around, it is the same bar.
    const auto   bar = [](double y) { return RT::box({ -30., 0., 0. }, { 30., y, 12. }) - RT::box({ -31., 0.5 * y - 3., 8. }, { 31., 0.5 * y + 3., 13. }); };
    const Folder folder;
    Cut2         how;
    how.recorded              = false;
    how.dowel                 = false;
    how.turned                = GENERATE(true, false);
    how.at                    = { 15., 10., 6. };
    const std::string project = make_cut_project(folder, "p.3mf", bar(20.), how);
    const auto        old     = contents(project);
    UpdateOptions     options = replace(folder.stl(File, bar(21.)));
    options.old_meshes        = { { folder.stl(File, bar(20.), "old"), {} } };

    Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    CHECK(contents(project) == old);
    CHECK(result["decision"]["about"] == "unsure");
    REQUIRE(result["decision"]["unsure"].size() == 1);
    const Json &unsure = result["decision"]["unsure"][0];
    CHECK(unsure["reasons"] == Json::array({ "cut-inferred-ambiguous" }));
    REQUIRE(unsure["readings"].size() == 2);
    CHECK(unsure["readings"][0]["n"] == 1);
    CHECK(unsure["readings"][1]["n"] == 2);
    CHECK(unsure["readings"][0]["used"] == !how.turned);
    CHECK(unsure["readings"][1]["used"] == false);
    // One of the two is the real cut. After the bar was turned on the plate nobody can tell which one.
    const Vec3d normal = Vec3d(1., 0.1, 0.2).normalized();
    std::vector<bool> real;
    for (const Json &reading : unsure["readings"]) {
        REQUIRE(reading["planes"].size() == 1);
        CHECK(reading["pieces"].size() == 2);
        CHECK(reading["text"].get<std::string>().rfind("cut at ", 0) == 0);
        const Json  &n    = reading["planes"][0]["normal"];
        const double side = Vec3d(n[0], n[1], n[2]).dot(normal);
        real.push_back(std::abs(std::abs(side) - 1.) < 1e-5 && std::abs(side * reading["planes"][0]["offset"].get<double>() - how.at.dot(normal)) < 0.01);
    }
    CHECK(real[0] != real[1]);
    CHECK((how.turned || real[0]));
    const Json offset = unsure["readings"][0]["planes"][0]["offset"], readings = unsure["readings"];

    options.policy.unsure = "skip";
    Json skipped          = update(project, options);
    REQUIRE(finding(skipped, "cut-skipped"));
    CHECK(skipped["skipped"][0]["reason"] == (how.turned ? "cut-reading-undecided" : "cut-inferred-ambiguous"));
    CHECK(contents(project) == old);

    options.policy.unsure = "apply";
    result                = update(project, options);
    INFO(result.dump(1));
    if (how.turned) {
        // No guess: the part stays, and what comes with it is done.
        CHECK(result["status"] == "unchanged");
        CHECK(result["level"] == "warn");
        CHECK(contents(project) == old);
        REQUIRE(result["skipped"].size() == 1);
        CHECK(result["skipped"][0]["reason"] == "cut-reading-undecided");
        CHECK(result["skipped"][0]["readings"] == readings);
        CHECK(finding(result, "cut-skipped")->at("reason") == "cut-reading-undecided");
        CHECK_FALSE(finding(result, "cut-inferred-ambiguous"));
        const Loaded was(project);
        options.additions = { { folder.stl("cube.stl", block({ 0, 0, 0 }, { 9, 9, 9 })), 1 } };
        result            = update(project, options);
        REQUIRE(result["status"] == "written");
        CHECK(result["skipped"].size() == 1);
        const Loaded is(project);
        REQUIRE(is.model.objects.size() == 3);
        for (size_t o = 0; o < 2; ++o)
            CHECK(world(is, o) == world(was, o));
        return;
    }
    REQUIRE(result["status"] == "written");
    CHECK(result["skipped"].empty());
    REQUIRE(finding(result, "cut-inferred-ambiguous"));
    CHECK(finding(result, "cut-inferred-ambiguous")->at("level") == "warn");
    CHECK(finding(result, "cut-inferred-ambiguous")->at("reading") == 1);
    CHECK(finding(result, "cut-inferred-ambiguous")->at("text").get<std::string>().find("It was taken as: cut at ") != std::string::npos);
    CHECK(std::abs(result["cuts"][0]["planes"][0]["offset_after"].get<double>()) == Approx(std::abs(offset.get<double>())).margin(1e-3));
    {
        const Loaded is(project);
        CHECK(volume_of(is, 0) + volume_of(is, 1) == Approx(std::abs(fingerprint(bar(21.)).volume)).epsilon(1e-4));
    }
    // It is in the record now, and nobody is asked again.
    options                 = replace(folder.stl(File, bar(22.), "next"));
    options.policy.unsure   = "ask";
    result                  = update(project, options);
    CHECK(result["status"] == "written");
    CHECK(result["cuts"][0]["readings"].empty());
}

TEST_CASE("A body that touches the cut one in its file hides no reading of an old cut", "[onslicer][cuts]")
{
    using RT::operator-;
    using RT::operator+;
    const bool twice = GENERATE(false, true), turned = GENERATE(false, true);
    INFO("cut twice " << twice << ", turned " << turned);
    // It is the same when it is turned around, so each piece fits in two ways.
    const auto bar   = RT::box({ -30., 0., 0. }, { 30., 20., 12. }) - RT::box({ -31., 7., 8. }, { 31., 13., 13. });
    const auto now   = bar + RT::box({ 10., 2., 11. }, { 16., 5., 16. });
    const auto block = [](double x) { return RT::box({ x, -10., -10. }, { x + 40., 30., 30. }); };
    const auto both  = [](indexed_triangle_set a, const indexed_triangle_set &b) {
        its_merge(a, b);
        return a;
    };

    const Folder      folder;
    const TempFolder  scratch;
    set_temporary_dir(scratch.path());
    RT::Project  project;
    ModelObject *object           = project.import(File, { bar });
    object->volumes.front()->name = File;
    object->instances.front()->set_offset(Vec3d(100., 100., 6.));
    object->instances.front()->set_rotation(Vec3d(0., 0., turned ? PI : 0.));
    const auto cut = [&project](ModelObject *o, bool along) {
        const BoundingBoxf3 box = o->instance_bounding_box(0, true);
        Recut::CutCall      call;
        call.C          = along ? RT::plane_at(Vec3d(box.center().x(), box.center().y(), box.min.z() + 5.), Transform3d::Identity()) : RT::plane_at(box.center() + Vec3d(20., 0., 0.), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int op          = -1;
        return project.cut(o, call, op);
    };
    const auto halves = cut(object, false);
    if (twice)
        for (ModelObject *half : halves)
            cut(half, true);
    REQUIRE(project.model.objects.size() == (twice ? 4 : 2));
    const std::string path = save(project.model, folder.file("p.3mf")); // without a record

    const auto readings = [&](const std::string &name, const indexed_triangle_set &before, const indexed_triangle_set &after) {
        UpdateOptions options = replace(folder.stl(File, after, name + "-new"));
        options.old_meshes    = { { folder.stl(File, before, name + "-old"), {} } };
        options.dry_run       = true;
        const Json result     = update(path, options);
        INFO(name << " " << result.dump(1));
        CHECK(result["status"] == "needs-decision");
        const Json *decision = result.contains("decision") ? &result["decision"] : nullptr;
        return decision && decision->contains("unsure") && !(*decision)["unsure"].empty() ? (*decision)["unsure"][0]["readings"].size() : size_t(0);
    };
    const size_t alone = readings("alone", bar, now);
    CHECK(alone >= 2);
    for (const double x : { 30., -70. }) {
        const std::string at = std::to_string(int(x));
        CHECK(readings("block first " + at, both(block(x), bar), both(block(x), now)) == alone);
        CHECK(readings("block last " + at, both(bar, block(x)), both(now, block(x))) == alone);
    }
}

TEST_CASE("Somebody says how an old cut is to be read", "[onslicer][cuts]")
{
    using RT::operator-;
    const auto   bar = [](double y) { return RT::box({ -30., 0., 0. }, { 30., y, 12. }) - RT::box({ -31., 0.5 * y - 3., 8. }, { 31., 0.5 * y + 3., 13. }); };
    const Folder folder;
    Cut2         how;
    how.recorded              = false;
    how.dowel                 = false;
    how.turned                = GENERATE(true, false);
    how.at                    = { 15., 10., 6. };
    const std::string project = make_cut_project(folder, "p.3mf", bar(20.), how);
    const auto        old     = contents(project);
    // The new bar is longer at one end, so the two readings give different pieces.
    const auto    longer      = RT::box({ -30., 0., 0. }, { 34., 20., 12. }) - RT::box({ -31., 7., 8. }, { 35., 13., 13. });
    UpdateOptions options     = replace(folder.stl(File, longer));
    options.old_meshes        = { { folder.stl(File, bar(20.), "old"), {} } };
    const Json question       = update(project, options);
    REQUIRE(question["status"] == "needs-decision");
    const Json &unsure        = question["decision"]["unsure"][0];
    REQUIRE(unsure["readings"].size() == 2);
    CHECK(unsure["readings"][0]["selectable"] == true);
    CHECK(unsure["readings"][1]["selectable"] == true);
    const std::string name    = unsure[unsure["link"].is_null() ? "mesh_file" : "link"];

    for (const auto &[part, n] : { std::pair<std::string, int>{ name, 3 }, { "other", 1 } }) {
        options.readings = { { part, n } };
        CHECK_THROWS_AS(update(project, options), Error);
    }
    CHECK(contents(project) == old);

    for (const int n : { 1, 2 }) {
        const std::string out = folder.file(std::to_string(n) + ".3mf");
        options.output        = out;
        options.readings      = { { name, n } };
        const Json result     = update(project, options);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK(result["skipped"].empty());
        CHECK_FALSE(finding(result, "cut-inferred-ambiguous"));
        REQUIRE(finding(result, "cut-reading-chosen"));
        CHECK(finding(result, "cut-reading-chosen")->at("level") == "info");
        CHECK(result["cuts"][0]["readings"].empty());
        // The plane is the one that was listed under this number.
        const Json  &is = result["cuts"][0]["planes"][0], &listed = unsure["readings"][n - 1]["planes"][0];
        const double same = Vec3d(is["normal"][0], is["normal"][1], is["normal"][2]).dot(Vec3d(listed["normal"][0], listed["normal"][1], listed["normal"][2]));
        CHECK(std::abs(same) == Approx(1.).margin(1e-6));
        CHECK(is["offset_before"].get<double>() * (same > 0 ? 1. : -1.) == Approx(listed["offset"].get<double>()).margin(1e-3));
        const Loaded loaded(out);
        CHECK(volume_of(loaded, 0) + volume_of(loaded, 1) == Approx(std::abs(fingerprint(longer).volume)).epsilon(1e-4));

        // The project knows the answer, and asks no more. Then there is nothing to choose.
        UpdateOptions next = replace(folder.stl(File, bar(21.), "next"));
        next.dry_run       = true;
        const Json again   = update(out, next);
        INFO(again.dump(1));
        CHECK(again["status"] == "planned");
        CHECK(finding(again, "cut-reading-chosen"));
        next.readings = { { name, 1 } };
        CHECK_THROWS_AS(update(out, next), Error);
    }
    // They are different answers.
    const Loaded one(folder.file("1.3mf")), two(folder.file("2.3mf"));
    CHECK(std::abs(volume_of(one, 0) - volume_of(two, 0)) > 100.);
    CHECK(contents(project) == old);
}

TEST_CASE("Pieces without a record need the mesh that was cut", "[onslicer][cuts]")
{
    const Folder folder;
    Cut2         how;
    how.recorded              = false;
    how.dowel                 = GENERATE(true, false); // without one the app does not mark the pieces
    how.lost                  = how.dowel ? GENERATE(0., 4.) : 0.;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    const auto        old     = contents(project);
    UpdateOptions     options = replace(folder.stl(File, changed_part()));

    Json result = update(project, options);
    CHECK(result["status"] == "refused");
    CHECK(finding(result, "cut-part"));
    options.old_meshes = { { folder.stl(File, RT::box({ 0, 0, 0 }, { 60, 40, 30 }), "wrong"), {} } };
    result             = update(project, options);
    CHECK(result["status"] == "refused");
    CHECK(finding(result, "cut-part"));
    CHECK(contents(project) == old);

    options.old_meshes = { { folder.stl(File, RT::bracket(), "old"), {} } };
    result             = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(finding(result, "cut-inferred-cut"));
    CHECK((finding(result, "connectors-unchecked") != nullptr) == (how.lost > 0));
    check_pieces(folder, result["backup"], project, result, how);
    // From now on there is a record.
    options.old_meshes.clear();
    result = update(project, options);
    CHECK(result["status"] == "unchanged");
    CHECK_FALSE(finding(result, "connectors-unchecked"));
    result = update(project, replace(folder.stl(File, RT::bracket(), "old")));
    CHECK(result["status"] == "written");
    CHECK((*finding(result, "cut-inferred-cut"))["level"] == "info"); // said once
    CHECK((finding(result, "connectors-unchecked") != nullptr) == (how.lost > 0));
}

TEST_CASE("A piece of a cut gets no uuid with the whole part of its link", "[onslicer][cuts][links]")
{
    const Folder folder;
    Cut2         how;
    how.recorded = how.dowel  = false;
    how.whole                 = true;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    add_link(project, File, folder.stl(File, RT::bracket(), "old"));
    ZipChanges changes; // as an app writes it that does not know the uuids of parts yet
    changes.replace[ModelSettingsEntry] = std::regex_replace(Project(project).config_text(), std::regex(" uuid=\"[^\"]*\""), "");
    const std::string ready             = folder.file("q.3mf");
    rewrite_zip(ZipReader(project), ready, changes);
    const Project was(ready);
    std::string   whole;
    for (const Object &o : was.objects())
        if (o.name == File)
            whole = "part:" + std::to_string(o.id) + "/0";
    REQUIRE_FALSE(whole.empty());

    const Json result = update(ready, replace(folder.stl(File, changed_part()), whole));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const Project now(ready);
    Json          guids = Json::array();
    for (const Object &o : now.objects()) {
        INFO(o.name);
        CHECK(o.parts.at(0).uuid.empty() == (o.name != File));
        if (o.name == File)
            guids.push_back(o.parts.at(0).uuid);
    }
    Json links = Json::parse(now.zip().read(LinkDataEntry));
    CHECK(links["links"][0]["bind"]["guids"] == guids);
}

TEST_CASE("A simplified or converted half of a cut without a record is refused, and nothing is written", "[onslicer][cuts][links]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    // As "Simplify model" does it, to a quarter of the triangles.
    const auto simplify = [](ModelVolume &volume) {
        indexed_triangle_set its       = volume.mesh().its;
        const size_t         triangles = its.indices.size();
        const double         size      = fingerprint(its).volume;
        its_quadric_edge_collapse(its, uint32_t(triangles / 4));
        REQUIRE(its.indices.size() < triangles / 2);
        REQUIRE(std::abs(fingerprint(its).volume - size) > 1.); // mm3
        volume.set_mesh(std::move(its));
        volume.calculate_convex_hull();
        volume.get_object()->invalidate_bounding_box();
    };
    // The cut goes through the axis of the post, so that both halves have a part of it.
    const auto post = [](double height) { return RT::operator+(RT::box({ 0., 0., 0. }, { 60., 40., 10. }), RT::moved(its_make_cylinder(12., height, PI / 36.), Vec3d(20., 18., 5.))); };
    const auto mesh = post(40.);

    RT::Project  project;
    ModelObject *object           = project.import(File, { mesh });
    object->volumes.front()->name = File;
    object->instances.front()->set_offset(Vec3d(100., 90., 30.));
    const std::string what = GENERATE(as<std::string>(), "nothing", "half", "part", "inches", "meters"); // the last three before the cut
    INFO("changed: " << what);
    if (what == "part")
        simplify(*object->volumes.front());
    if (what == "inches" || what == "meters") {
        if (what == "inches")
            object->volumes.front()->convert_from_imperial_units();
        else
            object->volumes.front()->convert_from_meters();
        object->invalidate_bounding_box();
    }
    Recut::CutCall call;
    call.C          = RT::plane_at(object->instance_bounding_box(0, true).center() - Vec3d(10., 0., 0.), RT::rotation_to(Vec3d::UnitX()));
    call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    int        op     = -1;
    const auto halves = project.cut(object, call, op);
    REQUIRE(halves.size() == 2);
    const size_t half = GENERATE(0, 1);
    if (what == "half")
        simplify(*halves[half]->volumes.front());
    const std::string path = save(project.model, folder.file("p.3mf"));
    add_link(path, File, folder.stl(File, mesh, "old"));

    // By the simplified half alone, by both, and by name.
    const std::string now = folder.stl(File, post(44.));
    const Project     was(path);
    REQUIRE(was.objects().size() == 2);
    const std::string simplified = "guid:" + was.objects()[half].parts.at(0).uuid, other = "guid:" + was.objects()[1 - half].parts.at(0).uuid;
    UpdateOptions     options    = replace(now);
    const int         named      = GENERATE(0, 1, 2);
    INFO("half " << half << ", named " << named);
    if (named > 0)
        options.replacements = { { now, simplified } };
    if (named > 1)
        options.replacements.push_back({ now, other });
    options.policy.apply("unsure", GENERATE("ask", "skip", "apply"));
    options.backup_folder = folder.file("backups");
    const auto before = contents(path);
    const Json result = update(path, options);
    INFO(result.dump(1));
    const Json *reason = finding(result, "cut-part");
    if (what == "nothing") {
        CHECK_FALSE(reason);
        CHECK(result["status"] == "written");
        return;
    }
    CHECK(result["status"] == "refused");
    REQUIRE(reason);
    CHECK((*reason)["level"] == "refuse");
    CHECK(contents(path) == before);
    CHECK_FALSE(boost::filesystem::exists(options.backup_folder));
}

TEST_CASE("Links know the pieces that were cut from their mesh", "[onslicer][cuts]")
{
    // The name in the record is the id of the link, or the name of the mesh file.
    const Folder folder;
    Cut2         how;
    how.file_key              = GENERATE(as<std::string>{}, File, "l_a");
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    UpdateOptions     options = replace(folder.stl(File, changed_part()));
    options.extras.link_data  = Json{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", { { { "id", "l_a" }, { "mesh_file", File } } } } }.dump();
    const Json result         = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    const Project is(project);
    const Json    link = Json::parse(is.zip().read(LinkDataEntry))["links"][0];
    REQUIRE(link["bind"]["pieces"].size() == 2);
    for (size_t o = 0; o < 2; ++o)
        CHECK(link["bind"]["pieces"][o]["guid"] == is.objects()[o].parts[0].uuid);
    CHECK(link["bind"]["guids"].empty());
    CHECK(link["applied"]["src_entry"] == "Auxiliaries/Onshape/src/l_a.stl");
    CHECK(is.metadata("OnslicerProjectId") == "p_1");
}

TEST_CASE("The app still knows the pieces of a link after it has cut them again", "[onslicer][cuts][links]")
{
    // An old cut of the app that this tool gave a record, under the id of the link. Every cut in the app gives new guids.
    const Folder folder;
    Cut2         how;
    how.recorded              = false;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    UpdateOptions     options = replace(folder.stl(File, changed_part()));
    options.old_meshes        = { { folder.stl(File, RT::bracket(), "old"), {} } };
    options.extras.link_data  = Json{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", { { { "id", "l_a" }, { "mesh_file", File } } } } }.dump();
    REQUIRE(update(project, options)["status"] == "written");

    const LoadedProject loaded(project);
    const std::string   links = Project(project).zip().read(LinkDataEntry);
    const TempFolder    scratch;
    set_temporary_dir(scratch.path());
    RT::Project app;
    app.model = loaded.model;
    REQUIRE(Recut::load_recipe(app.model, app.recipe) != Recut::LoadStatus::Unreadable);
    REQUIRE(Recut::find_link(app.model, app.recipe.journal, links, "l_a").size() == 2);
    app.files                = { { app.recipe.journal.solids.front().file, changed_part() } };
    const size_t        again = GENERATE(1, 2);
    std::vector<ModelObject *> objects(app.model.objects.begin(), app.model.objects.begin() + again);
    for (ModelObject *object : objects) {
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int op          = -1;
        app.cut(object, call, op);
        REQUIRE(app.recorded.can_refresh);
    }
    REQUIRE(app.model.objects.size() == 2 + again);
    CHECK(Recut::find_link(app.model, app.recipe.journal, links, "l_a").size() == 2 + again);

    // And so does this tool, with what the app saves then. In older versions the app lost the link when all pieces were cut
    // again, and an update of the closed project was the way around.
    REQUIRE(Recut::save_recipe(app.model, app.recipe).ok);
    ZipChanges changes;
    changes.add[LinkDataEntry] = links;
    rewrite_zip(ZipReader(save(app.model, folder.file("cut.3mf"))), folder.file("again.3mf"), changes);
    const Json result = update(folder.file("again.3mf"), replace(folder.stl(File, RT::bracket())));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(Json::parse(Project(folder.file("again.3mf")).zip().read(LinkDataEntry))["links"][0]["bind"]["pieces"].size() == 2 + again);
    // All pieces together are the new part.
    const Loaded now(folder.file("again.3mf"));
    REQUIRE(now.model.objects.size() == 2 + again);
    double volume = 0;
    for (size_t o = 0; o < now.model.objects.size(); ++o)
        volume += volume_of(now, o);
    CHECK(volume == Approx(std::abs(fingerprint(RT::bracket()).volume)).epsilon(1e-4));
    CHECK(volume != Approx(std::abs(fingerprint(changed_part()).volume)).epsilon(1e-3));
}

TEST_CASE("A piece without any mark is found when the old mesh is given", "[onslicer][cuts]")
{
    // What the app leaves when only one side is kept.
    const Folder folder;
    Cut2         how;
    how.recorded = how.dowel  = false;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    ZipChanges        changes;
    std::string       config = contents(project).at("Metadata/model_settings.config");
    for (const std::string suffix : { "_A", "_B" })
        config.replace(config.find(File + suffix), File.size() + 2, File);
    changes.replace["Metadata/model_settings.config"] = config;
    const std::string bare                            = folder.file("bare.3mf");
    rewrite_zip(ZipReader(project), bare, changes);

    UpdateOptions options = replace(folder.stl(File, changed_part()));
    options.old_meshes    = { { folder.stl(File, RT::box({ 0, 0, 0 }, { 60, 40, 30 }), "wrong"), {} } };
    const Json refused    = update(bare, options);
    CHECK(refused["status"] == "refused");
    CHECK(finding(refused, "old-mesh-differs"));
    options.old_meshes = { { folder.stl(File, RT::bracket(), "old"), {} } };
    const Json result  = update(bare, options);
    REQUIRE(result["status"] == "written");
    check_pieces(folder, result["backup"], bare, result, how);
}

TEST_CASE("A cut that can not be made again changes nothing", "[onslicer][cuts]")
{
    const Folder      folder;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket());
    const auto        old     = contents(project);

    Json result = update(project, replace(folder.stl(File, RT::make_shape(1))));
    CHECK(result["status"] == "refused");
    CHECK(finding(result, "cut-another-part"));

    // One piece needs the whole file. Two files for one cut make no sense.
    UpdateOptions two = replace(folder.stl(File, changed_part()));
    two.replacements.push_back({ folder.stl(File, RT::bracket(), "old"), "cut:" + File });
    CHECK_THROWS_WITH(update(project, two), Catch::Contains("two mesh files"));
    CHECK_THROWS_WITH(update(project, replace(folder.stl(File, changed_part()), "cut:other.stl")), Catch::Contains("no recorded cut"));

    UpdateOptions strict = replace(folder.stl(File, changed_part()));
    strict.policy.apply("cut_section_overlap", "2"); // nothing is that good
    strict.policy.apply("levels.cut-section-changed", "refuse");
    result = update(project, strict);
    CHECK(result["status"] == "refused");
    REQUIRE(finding(result, "cut-section-changed"));
    CHECK((*finding(result, "cut-section-changed"))["level"] == "refuse");
    UpdateOptions surface = replace(folder.stl(File, changed_part()));
    surface.policy.apply("cut_surface_change", "0"); // any change is too much
    surface.policy.apply("levels.cut-surface-changed", "refuse");
    result = update(project, surface);
    CHECK(result["status"] == "refused");
    REQUIRE(finding(result, "cut-surface-changed"));
    CHECK((*finding(result, "cut-surface-changed"))["value"].get<double>() > 0);
    surface.policy.apply("cut_surface_distance", "1000"); // nothing moved that far
    surface.dry_run = true;
    CHECK_FALSE(finding(update(project, surface), "cut-surface-changed"));
    CHECK_THROWS_WITH(strict.policy.apply("levels.cut-piece-empty", "warn"), Catch::Contains("has to stay"));
    CHECK(contents(project) == old);

    // A record from a newer version.
    ZipChanges  changes;
    std::string root = old.at("3D/3dmodel.model");
    const size_t begin = root.find('>', root.find("name=\"OnslicerRecut\"")) + 1;
    root.replace(begin, root.find("</metadata>", begin) - begin, "{&quot;schema&quot;:99}");
    changes.replace["3D/3dmodel.model"] = root;
    const std::string newer             = folder.file("newer.3mf");
    rewrite_zip(ZipReader(project), newer, changes);
    result = update(newer, replace(folder.stl(File, changed_part())));
    CHECK(result["status"] == "refused");
    CHECK(finding(result, "cut-record-unreadable"));
}

TEST_CASE("A cut part that was moved inside its file is a question", "[onslicer][cuts]")
{
    const Folder      folder;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket());
    const auto        old     = contents(project);
    const Vec3d       by(15, 0, 0);
    auto              moved   = changed_part();
    its_transform(moved, Transform3d(Eigen::Translation3d(by)));
    UpdateOptions options    = replace(folder.stl(File, moved));
    options.extras.link_data = Json{ { "schema", "onslicer.link/1" }, { "links", { { { "id", "l_a" }, { "mesh_file", File } } } } }.dump();
    const Json result        = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    CHECK(contents(project) == old);
    const Json &decision = result["decision"];
    REQUIRE(decision["moved"].size() == 1);
    CHECK(decision["moved"][0]["link"] == "l_a");
    CHECK(decision["moved"][0]["cut"] == true);
    CHECK(decision["moved"][0]["parts"].size() == 2);
    CHECK(std::abs(decision["moved"][0]["by"][0].get<double>() - by.x()) < 0.01);

    double volumes[2];
    const std::string choices[2] = { "stay", "follow" };
    for (int i : { 0, 1 }) {
        UpdateOptions answer = options;
        answer.policy.moved  = choices[i];
        answer.output        = folder.file(choices[i] + ".3mf");
        CHECK(decision["choices"][choices[i]]["status"] == "planned");
        REQUIRE(update(project, answer)["status"] == "written");
        volumes[i] = volume_of(Loaded(answer.output), 0);
    }
    // When one answer is refused, the other one is still offered. When both are, there is no question.
    options.policy.apply("levels.cut-volume-changed", "refuse");
    const Json one = update(project, options);
    REQUIRE(one["status"] == "needs-decision");
    CHECK(one["decision"]["choices"]["stay"]["status"] == "refused");
    CHECK(one["decision"]["choices"]["follow"]["status"] == "planned");
    options.policy.apply("volume_change", "0");
    const Json none = update(project, options);
    CHECK(none["status"] == "refused");
    CHECK(none["level"] == "refuse");
    CHECK(none.count("decision") == 0);
    CHECK(finding(none, "cut-volume-changed"));
    CHECK(contents(project) == old);

    // Only the cut that followed gives the pieces of the part that was not moved.
    const double same = volume_of(Loaded(make_cut_project(folder, "fresh.3mf", changed_part())), 0);
    CHECK(volumes[1] == Approx(same).epsilon(1e-3));
    CHECK(std::abs(volumes[0] - same) > 0.05 * same);
}

namespace {

// A block around the cut plane of make_cut_project().
indexed_triangle_set cut_block(double x = 60, double y = 40, double z = 20) { return RT::box({ 10., 5., 0. }, { 10. + x, 5. + y, z }); }

} // namespace

TEST_CASE("A clear edit of a cut part that is known by guid is no question", "[onslicer][cuts]")
{
    const Folder      folder;
    Cut2              how;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", cut_block(), how);
    const std::string guid    = "guid:" + Project(project).objects()[0].parts[0].uuid;
    // Thicker, longer, and with a hole. By the share of the surface that stayed some of them look like another part.
    const auto        hole    = its_make_cylinder(4., 40., PI / 18.);
    const auto        edit    = GENERATE_COPY(values<indexed_triangle_set>({ cut_block(60, 40, 22), cut_block(60, 48, 20), cut_block(66, 44, 22), RT::operator-(cut_block(), RT::moved(hole, Vec3d(20., 15., -5.))) }));
    const Json        result  = update(project, replace(folder.stl(File, edit), guid));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    REQUIRE(result["cuts"].size() == 1);
    CHECK(result["cuts"][0]["reasons"].empty());
    CHECK(result["cuts"][0]["parts"].size() == 2);
    CHECK(volume_of(Loaded(project), 0) + volume_of(Loaded(project), 1) == Approx(std::abs(fingerprint(edit).volume)).epsilon(1e-3));
}

TEST_CASE("A cut part that changed very much is a question", "[onslicer][cuts]")
{
    const Folder      folder;
    Cut2              how;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", cut_block(), how);
    const std::string guid    = "guid:" + Project(project).objects()[0].parts[0].uuid;
    // Also a whole part, which nobody has to ask about.
    UpdateOptions add;
    add.additions        = { { folder.stl("cube.stl", block({ 0, 0, 0 }, { 20, 20, 20 })), 1 } };
    add.extras.link_data = links_of({ File, "cube.stl" }, "e:old");
    REQUIRE(update(project, add)["status"] == "written");
    const Project     before(project);
    const auto        old  = contents(project);
    const Loaded      was(project);

    auto twice = cut_block();
    for (stl_vertex &v : twice.vertices)
        v *= 2.f;
    const std::string big = folder.stl(File, twice);
    CHECK(update(project, replace(big))["status"] == "refused"); // the name alone may be a coincidence

    UpdateOptions options    = replace(big, guid);
    options.extras.link_data = links_of({ File, "cube.stl" }, "e:new");
    options.replacements.push_back({ folder.stl("cube.stl", block({ 0, 0, 0 }, { 40, 40, 40 })), "guid:" + before.objects()[2].parts[0].uuid });
    const Json result = update(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    CHECK(contents(project) == old);
    const Json &decision = result["decision"];
    CHECK(decision["about"] == "unsure");
    CHECK(decision["option"] == "--when-unsure");
    CHECK(decision["choices"]["apply"]["status"] == "planned");
    CHECK(decision["choices"]["skip"]["status"] == "planned");
    REQUIRE(decision["unsure"].size() == 1);
    const Json &unsure = decision["unsure"][0];
    CHECK(unsure["link"] == "l_0");
    CHECK(unsure["mesh_file"] == File);
    CHECK(unsure["reasons"] == Json::array({ "cut-large-change" }));
    CHECK(unsure["parts"].size() == 2);
    CHECK(unsure["size_before"][0].get<double>() == Approx(60.));
    CHECK(unsure["size_after"][0].get<double>() == Approx(120.));
    CHECK(unsure["stayed"].get<double>() < 0.7);
    REQUIRE(unsure["planes"].size() >= 1);
    for (const Json &plane : unsure["planes"]) {
        CHECK(plane["offset_before"].get<double>() == Approx(plane["offset_after"].get<double>()));
        for (const char *range : { "range_before", "range_after" }) {
            CHECK(plane[range][0].get<double>() < plane["offset_before"].get<double>());
            CHECK(plane[range][1].get<double>() > plane["offset_before"].get<double>());
        }
    }

    const bool apply      = GENERATE(true, false);
    options.policy.unsure = apply ? "apply" : "skip";
    const Json answered   = update(project, options);
    INFO(answered.dump(1));
    REQUIRE(answered["status"] == "written");
    CHECK(answered["level"] == "warn");
    CHECK(answered.count("decision") == 0);
    CHECK((finding(answered, "cut-large-change") != nullptr) == apply);
    CHECK((finding(answered, "cut-skipped") != nullptr) == !apply);
    CHECK(finding(answered, "different-part")); // the cube, which is replaced in both cases
    const Loaded is(project);
    CHECK(volume_of(is, 2) == Approx(64000.));
    const double pieces = volume_of(is, 0) + volume_of(is, 1);
    CHECK(pieces == Approx(apply ? 8 * 48000. : 48000.).epsilon(1e-3));
    const Json links = Json::parse(contents(project).at(LinkDataEntry))["links"];
    CHECK(links[0]["applied"]["sig"] == (apply ? "e:new" : "e:old"));
    CHECK(links[1]["applied"]["sig"] == "e:new");
    if (apply)
        CHECK(answered["skipped"].empty());
    else {
        CHECK(answered["skipped"] == Json::array({ Json{ { "link", "l_0" }, { "mesh_file", File }, { "reason", "cut-large-change" }, { "readings", Json::array() }, { "replaced", Json::array() } } }));
        CHECK(answered["cuts"].empty());
        CHECK(world(is, 0) == world(was, 0));
    }
}

TEST_CASE("The tool asks about the same changes as the app", "[onslicer][cuts]")
{
    // The exit code and all that is shown as a warning or a question.
    using Codes = std::set<std::string>;
    const auto shown = [](const Json &result) {
        Codes out;
        for (const Json &f : result["findings"])
            if (f["level"] != "info")
                out.insert(f["code"].get<std::string>());
        return out;
    };
    // How far the boxes of the two pieces reach into each other, in mm. Below zero it is the gap.
    const auto depth = [](const std::string &project) {
        const Loaded        is(project);
        const BoundingBoxf3 a = is.model.objects[0]->instance_bounding_box(0), b = is.model.objects[1]->instance_bounding_box(0);
        return std::min(std::min(a.max.x(), b.max.x()) - std::max(a.min.x(), b.min.x()), std::min(a.max.y(), b.max.y()) - std::max(a.min.y(), b.min.y()));
    };
    for (const ChangedPart::Case &c : ChangedPart::cases())
        for (const bool is_cut : { false, true }) {
            INFO(c.name << (is_cut ? ", cut" : ""));
            const Folder folder;
            Cut2         how;
            how.dowel                 = false;
            how.at                    = c.cut;
            const std::string project = is_cut ? make_cut_project(folder, "p.3mf", c.before, how) : make_project(folder, "p.3mf", { { "part", { { File, c.before } }, { on_bed(c.before, place({ 60, 60, 0 })) } } });
            const double      depth_before = is_cut ? depth(project) : 0.;
            const std::string guid    = "guid:" + Project(project).objects()[0].parts[0].uuid + "=";
            std::vector<std::string> args{ "update", project, "--part", guid + folder.stl(File, c.after) };
            if (!is_cut)
                args.insert(args.end(), { "--old-part", guid + folder.stl(File, c.before, "old") });
            Run                result   = run(args, folder);
            const Recut::Level expected = is_cut ? c.pieces : c.uncut;
            UNSCOPED_INFO(result.json.dump(1));
            if (expected == Recut::Level::Silent) {
                CHECK(result.code == 0);
                CHECK(result.json["level"] == "silent");
                CHECK(shown(result.json) == Codes{});
            } else if (expected == Recut::Level::Warn) {
                CHECK(result.code == 6);
                CHECK(shown(result.json) == Codes{ "different-part", "volume-changed" });
            } else {
                CHECK(result.code == 4);
                CHECK(shown(result.json) == Codes{ "cut-large-change" });
                args.insert(args.end(), { "--when-unsure", "apply" });
                result = run(args, folder);
                CHECK(result.code == 6);
                CHECK(shown(result.json) == Codes{ "cut-large-change", "cut-section-changed", "cut-volume-changed" });
            }
            REQUIRE(result.json["status"] == "written");
            if (is_cut) {
                // The finding `overlap` is there when this passes the limit with the update. No case may come near it.
                const double depth_after = depth(project);
                printf("overlap of the two pieces: %8.4f mm before, %8.4f mm after, limit 0.01 mm: %s\n", depth_before, depth_after, c.name);
                CHECK(std::abs(depth_before - 0.01) > 1.);
                CHECK(std::abs(depth_after - 0.01) > 1.);
            }
            const Loaded is(project);
            CHECK(volume_of(is, 0) + (is_cut ? volume_of(is, 1) : 0.) == Approx(std::abs(fingerprint(c.after).volume)).epsilon(2e-3));
        }
}

TEST_CASE("Three updates of a cut part leave one mesh file", "[onslicer][cuts]")
{
    const Folder      folder;
    const std::string project = folder.file("cut.3mf");
    write_file(project, read_file(std::string(ONSLICER_SAMPLE_DIR) + "/cut.3mf"));
    for (const double height : { 21., 22., 23. }) {
        const std::string stl    = folder.stl(File, cut_block(60, 40, height));
        const Json        result = update(project, replace(stl, "guid:" + Project(project).objects()[0].parts[0].uuid));
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        std::vector<std::string> linked, recorded;
        const Json               shown = inspect(project, {});
        for (const Json &a : shown["auxiliaries"]) {
            const std::string name = a["name"];
            if (name.rfind("Auxiliaries/Onshape/src/", 0) == 0)
                linked.push_back(name);
            if (name.rfind("Auxiliaries/.recut/", 0) == 0)
                recorded.push_back(name);
        }
        REQUIRE(linked == std::vector<std::string>{ "Auxiliaries/Onshape/src/l_0.stl" });
        CHECK(recorded.size() == 1); // the solid that was cut
        CHECK(Project(project).zip().read(linked.front()) == read_file(stl));
    }
}

TEST_CASE("An old cut with a groove is refused, and nothing is written", "[onslicer][cuts][links]")
{
    // The pieces are not made by flat planes, so the cut cannot be read off them.
    const Folder folder;
    Cut2         how;
    how.recorded = false;
    how.dowel    = false;
    how.groove = how.as_in_app = true;
    how.turned                = GENERATE(true, false);
    how.at                    = { 42., 25., 12. };
    const auto        mesh    = cut_block(60, 40, 24);
    const std::string project = make_cut_project(folder, "p.3mf", mesh, how), old_file = folder.stl(File, mesh, "old");
    const bool        linked  = GENERATE(true, false);
    if (linked)
        add_link(project, File, old_file);
    const Project before(project);
    REQUIRE(before.objects().size() == 2);
    UpdateOptions options;
    for (const Object &o : before.objects()) {
        CHECK(o.is_cut());
        REQUIRE(o.parts.size() == 1);
        options.replacements.push_back({ folder.stl(File, cut_block(60, 40, 26)), "guid:" + o.parts[0].uuid });
    }
    options.old_meshes = { { old_file, {} } };
    options.policy.apply("unsure", GENERATE("ask", "apply", "skip"));
    const auto old    = contents(project);
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    const Json *reason = finding(result, "cut-part");
    REQUIRE(reason);
    CHECK((*reason)["level"] == "refuse");
    CHECK(contents(project) == old);
}

TEST_CASE("Whether a cut plate moved or got thicker on both sides is a question", "[onslicer][cuts]")
{
    // The cut stays at its place in the part or in the file, and nobody else can know which. Without a cut it makes no difference.
    const float  height = GENERATE(20.f, 10.f, 6.5f, 4.f);
    const Folder folder;
    Cut2         how;
    how.dowel = false;
    how.at    = { 15., 10., height / 2. };
    const auto        plate   = [height](float more) { return RT::box({ 0., 0., -more }, { 60., 40., height + more }); };
    const std::string project = make_cut_project(folder, "p.3mf", plate(0.f), how);
    const std::string hash    = sha256(read_file(project));
    UpdateOptions     options = replace(folder.stl(File, plate(1.f)));
    INFO("height " << height);
    const Json asked = update(project, options);
    INFO(asked.dump(1));
    REQUIRE(asked["status"] == "needs-decision");
    CHECK(asked["decision"]["about"] == "moved");
    CHECK(sha256(read_file(project)) == hash);
    options.policy.apply("moved", GENERATE("stay", "follow"));
    options.policy.apply("unsure", "apply");
    const Json done = update(project, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written");
}

TEST_CASE("The changed surface of a stretched part is no warning", "[onslicer][cuts]")
{
    const Folder folder;
    Cut2         how;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", cut_block(60, 40, 10), how);
    const std::string stl     = folder.stl(File, cut_block(60, 40, 11));
    const std::string guid    = "guid:" + Project(project).objects()[0].parts[0].uuid;
    UpdateOptions     options = replace(stl, guid);
    options.dry_run           = true;
    Json result               = update(project, options);
    INFO(result.dump(1));
    REQUIRE(finding(result, "cut-surface-changed"));
    CHECK((*finding(result, "cut-surface-changed"))["level"] == "info");
    CHECK((*finding(result, "cut-surface-changed"))["value"].get<double>() > 0.2);
    CHECK(result["level"] == "silent");
    // By name it may be another file, so there it is one.
    options.replacements = replace(stl).replacements;
    result               = update(project, options);
    CHECK((*finding(result, "cut-surface-changed"))["level"] == "warn");
}

// To make sample/cut.3mf and its mesh files again: set ONSLICER_KEEP to the folder and run "[.sample]".
TEST_CASE("Make the sample project with a cut", "[.sample]")
{
    const char *const keep = std::getenv("ONSLICER_KEEP");
    REQUIRE(keep);
    const std::string dir = std::string(keep) + "/";
    auto              moved = cut_block();
    its_transform(moved, Transform3d(Eigen::Translation3d(Vec3d(15, 0, 0))));
    boost::filesystem::create_directories(dir + "large");
    boost::filesystem::create_directories(dir + "moved");
    REQUIRE(its_write_stl_binary((dir + File).c_str(), "", cut_block()));
    REQUIRE(its_write_stl_binary((dir + "large/" + File).c_str(), "", cut_block(60, 40, 45)));
    REQUIRE(its_write_stl_binary((dir + "moved/" + File).c_str(), "", moved));
    const Folder folder;
    Cut2         how;
    how.file_key          = "l_0";
    UpdateOptions options = replace(dir + File, "cut:l_0");
    options.output        = dir + "cut.3mf";
    options.extras.link_data = links_of({ File }, "e:1");
    REQUIRE(update(make_cut_project(folder, "p.3mf", cut_block(), how), options)["status"] == "written");
}

// A bar that fits its old pieces in two ways, because it is the same when it is turned around. x: its length to one side.
static indexed_triangle_set sample_bar(double x = 30.)
{
    using RT::operator-;
    return RT::box({ -30., 0., 0. }, { x, 20., 12. }) - RT::box({ -31., 7., 8. }, { x + 1., 13., 13. });
}

// The same for sample/readings.3mf (turned on the plate before the cut, so nothing says which reading is right) and
// sample/readings-likely.3mf. As after a cut in the official app: the project has the link and the mesh file, but no record.
// sample/readings-dowel.3mf is like the first one, cut with a dowel, so the cut has a number, and with a copy that is not cut.
TEST_CASE("Make the sample projects with an old cut", "[.sample]")
{
    const char *const keep = std::getenv("ONSLICER_KEEP");
    REQUIRE(keep);
    const std::string dir = std::string(keep) + "/", mesh = dir + "readings/" + File;
    boost::filesystem::create_directories(dir + "readings/longer");
    REQUIRE(its_write_stl_binary(mesh.c_str(), "", sample_bar()));
    REQUIRE(its_write_stl_binary((dir + "readings/longer/" + File).c_str(), "", sample_bar(34.)));
    Json links                                    = Json::parse(links_of({ File }, "e:1"));
    links["links"][0]["applied"]["src_entry"]     = "Auxiliaries/Onshape/src/l_0.stl";
    links["links"][0]["applied"]["fp"]            = triangle_set(mesh);
    for (const std::string name : { "readings.3mf", "readings-likely.3mf", "readings-dowel.3mf" }) {
        const Folder folder;
        Cut2         how;
        how.recorded = false;
        how.dowel = how.as_in_app = how.whole = name == "readings-dowel.3mf";
        how.turned   = name != "readings-likely.3mf";
        how.at       = { 15., 10., how.dowel ? 4. : 6. };
        UpdateOptions options;
        options.output                                = dir + name;
        options.extras.link_data                      = links.dump();
        options.extras.auxiliaries["Onshape/src/l_0.stl"] = read_file(mesh);
        REQUIRE(update(make_cut_project(folder, "p.3mf", sample_bar(), how), options)["status"] == "written");
    }
}

// Projects and mesh files for a comparison of onslicer-cli on two computers: set ONSLICER_KEEP to a folder and run "[.kit]".
TEST_CASE("Make cut projects", "[.kit]")
{
    const char *const keep = std::getenv("ONSLICER_KEEP");
    REQUIRE(keep);
    const std::string dir = std::string(keep) + "/";
    write_file(dir + "cut-old.stl", read_file(Folder().stl(File, RT::bracket())));
    write_file(dir + "cut-changed.stl", read_file(Folder().stl(File, changed_part())));
    for (const std::string name : { "cut-turned", "cut-flat", "cut-not-recorded", "cut-painted", "cut-no-dowel" }) {
        const Folder folder;
        Cut2         how;
        how.turned   = name != "cut-flat";
        how.recorded = name != "cut-not-recorded";
        how.paint    = name == "cut-painted";
        how.dowel    = name != "cut-no-dowel";
        write_file(dir + name + ".3mf", read_file(make_cut_project(folder, "p.3mf", RT::bracket(), how)));
    }
}

TEST_CASE("The sample projects with an old cut ask how it is to be read", "[onslicer][cuts]")
{
    const bool        likely = GENERATE(false, true);
    const Folder      folder;
    const std::string project = folder.file("p.3mf"), dir = std::string(ONSLICER_SAMPLE_DIR) + "/", longer = dir + "readings/longer/" + File;
    write_file(project, read_file(dir + (likely ? "readings-likely.3mf" : "readings.3mf")));
    const Json shown = inspect(project, {});
    CHECK(shown["cut_record"].is_null());
    REQUIRE(shown["links"].size() == 1);
    for (const Json &object : shown["objects"])
        CHECK(object["parts"][0]["source"]["link"] == "l_0");
    CHECK(update(project, replace(dir + "readings/" + File))["status"] != "written"); // nothing changed

    Json result = update(project, replace(longer));
    INFO(result.dump(1));
    REQUIRE(result["status"] == "needs-decision");
    const Json unsure = result["decision"]["unsure"];
    REQUIRE(unsure.size() == 1);
    CHECK(unsure[0]["link"] == "l_0");
    REQUIRE(unsure[0]["readings"].size() == 2);
    CHECK(unsure[0]["readings"][0]["used"] == likely);
    for (const int n : { 1, 2 }) {
        UpdateOptions options = replace(longer);
        options.output        = folder.file(std::to_string(n) + ".3mf");
        options.readings      = { { "l_0", n } };
        REQUIRE(update(project, options)["status"] == "written");
        CHECK(update(options.output, replace(longer))["status"] == "unchanged");
        const std::vector<std::string> names = Project(options.output).zip().names();
        CHECK(std::count_if(names.begin(), names.end(), [](const std::string &name) { return name.rfind("Auxiliaries/.recut/", 0) == 0; }) == 1); // not the old one, too
        result = update(options.output, replace(dir + "readings/" + File)); // back, without a question
        INFO(result.dump(1));
        CHECK(result["status"] == "written");
    }
}

TEST_CASE("The sample project with an old cut with a dowel", "[onslicer][cuts][links]")
{
    const Folder      folder;
    const std::string path = folder.file("p.3mf"), dir = std::string(ONSLICER_SAMPLE_DIR) + "/";
    write_file(path, read_file(dir + "readings-dowel.3mf"));
    const Json shown = inspect(path, {});
    INFO(shown.dump(1));
    CHECK(shown["cut_record"].is_null());
    REQUIRE(shown["links"].size() == 1);
    const Project project(path);
    size_t        cut = 0;
    for (const Object &o : project.objects())
        cut += o.is_cut() && o.parts[0].name == File;
    CHECK(cut == 2);
    const Json &link = shown["links"][0];
    REQUIRE(link["parts"].size() == 1);
    REQUIRE(link["pieces"].size() == 2);
    for (const Json &piece : link["pieces"])
        for (const Json &o : shown.at("objects"))
            if (o.at("id") == piece.at("object_id")) {
                const Json &source = o.at("parts").at(piece.at("part").get<size_t>()).at("source");
                CHECK(source.at("cut_from").is_null());
                CHECK(source.at("link") == "l_0");
                --cut;
            }
    CHECK(cut == 0); // both were looked at

    const Json asked = update(path, replace(dir + "readings/longer/" + File));
    INFO(asked.dump(1));
    REQUIRE(asked["status"] == "needs-decision");
    CHECK(asked["decision"]["unsure"][0]["readings"].size() == 2);
    UpdateOptions options = replace(dir + "readings/longer/" + File);
    options.readings      = { { "l_0", 1 } };
    CHECK(update(path, options)["status"] == "written");
}

TEST_CASE("The sample project with a cut asks both questions", "[onslicer][cuts]")
{
    const Folder      folder;
    const std::string project = folder.file("cut.3mf"), dir = std::string(ONSLICER_SAMPLE_DIR) + "/";
    write_file(project, read_file(dir + "cut.3mf"));
    const std::string guid   = "guid:" + Project(project).objects()[0].parts[0].uuid;
    Json              result = update(project, replace(dir + "large/" + File, guid));
    REQUIRE(result["status"] == "needs-decision");
    CHECK(result["decision"]["about"] == "unsure");
    CHECK(result["decision"]["unsure"][0]["link"] == "l_0");
    CHECK(result["decision"]["unsure"][0]["mesh_file"] == File);
    result = update(project, replace(dir + "moved/" + File, guid));
    REQUIRE(result["status"] == "needs-decision");
    CHECK(result["decision"]["about"] == "moved");
    CHECK(update(project, replace(dir + File, guid))["status"] == "unchanged");
}

TEST_CASE("Nothing is left to do when the only part is skipped", "[onslicer][cuts]")
{
    const Folder      folder;
    Cut2              how;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", cut_block(), how);
    const auto        old     = contents(project);
    UpdateOptions     options = replace(folder.stl(File, cut_block(200, 150, 90)), "guid:" + Project(project).objects()[0].parts[0].uuid);
    options.policy.unsure     = "skip";
    const Json result         = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "unchanged");
    CHECK(result["level"] == "warn");
    CHECK(result["skipped"].size() == 1);
    CHECK(contents(project) == old);
}

TEST_CASE("The question about a move comes before the one about a doubt", "[onslicer][cuts]")
{
    const Folder      folder;
    Cut2              how;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    auto              moved   = changed_part();
    its_transform(moved, Transform3d(Eigen::Translation3d(Vec3d(15, 0, 0))));
    UpdateOptions options = replace(folder.stl(File, moved), "guid:" + Project(project).objects()[0].parts[0].uuid);
    options.policy.apply("min_fit", "1"); // everything is doubtful
    options.policy.apply("clear_change", "0");
    Json result = update(project, options);
    REQUIRE(result["status"] == "needs-decision");
    CHECK(result["decision"]["about"] == "moved");
    CHECK(result["decision"]["choices"]["follow"]["status"] == "planned");
    options.policy.moved = "follow";
    result               = update(project, options);
    REQUIRE(result["status"] == "needs-decision");
    CHECK(result["decision"]["about"] == "unsure");
    options.policy.unsure = "apply";
    CHECK(update(project, options)["status"] == "written");
}

TEST_CASE("The answer about a whole part that was moved is enough when a cut has another question", "[onslicer][cuts]")
{
    const Folder      folder;
    Cut2              how;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", cut_block(), how);
    UpdateOptions     add;
    add.additions        = { { folder.stl("cube.stl", bracket()), 1 } };
    add.extras.link_data = links_of({ File, "cube.stl" }, "e:old");
    REQUIRE(update(project, add)["status"] == "written");

    auto twice = cut_block();
    for (stl_vertex &v : twice.vertices)
        v *= 2.f;
    const Project before(project);
    UpdateOptions options = replace(folder.stl(File, twice), "guid:" + before.objects()[0].parts[0].uuid);
    options.replacements.push_back({ folder.stl("cube.stl", bracket(40, 10, Vec3f(13, 5, 7))), "guid:" + before.objects()[2].parts[0].uuid });
    if (const char *const keep = std::getenv("ONSLICER_KEEP")) { // sample/two-questions
        const std::string dir = std::string(keep) + "/two-questions/";
        boost::filesystem::create_directories(dir);
        write_file(dir + "two-questions.3mf", read_file(project));
        for (const Replacement &r : options.replacements)
            write_file(dir + boost::filesystem::path(r.mesh_file).filename().string(), read_file(r.mesh_file));
    }
    CHECK(update(project, options)["decision"]["about"] == "moved");
    options.policy.apply("moved", GENERATE("stay", "follow"));
    const Json second = update(project, options);
    INFO(second.dump(1));
    REQUIRE(second["status"] == "needs-decision");
    CHECK(second["decision"]["about"] == "unsure");
    options.policy.apply("unsure", "apply");
    CHECK(update(project, options)["status"] == "written");
}

TEST_CASE("A cut that does not meet the new part is refused", "[onslicer][cuts]")
{
    const Folder      folder;
    Cut2              how;
    how.dowel                 = false;
    const std::string project = make_cut_project(folder, "p.3mf", cut_block(), how);
    const auto        old     = contents(project);
    UpdateOptions     options = replace(folder.stl(File, cut_block(12, 40, 20)), "guid:" + Project(project).objects()[0].parts[0].uuid);
    options.policy.unsure     = GENERATE(as<std::string>{}, "ask", "apply");
    const Json result         = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(finding(result, "cut-piece-empty"));
    CHECK(contents(project) == old);
}

TEST_CASE("A part that is not found in its new file is refused in words", "[onslicer][cuts]")
{
    const Folder folder;
    Cut2         how;
    how.recorded              = false;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    const auto        old     = contents(project);
    // The file has two bodies now, and neither is like the one that was cut.
    UpdateOptions options = replace(folder.stl(File, RT::operator+(RT::box({ 300, 0, 0 }, { 330, 25, 20 }), RT::box({ 200, 0, 0 }, { 220, 20, 20 }))), "guid:" + Project(project).objects()[0].parts[0].uuid);
    options.old_meshes    = { { folder.stl(File, RT::operator+(RT::bracket(), RT::box({ 200, 0, 0 }, { 220, 20, 20 })), "old"), {} } };
    for (const char *answer : { "ask", "apply" }) {
        options.policy.unsure = answer;
        const Json result     = update(project, options);
        INFO(result.dump(1));
        CHECK(result["status"] == "refused");
        REQUIRE(finding(result, "cut-body-not-found"));
        CHECK((*finding(result, "cut-body-not-found"))["text"].get<std::string>().find("could not be matched") != std::string::npos);
        CHECK(result["cuts"][0]["size_after"].is_null());
        for (const char *other : { "cut-part", "cut-large-change" }) // about something else, or about no size at all
            CHECK_FALSE(finding(result, other));
        CHECK(contents(project) == old);
    }
    // One lost part does not have to stop the others.
    options.policy.unsure = "skip";
    const Json skipped    = update(project, options);
    INFO(skipped.dump(1));
    CHECK(skipped["status"] == "unchanged");
    REQUIRE(finding(skipped, "cut-skipped"));
    CHECK((*finding(skipped, "cut-skipped"))["reason"] == "cut-body-not-found");
    CHECK(contents(project) == old);
}

TEST_CASE("The names and the record that the findings of a cut use have the limits, too", "[onslicer][cuts]")
{
    // The same row twice, and only the second one is too long.
    const Folder      folder;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket()), config = "Metadata/model_settings.config", root = "3D/3dmodel.model";
    UpdateOptions     options = replace(folder.stl(File, RT::box({ 0., 0., 0. }, { 60., 20., 30. })));
    options.dry_run           = true;
    const auto with_second = [&](const std::string &entry, const std::string &before, const std::string &row, const std::string &end, const std::string &second) {
        ZipChanges      changes;
        const ZipReader zip(project);
        std::string     text = zip.read(entry);
        size_t          at   = 0;
        for (const std::string &next : { before, row, end }) {
            at = text.find(next, at);
            REQUIRE(at != std::string::npos);
            at += next.size();
        }
        text.insert(at, second);
        changes.replace[entry] = text;
        const std::string out = folder.file("twice.3mf");
        rewrite_zip(zip, out, changes);
        return out;
    };
    const auto named = [&](const std::string &element, size_t length) {
        const std::string row = "<metadata key=\"name\" value=\"";
        return with_second(config, element, row, "/>", row + std::string(length, 'x') + "\"/>");
    };
    const auto recorded = [&](size_t connectors) {
        Recut::Journal journal = *Recut::from_json(Project(project).metadata("OnslicerRecut"));
        journal.ops.front().connectors.resize(connectors, journal.ops.front().connectors.front());
        const std::string row = "<metadata name=\"OnslicerRecut\">", end = "</metadata>";
        return with_second(root, "", row, end, row + boost::replace_all_copy(Recut::to_json(journal), "\"", "&quot;") + end);
    };
    const Json before = update(project, options);
    INFO(before.dump(1));
    REQUIRE(before["findings"].size() > 0);
    // The dowel is an object, too, but no finding names it. The objects are in no fixed order in that file.
    const Project was(project);
    const auto    piece = std::find_if(was.objects().begin(), was.objects().end(), [](const Object &o) { return o.name == "part.stl_A"; });
    REQUIRE(piece != was.objects().end());
    const std::string object = "<object id=\"" + std::to_string(piece->id) + "\"";
    for (const std::string &element : { object, std::string("<part ") }) {
        INFO(element);
        const Json longest = update(named(element, 1024), options);
        INFO(longest["findings"].dump(1).substr(0, 4000));
        CHECK(longest["status"] == before["status"]);
        if (element == object) // that of a part is only said when its object has more of them
            CHECK(longest["findings"].dump().find(std::string(100, 'x')) != std::string::npos); // a plan says the beginning of it
        const std::string path = named(element, 1025), what = std::string("the name of ") + (element == "<part " ? "a part" : "an object") + " is too long (1025, the limit is 1024)";
        CHECK_THROWS_WITH(update(path, options), Catch::Contains(what));
        // An update can load the project before it looks at the cuts, to find the parts of a split.
        CHECK_THROWS_WITH(load_checked(path, Project(path)), Catch::Contains(what));
    }
    CHECK(update(recorded(10000), options)["status"] == before["status"]);
    const Json many = update(recorded(10001), options);
    CHECK(many["status"] == "refused");
    CHECK(finding(many, "cut-record-unreadable"));
}

TEST_CASE("Connectors that no longer fit are removed", "[onslicer][cuts]")
{
    // The second connector is near the side that goes away, and later the first one as well.
    const auto       type = GENERATE(CutConnectorType::Plug, CutConnectorType::Dowel, CutConnectorType::Snap);
    // The objects from this one on have one ear, and that is on a connector.
    const size_t     lonely = type == CutConnectorType::Dowel ? 0 : type == CutConnectorType::Snap ? 1 : 2;
    const Folder     folder;
    const TempFolder scratch;
    const auto       before = RT::box({ 0., 0., 0. }, { 60., 40., 20. });
    set_temporary_dir(scratch.path());
    RT::Project  cut;
    ModelObject *object           = cut.import(File, { before });
    object->volumes.front()->name = File;
    object->config.set("extruder", 1);
    cut.files        = { { File, before } };
    Transform3d pose = turned({ 0.34713, -0.92301, -0.54942 }, 1.10541);
    pose.translation() = Vec3d(100., 90., 40.);
    object->instances.front()->set_transformation(Geometry::Transformation(pose));
    const Transform3d to_cut = RT::without_offset(pose);
    Recut::CutCall    call;
    call.C          = RT::plane_at(to_cut * Vec3d(30., 20., 10.), to_cut * RT::rotation_to(Vec3d::UnitX()));
    call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower | RT::Attr::CreateDowels;
    call.connectors = { RT::connector(type, to_cut * Vec3d(30., 34., 10.), 3., 6., 0.1), RT::connector(type, to_cut * Vec3d(30., 10., 10.), 3., 6., 0.1) };
    for (Recut::ConnectorDef &c : call.connectors) {
        c.snap_space = 0.3;
        c.snap_bulge = 0.15;
    }
    Recut::add_connector_volumes(*object, call.connectors, call.C);
    int op = -1;
    cut.cut(object, call, op);
    REQUIRE(cut.recorded.can_refresh);
    REQUIRE(Recut::save_recipe(cut.model, cut.recipe).ok);
    for (ModelObject *o : cut.model.objects)
        for (ModelVolume *v : o->volumes)
            if (Recut::is_solid(*v))
                v->config.set("extruder", 2); // the filament of the piece, not of the object
    for (size_t o = 0; o < 2; ++o)
        for (int v = 0; v < 3; ++v)
            if (o < lonely || v == 1)
                cut.model.objects[o]->brim_points.emplace_back(Vec3f(1.f, 2.f, 10.f * float(v)), 5.f, v);
    const std::string project = save(cut.model, folder.file("p.3mf"));
    const size_t      objects = cut.model.objects.size();
    // Ears that name a part far behind the last one. They cost no time, and their number follows the parts that go.
    const size_t odd = type == CutConnectorType::Plug ? 10 : 0;
    if (odd > 0) {
        const std::string entry = "Metadata/brim_ear_points.txt", plain = folder.file("plain.3mf");
        boost::filesystem::rename(project, plain);
        const ZipReader zip(plain);
        std::string     ears = zip.read(entry);
        const size_t    line = ears.find("object_id=1|");
        REQUIRE(line != std::string::npos);
        std::string more;
        for (size_t i = 0; i < odd; ++i)
            more += " 1.000000 2.000000 3.000000 5.000000 2000000000";
        size_t end = std::min(ears.find('\n', line), ears.size());
        while (ears[end - 1] == ' ')
            --end;
        ears.insert(end, more);
        ZipChanges changes;
        changes.replace[entry] = ears;
        rewrite_zip(zip, project, changes);
    }

    const auto   narrow = RT::box({ 0., 0., 0. }, { 60., 30., 20. }), narrower = RT::box({ 0., 14., 0. }, { 60., 30., 20. });
    int          left   = 3; // parts of a piece: the solid and two connectors
    for (const auto &mesh : { narrow, narrower }) {
        INFO("parts before " << left);
        UpdateOptions options = replace(folder.stl(File, mesh));
        options.policy.moved  = "stay";
        options.policy.apply("levels.cut-another-part", "warn");
        options.policy.bed    = "leave";
        // What the engine does with the same project in memory.
        std::vector<std::vector<Vec3d>> wanted;
        {
            Loaded        reference(project);
            Recut::Recipe recipe;
            REQUIRE(Recut::load_recipe(reference.model, recipe) == Recut::LoadStatus::Loaded);
            Recut::Options how;
            how.moved_part                         = Recut::MovedPart::KeepPlane;
            how.levels[Recut::Reason::AnotherPart] = Recut::Level::Warn;
            const auto plan = Recut::plan_refresh(reference.model, recipe, { { File, mesh } }, how);
            REQUIRE(Recut::apply_refresh(reference.model, recipe, plan, how).ok);
            for (const ModelObject *o : reference.model.objects)
                for (const ModelVolume *v : o->volumes)
                    wanted.push_back(RT::mapped_vertices(v->mesh().its, o->instances.front()->get_matrix() * v->get_matrix()));
        }

        const auto began  = std::chrono::steady_clock::now();
        const Json result = update(project, options);
        REQUIRE(std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() < 5.);
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        CHECK(result["level"] == "warn");
        REQUIRE(result["dropped_connectors"].size() == 2);
        CHECK(finding(result, "cut-connector-sticks-out"));
        --left;
        const Loaded  is(project);
        const Project text(project);
        REQUIRE(is.model.objects.size() == objects); // dowels that are objects stay
        size_t at = 0;
        for (size_t o = 0; o < objects; ++o) {
            const ModelObject &now = *is.model.objects[o];
            if (o < 2) {
                CHECK(now.volumes.size() == size_t(left));
                CHECK(text.objects()[o].connectors.size() == size_t(left - 1));
                const ConfigOption *own = solid_of(is, o).config.option("extruder"), *all = now.config.option("extruder");
                CHECK((own ? own : all)->getInt() == 2);
                if (o >= lonely)
                    CHECK(now.brim_points.size() <= size_t(left - 1));
                else
                    CHECK(now.brim_points.size() == size_t(left) + (o == 0 ? odd : 0));
                for (size_t ear = 0; ear < now.brim_points.size(); ++ear)
                    CHECK((ear < size_t(left) ? now.brim_points[ear].volume_idx < left : now.brim_points[ear].volume_idx == 2000000000 - (3 - left)));
                if (const XmlElement *assemble = text.config().child("assemble"))
                    for (const XmlElement *item : assemble->all("assemble_item"))
                        if (item->attribute("volume_id") && item->value("object_id") == std::to_string(text.objects()[o].id))
                            CHECK(std::stoi(item->value("volume_id")) < left);
                for (const Connector &c : text.objects()[o].connectors)
                    CHECK(now.volumes[size_t(c.part)]->cut_info.is_connector);
            }
            for (const ModelVolume *v : now.volumes) {
                REQUIRE(at < wanted.size());
                const std::vector<Vec3d> points = RT::mapped_vertices(v->mesh().its, now.instances.front()->get_matrix() * v->get_matrix());
                CHECK(points.size() == wanted[at].size());
                CHECK(kept(points, wanted[at]) == 1.);
                ++at;
            }
        }
        CHECK(at == wanted.size());
        CHECK(update(project, options)["status"] == "unchanged");
    }
    // An object without ears has no line.
    const std::string ears = ZipReader(project).read("Metadata/brim_ear_points.txt");
    CHECK((ears.find("object_id=1|") == std::string::npos) == (lonely < 1));
    CHECK((ears.find("object_id=2|") == std::string::npos) == (lonely < 2));
    CHECK((ears == "brim_points_format_version=1\n") == (lonely < 1));
}

TEST_CASE("Paint on a piece follows the policy", "[onslicer][cuts]")
{
    const Folder folder;
    Cut2         how;
    how.paint                 = true;
    const bool        keep    = GENERATE(true, false);
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    UpdateOptions     options = replace(folder.stl(File, changed_part()));
    options.policy.apply("paint", keep ? "keep" : "drop");
    const Json result = update(project, options);
    REQUIRE(result["status"] == "written");
    CHECK(finding(result, keep ? "paint-moved" : "paint-dropped"));
    const Loaded is(project);
    for (size_t o = 0; o < 2; ++o)
        CHECK(solid_of(is, o).supported_facets.empty() == !keep);
}

TEST_CASE("Of paint on a part that moved in its file the tool says what it says of all paint", "[onslicer][cuts][paint]")
{
    const Folder folder;
    Cut2         how;
    how.paint                 = true;
    const bool        stays   = GENERATE(true, false);
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    UpdateOptions     options = replace(folder.stl(File, RT::moved(changed_part(), Vec3d(0., 0., 5.))));
    options.policy.apply("paint", "keep");
    options.policy.apply("unsure", "apply");
    options.policy.apply("moved", stays ? "stay" : "follow");
    const Json result = update(project, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "written");
    std::vector<std::string> codes;
    for (const Json &f : result["findings"])
        codes.push_back(f["code"]);
    CHECK(codes == (stays ? std::vector<std::string>{ "cut-part-moved", "cut-section-changed", "cut-section-changed", "cut-connector-sticks-out", "paint-moved", "paint-moved" } : std::vector<std::string>{ "cut-part-moved", "paint-moved", "paint-moved" }));
    CHECK(result.dump().find("may be missing") == std::string::npos); // the app says that
}

TEST_CASE("Paint on a piece that is split deeper than 64 levels is refused", "[onslicer][cuts][cli]")
{
    const Folder folder;
    Cut2         how;
    how.deep_paint            = std::string(66, '4') + std::string(65, '1');
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how), hash = sha256(read_file(project)), after = folder.stl(File, changed_part());
    const Run         keep    = run({ "update", project, "--mesh", after, "--set", "paint=keep" }, folder);
    INFO(keep.json.dump(1));
    CHECK(keep.code == 1);
    CHECK(keep.json.value("error", "").find("the paint of ") != std::string::npos);
    CHECK(keep.json.value("error", "").find("is split too deeply") != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
    CHECK_FALSE(boost::filesystem::exists(folder.file(".onslicer")));
    CHECK(run({ "update", project, "--mesh", after, "--set", "paint=drop" }, folder).json["status"] == "written");
    CHECK(solid_of(Loaded(project), 0).seam_facets.empty());
}

// ---- A cut that cannot be repeated: the copy of the part stays, the others are updated -----------

namespace {

// Copies of one linked part, one for each letter: "p" was cut by a plane, "c" by contours, "w" was not cut. "h" was cut
// by a plane, and then one half by contours. Those with a capital letter are of another linked part, with the file Other.
const std::string Other = "other.stl";

// With `two_names` the record has the first copy under the id of its link, and the others under the name of the file.
std::string make_copies(const Folder &folder, const std::string &name, const std::string &copies, bool two_names = false)
{
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::Project                project;
    std::vector<ModelObject *> objects;
    for (size_t i = 0; i < copies.size(); ++i) {
        const std::string &file   = std::isupper(copies[i]) ? Other : File;
        ModelObject       *object = project.import(file, { RT::bracket() });
        object->volumes.front()->name = object->volumes.front()->source.input_file = file;
        object->volumes.front()->ensure_part_guid();
        object->instances.front()->set_offset(Vec3d(50. + 100. * double(i % 2), 50. + 100. * double(i / 2), 30.));
        objects.push_back(object);
    }
    project.files = { { File, RT::bracket() }, { Other, RT::bracket() } };
    const auto cut = [&project](ModelObject *object, double x, bool by_contour) {
        const Vec3d    at(x, 25., 6.); // in the file
        Recut::CutCall call;
        call.C          = RT::plane_at(at, RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        Cut             tool(object, 0, call.C, call.attributes);
        ModelObjectPtrs pieces;
        for (const ModelObject *piece : tool.perform_with_plane())
            pieces.push_back(project.model.add_object(*piece));
        REQUIRE(pieces.size() == 2);
        if (by_contour) {
            call.by_contour = true;
            call.C          = RT::plane_at(at + Vec3d(2., 0., 0.), RT::rotation_to(Vec3d::UnitX())); // not where the pieces were made
        }
        REQUIRE(Recut::record_cut(project.recipe, *object, call, pieces, project.sources_of(*object)).can_refresh != by_contour);
        project.model.delete_object(object);
        return pieces;
    };
    for (size_t i = 0; i < copies.size(); ++i) {
        const int kind = std::tolower(copies[i]);
        if (kind == 'w')
            continue;
        const ModelObjectPtrs halves = cut(objects[i], 42., kind == 'c');
        if (kind == 'h')
            cut(halves[halves[0]->bounding_box().size().x() > halves[1]->bounding_box().size().x() ? 0 : 1], 20., true);
        if (two_names && i == 0)
            project.recipe.journal.solids.front().file = "l_0";
    }
    REQUIRE(Recut::save_recipe(project.model, project.recipe).ok);
    save(project.model, folder.file(name));
    add_link(folder.file(name), File, folder.stl(File, RT::bracket(), "old"));
    if (std::any_of(copies.begin(), copies.end(), [](char c) { return std::isupper(c); })) {
        std::map<std::string, std::string> entries = contents(folder.file(name));
        Json                               links   = Json::parse(entries[LinkDataEntry]);
        links["links"].push_back(Json{ { "id", "l_1" }, { "mesh_file", Other }, { "applied", { { "sig", "e:1" }, { "src_entry", "Auxiliaries/Onshape/src/l_1.stl" } } } });
        entries["Auxiliaries/Onshape/src/l_1.stl"] = entries["Auxiliaries/Onshape/src/l_0.stl"];
        entries[LinkDataEntry]                     = links.dump();
        write_zip(folder.file(name), entries);
    }
    return folder.file(name);
}

std::map<std::string, double> volumes_of(const std::string &project)
{
    const Loaded                  loaded(project);
    std::map<std::string, double> out;
    for (const ModelObject *o : loaded.model.objects)
        for (const ModelVolume *v : o->volumes)
            out[v->part_guid()] = std::abs(fingerprint(v->mesh().its).volume);
    return out;
}
// The guid of a part that is there and came from a cut by contours of this file.
std::string contour_piece(const std::string &path, const std::string &file)
{
    const Project         project(path);
    std::set<std::string> there;
    for (const Object &o : project.objects())
        for (const Part &part : o.parts)
            there.insert(part.uuid);
    const std::optional<Recut::Journal> journal = Recut::from_json(project.metadata(Recut::MetadataKey));
    REQUIRE(journal);
    for (size_t op = 0; op < journal->ops.size(); ++op)
        for (size_t i = 0; i < journal->ops[op].outputs.size(); ++i)
            if (const std::string &guid = journal->ops[op].outputs[i].guid; journal->ops[op].mode == Recut::Mode::Unsupported && there.count(guid) > 0 && journal->solids[size_t(Recut::root_solid(*journal, int(op), int(i)))].file == file)
                return guid;
    throw Error("no piece of a cut by contours");
}
size_t changed_count(const std::string &before, const std::string &after)
{
    size_t     out = 0;
    const auto was = volumes_of(before), is = volumes_of(after);
    REQUIRE(was.size() == is.size());
    for (const auto &[guid, volume] : was)
        out += std::abs(is.at(guid) - volume) > 1.;
    return out;
}

} // namespace

TEST_CASE("A copy with a cut that cannot be repeated stays and is named, and the other copy is updated, as in the app", "[onslicer][cuts][links][cli]")
{
    const Folder      folder;
    const bool        by_guid = GENERATE(false, true); // of a piece of the copy that stays
    const std::string project = make_copies(folder, "p.3mf", "pc"), before = folder.file("before.3mf"), after = folder.stl(File, changed_part());
    write_file(before, read_file(project));
    const std::string piece = contour_piece(project, File);
    const std::vector<std::string> call = by_guid ? std::vector<std::string>{ "update", project, "--part", "guid:" + piece + "=" + after } : std::vector<std::string>{ "update", project, "--mesh", after };
    const Run         first = run(call, folder);
    INFO(first.json.dump(1));
    CHECK(first.code == 6);
    REQUIRE(first.json["status"] == "written");
    CHECK(first.json["parts"].size() == 2);
    const auto is_named = [](const Json &result) {
        CHECK(std::count_if(result["findings"].begin(), result["findings"].end(), [](const Json &f) { return f["code"] == "cut-contour-cut"; }) == 1);
        const Json *named = finding(result, "cut-contour-cut");
        REQUIRE(named);
        CHECK((*named)["level"] == "warn");
        CHECK((*named)["text"] == "This copy stays as it is: it was cut by its contours, and such a cut cannot be repeated. To update it, delete its pieces, add the part again, and cut it again.");
        CHECK((*named)["file"] == File);
        CHECK((*named)["piece"].get<std::string>().find(File) == 0);
        CHECK((*named)["part"].get<std::string>().find(", ") != std::string::npos);
    };
    is_named(first.json);
    CHECK(changed_count(before, project) == 1); // the plane cuts off a side that did not change

    // The app does the same.
    const Recut::LinkResult said = update_in_app(before, after, folder.file("app.3mf"));
    INFO(said.message);
    CHECK(said.status == Recut::LinkStatus::Updated);
    CHECK(said.pieces == 2);
    REQUIRE(said.warnings.size() >= 1);
    CHECK(std::any_of(said.warnings.begin(), said.warnings.end(), [&](const std::string &w) { return w.find((*finding(first.json, "cut-contour-cut"))["text"].get<std::string>()) != std::string::npos; }));
    const auto tool = volumes_of(project), app = volumes_of(folder.file("app.3mf"));
    REQUIRE(tool.size() == app.size());
    for (const auto &[guid, volume] : tool)
        CHECK(app.at(guid) == Approx(volume));

    // With the same file there is nothing to write, and the copy is named again.
    const std::string hash = sha256(read_file(project));
    const Run         same = run(call, folder);
    INFO(same.json.dump(1));
    CHECK(same.code == 6);
    CHECK(same.json["status"] == "unchanged");
    is_named(same.json);
    CHECK(sha256(read_file(project)) == hash);
    // And the next version finds both.
    const Run next = run({ "update", project, "--mesh", folder.stl(File, RT::bracket(), "third") }, folder);
    INFO(next.json.dump(1));
    CHECK(next.json["status"] == "written");
    CHECK_FALSE(finding(next.json, "cut-contour-cut")); // it has the shape of this file
}

TEST_CASE("The tool updates the other copy as the app does when the record has the copies under two names", "[onslicer][cuts][links][cli]")
{
    const Folder      folder;
    const std::string copies = GENERATE(as<std::string>(), "cp", "pc", "hp", "cc");
    INFO(copies);
    const std::string project = make_copies(folder, "p.3mf", copies, true), before = folder.file("before.3mf"), after = folder.stl(File, changed_part());
    write_file(before, read_file(project));
    REQUIRE(read_cut_record(Project(project)).files == std::set<std::string>{ "l_0", File });
    const Run               result = run({ "update", project, "--mesh", after }, folder);
    const Recut::LinkResult said   = update_in_app(before, after, folder.file("app.3mf"));
    INFO(result.json.dump(1));
    INFO(said.message);
    const bool possible = copies != "cc";
    CHECK(said.status == (possible ? Recut::LinkStatus::Updated : Recut::LinkStatus::Refused));
    CHECK(result.code == (possible ? 6 : 3));
    CHECK(std::count_if(result.json["findings"].begin(), result.json["findings"].end(), [](const Json &f) { return f["code"] == "cut-contour-cut" && f["level"] == "warn"; }) == (possible ? 1 : 0));
    CHECK(changed_count(before, project) == (possible ? 1 : 0));
    const auto tool = volumes_of(project), app = volumes_of(folder.file("app.3mf"));
    REQUIRE(tool.size() == app.size());
    for (const auto &[guid, volume] : tool)
        CHECK(app.at(guid) == Approx(volume));
    if (possible) {
        const Run same = run({ "update", project, "--mesh", after }, folder);
        INFO(same.json.dump(1));
        CHECK(same.code == 6);
        CHECK(same.json["status"] == "unchanged");
    }
}

TEST_CASE("Without another copy a cut by contours is refused, and nothing is written", "[onslicer][cuts][links][cli]")
{
    const Folder      folder;
    const std::string copies = GENERATE(as<std::string>(), "c", "cc", "h");
    INFO(copies);
    const std::string project = make_copies(folder, "p.3mf", copies), hash = sha256(read_file(project)), after = folder.stl(File, changed_part());
    const Run         result  = run({ "update", project, "--mesh", after }, folder);
    INFO(result.json.dump(1));
    CHECK(result.code == 3);
    REQUIRE(finding(result.json, "cut-contour-cut"));
    CHECK((*finding(result.json, "cut-contour-cut"))["level"] == "refuse");
    CHECK((*finding(result.json, "cut-contour-cut"))["text"] == "This was cut by its contours, with parts moved to the other side. Such a cut cannot be repeated.");
    CHECK(sha256(read_file(project)) == hash);
    CHECK(update_in_app(project, after, folder.file("app.3mf")).status == Recut::LinkStatus::Refused);
}

TEST_CASE("A copy that was never cut is updated, and the one that was cut by contours stays, as in the app", "[onslicer][cuts][links][cli]")
{
    const Folder      folder;
    const std::string copies = GENERATE(as<std::string>(), "wc", "wh", "wwcc");
    INFO(copies);
    const long        whole   = std::count(copies.begin(), copies.end(), 'w'), stays = long(copies.size()) - whole;
    const std::string project = make_copies(folder, "p.3mf", copies), before = folder.file("before.3mf"), after = folder.stl(File, changed_part());
    write_file(before, read_file(project));
    const auto named = [](const Json &result) { return std::count_if(result["findings"].begin(), result["findings"].end(), [](const Json &f) { return f["code"] == "cut-contour-cut" && f["level"] == "warn"; }); };
    const Run  first = run({ "update", project, "--mesh", after }, folder);
    INFO(first.json.dump(1));
    CHECK(first.code == 6);
    REQUIRE(first.json["status"] == "written");
    CHECK(named(first.json) == stays);
    CHECK(changed_count(before, project) == size_t(whole));
    const Recut::LinkResult said = update_in_app(before, after, folder.file("app.3mf"));
    INFO(said.message);
    CHECK(said.status == Recut::LinkStatus::Updated);
    CHECK(said.parts == whole);
    CHECK(said.pieces == 0);
    CHECK(std::count_if(said.warnings.begin(), said.warnings.end(), [](const std::string &w) { return w.find("This copy stays as it is: ") != std::string::npos; }) == 1); // copies have the same names, and it says each line once
    const auto tool = volumes_of(project), app = volumes_of(folder.file("app.3mf"));
    REQUIRE(tool.size() == app.size());
    for (const auto &[guid, volume] : tool)
        CHECK(app.at(guid) == Approx(volume));
    // The same file again, for both.
    const std::string hash = sha256(read_file(project));
    const Run         same = run({ "update", project, "--mesh", after }, folder);
    INFO(same.json.dump(1));
    CHECK(same.code == 6);
    CHECK(same.json["status"] == "unchanged");
    CHECK(named(same.json) == stays);
    CHECK(sha256(read_file(project)) == hash);
    CHECK(update_in_app(project, after, folder.file("again.3mf")).status == Recut::LinkStatus::Unchanged);
    // And the next version.
    const Run next = run({ "update", project, "--mesh", folder.stl(File, RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 25. })), "third") }, folder);
    INFO(next.json.dump(1));
    CHECK(next.code == 6);
    CHECK(next.json["status"] == "written");
    CHECK(named(next.json) == stays);
}

TEST_CASE("Halves of an old cut stay at one version when one of them is cut by contours", "[onslicer][cuts][links][cli]")
{
    // A program without a record cut the part. An update read the cut off both halves, and each of them has a record of its own then:
    // nothing says that they are of one copy.
    const Folder folder;
    const bool   whole = GENERATE(false, true); // with a copy that was never cut
    INFO("with a whole copy " << whole);
    Cut2         how;
    how.recorded              = false;
    how.dowel                 = false;
    how.whole                 = whole;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket(), how);
    add_link(project, File, folder.stl(File, RT::bracket(), "old"));
    UpdateOptions options = replace(folder.stl(File, changed_part()));
    options.policy.apply("unsure", "apply");
    options.policy.apply("moved", "stay");
    const Json adopted = update(project, options);
    INFO(adopted.dump(1));
    REQUIRE(adopted["status"] == "written");

    const LoadedProject loaded(project);
    const std::string   links = Project(project).zip().read(LinkDataEntry);
    const TempFolder    scratch;
    set_temporary_dir(scratch.path());
    RT::Project app;
    app.model = loaded.model;
    REQUIRE(Recut::load_recipe(app.model, app.recipe) != Recut::LoadStatus::Unreadable);
    REQUIRE(std::count_if(app.recipe.journal.ops.begin(), app.recipe.journal.ops.end(), [](const Recut::Op &op) { return std::count(op.notes.begin(), op.notes.end(), Recut::Reason::InferredCut) > 0; }) == 2);
    app.files = { { app.recipe.journal.solids.front().file, changed_part() } };
    ModelObject *half = nullptr;
    for (ModelObject *object : app.model.objects)
        if (Recut::is_recorded(app.recipe.journal, *object->volumes.front()))
            half = object;
    REQUIRE(half);
    Recut::CutCall call;
    const Vec3d    middle = half->instance_bounding_box(0, true).center();
    call.C                = RT::plane_at(middle, RT::rotation_to(Vec3d::UnitX()));
    call.attributes       = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    Cut             tool(half, 0, call.C, call.attributes);
    ModelObjectPtrs pieces;
    for (const ModelObject *piece : tool.perform_with_plane())
        pieces.push_back(app.model.add_object(*piece));
    call.by_contour = true;
    call.C          = RT::plane_at(middle + Vec3d(2., 0., 0.), RT::rotation_to(Vec3d::UnitX())); // not where the pieces were made
    REQUIRE_FALSE(Recut::record_cut(app.recipe, *half, call, pieces, app.sources_of(*half)).can_refresh);
    app.model.delete_object(half);
    REQUIRE(Recut::save_recipe(app.model, app.recipe).ok);
    ZipChanges changes;
    changes.add[LinkDataEntry] = links;
    const std::string ready    = folder.file("again.3mf");
    rewrite_zip(ZipReader(save(app.model, folder.file("cut.3mf"))), ready, changes);

    const std::string hash = sha256(read_file(ready)), next = folder.stl(File, RT::operator+(RT::bracket(), RT::box({ 25., 8., 8. }, { 63., 18., 25. })), "third");
    const Run         result = run({ "update", ready, "--mesh", next }, folder);
    INFO(result.json.dump(1));
    CHECK(result.code == 3);
    CHECK(result.json["status"] == "refused");
    REQUIRE(finding(result.json, "cut-contour-cut"));
    CHECK((*finding(result.json, "cut-contour-cut"))["text"] == "This was cut by its contours, with parts moved to the other side. Such a cut cannot be repeated.");
    CHECK(sha256(read_file(ready)) == hash);
    const Recut::LinkResult said = update_in_app(ready, next, folder.file("app.3mf"));
    CHECK(said.status == Recut::LinkStatus::Refused);
    CHECK(said.code == Recut::to_string(Recut::Reason::ContourCut));
    CHECK(changed_count(ready, folder.file("app.3mf")) == 0);
}

TEST_CASE("With the same file again no piece of an old copy changes beside a cut that was not recorded, in the tool and in the app", "[onslicer][cuts][links][cli]")
{
    // One copy cut by a plane, and one with a half that was cut again by contours. An update leaves the second one.
    const Folder      folder;
    const std::string project = make_copies(folder, "p.3mf", "ph"), after = folder.stl(File, changed_part());
    REQUIRE(run({ "update", project, "--mesh", after }, folder).json["status"] == "written");

    // Then a third copy comes in, made from the file of today. The note is the one of a cut that was read off its pieces.
    const std::string   links = Project(project).zip().read(LinkDataEntry);
    LoadedProject       loaded(project);
    const TempFolder    scratch;
    set_temporary_dir(scratch.path());
    RT::Project app;
    REQUIRE(Recut::load_recipe(loaded.model, app.recipe) == Recut::LoadStatus::Loaded);
    app.model = loaded.model;
    REQUIRE(app.recipe.journal.solids.size() == 1);
    ModelObject *third = app.import(app.recipe.journal.solids.front().file, { changed_part() });
    app.files          = { { app.recipe.journal.solids.front().file, changed_part() } };
    third->volumes.front()->name = third->volumes.front()->source.input_file = File;
    third->volumes.front()->ensure_part_guid();
    third->instances.front()->set_offset(Vec3d(50., 150., 30.));
    Recut::CutCall call;
    call.C          = RT::plane_at(Vec3d(42., 25., 6.), RT::rotation_to(Vec3d::UnitX()));
    call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
    int op          = -1;
    REQUIRE(app.cut(third, call, op).size() == 2);
    REQUIRE(app.recorded.can_refresh);
    REQUIRE(app.recipe.journal.solids.size() == 1);
    app.recipe.journal.ops.back().notes.push_back(Recut::Reason::InferredCut);
    REQUIRE(Recut::save_recipe(app.model, app.recipe).ok);
    ZipChanges changes;
    changes.add[LinkDataEntry] = links;
    const std::string ready    = folder.file("again.3mf"), before = folder.file("before.3mf");
    rewrite_zip(ZipReader(save(app.model, folder.file("three.3mf"))), ready, changes);
    write_file(before, read_file(ready));
    REQUIRE(volumes_of(ready).size() == 7);

    const Run same = run({ "update", ready, "--mesh", after }, folder);
    INFO(same.json.dump(1));
    // Refused, as the pieces that have the shape already are in no plan. The app says that the part is up to date.
    // cut-part is the wrong text for those pieces, which are up to date. It is the same at 650a3c346.
    CHECK(same.code == 3);
    CHECK(same.json["status"] == "refused");
    CHECK(finding(same.json, "cut-part"));
    std::set<std::string> named;
    for (const Json &f : same.json["findings"])
        if (f["code"] == "cut-contour-cut") {
            CHECK(f["level"] == "warn");
            CHECK(f["text"].get<std::string>().find("This copy stays as it is: ") == 0);
            named.insert(f.value("part", f["piece"].get<std::string>()));
        }
    CHECK(named == std::set<std::string>{ File + "_A", File + "_B_A", File + "_B_B" });
    CHECK(sha256(read_file(ready)) == sha256(read_file(before)));
    const Recut::LinkResult said = update_in_app(before, after, folder.file("app.3mf"));
    INFO(said.message);
    CHECK(said.status == Recut::LinkStatus::Unchanged);
    CHECK(std::count_if(said.warnings.begin(), said.warnings.end(), [](const std::string &w) { return w.find("This copy stays as it is: ") != std::string::npos; }) == 3);
    CHECK(changed_count(before, folder.file("app.3mf")) == 0);
}

TEST_CASE("A whole copy counts only for the part that it is a copy of", "[onslicer][cuts][links][cli]")
{
    // The second linked part has a copy that was cut by a plane, or only one that cannot be updated.
    const Folder      folder;
    const bool        possible = GENERATE(true, false);
    const std::string project  = make_copies(folder, "p.3mf", possible ? "whP" : "wH"), hash = sha256(read_file(project));
    const Run         result   = run({ "update", project, "--mesh", folder.stl(File, changed_part()), "--mesh", folder.stl(Other, changed_part()) }, folder);
    INFO(result.json.dump(1));
    CHECK(result.code == (possible ? 6 : 3));
    CHECK(result.json["status"] == (possible ? "written" : "refused"));
    CHECK((sha256(read_file(project)) == hash) == !possible);
    // A call that names only the copy with that cut updates nothing.
    if (possible) {
        const Run alone = run({ "update", project, "--part", "guid:" + contour_piece(project, File) + "=" + folder.stl(File, RT::operator+(RT::bracket(), RT::box({ 55., 8., 8. }, { 63., 18., 25. })), "third") }, folder);
        INFO(alone.json.dump(1));
        CHECK(alone.code == 3);
        CHECK(finding(alone.json, "cut-contour-cut"));
    }
}

// To look at the result in the app: ONSLICER_KEEP=<folder> onslicer_project_tests "[.keep]"
TEST_CASE("Keep a project with a cut before and after an update", "[.keep]")
{
    const char *target = std::getenv("ONSLICER_KEEP");
    REQUIRE(target);
    const Folder      folder;
    const std::string project = make_cut_project(folder, "p.3mf", RT::bracket());
    UpdateOptions     options = replace(folder.stl(File, changed_part()));
    options.output            = std::string(target) + "/cut-after.3mf";
    REQUIRE(update(project, options)["status"] == "written");
    boost::filesystem::copy_file(project, std::string(target) + "/cut-before.3mf");
}
