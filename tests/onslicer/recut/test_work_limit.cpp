// What a plan may take: counted in triangles, so that each computer gives the same answer.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutDetail.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <sstream>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::Level;
using CR::Reason;

namespace {
enum class Kind { Planes, Splits };
// A ball that no cut touches, and a column that each cut takes a slice from. So the mesh keeps about its size.
indexed_triangle_set ball_and_column(double width, int triangles)
{
    return CR::normalized(together(moved(its_make_sphere(30., 2. * PI / std::sqrt(double(triangles))), Vec3d(0., 0., -40.)), box({ -10., -10., 0. }, { width, 10., 500. })));
}
// A part at the end of a chain of steps. The record is written by hand: making the cuts takes longer than the plan.
struct Long
{
    Project              p;
    ModelVolume *        volume { nullptr };
    int                  steps;
    int                  triangles;
    indexed_triangle_set new_file;

    Long(Kind kind, int steps, int triangles_wanted, int dowels = 0) : steps(steps)
    {
        const indexed_triangle_set old_file = ball_and_column(10., triangles_wanted);
        new_file                            = ball_and_column(10.4, triangles_wanted);
        triangles                           = int(old_file.indices.size());
        const std::string id                = CR::content_id(old_file);
        CR::Journal &     journal           = p.recipe.journal;
        p.recipe.solids[id]                 = old_file;
        journal.solids.push_back({ "part.stl", true, { { id, Vec3d::Zero() } } });
        double height = 500.;
        for (int k = 0; k < steps; ++k) {
            CR::Op         op;
            CR::Generation gen;
            op.inputs.push_back(k == 0 ? CR::Input { 0, -1, -1, Transform3d::Identity() } : CR::Input { 0, k - 1, 0, Transform3d::Identity() });
            if (kind == Kind::Splits) {
                op.mode = CR::Mode::Split;
                gen.all = true;
            } else {
                height -= 2.;
                op.C = Geometry::translation_transform(Vec3d(0., 0., height));
                for (int i = 0; k == 0 && i < dowels; ++i)
                    op.connectors.push_back(connector(CutConnectorType::Dowel, Vec3d(-6. + 12. * i / dowels, 0., height), 0.5, 3. + 3. * i / dowels, 0.1));
            }
            op.outputs.push_back({ 0, kind == Kind::Splits, "step-" + std::to_string(k), "part", { gen } });
            journal.ops.push_back(std::move(op));
        }
        // The one part in the project is the last piece.
        CR::Pieces                  pieces(journal, old_file, 0, CR::Options().plane_snap);
        const indexed_triangle_set *piece = pieces.mesh({ steps - 1, 0 });
        REQUIRE(piece);
        CR::Generation &shown = journal.ops.back().outputs[0].gens[0];
        shown.c               = CR::used_bounding_box(*piece).center();
        const TriangleMesh mesh(CR::translated(*piece, -shown.c));
        shown.fp             = CR::fingerprint(mesh.its);
        ModelObject *object  = p.model.add_object();
        object->name         = "part";
        volume               = object->add_volume(mesh, false);
        volume->name         = "part";
        volume->source.mesh_offset = shown.c;
        volume->set_transformation(Geometry::translation_transform(shown.c));
        volume->set_part_guid(journal.ops.back().outputs[0].guid);
        object->add_instance();
    }
    CR::RefreshPlan plan(const CR::Options &options = {}) const { return CR::plan_refresh(p.model, p.recipe, CR::SourceFiles { { "part.stl", new_file } }, options); }
};
bool is_refused(const CR::RefreshPlan &plan)
{
    return plan.level == Level::Refuse && plan.pieces.empty() && plan.splits.empty() && !plan.can_apply() &&
           std::count_if(plan.findings.begin(), plan.findings.end(), [](const CR::Finding &f) { return f.reason == Reason::TooLarge && f.solid == 0; }) == 1;
}
} // namespace

