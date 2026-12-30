// Optional: runs over a corpus of part versions. RECUT_CORPUS names the folder with manifest.json,
// RECUT_CORPUS_BASE limits the run to one base part, RECUT_CORPUS_CSV receives the signals.
#include "recut_utils.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using json   = nlohmann::json;

namespace {

Vec3d vec(const json &j) { return Vec3d(j[0].get<double>(), j[1].get<double>(), j[2].get<double>()); }

indexed_triangle_set read_stl(const std::string &path)
{
    TriangleMesh mesh;
    REQUIRE(mesh.ReadSTLFile(path.c_str()));
    return mesh.its;
}

Transform3d basis(const json &plane)
{
    Transform3d t = Transform3d::Identity();
    t.linear().col(0) = vec(plane["u_axis"]);
    t.linear().col(1) = vec(plane["v_axis"]);
    t.linear().col(2) = vec(plane["normal"]);
    return t;
}

// A recorded cut spec. Piece names are those of the manifest, "<cut id>.<side>".
struct Recorded
{
    std::unique_ptr<Project>                  project { new Project };
    std::map<std::string, std::pair<int, int>> pieces;
    std::string                                source;
};

Recorded record_spec(const std::string &base, const indexed_triangle_set &mesh, const json &spec, bool rotated)
{
    Recorded     r;
    Project &    project = *r.project;
    ModelObject *root    = project.import(base, { mesh });
    r.source             = root->volumes.front()->name;
    if (rotated)
        root->instances.front()->set_transformation(Geometry::Transformation(Rng(11).rotation()));
    std::map<std::string, ModelObject *> objects { { "root", root } };
    for (const json &cut : spec["cuts"]) {
        ModelObject *      object = objects.at(cut["applies_to"].get<std::string>());
        const ModelVolume *solid  = nullptr;
        for (const ModelVolume *v : object->volumes)
            if (is_solid(*v))
                solid = v;
        REQUIRE(solid);
        Transform3d to_out = Transform3d::Identity();
        if (const auto it = r.pieces.find(cut["applies_to"].get<std::string>()); it != r.pieces.end())
            to_out = CR::derive_view(project.recipe.journal, it->second.first, it->second.second).M;
        const Transform3d M = without_offset(object->instances.front()->get_matrix()) * solid->get_matrix() * Geometry::translation_transform(-solid->source.mesh_offset) * to_out;

        CR::CutCall call;
        call.C = plane_at(M * vec(cut["plane"]["point"]), without_offset(M) * basis(cut["plane"]));
        // The pieces a user keeps; the default is to lay them on the cut face.
        if (cut["keep"]["upper"].get<bool>())
            call.attributes = call.attributes | Attr::KeepUpper | Attr::PlaceOnCutUpper;
        if (cut["keep"]["lower"].get<bool>())
            call.attributes = call.attributes | Attr::KeepLower | Attr::PlaceOnCutLower;
        call.attributes = call.attributes | Attr::CreateDowels;
        for (const json &c : cut["connectors"])
            call.connectors.push_back(connector(c["type"] == "dowel" ? CutConnectorType::Dowel : CutConnectorType::Plug, M * vec(c["position"]), c["radius"].get<double>(), c["depth"].get<double>(),
                                                c["tolerance"].get<double>()));
        CR::add_connector_volumes(*object, call.connectors, call.C);
        int op = -1;
        project.cut(object, call, op);
        REQUIRE(project.recorded.can_refresh);
        for (const LivePiece &p : live_pieces(project))
            if (p.op == op) {
                const std::string name = cut["id"].get<std::string>() + (project.recipe.journal.ops[op].outputs[p.output].upper ? ".upper" : ".lower");
                r.pieces[name]         = { p.op, p.output };
                objects[name]          = p.object;
            }
    }
    return r;
}

struct Check { bool volume, box, closed; double volume_err, box_err; };
Check check(indexed_triangle_set out, const Transform3d &out_to_cad, const json &fact)
{
    its_transform(out, out_to_cad);
    const double        want = fact["volume_mm3"].get<double>();
    Check               c { true, true, its_num_open_edges(out) == 0, 0., 0. };
    const double        have = CR::mesh_volume(out);
    c.volume_err             = std::abs(have - want) / std::max(std::abs(want), 1.);
    c.volume                 = c.volume_err < 1e-3;
    if (want > 1. && !fact["bbox"].is_null()) {
        BoundingBoxf3 bb;
        for (const Vec3d &p : mapped_vertices(out, Transform3d::Identity()))
            bb.merge(p);
        c.box_err = bb.defined ? std::max((bb.min - vec(fact["bbox"]["min"])).cwiseAbs().maxCoeff(), (bb.max - vec(fact["bbox"]["max"])).cwiseAbs().maxCoeff()) : 1e9;
        c.box     = c.box_err < 0.02;
    }
    return c;
}

} // namespace

