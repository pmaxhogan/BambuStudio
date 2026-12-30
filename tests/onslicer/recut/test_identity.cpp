// Which recorded piece is a live volume, when its guid is gone or its twin looks the same?
#include "recut_utils.hpp"

#include "libslic3r/onslicer/Random.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutRemember.hpp"

#include <cstdio>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using How    = CR::Match::How;

namespace {

// A box cut in the middle: both halves are the same mesh once they are centered.
std::vector<ModelObject *> cut_box(Project &project, Attrs extra = {})
{
    ModelObject *object = project.import("box", { box({ 0., 0., 0. }, { 60., 40., 20. }) });
    CR::CutCall  call;
    call.C          = plane_at({ 30., 20., 10. }, rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | extra;
    int        op     = -1;
    const auto pieces = project.cut(object, call, op);
    REQUIRE(op == 0);
    REQUIRE(pieces.size() == 2);
    REQUIRE(project.recipe.journal.ops[0].outputs.size() == 2);
    return pieces;
}

int recorded_side(const Project &project, const ModelVolume &v)
{
    for (int i = 0; i < 2; ++i)
        if (project.recipe.journal.ops[0].outputs[i].guid == v.part_guid())
            return i;
    return -1;
}

} // namespace

TEST_CASE("Identical halves of a box are told apart or refused", "[recut][identity]")
{
    const Attrs extra = GENERATE(Attrs(), Attrs(Attr::PlaceOnCutUpper) | Attr::PlaceOnCutLower, Attrs(Attr::FlipUpper) | Attr::FlipLower);
    Project     project;
    const auto  pieces = cut_box(project, extra);
    REQUIRE(CR::same_shape(project.recipe.journal.ops[0].outputs[0].gens[0].fp, project.recipe.journal.ops[0].outputs[1].gens[0].fp));
    for (ModelObject *o : pieces) {
        ModelVolume &v    = *o->volumes.front();
        const int    side = recorded_side(project, v);
        REQUIRE(side >= 0);
        CR::Match m = CR::resolve(project.recipe.journal, v);
        CHECK(m.how == How::Guid);
        CHECK(m.output == side);

        v.set_part_guid("");
        m = CR::resolve(project.recipe.journal, v);
        CHECK(m.how == How::MeshOffset);
        CHECK(m.output == side);

        const Vec3d offset    = v.source.mesh_offset;
        v.source.mesh_offset  = Vec3d::Zero();
        m                     = CR::resolve(project.recipe.journal, v);
        CHECK(m.how == How::ObjectName);
        CHECK(m.output == side);

        const std::string name = o->name;
        o->name                = "renamed";
        m                      = CR::resolve(project.recipe.journal, v);
        CHECK(m.how == How::Ambiguous);
        CHECK_FALSE(m.found());
        v.source.mesh_offset = offset;
        o->name              = name;
    }
}

TEST_CASE("Mirrored halves have different fingerprints", "[recut][identity]")
{
    // The two ends of an L are mirror images: same volume, area, box and second moments.
    const indexed_triangle_set a = box({ 0., 0., 0. }, { 10., 10., 5. }) + box({ 0., 0., 0. }, { 4., 10., 15. });
    indexed_triangle_set       b = a;
    for (stl_vertex &v : b.vertices)
        v.x() = 10.f - v.x();
    its_flip_triangles(b);
    TriangleMesh ma(a), mb(b);
    for (TriangleMesh *m : { &ma, &mb }) {
        const Vec3d center = m->bounding_box().center();
        m->translate(-center.cast<float>());
    }
    CR::Fingerprint fa = CR::fingerprint(ma.its), fb = CR::fingerprint(mb.its);
    CHECK((fa.second_moments - fb.second_moments).norm() < 1e-3 * fa.second_moments.norm());
    CHECK_FALSE(CR::same_shape(fa, fb));
    fb.centroid = fa.centroid;
    CHECK(CR::same_shape(fa, fb)); // so the centroid is what separates them
}

TEST_CASE("An edited piece and an unrelated part are not matched", "[recut][identity]")
{
    Project      project;
    const auto   pieces = cut_box(project);
    ModelVolume &v      = *pieces.front()->volumes.front();
    v.set_mesh(moved(v.mesh().its, Vec3d(0., 0., 0.)) + box({ -3., -3., 0. }, { 3., 3., 25. }));
    CHECK(CR::resolve(project.recipe.journal, v).how == How::Stale);
    v.set_part_guid("");
    CHECK(CR::resolve(project.recipe.journal, v).how == How::None);
    CHECK(CR::resolve(project.recipe.journal, *project.import("other", { bracket() })->volumes.front()).how == How::None);
}

TEST_CASE("A copied piece is found and shares the guid of its original", "[recut][identity]")
{
    Project      project;
    const auto   pieces = cut_box(project);
    ModelObject *copy   = project.model.add_object(*pieces.front());
    const CR::Match a = CR::resolve(project.recipe.journal, *pieces.front()->volumes.front()), b = CR::resolve(project.recipe.journal, *copy->volumes.front());
    CHECK(a.how == How::Guid);
    CHECK(b.how == How::Guid);
    CHECK(a.output == b.output);
}

TEST_CASE("The record is gone through once for all parts of a project", "[recut][identity][count]")
{
    Project    project;
    const auto pieces = cut_box(project);
    for (int i = 0; i < 20; ++i)
        project.model.add_object(*pieces.front());
    std::vector<const ModelVolume *> all;
    for (const ModelObject *o : project.model.objects)
        for (const ModelVolume *v : o->volumes)
            all.push_back(v);
    REQUIRE(all.size() == 22);
    size_t before = CR::used_up_made();
    CHECK(CR::find_live(project.model, project.recipe.journal).size() == 22);
    CHECK(CR::used_up_made() - before == 1);
    before = CR::used_up_made();
    CHECK(CR::find_pieces(project.recipe.journal, all).volumes.size() == 22);
    CHECK(CR::used_up_made() - before == 1);
}

TEST_CASE("The journal survives text and refuses what it cannot read", "[recut][json]")
{
    Project      project;
    ModelObject *object = project.import("a&b <\"q\"> \xC3\xA9", { bracket() });
    CR::CutCall  call;
    call.C          = plane_at({ 40., 20., 7. }, Rng(3).rotation());
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    call.connectors = { connector(CutConnectorType::Plug, { 40., 20., 7. }, 2., 5., 0.1) };
    int op = -1;
    project.cut(object, call, op);
    REQUIRE(op == 0);
    const std::string text = CR::to_json(project.recipe.journal);
    for (char c : text)
        REQUIRE((c >= 32 && c < 127 && c != '&' && c != '<' && c != '>'));
    const auto back = CR::from_json(text);
    REQUIRE(back);
    CHECK(CR::to_json(*back) == text);
    CHECK(back->solids[0].file == project.recipe.journal.solids[0].file);
    CHECK((back->ops[0].C.matrix() - call.C.matrix()).cwiseAbs().maxCoeff() == 0.);

    CHECK_FALSE(CR::from_json(""));
    CHECK_FALSE(CR::from_json("[]"));
    CHECK_FALSE(CR::from_json(text.substr(0, text.size() / 2)));
    CR::Journal newer = project.recipe.journal;
    newer.schema      = CR::Journal::CurrentSchema + 1;
    CHECK_FALSE(CR::from_json(CR::to_json(newer)));
}

TEST_CASE("Random numbers are the same with every compiler and library", "[recut][random]")
{
    // The numbers come from another implementation, in Python. When one of them differs, this platform picks other
    // points of a part, and can decide otherwise about the same project.
    CR::Random unit(1), digit(1), large(1), order(1);
    for (double expected : { 0.417022004702574, 0.7203244934421581, 0.00011437481734488664, 0.30233257263183977 })
        CHECK(unit.unit() == expected);
    for (uint32_t expected : { 5, 9, 4, 8, 3, 3, 1, 1 })
        CHECK(digit.below(10) == expected);
    for (uint32_t expected : { 1791095845u, 1282876139u, 93770124u, 1005303368u, 1298508491u, 1290846341u })
        CHECK(large.below(3000000000u) == expected);
    std::vector<int> v { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    order.shuffle(v);
    CHECK(v == std::vector<int> { 0, 8, 2, 7, 6, 1, 3, 4, 9, 5 });
}

TEST_CASE("An unrecorded piece whose outline was moved along the cut plane is found", "[recut][infer][regression]")
{
    // This one failed in the first run on Windows: 0.0052 mm over a limit of 0.005, as its pose was not exact.
    Rng                        rng(0, true);
    Project                    project;
    const indexed_triangle_set source = bracket();
    ModelObject *              object = project.import("part", { source });
    object->instances.front()->set_transformation(Geometry::Transformation(Transform3d(rng.rotation() * without_offset(object->instances.front()->get_matrix()))));
    CR::CutCall call;
    call.C          = plane_at(object->instance_bounding_box(0, true).center(), rng.rotation());
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::PlaceOnCutUpper;
    int op          = -1;
    project.cut(object, call, op);
    REQUIRE(op == 0);
    for (const LivePiece &p : live_pieces(project)) {
        const auto inferred = CR::infer_view(p.volume->mesh().its, source);
        REQUIRE(inferred);
        const CR::Deviation dev = CR::compare(p.volume->mesh().its, CR::apply_view(inferred->view, inferred->solid));
        std::printf("seed 0, piece %d: %.1e mm (limit 1.0e-03; it was 5.2e-03)\n", p.output, dev.max_dev);
        CHECK(inferred->reproduced);
        CHECK(dev.max_dev < 1e-3);
    }
}

TEST_CASE("The pose and planes of an unrecorded piece are found from its source", "[recut][infer]")
{
    int found[3] = { 0, 0, 0 }, pieces[3] = { 0, 0, 0 };
    double worst = 0., worst_off = 0., nearest_miss = 1e9;
    for (uint64_t i = 0; i < 60 * uint64_t(many_seeds()); ++i) {
        const uint64_t seed      = i / 2;
        const bool     backwards = i % 2 == 1;
        INFO("seed " << seed << (backwards ? " backwards" : ""));
        Rng                        rng(seed, backwards);
        Project                    project;
        const indexed_triangle_set source = bracket();
        ModelObject *              object = project.import("part", { source });
        std::vector<ModelObject *> live { object };
        for (int level = 0; level < 1 + int(seed % 3); ++level) {
            ModelObject *target = live.front();
            target->instances.front()->set_transformation(Geometry::Transformation(Transform3d(rng.rotation() * without_offset(target->instances.front()->get_matrix()))));
            CR::CutCall         call;
            const BoundingBoxf3 bb = target->instance_bounding_box(0, true);
            call.C                 = plane_at(bb.center(), rng.rotation());
            call.attributes        = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::PlaceOnCutUpper;
            int op                 = -1;
            live                   = project.cut(target, call, op);
            REQUIRE(op >= 0);
        }
        for (const LivePiece &p : live_pieces(project)) {
            const int depth = int(CR::derive_view(project.recipe.journal, p.op, p.output).cells.front().size()) - 1;
            ++pieces[depth];
            const auto inferred = CR::infer_view(p.volume->mesh().its, source);
            if (!inferred) {
                std::printf("  seed %d piece %d.%d: no pose, facets %zu\n", int(seed), p.op, p.output, p.volume->mesh().its.indices.size());
                continue;
            }
            const indexed_triangle_set again = CR::apply_view(inferred->view, inferred->solid);
            const CR::Deviation        dev   = CR::compare(p.volume->mesh().its, again);
            const double               off   = CR::deviation_off_planes(p.volume->mesh().its, again, CR::faces_in_out(inferred->view));
            found[depth] += inferred->reproduced;
            if (inferred->reproduced) {
                worst     = std::max(worst, dev.max_dev);
                worst_off = std::max(worst_off, off);
            } else
                nearest_miss = std::min(nearest_miss, std::max(off / 5e-3, dev.max_dev / 0.05));
            if (!inferred->reproduced)
                std::printf("  seed %d piece %d.%d: facets %zu, matched %.3f, poses %d, planes %zu of %zu, dev %.4f vol %.1e, shells %zu, wanted %zu\n", int(seed), p.op, p.output, p.volume->mesh().its.indices.size(),
                            inferred->matched, inferred->poses, inferred->view.cells.front().size(), CR::derive_view(project.recipe.journal, p.op, p.output).cells.front().size(), dev.max_dev, dev.volume_rel,
                            its_number_of_patches(again), its_number_of_patches(p.volume->mesh().its));
        }
    }
    std::printf("worst that was accepted: %.1e mm at the planes (limit 0.05), %.1e mm elsewhere (limit 0.005); nearest that was refused: %.1f times a limit\n", worst, worst_off, nearest_miss);
    // The pose has to be that good, or the limit decides by chance.
    CHECK(worst_off < 1e-3);
    std::printf("inferred and reproduced: %d of %d pieces after 1 cut, %d of %d after 2, %d of %d after 3\n", found[0], pieces[0], found[1], pieces[1], found[2], pieces[2]);
    CHECK(found[0] + pieces[0] / 100 >= pieces[0]); // all, unless RECUT_MANY_SEEDS is set
    // Deeper pieces of this coarse part keep few whole source triangles.
    CHECK(found[1] + found[2] >= (pieces[1] + pieces[2]) / 2);
    // A piece of another part is not explained.
    const auto other = CR::infer_view(box({ 0., 0., 0. }, { 11., 13., 17. }), bracket());
    CHECK((!other || !CR::compare(box({ 0., 0., 0. }, { 11., 13., 17. }), CR::apply_view(other->view, bracket())).within(5e-3, 1e-3)));
}