TEST_CASE("A plan counts what it does and keeps", "[recut][work]")
{
    // The bodies of the shape do not touch, and each cut takes a slice off its end, so the numbers are nearly exact.
    SECTION("cuts in a row")
    {
        const int             n = GENERATE(1, 3, 6);
        const Long            s(Kind::Planes, n, 10000);
        const CR::RefreshPlan plan = s.plan();
        REQUIRE(plan.pieces.size() == 1);
        // For the old and the new file: each piece of the chain is cut from the whole part, the k-th one with k planes. Each
        // is compared at its cut face: one section of the old piece and one of the new one.
        // Before that the old and the new file are taken apart once, for the bodies of the part.
        const double files = 2. * 3., cuts = 2. * n * (n + 1) / 2., sections = 2. * n / 3.;
        INFO(n << " cuts, " << s.triangles << " triangles, " << plan.work.done << " done, " << plan.work.most_kept << " kept");
        CHECK(plan.work.done / s.triangles == Approx(files + cuts + sections).epsilon(0.02));
        CHECK(plan.work.most_kept / s.triangles == Approx(2. * n + 1.).epsilon(0.02));
        CHECK(plan.work.kept / s.triangles == Approx(1.).epsilon(0.02)); // the piece in the plan
    }
    SECTION("splits in a row")
    {
        const int             n = GENERATE(1, 4);
        const Long            s(Kind::Splits, n, 10000);
        const CR::RefreshPlan plan = s.plan();
        REQUIRE(plan.pieces.size() == 1);
        INFO(n << " splits, " << s.triangles << " triangles, " << plan.work.done << " done, " << plan.work.most_kept << " kept");
        CHECK(plan.work.done / s.triangles == Approx(2. * 3. * (n + 1)).epsilon(0.02));
        CHECK(plan.work.most_kept / s.triangles == Approx(2. * 2. * n + 1.).epsilon(0.02)); // the bodies and the piece of each
        CHECK(plan.work.kept / s.triangles == Approx(1.).epsilon(0.02));
    }
}

TEST_CASE("A part that takes more than the limits is refused and stays as it is", "[recut][work]")
{
    const Kind            kind = GENERATE(Kind::Planes, Kind::Splits);
    const Long            s(kind, 4, 10000);
    const CR::RefreshPlan full = s.plan();
    REQUIRE(full.pieces.size() == 1);
    REQUIRE_FALSE(full.has(Reason::TooLarge));

    // Exactly what it takes is enough, less is not.
    CR::Options options;
    options.max_work = full.work.done;
    options.max_kept = full.work.most_kept;
    CHECK(s.plan(options).pieces.size() == 1);
    const bool by_work = GENERATE(true, false);
    INFO((kind == Kind::Planes ? "cuts" : "splits") << (by_work ? ", work" : ", kept"));
    (by_work ? options.max_work : options.max_kept) -= 1.;
    const CR::RefreshPlan plan = s.plan(options);
    CHECK(is_refused(plan));
    CHECK(plan.work.done <= options.max_work);
    CHECK(plan.work.most_kept <= options.max_kept);
    CHECK(plan.work.kept == 0.);

    // Nobody can say that it goes on all the same.
    CHECK_FALSE(CR::can_override(Reason::TooLarge));
    options.levels[Reason::TooLarge] = Level::Warn;
    CHECK(is_refused(s.plan(options)));
    Model &           model  = const_cast<Model &>(s.p.model);
    CR::Recipe        recipe = s.p.recipe;
    const std::string was    = CR::to_json(recipe.journal), mesh = CR::content_id(s.volume->mesh().its);
    CHECK_FALSE(CR::apply_refresh(model, recipe, plan).ok);
    CHECK(CR::to_json(recipe.journal) == was);
    CHECK(CR::content_id(s.volume->mesh().its) == mesh);
}

