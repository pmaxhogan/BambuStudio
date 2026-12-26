// Connectors next to a refreshed solid.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutRemember.hpp"

#include <cstdio>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

namespace {

struct ConnectorState { std::string object, name; ModelVolumeType type; Transform3d matrix; std::vector<Vec3d> points; };

// Connector volumes in the object frame of their piece.
std::vector<ConnectorState> connector_volumes(const std::vector<ModelObject *> &objects)
{
    std::vector<ConnectorState> out;
    for (const ModelObject *o : objects)
        for (const ModelVolume *v : o->volumes)
            if (!is_solid(*v))
                out.push_back({ o->name, v->name, v->type(), v->get_matrix(), mapped_vertices(v->mesh().its, v->get_matrix()) });
    return out;
}

double difference(const std::vector<ConnectorState> &a, const std::vector<ConnectorState> &b)
{
    if (a.size() != b.size())
        return 1e9;
    double dev = 0.;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].object != b[i].object || a[i].name != b[i].name || a[i].type != b[i].type || a[i].points.size() != b[i].points.size())
            return 1e9;
        for (size_t k = 0; k < a[i].points.size(); ++k)
            dev = std::max(dev, (a[i].points[k] - b[i].points[k]).norm());
    }
    return dev;
}

} // namespace

TEST_CASE("Connectors stay in place when the solid next to them is refreshed", "[recut][connectors]")
{
    const indexed_triangle_set old_mesh = box({ 0., 0., 0. }, { 60., 40., 20. });
    const indexed_triangle_set new_mesh = box({ 0., -3., 0. }, { 66., 40., 23. }) + box({ 50., 30., 10. }, { 58., 38., 30. });
    double regenerated = 0., regenerated_new = 0., moved_by_view = 0., off_axis = 0., solid_dev = 0.;
    int    volumes = 0;
    for (uint64_t seed = 0; seed < 40; ++seed) {
        INFO("seed " << seed);
        Rng          rng(seed);
        Project      project;
        ModelObject *object = project.import("part", { old_mesh });
        Transform3d  pose   = seed % 4 ? rng.rotation() : Transform3d(Transform3d::Identity());
        pose.translation()  = Vec3d(100., 80., 12.);
        object->instances.front()->set_transformation(Geometry::Transformation(pose));
        const Transform3d to_cut = without_offset(pose); // import() keeps OBJ equal to CAD
        const Transform3d tilt   = rotation_to(rng.vec({ 1., -.2, -.2 }, { 1., .2, .2 }).normalized());
        CR::CutCall       call;
        call.C          = plane_at(to_cut * Vec3d(30., 20., 10.), to_cut * tilt);
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::CreateDowels;
        for (Attr a : { Attr::FlipUpper, Attr::FlipLower, Attr::PlaceOnCutUpper, Attr::PlaceOnCutLower })
            if (rng.chance(.4))
                call.attributes = call.attributes | a;
        call.connectors = { connector(CutConnectorType::Plug, call.C * Vec3d(0., -9., 0.), 3., 6., 0.1),
                            connector(CutConnectorType::Dowel, call.C * Vec3d(0., 9., 0.), 2.5, 5., 0.15) };
        CR::add_connector_volumes(*object, call.connectors, call.C);

        int        op   = -1;
        const auto live = project.cut(object, call, op);
        REQUIRE(op == 0);
        REQUIRE(live.size() == 3); // two pieces and the dowel
        const auto before = connector_volumes(live);
        volumes += int(before.size());

        // The axis of every connector in a piece goes through the recorded point.
        for (const ModelObject *o : { live[0], live[1] })
            for (const ModelVolume *v : o->volumes)
                if (!is_solid(*v)) {
                    double best = 1e9;
                    for (const CR::ConnectorDef &d : project.recipe.journal.ops[0].connectors) {
                        Vec3d local = call.C.inverse() * (v->get_matrix() * v->mesh().bounding_box().center()) - call.C.inverse() * d.pos;
                        local.z()   = 0.;
                        best        = std::min(best, local.norm());
                    }
                    off_axis = std::max(off_axis, best);
                }

        // Built again from the record alone, by the upstream code, on the old and on the new mesh.
        auto regenerate = [&](const indexed_triangle_set &mesh, Model &model) {
            const CR::Op &r = project.recipe.journal.ops[0];
            ModelObject * o = model.add_object();
            o->name         = "part";
            ModelVolume *v  = o->add_volume(TriangleMesh(mesh));
            v->set_transformation(r.inputs[0].X * Geometry::translation_transform(v->source.mesh_offset));
            o->add_instance()->set_transformation(Geometry::Transformation(r.I0));
            CR::add_connector_volumes(*o, r.connectors, r.C);
            Cut cut(o, 0, r.C, r.attributes);
            std::vector<ModelObject *> out;
            for (const ModelObject *result : cut.perform_with_plane())
                out.push_back(model.add_object(*result));
            return out;
        };
        Model model_old, model_new;
        const auto again = regenerate(old_mesh, model_old), fresh = regenerate(new_mesh, model_new);
        regenerated     = std::max(regenerated, difference(before, connector_volumes(again)));
        regenerated_new = std::max(regenerated_new, difference(before, connector_volumes(fresh)));

        // The refresh leaves them alone, and gives the same solid as a new cut of the new mesh.
        // Half of the faces moved by several mm, which the default limit takes for another part.
        CR::Options bold;
        bold.levels[CR::Reason::AnotherPart] = CR::Level::Warn;
        std::vector<ObjectID> before_refresh;
        for (const LivePiece &p : live_pieces(project))
            before_refresh.push_back(p.volume->id());
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { project.files.begin()->first, new_mesh } }, bold);
        REQUIRE(plan.can_apply());
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).changed.size() == before_refresh.size());
        moved_by_view = std::max(moved_by_view, difference(before, connector_volumes(live)));
        for (int i = 0; i < 2; ++i) {
            auto solid = [](const ModelObject &o) {
                for (const ModelVolume *v : o.volumes)
                    if (is_solid(*v)) {
                        indexed_triangle_set its = v->mesh().its;
                        its_transform(its, v->get_matrix());
                        return its;
                    }
                return indexed_triangle_set();
            };
            solid_dev = std::max(solid_dev, CR::compare(solid(*live[i]), solid(*fresh[i])).max_dev);
        }
    }
    std::printf("\nconnectors: %d volumes, off axis %.1e, regenerated on old mesh %.1e, on new mesh %.1e, moved by refresh %.1e, refreshed solid vs new cut %.1e mm\n", volumes, off_axis, regenerated,
                regenerated_new, moved_by_view, solid_dev);
    CHECK(volumes == 40 * 5);
    CHECK(off_axis < 1e-4);
    CHECK(regenerated < 1e-4);
    CHECK(regenerated_new < 1e-4);
    CHECK(moved_by_view == 0.);
    CHECK(solid_dev < 1e-3);
}

