// The source changed: is the plane still at its CAD position, and do unchanged points stay put?
#include "cut_recipe_utils.hpp"

#include "libslic3r/TriangleMeshSlicer.hpp"
#include "libslic3r/TriangleSelector.hpp"

#include <cstdio>

using namespace CutRecipeTest;
namespace CR = Slic3r::CutRecipe;

namespace {

// 60 x 40 x 20 block, corner at the CAD origin, with a hole and a small boss on top. Cut near x = 30.
struct Part
{
    double x0 { 0. }, x1 { 60. }, y1 { 40. }, z1 { 20. }, hole_x { 15. };
    bool   boss_far { false }, boss_across { false };
    indexed_triangle_set mesh() const
    {
        indexed_triangle_set m = box({ x0, 0., 0. }, { x1, y1, z1 }) + box({ 44., 8., 15. }, { 50., 14., 26. });
        m = m - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(hole_x, 22., -10.));
        if (boss_far)
            m = m + box({ 52., 20., 10. }, { 57., 30., 31. });
        if (boss_across)
            m = m + box({ 24., 25., 10. }, { 37., 33., 27. });
        return m;
    }
};

indexed_triangle_set retessellated(const indexed_triangle_set &its)
{
    indexed_triangle_set out;
    out.vertices = its.vertices;
    std::map<std::pair<int, int>, int> middle;
    auto mid = [&](int a, int b) {
        auto [it, inserted] = middle.try_emplace(std::minmax(a, b), int(out.vertices.size()));
        if (inserted)
            out.vertices.push_back(0.5f * (its.vertices[a] + its.vertices[b]));
        return it->second;
    };
    for (const auto &f : its.indices) {
        const int a = mid(f[0], f[1]), b = mid(f[1], f[2]), c = mid(f[2], f[0]);
        out.indices.emplace_back(f[0], a, c);
        out.indices.emplace_back(a, f[1], b);
        out.indices.emplace_back(c, b, f[2]);
        out.indices.emplace_back(a, b, c);
    }
    return out;
}

struct Variant { std::string name; indexed_triangle_set mesh; };
std::vector<Variant> variants()
{
    auto with = [](std::function<void(Part &)> set) { Part p; set(p); return p.mesh(); };
    return {
        { "unchanged", Part().mesh() },
        { "grown along the normal, far end", with([](Part &p) { p.x1 = 63.; }) },
        { "grown along the normal, near end", with([](Part &p) { p.x0 = -4.; }) },
        { "grown across the normal", with([](Part &p) { p.y1 = 47.; }) },
        { "taller", with([](Part &p) { p.z1 = 22.5; }) },
        { "boss far from the plane", with([](Part &p) { p.boss_far = true; }) },
        { "boss across the plane", with([](Part &p) { p.boss_across = true; }) },
        { "hole moved", with([](Part &p) { p.hole_x = 21.; }) },
        { "other tessellation", retessellated(Part().mesh()) },
    };
}

std::vector<Vec3d> world_vertices(const ModelObject &o, const ModelVolume &v, size_t instance)
{
    return mapped_vertices(v.mesh().its, o.instances[instance]->get_matrix() * v.get_matrix());
}

double painted_area(const ModelVolume &v)
{
    return CR::mesh_area(v.supported_facets.get_facets(v, EnforcerBlockerType::ENFORCER));
}

void paint_everything(ModelVolume &v)
{
    for (size_t i = 0; i < v.mesh().its.indices.size(); ++i)
        v.supported_facets.set_triangle_from_string(int(i), "4");
}

} // namespace

