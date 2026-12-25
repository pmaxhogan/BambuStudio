// The source did not change: does the record explain every piece the upstream cut made?
#include "recut_utils.hpp"

#include "libslic3r/TriangleMeshSlicer.hpp"

#include <cstdio>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

TEST_CASE("A stored matrix comes back from Transformation unchanged", "[recut][frames]")
{
    // Rotation, non-uniform scale and mirror on top of another scale give a skewed matrix. The recipe
    // hands such matrices to volumes, so Transformation must not decompose them.
    Rng rng(1);
    for (int i = 0; i < 100; ++i) {
        const Transform3d m = rng.rotation() * scaling({ rng.uniform(0.2, 3.), -rng.uniform(0.2, 3.), rng.uniform(0.2, 3.) }) * rng.rotation() *
                              scaling({ rng.uniform(0.2, 3.), 1., rng.uniform(0.2, 3.) });
        REQUIRE((Geometry::Transformation(m).get_matrix().matrix() - m.matrix()).cwiseAbs().maxCoeff() == 0.);
    }
}

namespace {

struct Options
{
    bool rotated { false }, scaled { false }, mirrored { false }, volume_pose { false }, axis_plane { false };
    bool one_side { false }, flags { false }, to_parts { false }, modifier { false }, connectors { false }, groove { false };
    int  solids { 1 }, depth { 1 };
};

struct Stats
{
    int    cases { 0 }, pieces { 0 }, record_failed { 0 }, folded { 0 }, b_failed { 0 }, frame_failed { 0 };
    double b_surface { 0. }, b_volume { 0. }, b_vertex { 0. }, frame { 0. };
    int    b_facets_differ { 0 }, open_live { 0 }, open_b { 0 };
};

Transform3d random_pose(Rng &rng, const Options &o)
{
    Transform3d t = o.rotated ? rng.rotation() : Transform3d::Identity();
    if (o.scaled)
        t = t * scaling({ rng.uniform(0.5, 2.), rng.uniform(0.5, 2.), rng.uniform(0.5, 2.) });
    if (o.mirrored) {
        Vec3d m = Vec3d::Ones();
        m[rng.index(3)] = -1.;
        t = t * scaling(m);
    }
    return t;
}

BoundingBoxf3 box_of(const std::vector<Vec3d> &points)
{
    BoundingBoxf3 bb;
    for (const Vec3d &p : points)
        bb.merge(p);
    return bb;
}

// Vertices of all solids in the frame the cut matrix lives in: instance without offset * volume * mesh.
std::vector<Vec3d> cut_frame_vertices(const ModelObject &object, int instance)
{
    const Transform3d  I0 = without_offset(object.instances[instance]->get_transformation().get_matrix());
    std::vector<Vec3d> out;
    for (const ModelVolume *v : object.volumes)
        if (is_solid(*v))
            for (const Vec3d &p : mapped_vertices(v->mesh().its, I0 * v->get_matrix()))
                out.push_back(p);
    return out;
}

// Independent of both mechanisms and of the re-anchoring formula: every vertex the cut did not remove
// has to be found at I0 * V * mesh, and every vertex the cut added has to lie on the plane.
double check_frame(const std::vector<Vec3d> &before, const Transform3d &C, const std::vector<ModelObject *> &pieces, const CR::Op &op)
{
    const Transform3d  inv = C.inverse();
    std::vector<Vec3d> up, down;
    for (const Vec3d &p : before)
        ((inv * p).z() > 0. ? up : down).push_back(p);
    std::vector<Vec3d> piece_up, piece_down;
    for (const CR::Output &out : op.outputs)
        for (const ModelObject *o : pieces)
            for (const ModelVolume *v : o->volumes)
                if (is_solid(*v) && v->part_guid() == out.guid)
                    for (const Vec3d &p : mapped_vertices(v->mesh().its, Geometry::translation_transform(v->source.mesh_offset)))
                        (out.upper ? piece_up : piece_down).push_back(p);
    double dev = 0.;
    auto   one_side = [&](const std::vector<Vec3d> &source, const std::vector<Vec3d> &piece) {
        if (piece.empty())
            return;
        const PointSet in_piece(piece), in_source(source);
        for (const Vec3d &p : source)
            if (std::abs((inv * p).z()) > 2e-3)
                dev = std::max(dev, in_piece.distance(p));
        for (const Vec3d &p : piece)
            dev = std::max(dev, std::min(std::abs((inv * p).z()), in_source.distance(p)));
    };
    one_side(up, piece_up);
    one_side(down, piece_down);
    return dev;
}

void run_case(uint64_t seed, const Options &o, Stats &stats)
{
    Rng     rng(seed);
    Project project;
    std::vector<indexed_triangle_set> solids;
    for (int i = 0; i < o.solids; ++i)
        solids.push_back(moved(make_shape(rng.index(5)), Vec3d(45. * i, 0., 6. * i)));
    ModelObject *object = project.import("part", solids);
    if (o.volume_pose)
        for (ModelVolume *v : object->volumes)
            v->set_transformation(Geometry::translation_transform(Vec3d(rng.uniform(-9., 9.), 3., -2.)) * random_pose(rng, o) * v->get_matrix());
    if (o.modifier) {
        ModelVolume *m = object->add_volume(TriangleMesh(box({ 200., 200., 200. }, { 210., 210., 210. })));
        m->set_type(ModelVolumeType::PARAMETER_MODIFIER);
        m->name = "far modifier";
    }

    std::vector<ModelObject *> live { object };
    ++stats.cases;
    for (int level = 0; level < o.depth; ++level) {
        // Cut the largest solid object that is left, after the user moved it about.
        ModelObject *target = live.front();
        for (ModelObject *candidate : live)
            if (Project::solids({ candidate }) > 0 && candidate->full_raw_mesh_bounding_box().size().norm() > target->full_raw_mesh_bounding_box().size().norm())
                target = candidate;
        Transform3d pose = random_pose(rng, o);
        if (level > 0)
            pose = pose * without_offset(target->instances.front()->get_matrix());
        pose.translation() = Vec3d(rng.uniform(50., 200.), rng.uniform(50., 200.), rng.uniform(0., 30.));
        target->instances.front()->set_transformation(Geometry::Transformation(pose));

        const std::vector<Vec3d> before = cut_frame_vertices(*target, 0);
        const BoundingBoxf3      bb     = box_of(before);
        CR::CutCall              call;
        const Vec3d              at = bb.center() + Vec3d(rng.uniform(-.2, .2) * bb.size().x(), rng.uniform(-.2, .2) * bb.size().y(), rng.uniform(-.2, .2) * bb.size().z());
        const Vec3d              axes[3] = { Vec3d::UnitX(), Vec3d::UnitY(), Vec3d::UnitZ() };
        const Transform3d        rot = o.axis_plane ? rotation_to(axes[rng.index(3)]) : rng.rotation();
        call.C          = plane_at(at, rot);
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        if (o.one_side)
            call.attributes = rng.chance(.5) ? Attrs(Attr::KeepUpper) : Attrs(Attr::KeepLower);
        if (o.to_parts)
            call.attributes = call.attributes | Attr::CutToParts;
        if (o.flags)
            for (Attr a : { Attr::FlipUpper, Attr::FlipLower, Attr::PlaceOnCutUpper, Attr::PlaceOnCutLower })
                if (rng.chance(.5))
                    call.attributes = call.attributes | a;
        Groove groove;
        if (o.groove) {
            groove.depth       = 5.f;
            groove.width       = 9.f;
            groove.flaps_angle = float(PI / 3.);
            groove.angle       = float(rng.uniform(0., 0.1));
            call.groove        = &groove;
            call.rotation_m    = rot;
        }
        if (o.connectors) {
            // The state GLGizmoAdvancedCut hands to Cut: see test_connectors.cpp.
            for (int i = 0; i < 2; ++i) {
                const bool   dowel = i == 1;
                CutConnector c(at + rot * Vec3d(6. * i - 3., 0., 0.) + (dowel ? Vec3d(Vec3d::Zero()) : Vec3d(rot * Vec3d(0., 0., 2.5))), rot, 1.5f, dowel ? 10.f : 5.f, 0.1f, 0.1f,
                               CutConnectorAttributes(dowel ? CutConnectorType::Dowel : CutConnectorType::Plug, CutConnectorStyle::Prizm, CutConnectorShape::Circle));
                target->cut_connectors.push_back(c);
            }
            target->apply_cut_connectors("Connector");
            call.attributes = call.attributes | Attr::CreateDowels;
        }

        int                        op     = -1;
        std::vector<ModelObject *> pieces = project.cut(target, call, op);
        live.erase(std::find(live.begin(), live.end(), target));
        if (op < 0 || !project.recorded.can_refresh) {
            ++stats.record_failed;
            return;
        }
        if (!o.groove) {
            const double dev = check_frame(before, call.C, pieces, project.recipe.journal.ops[op]);
            stats.frame      = std::max(stats.frame, dev);
            stats.frame_failed += dev > 2e-3;
        }
        live.insert(live.end(), pieces.begin(), pieces.end());
    }

    for (const LivePiece &live_piece : live_pieces(project)) {
        ++stats.pieces;
        const Vec3d                c    = live_piece.volume->source.mesh_offset;
        const indexed_triangle_set mesh = live_piece.volume->mesh().its;
        stats.folded += (live_piece.volume->get_matrix().matrix() - Geometry::translation_transform(c).matrix()).cwiseAbs().maxCoeff() > 1e-6;

        const CR::View             view   = CR::derive_view(project.recipe.journal, live_piece.op, live_piece.output);
        const indexed_triangle_set in_out = moved(mesh, c);
        const indexed_triangle_set viewed = CR::apply_view(view, project.solid(view.solid));
        const CR::Deviation        dev    = CR::compare(in_out, viewed);
        stats.b_surface = std::max(stats.b_surface, dev.max_dev);
        stats.b_volume  = std::max(stats.b_volume, dev.volume_rel);
        stats.b_vertex  = std::max(stats.b_vertex, vertex_set_deviation(in_out, viewed));
        stats.b_facets_differ += viewed.indices.size() != mesh.indices.size();
        stats.open_live += its_num_open_edges(mesh) > 0;
        stats.open_b += its_num_open_edges(viewed) > 0;
        // cut_mesh() snaps vertices within 0.001 mm in the frame it works in. The view works in the CAD
        // frame, so the snap is multiplied by the scale of the piece.
        const double scale = view.M.linear().colwise().norm().maxCoeff();
        stats.b_failed += !dev.within(1e-3 * std::max(1., scale), 1e-4);
        if (dev.max_dev > 8e-4)
            std::printf("  large deviation: %.2e mm at scale %.2f, per scale %.2e\n", dev.max_dev, scale, dev.max_dev / scale);
    }
}

struct Row { const char *name; Options options; int seeds; };

void run_rows(const std::vector<Row> &rows)
{
    std::printf("\n%-34s %5s %6s | %4s %6s %8s | %5s %8s %8s %8s %6s | %4s %4s\n", "mode", "cases", "pieces", "rec", "folded", "frame", "bad", "surface",
                "volume", "vertex", "facets", "opnA", "opnB");
    for (const Row &row : rows) {
        Stats s;
        for (int i = 0; i < row.seeds; ++i)
            run_case(1000 + uint64_t(i), row.options, s);
        std::printf("%-34s %5d %6d | %4d %6d %8.1e | %5d %8.1e %8.1e %8.1e %6d | %4d %4d\n", row.name, s.cases, s.pieces, s.record_failed, s.folded, s.frame, s.b_failed, s.b_surface, s.b_volume, s.b_vertex, s.b_facets_differ, s.open_live, s.open_b);
        std::fflush(stdout);
        INFO(row.name);
        CHECK(s.pieces > 0);
        CHECK(s.record_failed == 0);
        CHECK(s.frame_failed == 0);
        CHECK(s.b_failed == 0);
    }
}

Options make(std::function<void(Options &)> set) { Options o; set(o); return o; }

} // namespace