TEST_CASE("Connector fit follows the changed section", "[recut][connectors]")
{
    CR::Op op;
    op.C = plane_at({ 30., 0., 0. }, rotation_to(Vec3d::UnitX()));
    const CR::ConnectorDef plug = connector(CutConnectorType::Plug, { 30., 12., 10. }, 3., 6., 0.1);
    auto fit = [&](double width, double length) { return CR::check_connector(plug, op, true, box({ 30., 0., 0. }, { 30. + length, width, 20. })); };
    // The axis is 12 mm from one side and 10 mm from top and bottom; the radius is 3 mm.
    CHECK(fit(40., 30.).on_plane == Approx(7.).margin(1e-3));
    CHECK(fit(17., 30.).on_plane == Approx(2.).margin(1e-3));
    CHECK(fit(13., 30.).on_plane == Approx(-2.).margin(1e-3));
    CHECK(fit(11., 30.).on_plane == Approx(-4.).margin(1e-3));
    CHECK(fit(40., 30.).along_depth == Approx(7.).margin(1e-3));
    CHECK(fit(40., 4.).along_depth < 0.); // the piece is shorter than the plug
    // On the lower side a plug needs only the face it stands on.
    CHECK(CR::check_connector(plug, op, false, box({ 28., 0., 0. }, { 30., 40., 20. })).along_depth == Approx(7.).margin(1e-3));
}