TEST_CASE("Corpus: refreshed pieces are the reference pieces", "[recut][corpus]")
{
    const char *root = std::getenv("RECUT_CORPUS");
    if (!root || !*root) {
        std::printf("skipped: RECUT_CORPUS is not set\n");
        return;
    }
    const std::string dir = std::string(root) + "/";
    const char *      only = std::getenv("RECUT_CORPUS_BASE"), *csv_path = std::getenv("RECUT_CORPUS_CSV");
    std::ifstream     file(dir + "manifest.json");
    REQUIRE(file);
    const json manifest = json::parse(file);
    FILE *     csv      = csv_path ? std::fopen(csv_path, "w") : nullptr;
    if (csv)
        std::fprintf(csv, "base,variant,spec,label,ambiguous,piece,empty,agreement,back,volume,iou,sec_old,sec_new,cont_old,cont_new,holes_old,holes_new,shells_old,shells_new,open_old,open_new,connector,connector_was,fit,verdict,reasons,source_agree,source_back,"
                          "rigid,size_ratio\n");

    int connectors = 0, clearance_bad = 0;
    double clearance_dev = 0.;
    int pieces = 0, bad = 0, open = 0, stock_open = 0, stock_pieces = 0;
    for (const json &base : manifest["bases"]) {
        const std::string id = base["id"];
        if (only && id != only)
            continue;
        const indexed_triangle_set old_mesh = read_stl(dir + base["mesh"]["path"].get<std::string>());
        CHECK(its_num_open_edges(old_mesh) == 0);
        std::map<std::string, indexed_triangle_set> variants;
        for (const json &v : base["variants"])
            variants[v["id"]] = read_stl(dir + v["mesh"]["path"].get<std::string>());

        for (const json &spec : base["cut_specs"])
            for (bool rotated : { false, true }) {
                INFO(id << " " << spec["id"] << " rotated " << rotated);
                const Recorded     r       = record_spec(id, old_mesh, spec, rotated);
                const CR::Journal &journal = r.project->recipe.journal;
                const auto         live    = live_pieces(*r.project);
                for (const LivePiece &p : live) {
                    ++stock_pieces;
                    if (its_num_open_edges(p.volume->mesh().its) > 0) {
                        ++stock_open;
                        std::printf("  stock cut open: %s/%s rotated %d, output %d\n", id.c_str(), spec["id"].get<std::string>().c_str(), int(rotated), p.output);
                    }
                }
                for (const json &pair : manifest["pairs"]) {
                    if (pair["base"] != id || pair["cut_spec"] != spec["id"])
                        continue;
                    const std::string           variant  = pair["variant"];
                    const indexed_triangle_set &new_mesh = variants.at(variant);
                    const CR::RefreshPlan       plan = CR::plan_refresh(r.project->model, r.project->recipe, { { r.source, new_mesh } });
                    const double source_agree = csv && !rotated ? CR::surface_agreement(old_mesh, new_mesh, 0.05) : 0., source_back = csv && !rotated ? CR::surface_agreement(new_mesh, old_mesh, 0.05) : 0.;
                    const CR::Fingerprint fo = CR::fingerprint(old_mesh), fn = CR::fingerprint(new_mesh);
                    const bool signals = !rotated;
                    std::vector<CR::PieceSignals> all;
                    std::vector<std::string>      rows;
                    std::vector<double>           clearance; // per connector of the first cut, lower of both sides
                    for (const json &fact : pair["facts"]["pieces"]) {
                        const std::string name = fact["piece"];
                        const auto        it   = r.pieces.find(name);
                        if (it == r.pieces.end())
                            continue; // not kept, or cut again
                        const auto [op, output] = it->second;
                        const CR::View             view     = CR::derive_view(journal, op, output);
                        // As planned; for pieces that were cut again, and for refused plans without pieces, from the view.
                        const auto planned = std::find_if(plan.pieces.begin(), plan.pieces.end(), [op = op, output = output](const CR::PiecePlan &p) { return p.op == op && p.output == output; });
                        const indexed_triangle_set viewed = planned == plan.pieces.end() ? CR::apply_view(view, new_mesh) : planned->mesh;
                        ++pieces;
                        const Check c = check(viewed, view.M.inverse(), fact);
                        open += !c.closed;
                        if (!c.volume || !c.box || !c.closed) {
                            ++bad;
                            std::printf("  %s/%s/%s/%s rotated %d: volume err %.1e, box err %.2e mm, closed %d\n", id.c_str(), variant.c_str(), spec["id"].get<std::string>().c_str(), name.c_str(), int(rotated), c.volume_err,
                                        c.box_err, int(c.closed));
                        }
                        if (!signals)
                            continue;
                        const CR::Op &             o        = journal.ops[op];
                        const bool                 upper    = o.outputs[output].upper;
                        const indexed_triangle_set old_view = CR::apply_view(view, old_mesh);
                        const CR::Cell             faces    = CR::faces_in_out(view);
                        const CR::PieceSignals     s        = CR::piece_signals(old_view, viewed, o, upper, faces);
                        const double               back     = CR::surface_agreement(viewed, old_view, 0.05, faces);
                        double                     is = 99., was = 99.;
                        for (size_t i = 0; i < s.connectors_new.size(); ++i) {
                            is  = std::min(is, s.connectors_new[i].along_depth);
                            was = std::min(was, s.connectors_old[i].along_depth);
                        }
                        if (op == 0 && o.outputs.size() == 2 && !s.empty) {
                            clearance.resize(s.connectors_new.size(), 1e9);
                            for (size_t i = 0; i < s.connectors_new.size(); ++i)
                                clearance[i] = std::min(clearance[i], s.connectors_new[i].on_plane);
                        }
                        all.push_back(s);
                        char row[600];
                        std::snprintf(row, sizeof(row), "%s,%d,%.4f,%.4f,%.5f,%.5f,%.3f,%.3f,%d,%d,%d,%d,%d,%d,%zu,%zu,%.3f,%.3f", name.c_str(), int(s.empty), s.agreement, back, s.volume_change, s.section_iou, s.section_old,
                                      s.section_new, s.outlines_old, s.outlines_new, s.holes_old, s.holes_new, s.shells_old, s.shells_new, s.open_edges_old, s.open_edges_new, is, was);
                        rows.push_back(row);
                    }
                    if (!signals)
                        continue;
                    // The manifest measured the clearance on its own, against the area both sides share.
                    const json &cut_fact = pair["facts"]["cuts"][0];
                    if (journal.ops[0].outputs.size() == 2 && all.size() >= 2)
                        for (size_t i = 0; i < clearance.size(); ++i)
                            if (const json &want = cut_fact["connectors"][i]["clearance_mm"]; !want.is_null() && clearance[i] < 1e8 && r.pieces.size() == 2) {
                                ++connectors;
                                const double dev = std::abs(clearance[i] - want.get<double>());
                                clearance_dev    = std::max(clearance_dev, dev);
                                clearance_bad += dev > 0.05;
                                if (dev > 0.05)
                                    std::printf("  clearance %s/%s/%s connector %zu: %.3f, manifest %.3f\n", id.c_str(), variant.c_str(), spec["id"].get<std::string>().c_str(), i, clearance[i], want.get<double>());
                            }
                    const double fit = plan.solids.empty() ? 1. : plan.solids.front().fit;
                    std::string  reasons;
                    for (const CR::Finding &f : plan.findings)
                        if (f.level != CR::Level::Silent && reasons.find(CR::to_string(f.reason)) == std::string::npos)
                            reasons += (reasons.empty() ? "" : "; ") + std::string(CR::to_string(f.reason));
                    if (csv)
                        for (const std::string &row : rows)
                            std::fprintf(csv, "%s,%s,%s,%s,%d,%s,%.4f,%s,\"%s\",%.4f,%.4f,%d,%.4f\n", id.c_str(), variant.c_str(), spec["id"].get<std::string>().c_str(), pair["expected"]["outcome"].get<std::string>().c_str(),
                                         int(pair["expected"]["ambiguous"].get<bool>()), row.c_str(), fit, plan.level == CR::Level::Silent ? "auto" : CR::to_string(plan.level), reasons.c_str(),
                                         source_agree, source_back, 0, (fn.bb_max - fn.bb_min).norm() / (fo.bb_max - fo.bb_min).norm());
                }
            }
    }
    if (csv)
        std::fclose(csv);
    std::printf("corpus %s: stock cuts of the base open %d of %d | %d pieces | bad %d (open %d)\n", only ? only : "all", stock_open, stock_pieces, pieces, bad, open);
    std::printf("clearance: %d connectors, largest difference from the manifest %.3f mm, %d beyond 0.05 mm\n", connectors, clearance_dev, clearance_bad);
    CHECK(pieces > 0);
    CHECK(bad == 0);
}