TEST_CASE("Unchanged mesh, one planar cut: the view reproduces every piece", "[recut][unchanged]")
{
    run_rows({
        { "as imported, axis plane", make([](Options &o) { o.axis_plane = true; }), 60 },
        { "as imported, any plane", make([](Options &) {}), 60 },
        { "rotated", make([](Options &o) { o.rotated = true; }), 60 },
        { "rotated, scaled", make([](Options &o) { o.rotated = o.scaled = true; }), 60 },
        { "rotated, scaled, mirrored", make([](Options &o) { o.rotated = o.scaled = o.mirrored = true; }), 60 },
        { "volume posed too (skew)", make([](Options &o) { o.rotated = o.scaled = o.mirrored = o.volume_pose = true; }), 60 },
        { "keep one side", make([](Options &o) { o.rotated = o.scaled = o.one_side = true; }), 60 },
        { "flip and place-on-cut flags", make([](Options &o) { o.rotated = o.scaled = o.mirrored = o.flags = true; }), 60 },
        { "cut to parts", make([](Options &o) { o.rotated = o.scaled = o.to_parts = true; }), 60 },
        { "two solids in one object", make([](Options &o) { o.rotated = o.scaled = o.volume_pose = true; o.solids = 2; }), 60 },
        { "modifier far away", make([](Options &o) { o.rotated = o.modifier = o.flags = true; }), 60 },
        { "plug and dowel present", make([](Options &o) { o.rotated = o.connectors = o.flags = true; }), 60 },
    });
}