TEST_CASE("Unchanged CAD points keep their world position after a reload", "[cut_recipe][changed]")
{
    enum Mechanism { Replay, View };
    struct Tally { int updates { 0 }, points { 0 }, alone { 0 }, instance_changed_alone { 0 }, instance_changed_other { 0 }, volume_changed { 0 }; double moved { 0. }, plane { 0. }; };
    Tally tally[2];

    const std::vector<Variant> all = variants();
    for (Mechanism mechanism : { Replay, View })
        for (const Variant &variant : all)
            for (uint64_t seed = 0; seed < 12; ++seed) {
                Rng          rng(seed);
                Project      project;
                ModelObject *object = project.import("part", { Part().mesh() });
                const Transform3d turn = seed % 3 == 0 ? Transform3d(Transform3d::Identity()) : rng.rotation();
                Transform3d       pose = turn * (seed % 3 == 2 ? scaling({ 1.3, -0.8, 1.1 }) : Transform3d(Transform3d::Identity()));
                pose.translation()     = Vec3d(120., 90., 10.);
                object->instances.front()->set_transformation(Geometry::Transformation(pose));

                // The plane is given in CAD coordinates and handed to Cut in its own frame.
                const ModelVolume &source = *object->volumes.front();
                const Transform3d  M      = without_offset(pose) * source.get_matrix() * Geometry::translation_transform(-source.source.mesh_offset);
                const Vec3d        n_cad  = Vec3d(1., seed % 2 ? 0.25 : 0., seed % 2 ? -0.15 : 0.).normalized();
                CR::CutCall        call;
                call.C          = plane_at(M * Vec3d(30., 20., 10.), rotation_to((M.linear().inverse().transpose() * n_cad).normalized()));
                call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
                for (Attr a : { Attr::FlipUpper, Attr::FlipLower, Attr::PlaceOnCutUpper, Attr::PlaceOnCutLower })
                    if (rng.chance(.5))
                        call.attributes = call.attributes | a;
                int op = -1;
                project.cut(object, call, op);
                REQUIRE(op == 0);

                // What a user does next: move, turn and scale a piece, and copy it.
                for (ModelObject *o : project.model.objects) {
                    if (rng.chance(.6)) {
                        Transform3d t   = rng.rotation() * without_offset(o->instances.front()->get_matrix()) * scaling({ rng.uniform(.6, 1.5), rng.uniform(.6, 1.5), rng.uniform(.6, 1.5) });
                        t.translation() = Vec3d(rng.uniform(0., 200.), rng.uniform(0., 200.), rng.uniform(0., 20.));
                        o->instances.front()->set_transformation(Geometry::Transformation(t));
                    }
                    ModelInstance *copy = o->add_instance(*o->instances.front());
                    copy->set_offset(copy->get_offset() + Vec3d(70., 5., 0.));
                    // A second volume, as a connector would be.
                    if (seed % 2) {
                        ModelVolume *extra = o->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 2., 2., 2. })));
                        extra->set_type(ModelVolumeType::NEGATIVE_VOLUME);
                    }
                }

                CR::Sources changed;
                changed[project.sources.begin()->first] = variant.mesh;
                const CR::Pieces replayed = CR::replay(project.journal, changed);
                const PointSet   old_cad(mapped_vertices(project.sources.begin()->second, Transform3d::Identity()));

                for (const LivePiece &p : live_pieces(project)) {
                    INFO(variant.name << ", seed " << seed << ", mechanism " << int(mechanism) << ", output " << p.output);
                    const CR::Output &out     = project.journal.ops[0].outputs[p.output];
                    const Vec3d       c_old   = out.gens.back().c;
                    const std::string guid    = p.volume->part_guid(), name = p.volume->name;
                    const size_t      volumes = p.object->volumes.size();
                    const size_t      index   = std::find(p.object->volumes.begin(), p.object->volumes.end(), p.volume) - p.object->volumes.begin();
                    std::vector<Transform3d> old_world, old_instance;
                    for (const ModelInstance *i : p.object->instances) {
                        old_world.push_back(i->get_matrix() * p.volume->get_matrix());
                        old_instance.push_back(i->get_matrix());
                    }
                    const Transform3d old_volume = p.volume->get_matrix();
                    const Transform3d extra      = volumes > 1 ? p.object->volumes.back()->get_matrix() : Transform3d(Transform3d::Identity());
                    std::vector<PointSet> before;
                    for (size_t i = 0; i < old_world.size(); ++i)
                        before.emplace_back(world_vertices(*p.object, *p.volume, i));

                    ModelVolume *live = p.volume;
                    if (mechanism == Replay) {
                        const auto it = replayed.find({ 0, p.output });
                        REQUIRE(it != replayed.end());
                        live = CR::swap_volume(*p.object, index, it->second, c_old);
                    } else
                        CR::refresh_volume(*live, CR::apply_view(CR::derive_view(project.journal, 0, p.output), variant.mesh), c_old);

                    Tally &t = tally[mechanism];
                    ++t.updates;
                    t.alone += volumes == 1;
                    bool instance_changed = false;
                    t.volume_changed += (live->get_matrix().matrix() - old_volume.matrix()).cwiseAbs().maxCoeff() > 1e-9;
                    CHECK(live->part_guid() == guid);
                    CHECK(live->name == name);
                    CHECK(p.object->volumes.size() == volumes);
                    CHECK(p.object->volumes[index] == live);
                    CHECK(live->mesh().bounding_box().center().norm() < 1e-4);
                    CHECK(its_num_open_edges(live->mesh().its) == 0);
                    const BoundingBoxf3 hull = live->get_convex_hull().bounding_box(), mesh_bb = live->mesh().bounding_box();
                    CHECK((hull.min - mesh_bb.min).norm() + (hull.max - mesh_bb.max).norm() < 1e-3);
                    if (volumes > 1)
                        CHECK((p.object->volumes.back()->get_matrix().matrix() - extra.matrix()).cwiseAbs().maxCoeff() == 0.);

                    for (size_t i = 0; i < old_world.size(); ++i) {
                        instance_changed |= (p.object->instances[i]->get_matrix().matrix() - old_instance[i].matrix()).cwiseAbs().maxCoeff() > 1e-9;
                        const PointSet    after(world_vertices(*p.object, *live, i));
                        const Transform3d out_to_world = old_world[i] * Geometry::translation_transform(-c_old);
                        double            lowest = std::numeric_limits<double>::infinity();
                        const Transform3d inv    = call.C.inverse();
                        for (const Vec3d &cad : mapped_vertices(variant.mesh, Transform3d::Identity())) {
                            const double z = (inv * (M * cad)).z();
                            if (old_cad.distance(cad) > 1e-6 || (out.upper ? z : -z) < 5e-3)
                                continue;
                            const Vec3d world = out_to_world * (M * cad);
                            // The live mesh from before the reload confirms where that point was.
                            REQUIRE(before[i].distance(world) < 2e-3);
                            t.moved = std::max(t.moved, after.distance(world));
                            ++t.points;
                        }
                        // The cut face: still at the same place in the world.
                        for (const Vec3d &w : after.points) {
                            const double z = (inv * (out_to_world.inverse() * w)).z();
                            lowest = std::min(lowest, out.upper ? z : -z);
                        }
                        t.plane = std::max(t.plane, std::abs(lowest));
                    }
                    (volumes == 1 ? t.instance_changed_alone : t.instance_changed_other) += instance_changed;
                }
            }
    std::printf("\n%-10s %8s %8s %12s %12s %22s %22s %10s\n", "mechanism", "updates", "points", "max move mm", "plane off mm", "inst chg, one volume", "inst chg, more", "V chg");
    for (int m : { 0, 1 }) {
        std::printf("%-10s %8d %8d %12.2e %12.2e %12d of %6d %12d of %6d %10d\n", m ? "view" : "replay", tally[m].updates, tally[m].points, tally[m].moved, tally[m].plane, tally[m].instance_changed_alone, tally[m].alone, tally[m].instance_changed_other, tally[m].updates - tally[m].alone, tally[m].volume_changed);
        CHECK(tally[m].points > 1000);
        CHECK(tally[m].moved < 2e-3);
        CHECK(tally[m].plane < 2e-3);
    }
    CHECK(tally[View].instance_changed_alone + tally[View].instance_changed_other == 0);
}