TEST_CASE("A connector that no longer fits is removed from both pieces, the others stay", "[recut][connectors][drop]")
{
    const indexed_triangle_set old_mesh = box({ 0., 0., 0. }, { 60., 40., 20. }), narrow = box({ 0., 0., 0. }, { 60., 30., 20. });
    for (CutConnectorType type : { CutConnectorType::Plug, CutConnectorType::Dowel, CutConnectorType::Snap })
        for (CutConnectorShape shape : { CutConnectorShape::Circle, CutConnectorShape::Triangle }) {
            INFO("type " << int(type) << " shape " << int(shape));
            Project      project;
            ModelObject *object = project.import("part", { old_mesh });
            Transform3d  pose   = Rng(5).rotation();
            pose.translation()  = Vec3d(100., 80., 12.);
            object->instances.front()->set_transformation(Geometry::Transformation(pose));
            const Transform3d to_cut = without_offset(pose);
            CR::CutCall       call;
            call.C          = plane_at(to_cut * Vec3d(30., 20., 10.), to_cut * rotation_to(Vec3d::UnitX()));
            call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::CreateDowels;
            call.connectors = { connector(type, to_cut * Vec3d(30., 10., 10.), 3., 6., 0.1), connector(type, to_cut * Vec3d(30., 34., 10.), 3., 6., 0.1) };
            for (CR::ConnectorDef &d : call.connectors) {
                d.shape      = int(shape);
                d.snap_space = 0.3;
                d.snap_bulge = 0.15;
            }
            CR::add_connector_volumes(*object, call.connectors, call.C);
            int  op   = -1;
            auto live = project.cut(object, call, op);
            REQUIRE(project.recorded.can_refresh);
            // A copy of one piece, renamed. Its connector goes as well.
            ModelObject *copy = project.model.add_object(*live[1]);
            for (ModelVolume *v : copy->volumes)
                v->name = "renamed";
            const std::vector<ModelObject *> pieces { live[0], live[1], copy };
            const auto                       before    = connector_volumes(pieces);
            const size_t                     n_objects = project.model.objects.size();
            REQUIRE(before.size() == 6);

            const CR::SourceFiles files { { "part#0.stl", narrow } };
            const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, files);
            CHECK(plan.level == CR::Level::Warn);
            REQUIRE(plan.dropped.size() == 3);
            for (const CR::DroppedConnector &d : plan.dropped) {
                CHECK(plan.findings[d.finding].reason == CR::Reason::ConnectorSticksOut);
                CHECK(plan.findings[d.finding].connector == 1);
                CHECK(project.model.objects[d.object]->volumes[d.volume]->id() == d.volume_id);
            }
            CHECK(CR::describe(plan.findings[plan.dropped[0].finding], plan).find("Connector-2 ") == 0);
            REQUIRE(plan.connectors.size() == 2);
            CHECK(plan.connectors[0].name == "Connector-1");
            CHECK_FALSE(plan.connectors[0].dropped);
            CHECK(plan.connectors[1].dropped);
            const std::string text = CR::question(plan, project.recipe).text;
            CHECK(text.find("without their connectors") != std::string::npos);
            CHECK(text.find("Connectors kept: Connector-1\nConnectors removed: Connector-2\n") != std::string::npos);
            CHECK(CR::report(plan, project.recipe).find("Connectors removed: Connector-2.") != std::string::npos);

            std::vector<Transform3d> poses;
            for (const ModelObject *o : pieces)
                poses.push_back(o->instances[0]->get_matrix());
            const CR::ApplyResult result = CR::apply_refresh(project.model, project.recipe, plan);
            REQUIRE(result.ok);
            CHECK(project.model.objects.size() == n_objects); // the dowels stay
            const auto after = connector_volumes(pieces);
            REQUIRE(after.size() == 3);
            for (size_t i = 0; i < 3; ++i) {
                CHECK(poses[i].matrix() == pieces[i]->instances[0]->get_matrix().matrix());
                CHECK(difference({ before[2 * i] }, { after[i] }) == 0.);
            }

            // The other one goes, too. One volume is left, and it does not move. Its settings go to the object.
            for (ModelObject *o : pieces)
                for (ModelVolume *v : o->volumes)
                    if (is_solid(*v))
                        v->config.set("extruder", 3);
            const CR::SourceFiles none { { "part#0.stl", box({ 0., 14., 0. }, { 60., 30., 20. }) } };
            CR::Options           bold;
            bold.moved_part                      = CR::MovedPart::KeepPlane;
            bold.levels[CR::Reason::AnotherPart] = CR::Level::Warn;
            const CR::RefreshPlan last           = CR::plan_refresh(project.model, project.recipe, none, bold);
            CHECK(last.dropped.size() == 3);
            REQUIRE(CR::apply_refresh(project.model, project.recipe, last).ok);
            for (size_t i = 0; i < 3; ++i) {
                REQUIRE(pieces[i]->volumes.size() == 1);
                CHECK(pieces[i]->config.extruder() == 3);
                CHECK_FALSE(pieces[i]->volumes[0]->config.has("extruder"));
                CHECK(poses[i].matrix() == pieces[i]->instances[0]->get_matrix().matrix());
                indexed_triangle_set its = pieces[i]->volumes[0]->mesh().its;
                its_transform(its, pieces[i]->volumes[0]->get_matrix());
                const LivePiece *p = nullptr;
                const auto       all = live_pieces(project);
                for (const LivePiece &l : all)
                    if (l.object == pieces[i])
                        p = &l;
                REQUIRE(p);
                CHECK(CR::compare(its, last.pieces[i].mesh).max_dev < 1e-4);
            }
            // What is gone is not mentioned again, also when the part grows back.
            CHECK(CR::plan_refresh(project.model, project.recipe, files, bold).dropped.empty());
            CHECK_FALSE(CR::plan_refresh(project.model, project.recipe, files, bold).has(CR::Reason::ConnectorSticksOut));
        }
}