TEST_CASE("Unchanged mesh, chained cuts: the view reproduces every piece", "[recut][unchanged][chain]")
{
    run_rows({
        { "2 cuts, rotated between", make([](Options &o) { o.rotated = o.flags = true; o.depth = 2; }), 60 },
        { "3 cuts, rotated between", make([](Options &o) { o.rotated = o.flags = true; o.depth = 3; }), 60 },
        { "2 cuts, scaled, mirrored between", make([](Options &o) { o.rotated = o.scaled = o.mirrored = o.flags = true; o.depth = 2; }), 60 },
        { "3 cuts, scaled, mirrored between", make([](Options &o) { o.rotated = o.scaled = o.mirrored = o.flags = true; o.depth = 3; }), 60 },
        { "2 cuts, connectors in both", make([](Options &o) { o.rotated = o.connectors = true; o.depth = 2; }), 40 },
        { "2 cuts, modifier far away", make([](Options &o) { o.rotated = o.scaled = o.modifier = true; o.depth = 2; }), 40 },
    });
}

TEST_CASE("Unchanged mesh, dovetail cut", "[recut][unchanged][groove]")
{
    run_rows({
        { "groove", make([](Options &o) { o.groove = true; o.axis_plane = true; }), 40 },
        { "groove, rotated", make([](Options &o) { o.groove = o.rotated = true; }), 40 },
    });
}