TEST_CASE("Corpus: a part that moved is noticed, edited or not", "[recut][corpus_shift]")
{
    const char *root = std::getenv("RECUT_CORPUS");
    if (!root || !*root) {
        std::printf("skipped: RECUT_CORPUS is not set\n");
        return;
    }
    const std::string dir  = std::string(root) + "/";
    const char *      only = std::getenv("RECUT_CORPUS_BASE");
    std::ifstream     file(dir + "manifest.json");
    REQUIRE(file);
    const json manifest = json::parse(file);
    for (const json &base : manifest["bases"]) {
        if (only && base["id"] != only)
            continue;
        const indexed_triangle_set old_mesh = read_stl(dir + base["mesh"]["path"].get<std::string>());
        for (const json &v : base["variants"]) {
            const std::string id = v["id"];
            const indexed_triangle_set mesh = read_stl(dir + v["mesh"]["path"].get<std::string>());
            for (const Vec3d &by : { Vec3d(0., 0., 0.), Vec3d(5., -3., 2.), Vec3d(5., 0., 0.), Vec3d(0.5, 0., 0.) }) {
                const indexed_triangle_set now   = moved(mesh, by);
                const auto                 shift = CR::frame_shift(old_mesh, now);
                const Vec3d                want  = by + (id == "v10" ? Vec3d(5., -3., 2.) : Vec3d(0., 0., 0.));
                std::printf("shift %s %s by %.1f %.1f %.1f: found %d right %d rigid %d fit %.3f tight %.3f\n", base["id"].get<std::string>().c_str(), id.c_str(), by.x(), by.y(), by.z(), int(bool(shift)),
                            int(shift ? (*shift - want).norm() < 0.06 : want.norm() == 0.), 0, CR::source_fit(old_mesh, now),
                            CR::surface_agreement(old_mesh, now, 0.05));
            }
        }
    }
}