TEST_CASE("Connectors of a cut that was never recorded are found on the pieces", "[recut][connectors][drop][infer]")
{
    const indexed_triangle_set old_mesh = box({ 0., 0., 0. }, { 60., 40., 20. }) + box({ 5., 5., 15. }, { 12., 16., 27. }) + box({ 48., 7., 15. }, { 57., 13., 31. });
    // Narrower: a connector sticks out to the side, in both pieces. Shorter: only the hole in the upper piece is too deep.
    const indexed_triangle_set narrow = old_mesh - box({ -1., 31., -1. }, { 61., 41., 40. }), shorter = old_mesh - box({ 34., 20., -1. }, { 61., 41., 40. });
    for (CutConnectorType type : { CutConnectorType::Plug, CutConnectorType::Dowel, CutConnectorType::Snap })
        for (const indexed_triangle_set *now : { &narrow, &shorter }) {
            INFO("type " << int(type) << (now == &narrow ? " narrow" : " shorter"));
            Project      project;
            ModelObject *object = project.import("part", { old_mesh });
            Transform3d  pose   = Rng(5).rotation();
            pose.translation()  = Vec3d(100., 80., 12.);
            object->instances.front()->set_transformation(Geometry::Transformation(pose));
            object->volumes.front()->config.set("extruder", 2);
            const Transform3d to_cut = without_offset(pose);
            CR::CutCall       call;
            call.C          = plane_at(to_cut * Vec3d(30., 20., 10.), to_cut * rotation_to(Vec3d::UnitX()));
            call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::CreateDowels;
            call.connectors = { connector(type, to_cut * Vec3d(30., 10., 10.), 3., 6., 0.1), connector(type, to_cut * Vec3d(30., 30., 10.), 2.5, 6., 0.1) };
            CR::add_connector_volumes(*object, call.connectors, call.C);
            int  op   = -1;
            auto live = project.cut(object, call, op);
            REQUIRE(project.recorded.can_refresh);
            CR::Options bold;
            bold.levels[CR::Reason::AnotherPart] = CR::Level::Warn;
            const CR::SourceFiles files { { "part#0.stl", *now } };
            auto                  gone = [&](const CR::RefreshPlan &plan) { std::set<std::pair<size_t, size_t>> out; for (const auto &d : plan.dropped) out.insert({ d.object, d.volume }); return out; };
            const auto            want = gone(CR::plan_refresh(project.model, project.recipe, files, bold));
            REQUIRE(want.size() == 2);

            // As in a project from before.
            project.recipe = CR::Recipe();
            for (int i = 0; i < 2; ++i)
                for (ModelVolume *v : live[i]->volumes) {
                    v->set_part_guid("");
                    if (!is_solid(*v))
                        continue;
                    const auto inferred = CR::infer_view(v->mesh().its, old_mesh);
                    REQUIRE(inferred);
                    REQUIRE(inferred->poses == 1);
                    REQUIRE(CR::adopt_piece(project.recipe, *v, *inferred, "part#0.stl").can_refresh);
                    CHECK(project.recipe.journal.ops.back().connectors.size() == 2);
                }
            const CR::RefreshPlan same = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", old_mesh } }, bold);
            CHECK(same.has(CR::Reason::Unchanged));
            const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, files, bold);
            CHECK(gone(plan) == want);
            CHECK(std::count_if(plan.findings.begin(), plan.findings.end(), [](const CR::Finding &f) { return f.reason == CR::Reason::ConnectorSticksOut; }) == 1);
            REQUIRE(plan.connectors.size() == 2);
            CHECK(plan.connectors[0].dropped != plan.connectors[1].dropped);
            CHECK(plan.has(CR::Reason::InferredCut));
            CHECK(plan.level == CR::Level::Warn);
            REQUIRE(CR::apply_refresh(project.model, project.recipe, plan, bold).ok);
            CHECK(live[0]->volumes.size() == 2);
            CHECK(live[1]->volumes.size() == 2);

            // The warning about the inferred cut comes once.
            const CR::RefreshPlan next = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", *now + box({ 1., 20., 15. }, { 4., 24., 22. }) } }, bold);
            CHECK(next.can_apply());
            CHECK(std::none_of(next.findings.begin(), next.findings.end(), [](const CR::Finding &f) { return f.reason == CR::Reason::InferredCut && f.level != CR::Level::Silent; }));
        }
}