TEST_CASE("The verifier rejects a derivation that is slightly wrong", "[recut][negative]")
{
    Project      project;
    ModelObject *object = project.import("part", { bracket() });
    CR::CutCall  call;
    call.C          = plane_at({ 3., 2., 1. }, Rng(5).rotation());
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op     = -1;
    const auto pieces = project.cut(object, call, op);
    REQUIRE(op == 0);
    REQUIRE(pieces.size() == 2);
    const ModelVolume &        v     = *pieces.front()->volumes.front();
    const indexed_triangle_set piece = moved(v.mesh().its, v.source.mesh_offset);
    const CR::View             good  = CR::derive_view(project.recipe.journal, 0, 0);
    const indexed_triangle_set &src  = project.files.begin()->second;
    REQUIRE(CR::compare(piece, CR::apply_view(good, src)).within(1e-3, 1e-4));

    auto rejected = [&](const CR::View &view, const indexed_triangle_set &source) { return !CR::compare(piece, CR::apply_view(view, source)).within(1e-3, 1e-4); };
    CR::View plane_off = good, side_off = good, map_off = good, no_plane = good;
    plane_off.cells[0][0].d += 0.01;
    side_off.cells[0][0].upper = !side_off.cells[0][0].upper;
    map_off.M.translation().x() += 0.01;
    no_plane.cells[0].clear();
    CHECK(rejected(plane_off, src));
    CHECK(rejected(side_off, src));
    CHECK(rejected(map_off, src));
    CHECK(rejected(no_plane, src));
    CHECK(rejected(good, moved(src, Vec3d(0., 0.01, 0.))));
}