TEST_CASE("A stale centering shift from before the cut does not spoil the record", "[cut_recipe][stale_offset]")
{
    // Stock "Reload from disk" and probably "Replace with STL" put a new mesh into the volume and keep the old
    // source.mesh_offset. The user then cuts that part.
    for (const Vec3d &error : { Vec3d(0., 0., 0.), Vec3d(0.1, 0., 0.), Vec3d(-6., 4., 17.) }) {
        INFO("error " << error.transpose());
        Project      project;
        ModelObject *object = project.import("part", { Part().mesh() });
        ModelVolume &volume = *object->volumes.front();
        const Vec3d  true_shift = volume.source.mesh_offset;
        volume.source.mesh_offset += error;
        CR::CutCall call;
        call.C          = plane_at(volume.get_offset() - true_shift + Vec3d(30., 20., 10.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op = -1;
        project.cut(object, call, op);
        REQUIRE(op == 0);
        Part grown;
        grown.y1 = 47.;
        for (const LivePiece &p : live_pieces(project)) {
            const CR::View view = CR::derive_view(project.journal, 0, p.output);
            CHECK(std::abs(std::abs(view.cells[0][0].d) - 30.) < 1e-4); // the plane in CAD coordinates
            CHECK(CR::compare(moved(p.volume->mesh().its, p.volume->source.mesh_offset), CR::apply_view(view, project.sources.begin()->second)).within(1e-3, 1e-4));
            CHECK(CR::mesh_volume(CR::apply_view(view, grown.mesh())) > CR::mesh_volume(p.volume->mesh().its) + 1000.);
        }
    }
    // A source file that is not what was cut must not be recorded.
    Project      project;
    ModelObject *object = project.import("part", { Part().mesh() });
    Part         other;
    other.hole_x = 21.;
    project.sources.begin()->second = other.mesh();
    CR::CutCall call;
    call.C          = plane_at({ 30., 20., 10. }, rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op = 0;
    project.cut(object, call, op);
    CHECK(op == -1);
}

TEST_CASE("set_mesh_keep_paint alone leaves hull, shift and centering stale", "[cut_recipe][refresh]")
{
    Model        model;
    ModelObject *object = model.add_object();
    ModelVolume *volume = object->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 10., 10., 10. })));
    object->add_instance()->set_offset(Vec3d(100., 100., 5.));
    const Transform3d V = volume->get_matrix(), I = object->instances.front()->get_matrix();
    const ObjectID    id = volume->id();
    volume->ensure_part_guid();
    const std::string guid = volume->part_guid();

    // The same corner, 6 mm longer in x, in the frame of the old mesh.
    REQUIRE(volume->set_mesh_keep_paint(TriangleMesh(box({ -5., -5., -5. }, { 11., 5., 5. }))));
    CHECK(volume->get_matrix().isApprox(V));
    CHECK(object->instances.front()->get_matrix().isApprox(I));
    CHECK(volume->part_guid() == guid);
    CHECK(volume->id() == id);                                                  // the 3D view keys its cache on this
    CHECK(volume->mesh().bounding_box().center().x() == Approx(3.));            // no longer centered
    CHECK(volume->source.mesh_offset.x() == Approx(5.));                        // still the old shift
    CHECK(volume->get_convex_hull().bounding_box().max.x() == Approx(5.));      // still the old hull

    // The upstream centering call ignores the volume rotation.
    ModelVolume *turned = object->add_volume(TriangleMesh(box({ -5., -5., -5. }, { 5., 5., 5. })));
    turned->set_transformation(Geometry::rotation_transform(Vec3d(0., 0., PI / 2.)));
    turned->set_mesh(box({ -5., -5., -5. }, { 11., 5., 5. }));
    const Vec3d corner = turned->get_matrix() * Vec3d(11., 5., 5.);
    turned->center_geometry_after_creation();
    CHECK((turned->get_matrix() * Vec3d(8., 5., 5.) - corner).norm() == Approx(std::sqrt(18.)).margin(1e-4));
}