TEST_CASE("Time of the steps on a dense mesh", "[recut][timing]")
{
    indexed_triangle_set dense = its_make_sphere(40., PI / 200.);
    for (stl_vertex &v : dense.vertices)
        v.x() *= 1.5f;
    auto seconds = [](auto &&f) {
        const auto t = std::chrono::steady_clock::now();
        f();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
    };
    // The top pulled out a little, so that every step has work to do.
    indexed_triangle_set edited = dense;
    for (stl_vertex &v : edited.vertices)
        if (v.z() > 30.f)
            v.z() += 0.2f * (v.z() - 30.f);
    Project      project;
    ModelObject *object = project.import("dense", { dense });
    CR::CutCall  call;
    call.C          = plane_at({ 7., 1., 2. }, rotation_to(Vec3d(1., .2, .1).normalized()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    std::vector<ModelObject *> live;
    const double cut = seconds([&] {
        Cut c(object, 0, call.C, call.attributes);
        c.set_offset_for_two_part = true;
        for (const ModelObject *r : c.perform_with_plane())
            live.push_back(project.model.add_object(*r));
    });
    CR::RecordResult recorded;
    CR::RefreshPlan  plan;
    CR::ApplyResult  applied;
    const double record = seconds([&] { recorded = CR::record_cut(project.recipe, *object, call, live, project.files); });
    REQUIRE(recorded);
    const double planning = seconds([&] { plan = CR::plan_refresh(project.model, project.recipe, { { "dense#0.stl", edited } }); });
    REQUIRE(plan.can_apply());
    const double shift = seconds([&] { CR::frame_shift(dense, edited); });
    const double apply = seconds([&] { applied = CR::apply_refresh(project.model, project.recipe, plan); });
    REQUIRE(applied.ok);
    std::printf("%zu facets: cut %.2f s, record %.2f s, plan %.2f s (search for a move %.2f s), apply %.2f s\n", dense.indices.size(), cut, record, planning, shift, apply);
}