TEST_CASE("Many connectors of one size need no more sections and views than one", "[recut][connectors][count]")
{
    struct Counts { size_t sections, views; };
    const auto run = [](int count, bool one_size) {
        Project      project;
        ModelObject *object = project.import("part", { box({ 0., 0., 0. }, { 200., 120., 40. }) });
        CR::CutCall  call;
        call.C          = plane_at({ 100., 60., 20. }, Transform3d::Identity());
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        for (int i = 0; i < count; ++i)
            call.connectors.push_back(connector(CutConnectorType::Plug, { 12. + 18. * (i % 10), 15. + 18. * (i / 10), 20. }, 3., one_size ? 6. : 6. + 0.1 * i, 0.1));
        CR::add_connector_volumes(*object, call.connectors, call.C);
        int op = -1;
        project.cut(object, call, op);
        REQUIRE(op == 0);
        REQUIRE(project.recorded.can_refresh);
        const Counts          before { CR::sections_made(), CR::views_made() };
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", box({ 0., 0., 0. }, { 200., 121., 41. }) } });
        const Counts          out { CR::sections_made() - before.sections, CR::views_made() - before.views };
        std::printf("%d connectors, one size %d: %zu sections, %zu views\n", count, int(one_size), out.sections, out.views);
        CHECK(plan.connectors.size() == size_t(count));
        CHECK(std::none_of(plan.connectors.begin(), plan.connectors.end(), [](const CR::ConnectorPlan &c) { return c.dropped; }));
        return out;
    };
    const Counts one = run(1, true), many = run(50, true);
    CHECK(many.sections == one.sections);
    CHECK(many.views == one.views);
    // Each in its own depths: more than are kept at a time.
    CHECK(run(50, false).sections > many.sections);
}