TEST_CASE("Paint survives a refresh on unchanged surfaces", "[cut_recipe][refresh][paint]")
{
    for (const Variant &variant : variants()) {
        INFO(variant.name);
        Project      project;
        ModelObject *object = project.import("part", { Part().mesh() });
        CR::CutCall  call;
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        // import() leaves the object where it is in CAD, so OBJ is the CAD frame here.
        call.C = plane_at(Vec3d(30., 20., 10.), rotation_to(Vec3d::UnitX()));
        int op = -1;
        project.cut(object, call, op);
        REQUIRE(op == 0);
        for (const LivePiece &p : live_pieces(project)) {
            paint_everything(*p.volume);
            const double old_area = CR::mesh_area(p.volume->mesh().its);
            REQUIRE(painted_area(*p.volume) == Approx(old_area).epsilon(1e-4));
            const Vec3d c_old = p.volume->source.mesh_offset;
            const indexed_triangle_set old_out = moved(p.volume->mesh().its, c_old);
            CR::refresh_volume(*p.volume, CR::apply_view(CR::derive_view(project.journal, 0, p.output), variant.mesh), c_old);
            const indexed_triangle_set new_out  = moved(p.volume->mesh().its, p.volume->source.mesh_offset);
            const double               new_area = CR::mesh_area(new_out);
            const double               kept     = CR::surface_agreement(new_out, old_out, 1e-3) * new_area;
            std::printf("paint  %-34s output %d: new area %7.0f, on the old surface %7.0f, painted %7.0f\n", variant.name.c_str(), p.output, new_area, kept, painted_area(*p.volume));
            CHECK(painted_area(*p.volume) > 0.97 * kept);
        }
    }
}