TEST_CASE("A dovetail piece is not one half-space of the source", "[recut][negative][groove]")
{
    Project      project;
    ModelObject *object = project.import("part", { box({ 0., 0., 0. }, { 40., 30., 20. }) });
    Groove       groove;
    groove.depth       = 5.f;
    groove.width       = 9.f;
    groove.flaps_angle = float(PI / 3.);
    CR::CutCall call;
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    call.groove     = &groove;
    int op = -1;
    project.cut(object, call, op);
    REQUIRE(op == 0);
    REQUIRE(project.recipe.journal.ops[0].outputs.size() == 2);
    CR::Journal planar = project.recipe.journal;
    planar.ops[0].mode = CR::Mode::Planar;
    for (const LivePiece &p : live_pieces(project)) {
        const indexed_triangle_set piece  = moved(p.volume->mesh().its, p.volume->source.mesh_offset);
        const indexed_triangle_set source = project.files.begin()->second;
        const CR::Deviation        naive  = CR::compare(piece, CR::apply_view(CR::derive_view(planar, 0, p.output), source));
        const CR::Deviation        cells  = CR::compare(piece, CR::apply_view(CR::derive_view(project.recipe.journal, 0, p.output), source));
        CHECK(naive.max_dev > 1.);
        CHECK(cells.within(1e-3, 1e-4));
    }
}

TEST_CASE("Bodies that share faces or edges are told apart", "[recut][unchanged]")
{
    const indexed_triangle_set cube = box({ 0., 0., 0. }, { 10., 10., 10. });
    struct Neighbor { Vec3d shift; const char *what; };
    for (const Neighbor &n : { Neighbor { { 10., 0., 0. }, "face" }, Neighbor { { 10., 10., 0. }, "edge" }, Neighbor { { 10., 10., 10. }, "corner" }, Neighbor { { 15., 0., 0. }, "nothing" } }) {
        INFO(n.what);
        const std::vector<indexed_triangle_set> shells = CR::split_shells(together(cube, moved(cube, n.shift)));
        REQUIRE(shells.size() == 2);
        for (const indexed_triangle_set &shell : shells) {
            CHECK(its_num_open_edges(shell) == 0);
            CHECK(CR::mesh_volume(shell) == Approx(1000.));
        }
    }
    // A bore and the pin that fills it, and a stack of plates.
    const indexed_triangle_set pin   = moved(its_make_cylinder(3., 10., PI / 12.), Vec3d(5., 5., 0.));
    indexed_triangle_set       plates;
    double                     volume = 0.;
    for (int i = 0; i < 5; ++i)
        plates = together(plates, moved(cube, Vec3d(0., 0., 10. * i)));
    CHECK(CR::split_shells(plates).size() == 5);
    for (const indexed_triangle_set &shell : CR::split_shells(together(cube - pin, pin))) {
        CHECK(CR::mesh_volume(shell) > 100.);
        volume += CR::mesh_volume(shell);
    }
    CHECK(volume == Approx(1000.));
}