TEST_CASE("The same part with fewer triangles is not refused", "[recut][work]")
{
    const Long  fine(Kind::Planes, 4, 40000), coarse(Kind::Planes, 4, 10000);
    CR::Options options;
    options.max_work = 0.5 * fine.plan().work.done;
    CHECK(is_refused(fine.plan(options)));
    CHECK(coarse.plan(options).pieces.size() == 1);
}

TEST_CASE("The code and the level of a part that is too large", "[recut][work]")
{
    CHECK(std::string(CR::to_string(Reason::TooLarge)) == "too-large");
    CHECK(CR::default_level(Reason::TooLarge) == Level::Refuse);
}

// ---- Only measures -------------------------------------------------------------------------

// WORK_RUN="planes 76 100000 0": kind, steps, triangles, dowels. One call for each, about a minute at the limit.
TEST_CASE("What a plan takes at the limits", "[.measure][work]")
{
    const char *run = std::getenv("WORK_RUN");
    if (!run) {
        std::printf("skipped: WORK_RUN is not set\n");
        return;
    }
    std::string        kind;
    int                steps = 0, triangles = 0, dowels = 0;
    std::istringstream words(run);
    words >> kind >> steps >> triangles >> dowels;
    REQUIRE(steps > 0);
    if (kind == "pieces") { // a ball in slices, all of them in the project, and dowels on each cut
        const double fine = 2. * PI / std::sqrt(double(triangles));
        Project      p;
        ModelObject *left = p.import("part", { its_make_sphere(30., fine) });
        size_t       made = 0;
        for (int k = 0; k < steps; ++k) {
            CR::CutCall call;
            call.C          = Geometry::translation_transform(Vec3d(0., 0., -20. + 40. * (k + 1) / (steps + 1)));
            call.attributes = ModelObjectCutAttributes(Attr::KeepUpper) | Attr::KeepLower;
            int  op         = -1;
            const std::vector<ModelObject *> both = p.cut(left, call, op);
            REQUIRE(p.recorded.reasons.empty());
            REQUIRE(both.size() == 2);
            for (int i = 0; i < dowels; ++i)
                p.recipe.journal.ops[size_t(op)].connectors.push_back(connector(CutConnectorType::Dowel, Vec3d(-6. + 12. * i / dowels, 0., call.C.translation().z()), 0.5, 3. + 3. * i / dowels, 0.1));
            left = both.front(); // the upper one
            made = p.model.objects.size();
        }
        const auto            begin   = std::chrono::steady_clock::now();
        const CR::RefreshPlan plan    = CR::plan_refresh(p.model, p.recipe, CR::SourceFiles { { p.files.begin()->first, its_make_sphere(30.1, fine) } });
        const double          seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        std::printf("WORK %s: %d triangles, %d parts, %.2f s, %.1f million done of %.0f, %.1f million kept of %.0f\n", run, int(p.files.begin()->second.indices.size()), int(plan.pieces.size()), seconds,
                    plan.work.done / 1e6, CR::Options().max_work / 1e6, plan.work.most_kept / 1e6, CR::Options().max_kept / 1e6);
        CHECK(made == size_t(steps) + 1);
        CHECK(plan.pieces.size() == made);
        return;
    }
    const Long            s(kind == "splits" ? Kind::Splits : Kind::Planes, steps, triangles, dowels);
    const auto            begin   = std::chrono::steady_clock::now();
    const CR::RefreshPlan plan    = s.plan();
    const double          seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    std::printf("WORK %s: %d triangles, %.2f s, %.1f million done of %.0f, %.1f million kept of %.0f, %s\n", run, s.triangles, seconds, plan.work.done / 1e6, CR::Options().max_work / 1e6, plan.work.most_kept / 1e6,
                CR::Options().max_kept / 1e6, plan.has(Reason::TooLarge) ? "refused" : "taken");
    CHECK(plan.work.done > 0.);
}
