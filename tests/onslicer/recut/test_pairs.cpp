// Optional: RECUT_PAIRS names a folder with one folder per pair, each with old.stl and new.stl in the same CAD frame.
// Every old mesh is cut in the same five ways by rule, recorded, and refreshed from the new mesh.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutReload.hpp"

#include <boost/filesystem.hpp>
#include <cstdio>
#include <cstdlib>

using namespace RecutTest;
namespace CR = Slic3r::Recut;

namespace {

struct Plane { std::string name; Vec3d point, normal; };

std::vector<Plane> planes_for(const indexed_triangle_set &mesh)
{
    const BoundingBoxf3 bb = CR::used_bounding_box(mesh);
    std::vector<Plane>  out { { "x", bb.center(), Vec3d::UnitX() }, { "y", bb.center(), Vec3d::UnitY() }, { "z", bb.center(), Vec3d::UnitZ() }, { "tilted", bb.center(), Vec3d(1., 0.2, 0.3).normalized() } };
    // The largest flat face that is not on the outside.
    struct Face { Vec3d n; double d, area; };
    std::vector<Face> faces;
    for (const auto &f : mesh.indices) {
        const Vec3d  a = mesh.vertices[f[0]].cast<double>(), cross = (mesh.vertices[f[1]].cast<double>() - a).cross(mesh.vertices[f[2]].cast<double>() - a);
        const double area = 0.5 * cross.norm();
        if (area < 1.)
            continue;
        const Vec3d n = cross.normalized();
        double      lo = 1e9, hi = -1e9;
        for (int i = 0; i < 8; ++i) {
            const double at = n.dot(Vec3d(i & 1 ? bb.max.x() : bb.min.x(), i & 2 ? bb.max.y() : bb.min.y(), i & 4 ? bb.max.z() : bb.min.z()));
            lo = std::min(lo, at);
            hi = std::max(hi, at);
        }
        const double d = n.dot(a);
        if (d < lo + 0.1 * (hi - lo) || d > hi - 0.1 * (hi - lo))
            continue;
        auto same = std::find_if(faces.begin(), faces.end(), [&](const Face &g) { return g.n.dot(n) > 0.99999 && std::abs(g.d - d) < 0.01; });
        if (same == faces.end())
            faces.push_back({ n, d, area });
        else
            same->area += area;
    }
    if (!faces.empty()) {
        const Face &best = *std::max_element(faces.begin(), faces.end(), [](const Face &a, const Face &b) { return a.area < b.area; });
        out.push_back({ "flush", best.n * best.d + (bb.center() - best.n * best.n.dot(bb.center())), best.n });
    }
    return out;
}

} // namespace