TEST_CASE("Bodies that touch or overlap give closed pieces", "[recut][unchanged]")
{
    // Outlines that overlap or share part of an edge can leave edges with three faces when they are triangulated together.
    const indexed_triangle_set base = box({ 0., 0., 0. }, { 40., 30., 20. });
    Rng                        rng(11);
    int                        open_before = 0;
    for (int i = 0; i < 60; ++i) {
        // A bar with the profile of a box or of a disc, along the cut direction.
        indexed_triangle_set other;
        const Vec3d          middle(0., rng.uniform(-2., 32.), rng.uniform(-2., 22.));
        if (i % 2 == 0)
            other = box(Vec3d(10., middle.y() - 6., middle.z() - 5.), Vec3d(45., middle.y() + 6., middle.z() + 5.));
        else {
            other = its_make_cylinder(7., 35., PI / 12.);
            its_transform(other, rotation_to(Vec3d::UnitX()));
            other = moved(other, middle + Vec3d(5., 0., 0.));
        }
        // Overlapping, or in a groove that fits: then both have the same points where they touch.
        const indexed_triangle_set around = i % 4 < 2 ? base : base - other, solid = together(around, other);
        if (its_num_open_edges(solid) > 0)
            continue;
        for (bool upper : { true, false }) {
            const CR::Cell cell { { Vec3d::UnitX(), 20., upper } };
            CHECK(its_num_open_edges(CR::clip(solid, cell)) == 0);
            indexed_triangle_set plain;
            indexed_triangle_set turned = moved(solid, Vec3d(-20., 0., 0.));
            its_transform(turned, Transform3d(rotation_to(Vec3d::UnitX())).inverse());
            cut_mesh(turned, 0.f, upper ? &plain : nullptr, upper ? nullptr : &plain);
            if (its_num_open_edges(plain) > 0) {
                ++open_before;
                CHECK(CR::mesh_volume(CR::clip(solid, cell)) == Approx(CR::mesh_volume(CR::clip(around, cell)) + CR::mesh_volume(CR::clip(other, cell))));
            }
        }
    }
    std::printf("overlapping bodies: %d plain cuts with open edges\n", open_before);
    CHECK(open_before > 0);
    // A void stays a hole in the body around it.
    const indexed_triangle_set hollow = together(base - box({ 15., 10., 5. }, { 25., 20., 15. }), box({ 0., 30., 0. }, { 40., 40., 20. }));
    CHECK(CR::mesh_volume(CR::clip(hollow, { { Vec3d::UnitX(), 20., true } })) == Approx(0.5 * CR::mesh_volume(hollow)));
}

TEST_CASE("A corner of a shallow face next to the plane does not stop the recording", "[recut][unchanged]")
{
    // Snapping the corner to the plane moves the outline by five times its distance.
    auto part = [](double right) {
        const std::vector<std::pair<double, double>> outline { { 0., 0. }, { right, 0. }, { right, 10. }, { 20., 10. }, { 20., 5.0012 }, { 0., 1. } };
        const int                                n = int(outline.size());
        indexed_triangle_set                     mesh;
        for (double z : { 0., 12. }) {
            for (const auto &p : outline)
                mesh.vertices.push_back(Vec3f(float(p.first), float(p.second), float(z)));
            mesh.vertices.push_back(Vec3f(30.f, 0.5f, float(z)));
        }
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n, up = n + 1;
            mesh.indices.push_back({ n, j, i });
            mesh.indices.push_back({ up + n, up + i, up + j });
            mesh.indices.push_back({ i, j, up + j });
            mesh.indices.push_back({ i, up + j, up + i });
        }
        return mesh;
    };
    const indexed_triangle_set mesh = part(40.);
    REQUIRE(its_num_open_edges(mesh) == 0);
    REQUIRE(CR::mesh_volume(mesh) > 0.);
    CR::CutCall call;
    call.C          = plane_at(Vec3d(20., 5., 6.), rotation_to(Vec3d::UnitY()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    Project project;
    int     op = -1;
    project.cut(project.import("part", { mesh }), call, op);
    REQUIRE(project.recorded.can_refresh);
    CHECK(project.recorded.reasons.empty());
    CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0", mesh } }).has(CR::Reason::Unchanged));
    for (double right : { 42., 45. }) {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0", part(right) } });
        CHECK_FALSE(plan.has(CR::Reason::PieceEdited));
        REQUIRE(plan.can_apply());
        CHECK(plan.pieces.size() == 2);
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    }
}