TEST_CASE("Cut plane on or next to a face of the mesh", "[cut_recipe][flush]")
{
    // Block with a boss; the plane sits at the height of the top face of the block. The upstream cut
    // is only measured here: it returns broken caps when the face is next to the plane.
    std::printf("\n%-10s %6s | %8s %8s %9s | %8s %9s | %8s %9s\n", "offset mm", "pieces", "raw bad", "raw open", "vol err", "A bad", "vol err", "B bad", "vol err");
    int raw_bad = 0;
    for (double offset : { 0., 1e-6, -1e-6, 1e-5, -1e-5, 1e-4, -1e-4, 3e-4, -3e-4, 1e-3, -1e-3, 2e-3, -2e-3, 1e-2, -1e-2 }) {
        struct Tally { int bad { 0 }, open { 0 }; double volume { 0. }; } raw, a, b;
        int pieces = 0;
        for (uint64_t seed = 0; seed < 24; ++seed) {
            Rng          rng(seed);
            const double top = double(float(rng.uniform(8., 14.))), side = rng.uniform(30., 50.);
            Project      project;
            // The boss stands free on the face, or shares three side walls with the block.
            const bool   island = seed % 4 < 2;
            const double area   = island ? 13. * 11. : 13. * 30.;
            ModelObject *object = project.import("part", { box({ 0., 0., 0. }, { side, 30., top }) + (island ? box({ 8., 9., 2. }, { 21., 20., top + 7. }) : box({ 0., 0., 2. }, { 13., 30., top + 7. })) });
            Transform3d  pose   = seed % 2 ? rng.rotation() : Transform3d(Transform3d::Identity());
            object->instances.front()->set_transformation(Geometry::Transformation(pose));

            // Record far from the face, then move the plane: the state after the face moved to it.
            CR::CutCall call;
            call.C          = plane_at(pose * Vec3d(5., 5., top + 3.), pose);
            call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
            int op = -1;
            project.cut(object, call, op);
            REQUIRE(op == 0);
            REQUIRE(project.journal.ops[0].outputs.size() == 2);
            project.journal.ops[0].C = plane_at(pose * Vec3d(5., 5., top + offset), pose);

            const indexed_triangle_set source = project.sources.begin()->second;
            const CR::Pieces           replayed = CR::replay(project.journal, project.sources);
            indexed_triangle_set       in_plane = source, up, down;
            its_transform(in_plane, Transform3d(project.journal.ops[0].C.inverse() * pose));
            cut_mesh(in_plane, 0.f, &up, &down);
            for (int i = 0; i < 2; ++i) {
                const bool   upper    = project.journal.ops[0].outputs[i].upper;
                const double expected = upper ? area * 7. : side * 30. * top;
                auto measure = [&](const indexed_triangle_set &m, Tally &t) {
                    // The slab between plane and face is at most 0.02 mm thick. This also accepts the film that the
                    // moved plane of the replay can leave; the corpus test shows it as a wrong bounding box.
                    const double err = std::abs(CR::mesh_volume(m) - expected);
                    const bool   open = its_num_open_edges(m) > 0;
                    t.open += open;
                    t.bad += open || err > 0.0205 * side * 30.;
                    t.volume = std::max(t.volume, err / expected);
                };
                ++pieces;
                // Off z = 0, or a doubled or missing cap would not show in the volume.
                measure(moved(upper ? up : down, Vec3d(0., 0., 25.)), raw);
                REQUIRE(replayed.count({ 0, i }) == 1);
                measure(replayed.at({ 0, i }).mesh.its, a);
                measure(CR::apply_view(CR::derive_view(project.journal, 0, i), source), b);
            }
        }
        raw_bad += raw.bad;
        std::printf("%-10.0e %6d | %8d %8d %9.1e | %8d %9.1e | %8d %9.1e\n", offset, pieces, raw.bad, raw.open, raw.volume, a.bad, a.volume, b.bad, b.volume);
        CHECK(a.bad == 0);
        CHECK(b.bad == 0);
    }
    // When this fails, upstream has fixed cut_mesh() and the workarounds can go.
    CHECK(raw_bad > 0);
}