TEST_CASE("Pairs of old and new parts: level, fit and a new cut as reference", "[recut][pairs]")
{
    const char *root = std::getenv("RECUT_PAIRS");
    if (!root || !*root) {
        std::printf("skipped: RECUT_PAIRS is not set\n");
        return;
    }
    const char *only = std::getenv("RECUT_PAIRS_ONLY");
    for (const auto &entry : boost::filesystem::directory_iterator(root)) {
        const std::string pair = entry.path().filename().string();
        if (only && pair != only)
            continue;
        auto read = [&entry](const char *name) {
            TriangleMesh mesh;
            REQUIRE(mesh.ReadSTLFile((entry.path() / name).string().c_str()));
            return mesh.its;
        };
        const indexed_triangle_set old_mesh = read("old.stl"), new_mesh = read("new.stl");
        std::printf("pair %s: open edges %zu -> %zu, bodies %zu -> %zu\n", pair.c_str(), its_num_open_edges(old_mesh), its_num_open_edges(new_mesh), CR::split_solid(old_mesh).size(), CR::split_solid(new_mesh).size());
        for (const Plane &plane : planes_for(old_mesh)) {
            CR::CutCall call;
            call.C          = plane_at(plane.point, rotation_to(plane.normal));
            call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
            int          op = -1;
            Project      project, fresh;
            ModelObject *object = project.import("part", { old_mesh });
            project.cut(object, call, op);
            std::string notes;
            for (CR::Reason r : project.recorded.reasons)
                notes += std::string(" ") + CR::to_string(r);
            if (!project.recorded.can_refresh) {
                std::printf("result %s %s record-failed fit 0 moved 0 dev -1 stock-open 0 |%s\n", pair.c_str(), plane.name.c_str(), notes.c_str());
                continue;
            }
            const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", new_mesh } });
            // The stock cut of the solid that the plan chose.
            double dev = -1.;
            int    stock_open = 0;
            if (!plan.solids.empty() && !plan.solids[0].mesh.indices.empty()) {
                ModelObject *again = fresh.import("part", { plan.solids[0].mesh });
                const int    open  = int(its_num_open_edges(plan.solids[0].mesh) > 0);
                Cut          cut(again, 0, call.C, call.attributes);
                cut.set_offset_for_two_part = true;
                dev = 0.;
                for (const ModelObject *o : cut.perform_with_plane())
                    for (const ModelVolume *v : o->volumes)
                        if (is_solid(*v)) {
                            stock_open += its_num_open_edges(v->mesh().its) > 0 && !open;
                            const bool upper = o->name.size() > 2 && o->name.compare(o->name.size() - 2, 2, "_A") == 0;
                            for (const CR::PiecePlan &p : plan.pieces)
                                if (project.recipe.journal.ops[p.op].outputs[p.output].upper == upper)
                                    dev = std::max(dev, CR::compare(p.mesh, moved(v->mesh().its, v->source.mesh_offset)).max_dev);
                        }
            }
            std::string reasons;
            for (const CR::Finding &f : plan.findings) {
                if (plane.name == "x" && f.op < 0)
                    std::printf("  %s: %s\n", CR::to_string(f.reason), CR::describe(f, plan).c_str());
                char text[80];
                std::snprintf(text, sizeof(text), " %s(%.3g)", CR::to_string(f.reason), f.value);
                reasons += text;
            }
            size_t open = 0;
            for (const CR::PiecePlan &p : plan.pieces)
                open += p.signals.open_edges_new;
            const bool applied = plan.can_apply() && CR::apply_refresh(project.model, project.recipe, plan).ok;
            CHECK(applied == plan.can_apply());
            std::printf("result %s %s %s fit %.3f changed %.3f moved %d dev %.4f stock-open %d open %zu |%s%s\n", pair.c_str(), plane.name.c_str(), CR::to_string(plan.level), plan.solids.empty() ? 1. : plan.solids[0].fit, plan.solids.empty() ? 0. : plan.solids[0].changed,
                        int(!plan.solids.empty() && plan.solids[0].moved), dev, stock_open, open, notes.empty() ? "" : (" recorded:" + notes).c_str(), reasons.c_str());
        }
    }
}

static indexed_triangle_set at_origin(const indexed_triangle_set &mesh) { return CR::translated(mesh, -CR::used_bounding_box(mesh).center()); }

// The same cuts, each half without a record: picks the old file, then reloads. "right": as with a record.
TEST_CASE("Pairs of old and new parts: cuts without a record", "[recut][pairs][pairs_old]")
{
    const char *root = std::getenv("RECUT_PAIRS");
    if (!root || !*root) {
        std::printf("skipped: RECUT_PAIRS is not set\n");
        return;
    }
    const char *only = std::getenv("RECUT_PAIRS_ONLY");
    for (const auto &entry : boost::filesystem::directory_iterator(root)) {
        const std::string pair = entry.path().filename().string();
        if (only && pair != only)
            continue;
        TriangleMesh was, is;
        REQUIRE(was.ReadSTLFile((entry.path() / "old.stl").string().c_str()));
        REQUIRE(is.ReadSTLFile((entry.path() / "new.stl").string().c_str()));
        for (const Plane &plane : planes_for(was.its))
            for (const bool split : { false, true }) {
                CR::CutCall call;
                call.C          = plane_at(plane.point, rotation_to(plane.normal));
                call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
                int          op = -1;
                Project      project;
                ModelObject *object = project.import("part", { was.its });
                if (split && project.split(object).size() < 2)
                    continue;
                const auto            halves = project.cut(object, call, op);
                const CR::SourceFiles files { { "part#0.stl", is.its } };
                const CR::RefreshPlan with = CR::plan_refresh(project.model, project.recipe, files);
                project.recipe             = CR::Recipe();
                std::vector<const ModelVolume *> volumes;
                for (ModelObject *o : halves)
                    for (ModelVolume *v : o->volumes)
                        if (is_solid(*v)) {
                            v->set_part_guid("");
                            v->source            = ModelVolume::Source(); // as in a project of another program
                            v->source.input_file = "old.3mf";
                            volumes.push_back(v);
                        }
                const CR::OldPieces   old  = CR::adopt_old_pieces(project.model, project.recipe, volumes, "/x/part.stl", was.its, {});
                const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { old.source, is.its } });
                int                   right = 0;
                for (const CR::PiecePlan &p : plan.pieces)
                    right += std::any_of(with.pieces.begin(), with.pieces.end(), [&](const CR::PiecePlan &q) { return q.volume_id == p.volume_id && CR::compare(at_origin(p.mesh), at_origin(q.mesh)).within(5e-3, 1e-3); });
                std::string reasons;
                for (const CR::Finding &f : plan.findings)
                    reasons += std::string(" ") + CR::to_string(f.reason);
                for (const auto &[index, text] : CR::reading_choice(plan, project.recipe).readings)
                    std::printf("  reading: %s\n", text.c_str());
                std::printf("old %s %s split %d pieces %zu found %zu equal %zu missing %zu level %s (with a record %s) pieces %zu right %d |%s\n", pair.c_str(), plane.name.c_str(), int(split), volumes.size(), old.found.size(),
                            old.equal.size(), old.missing.size(), CR::to_string(plan.level), CR::to_string(with.level), plan.pieces.size(), right, reasons.c_str());
            }
    }
}

// Splits the old file and prints what a plan for the new one says, with and without Options::pair_bodies, in both directions.
TEST_CASE("Pairs of old and new parts: what became of the bodies", "[recut][pairs][pairs_split]")
{
    const char *root = std::getenv("RECUT_PAIRS");
    if (!root || !*root) {
        std::printf("skipped: RECUT_PAIRS is not set\n");
        return;
    }
    const char *only = std::getenv("RECUT_PAIRS_ONLY");
    for (const auto &entry : boost::filesystem::directory_iterator(root)) {
        const std::string pair = entry.path().filename().string();
        if (only && pair != only)
            continue;
        for (const bool back : { false, true }) {
            auto read = [&entry](const char *name) {
                TriangleMesh mesh;
                REQUIRE(mesh.ReadSTLFile((entry.path() / name).string().c_str()));
                return mesh.its;
            };
            const indexed_triangle_set was = read(back ? "new.stl" : "old.stl"), is = read(back ? "old.stl" : "new.stl");
            if (its_split(was).size() < 2)
                continue;
            Project      project;
            ModelObject *object = project.import("part", { was });
            project.split(object);
            if (!project.recorded.can_refresh) {
                std::printf("split %s%s not recorded\n", pair.c_str(), back ? " back" : "");
                continue;
            }
            for (const bool same_part : { false, true }) {
                CR::Options off, on;
                off.same_part = on.same_part = same_part;
                off.pair_bodies              = false;
                const CR::RefreshPlan a = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", is } }, off), b = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", is } }, on);
                const auto            count = [](const CR::RefreshPlan &plan, CR::Reason reason) { return std::count_if(plan.findings.begin(), plan.findings.end(), [reason](const CR::Finding &f) { return f.reason == reason; }); };
                std::printf("split %s%s same_part %d bodies %zu -> %zu, level %s -> %s, gone %d added %zu, replaced %zu, likely %d\n", pair.c_str(), back ? " back" : "", int(same_part), its_split(was).size(),
                            its_split(is).size(), CR::to_string(a.level), CR::to_string(b.level), int(count(a, CR::Reason::BodyGone)), a.new_bodies.size(), b.replaced.size(),
                            int(std::count_if(b.replaced.begin(), b.replaced.end(), [](const CR::ReplacedBody &r) { return r.likely; })));
            }
        }
    }
}
