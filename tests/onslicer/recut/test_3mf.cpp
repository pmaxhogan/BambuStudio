// The journal and the pieces go through the real project file writer and reader.
#include "recut_utils.hpp"

#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/onslicer/OpenedFiles.hpp"
#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#include <set>
#include <sstream>
#include <tuple>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using How    = CR::Match::How;

namespace {

const char *const Key = CR::MetadataKey;

struct TempDir
{
    boost::filesystem::path path { test_folder() };
    TempDir() { boost::filesystem::create_directories(path); set_temporary_dir(path.string()); }
    ~TempDir() { boost::system::error_code ec; boost::filesystem::remove_all(path, ec); }
};

bool load(const std::string &path, Model &out)
{
    DynamicPrintConfig         loaded;
    ConfigSubstitutionContext  context(ForwardCompatibilitySubstitutionRule::Enable);
    PlateDataPtrs              plates;
    std::vector<Preset *>      presets;
    bool                       is_bbl = false;
    Semver                     version;
    const bool ok = load_bbs_3mf(path.c_str(), &loaded, &context, &out, &plates, &presets, &is_bbl, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig | LoadStrategy::LoadAuxiliary | LoadStrategy::AddDefaultInstances);
    release_PlateData_list(plates);
    return ok && is_bbl;
}

bool round_trip(const TempDir &dir, Model &in, Model &out)
{
    const std::string  path = (dir.path / "project.3mf").string();
    DynamicPrintConfig config; // full_print_config() holds an enum without a key map, which the writer cannot print
    StoreParams        params;
    params.path     = path.c_str();
    params.model    = &in;
    params.config   = &config;
    params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::ShareMesh;
    if (!store_bbs_3mf(params))
        return false;
    return load(path, out);
}

void set_metadata(Model &model, const std::string &key, const std::string &value)
{
    if (!model.model_info)
        model.model_info = std::make_shared<ModelInfo>();
    model.model_info->metadata_items[key] = value;
}

std::string metadata(const Model &model, const std::string &key)
{
    if (!model.model_info)
        return "(no model info)";
    const auto it = model.model_info->metadata_items.find(key);
    return it == model.model_info->metadata_items.end() ? "(missing)" : it->second;
}

std::vector<Vec3d> world_points(const ModelObject &o, const ModelVolume &v) { return mapped_vertices(v.mesh().its, o.instances.front()->get_matrix() * v.get_matrix()); }

} // namespace

TEST_CASE("Model metadata survives the project file", "[recut_3mf][metadata]")
{
    TempDir      dir;
    Model        in, out;
    ModelObject *o = in.add_object();
    o->name        = "box";
    o->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 10., 10., 10. })));
    o->add_instance();
    const std::string plain = "{\"a\":[1.25,-3e-17],\"b\":\"x\"}", special = "a&b<c>\"d\" 'e'", literal = "&amp;", big(300000, 'x');
    set_metadata(in, Key, plain);
    set_metadata(in, "CutRecipeSpecial", special);
    set_metadata(in, "CutRecipeLiteral", literal);
    set_metadata(in, "CutRecipeBig", big);
    REQUIRE(round_trip(dir, in, out));
    CHECK(metadata(out, Key) == plain);
    CHECK(metadata(out, "CutRecipeBig") == big);
    std::printf("metadata: special came back as [%s], literal &amp; as [%s]\n", metadata(out, "CutRecipeSpecial").c_str(), metadata(out, "CutRecipeLiteral").c_str());
}

TEST_CASE("A sidecar below Auxiliaries survives two saves", "[recut_3mf][sidecar]")
{
    TempDir      dir;
    Model        first, second, third;
    ModelObject *o = first.add_object();
    o->name        = "box";
    o->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 10., 10., 10. })));
    o->add_instance();

    // Binary content, all byte values, larger than one zip block.
    std::string blob(200000, 0);
    for (size_t i = 0; i < blob.size(); ++i)
        blob[i] = char((i * 31 + i / 251) & 0xff);
    const std::string                        folder = CR::SidecarFolder;
    const std::map<std::string, std::string> files { { folder + "/recut.json", "{\"schema\":1}" }, { folder + "/src-0123456789ab.stl", blob }, { "Onshape/link.json", "{}" }, { folder + "/empty", "" } };
    auto path = [](Model &m, const std::string &name) { return boost::filesystem::path(m.get_auxiliary_file_temp_path()) / name; };
    auto read = [](const boost::filesystem::path &p) {
        std::ifstream in(p.string(), std::ios::binary);
        return in ? std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) : std::string("(missing)");
    };
    for (const auto &[name, content] : files) {
        boost::filesystem::create_directories(path(first, name).parent_path());
        std::ofstream(path(first, name).string(), std::ios::binary) << content;
    }
    REQUIRE(round_trip(dir, first, second));
    REQUIRE(path(first, "x") != path(second, "x"));
    REQUIRE(round_trip(dir, second, third));
    for (Model *m : { &second, &third })
        for (const auto &[name, content] : files) {
            INFO(name);
            if (content.empty())
                CHECK(read(path(*m, name)) == "(missing)"); // the reader skips empty files
            else
                CHECK(read(path(*m, name)) == content);
        }
}

TEST_CASE("The centering shift is saved, with an input file and without one", "[recut_3mf][frames]")
{
    const bool   from_file = GENERATE(true, false);
    TempDir      dir;
    Project      project;
    Model        out;
    ModelVolume &v = *project.import("part", { bracket() })->volumes.front();
    v.source.input_file = from_file ? "/some/folder/part.stl" : "";
    REQUIRE(v.source.mesh_offset.norm() > 1.);
    REQUIRE(round_trip(dir, project.model, out));
    const ModelVolume &loaded = *out.objects.front()->volumes.front();
    CHECK((loaded.source.mesh_offset - v.source.mesh_offset).norm() < 1e-6);
}

TEST_CASE("Parts of a split without a record lack their file, at the latest when the project is opened again", "[recut_3mf][old][split]")
{
    const bool   named = GENERATE(false, true);
    TempDir      dir;
    Project      project;
    Model        before, out;
    ModelObject *object = project.import("part", { box({ 0., 0., 0. }, { 20., 30., 10. }) + box({ 40., 0., 0. }, { 55., 12., 25. }) });
    object->volumes[0]->source.input_file = "/some/folder/part.stl";
    before.add_object(*object);
    REQUIRE(object->volumes[0]->split(16, 1.f) == 2);
    if (named)
        CR::keep_origin(*before.objects[0], object->volumes);
    for (const ModelVolume *v : object->volumes)
        CHECK(CR::lacks_file(*v) == named);
    REQUIRE(round_trip(dir, project.model, out));
    REQUIRE(out.objects.front()->volumes.size() == 2);
    for (const ModelVolume *v : out.objects.front()->volumes)
        CHECK(CR::lacks_file(*v));
}

TEST_CASE("Pieces loaded from a project file are found and refreshed in place", "[recut_3mf][identity]")
{
    // A box cut in the middle has identical halves; the bracket is the ordinary case.
    const bool twin = GENERATE(true, false);
    const bool turn = GENERATE(false, true);
    // An imported part knows its file; one made in the program does not.
    const bool from_file = GENERATE(true, false);
    INFO("twin " << twin << ", turned " << turn << ", from file " << from_file);
    TempDir                    dir;
    Project                    project;
    const indexed_triangle_set old_mesh = twin ? box({ 0., 0., 0. }, { 60., 40., 20. }) : bracket();
    const indexed_triangle_set new_mesh = old_mesh + box({ 12., 8., 5. }, { 18., 14., 40. });
    ModelObject *              object   = project.import("part", { old_mesh });
    if (from_file)
        object->volumes.front()->source.input_file = "/some/folder/part#0.stl";
    Transform3d                pose     = turn ? Rng(7).rotation() : Transform3d(Transform3d::Identity());
    pose.translation()                  = Vec3d(120., 110., 15.);
    object->instances.front()->set_transformation(Geometry::Transformation(pose));
    CR::CutCall call;
    call.C          = plane_at(without_offset(pose) * Vec3d(30., 20., 10.), without_offset(pose) * rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::PlaceOnCutUpper | Attr::CreateDowels;
    if (twin) {
        call.connectors = { connector(CutConnectorType::Plug, call.C * Vec3d(0., 0., 0.), 3., 6., 0.1) };
        CR::add_connector_volumes(*object, call.connectors, call.C);
    }
    int op = -1;
    project.cut(object, call, op);
    REQUIRE(op == 0);
    set_metadata(project.model, Key, CR::to_json(project.recipe.journal));

    // What the file does to the frames, after one and after two saves. Objects and volumes keep their order.
    for (int saves : { 1, 2 }) {
        Model once, twice;
        REQUIRE(round_trip(dir, project.model, once));
        if (saves == 2)
            REQUIRE(round_trip(dir, once, twice));
        const Model &out = saves == 2 ? twice : once;
        REQUIRE(out.objects.size() == project.model.objects.size());
        double shift = 0., mesh = 0., world = 0., V = 0., I = 0.;
        int    guids = 0, volumes = 0, folded = 0;
        for (size_t oi = 0; oi < out.objects.size(); ++oi) {
            const ModelObject &a = *project.model.objects[oi], &b = *out.objects[oi];
            CHECK(a.name == b.name);
            REQUIRE(a.volumes.size() == b.volumes.size());
            I = std::max(I, (a.instances.front()->get_matrix().matrix() - b.instances.front()->get_matrix().matrix()).cwiseAbs().maxCoeff());
            for (size_t vi = 0; vi < a.volumes.size(); ++vi) {
                const ModelVolume &va = *a.volumes[vi], &vb = *b.volumes[vi];
                CHECK(va.cut_info.is_connector == vb.cut_info.is_connector);
                CHECK(va.type() == vb.type());
                if (is_solid(va)) {
                    ++volumes;
                    guids += va.part_guid() == vb.part_guid();
                    shift = std::max(shift, (va.source.mesh_offset - vb.source.mesh_offset).norm());
                    folded += (vb.get_matrix().matrix() - va.get_matrix().matrix()).cwiseAbs().maxCoeff() > 1e-4;
                }
                V     = std::max(V, (va.get_matrix().matrix() - vb.get_matrix().matrix()).cwiseAbs().maxCoeff());
                mesh  = std::max(mesh, vertex_set_deviation(va.mesh().its, vb.mesh().its));
                const PointSet pa(world_points(a, va)), pb(world_points(b, vb));
                for (const Vec3d &p : pa.points)
                    world = std::max(world, pb.distance(p));
            }
        }
        std::printf("frames twin %d turned %d from file %d saves %d: input_file '%s' | guid kept %d of %d | mesh_offset change %.1e | mesh %.1e | world %.1e | V change %.1e (%d solids) | I change %.1e\n", twin, turn, from_file, saves, out.objects.front()->volumes.front()->source.input_file.substr(0, 60).c_str(), guids, volumes, shift, mesh, world, V, folded, I);
        CHECK(guids == volumes);
        CHECK(world < 1e-3);
        CHECK(mesh < 1e-3);
        // Cut gives its pieces no input file. Their shift is saved all the same.
        CHECK(project.model.objects.front()->volumes.front()->source.input_file.empty());
        CHECK(shift < 1e-6);
    }

    enum Tier { WithGuid, NoGuid, NoGuidRenamed };
    for (Tier tier : { WithGuid, NoGuid, NoGuidRenamed }) {
        INFO("tier " << int(tier));
        Model out;
        REQUIRE(round_trip(dir, project.model, out));
        const auto journal = CR::from_json(metadata(out, Key));
        REQUIRE(journal);
        CHECK(CR::to_json(*journal) == CR::to_json(project.recipe.journal));
        REQUIRE(out.objects.size() == project.model.objects.size());
        // Which piece it is, before the ids are gone. An older program writes none, so then all of them are gone at once.
        std::map<const ModelVolume *, int> truths;
        for (ModelObject *o : out.objects)
            for (ModelVolume *v : o->volumes)
                for (int i = 0; i < 2 && is_solid(*v); ++i)
                    if (journal->ops[0].outputs[i].guid == v->part_guid()) {
                        truths[v] = i;
                        if (tier != WithGuid)
                            v->set_part_guid("");
                        break;
                    }
        std::set<int>   seen;
        CR::RefreshPlan planned;
        CR::Journal     said = *journal;
        for (ModelObject *o : out.objects)
            for (size_t vi = 0; vi < o->volumes.size(); ++vi) {
                ModelVolume &v = *o->volumes[vi];
                if (!is_solid(v))
                    continue;
                REQUIRE(truths.count(&v) == 1);
                const int   truth    = truths.at(&v);
                const Vec3d recorded = journal->ops[0].outputs[truth].gens.back().c;
                if (tier == NoGuidRenamed) {
                    o->name = "renamed";
                    v.source.mesh_offset = Vec3d::Zero();
                }
                const CR::Match m = CR::resolve(*journal, v);
                std::printf("3mf twin %d turned %d from file %d tier %d: how %d, shift after load %.3f of %.3f, V is T(c): %d\n", twin, turn, from_file, int(tier), int(m.how), v.source.mesh_offset.norm(), recorded.norm(),
                            int((v.get_matrix().matrix() - Geometry::translation_transform(recorded).matrix()).cwiseAbs().maxCoeff() < 1e-4));
                if (tier == NoGuidRenamed && twin) {
                    CHECK(m.how == How::Ambiguous);
                    continue;
                }
                REQUIRE(m.found());
                CHECK(m.output == truth);
                CHECK(seen.insert(m.output).second);

                // Refresh the loaded piece: old CAD points must not move.
                const Transform3d world = o->instances.front()->get_matrix() * v.get_matrix() * Geometry::translation_transform(-recorded);
                const CR::View    view  = CR::derive_view(*journal, 0, m.output);
                const PointSet    before(world_points(*o, v));
                if (seen.size() == 1) { // the first of two; both are put in at once
                    // Without ids somebody has to say that they are the pieces.
                    CR::confirm_shapes(out, said, CR::plan_refresh(out, { said, project.recipe.solids }, { { "part#0.stl", new_mesh } }));
                    planned = CR::plan_refresh(out, { said, project.recipe.solids }, { { "part#0.stl", new_mesh } });
                }
                CR::RefreshPlan one = planned;
                one.pieces.erase(std::remove_if(one.pieces.begin(), one.pieces.end(), [&v](const CR::PiecePlan &q) { return q.volume_id != v.id(); }), one.pieces.end());
                CR::Recipe recipe { said, project.recipe.solids };
                REQUIRE(CR::apply_refresh(out, recipe, one).ok);
                const PointSet after(world_points(*o, v)), old_cad(mapped_vertices(old_mesh, Transform3d::Identity()));
                const Transform3d inv    = journal->ops[0].C.inverse();
                double            dev    = 0.;
                int               points = 0;
                for (const Vec3d &cad : mapped_vertices(new_mesh, Transform3d::Identity())) {
                    const double z = (inv * (view.M * cad)).z();
                    if (old_cad.distance(cad) > 1e-6 || (journal->ops[0].outputs[m.output].upper ? z : -z) < 5e-3)
                        continue;
                    const Vec3d w = world * (view.M * cad);
                    REQUIRE(before.distance(w) < 2e-3);
                    dev = std::max(dev, after.distance(w));
                    ++points;
                }
                CHECK(points > 0);
                CHECK(dev < 2e-3);
            }
    }
}

// Import keeps the ids of the parts, so only the place tells that they are the older ones.
TEST_CASE("Parts from an older project file follow when one of them only moved", "[recut_3mf][recipe][copies]")
{
    const bool same_id = GENERATE(true, false);
    const bool cut     = GENERATE(false, true);
    INFO("same id " << same_id << ", cut " << cut);
    const indexed_triangle_set plate = box({ 0., 0., 0. }, { 40., 30., 10. });
    const auto                 post  = [&](double x) { return plate + box({ x, 0., 0. }, { x + 12., 12., 25. }); };
    TempDir                    dir;
    Project                    project;
    ModelObject *              object = project.import("part", { post(60.) });
    if (cut) {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(50., 10., 5.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int op = -1;
        project.cut(object, call, op);
        REQUIRE(op == 0);
    } else
        project.split(object);
    const auto stored = [&] { set_metadata(project.model, Key, CR::to_json(project.recipe.journal)); };
    const auto plan   = [&](double x) { return CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", post(x) } }); };
    stored();
    Model older;
    REQUIRE(round_trip(dir, project.model, older));

    REQUIRE(CR::apply_refresh(project.model, project.recipe, plan(66.)).ok);
    CHECK(plan(66.).has(CR::Reason::Unchanged));
    const auto places = [](const Model &model) {
        std::vector<Vec3d> out;
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                out.push_back(v->mesh().bounding_box().center() + v->get_offset());
        return out;
    };
    const std::vector<Vec3d> want = places(project.model);
    project.model.clear_objects();
    for (const ModelObject *o : older.objects)
        for (ModelVolume *v : project.model.add_object(*o)->volumes)
            if (!same_id)
                v->ensure_part_guid(true);

    if (!same_id)
        CR::confirm_shapes(project.model, project.recipe.journal, plan(66.));
    const CR::RefreshPlan late = plan(66.);
    CHECK_FALSE(late.has(CR::Reason::Unchanged));
    CHECK(late.can_apply());
    CHECK(CR::apply_refresh(project.model, project.recipe, late).ok);
    CHECK(plan(66.).has(CR::Reason::Unchanged));
    const std::vector<Vec3d> is = places(project.model);
    REQUIRE(is.size() == want.size());
    for (size_t i = 0; i < is.size() && !cut; ++i) // each half of a cut is an object of its own, which stays where it is
        CHECK((is[i] - want[i]).norm() < 1e-3);
}

TEST_CASE("Cut, save, load, refresh, save, load, refresh", "[recut_3mf][recipe]")
{
    TempDir                    dir;
    const indexed_triangle_set first = bracket(), second = first + box({ 30., 30., 8. }, { 38., 40., 20. }), third = second - box({ 60., 0., -1. }, { 66., 50., 4. });
    const std::string          file  = "a&b <c> \"d\" \xC3\xA9.stl"; // names go through XML
    auto cut = [&](Project &project, const indexed_triangle_set &mesh) {
        ModelObject *object = project.import("part", { mesh });
        project.files       = { { file, mesh } };
        object->volumes.front()->source.input_file = file;
        Transform3d pose    = Rng(7).rotation();
        pose.translation()  = Vec3d(120., 110., 15.);
        object->instances.front()->set_transformation(Geometry::Transformation(pose));
        CR::CutCall call;
        call.C          = plane_at(without_offset(pose) * Vec3d(42., 25., 6.), without_offset(pose) * rotation_to(Vec3d(1., 0.1, 0.2).normalized()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower | Attr::CreateDowels;
        call.connectors = { connector(CutConnectorType::Dowel, call.C * Vec3d(0., 0., 0.), 1., 3., 0.1) };
        CR::add_connector_volumes(*object, call.connectors, call.C);
        int op = -1;
        project.cut(object, call, op);
        REQUIRE(project.recorded.can_refresh);
    };
    Project project;
    cut(project, first);
    const CR::SaveResult saved = CR::save_recipe(project.model, project.recipe);
    REQUIRE(saved.ok);
    CHECK(saved.metadata_key == CR::MetadataKey);
    REQUIRE(saved.files.size() == 1);
    CHECK(boost::filesystem::exists(boost::filesystem::path(project.model.get_auxiliary_file_temp_path()) / saved.files.front()));
    CHECK(CR::save_recipe(project.model, project.recipe).files.empty()); // already there

    Model  one, two;
    Model *from = &project.model, *to = &one;
    for (const indexed_triangle_set *now : { &second, &third }) {
        REQUIRE(round_trip(dir, *from, *to));
        CR::Recipe recipe;
        REQUIRE(CR::load_recipe(*to, recipe) == CR::LoadStatus::Loaded);
        CHECK(recipe.journal.solids.at(0).file == file);
        CHECK(CR::plan_refresh(*to, recipe, { { file, now == &second ? first : second } }).has(CR::Reason::Unchanged));
        const CR::RefreshPlan plan = CR::plan_refresh(*to, recipe, { { file, *now } });
        for (const CR::Finding &f : plan.findings)
            std::printf("recipe: %s %s %.3f\n", CR::to_string(f.level), CR::to_string(f.reason), f.value);
        REQUIRE(plan.can_apply());
        REQUIRE(plan.pieces.size() == 2);
        REQUIRE(CR::apply_refresh(*to, recipe, plan).ok);
        const CR::SaveResult again = CR::save_recipe(*to, recipe);
        CHECK(again.ok);
        CHECK(again.files.size() == 1);

        Project fresh;
        cut(fresh, *now);
        REQUIRE(fresh.model.objects.size() == to->objects.size());
        for (const CR::PiecePlan &p : plan.pieces)
            for (const LivePiece &l : live_pieces(fresh))
                if (l.output == p.output)
                    CHECK(CR::compare(p.mesh, moved(l.volume->mesh().its, l.volume->source.mesh_offset)).within(1e-3, 1e-5));
        from = to;
        to   = &two;
    }

    // A lost or damaged file is noticed; a damaged journal is not taken for an empty one.
    Model      last;
    CR::Recipe recipe;
    REQUIRE(round_trip(dir, one, last));
    const boost::filesystem::path folder = boost::filesystem::path(last.get_auxiliary_file_temp_path()) / CR::SidecarFolder;
    REQUIRE(CR::load_recipe(last, recipe) == CR::LoadStatus::Loaded);
    CHECK(recipe.solids.size() == 2);
    {
        std::fstream f((folder / ("src-" + recipe.journal.solids[0].versions[0].id + ".stl")).string(), std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(200);
        f.put('x');
    }
    CHECK(CR::load_recipe(last, recipe) == CR::LoadStatus::SolidsMissing);
    CHECK(recipe.solids.size() == 1);
    last.model_info->metadata_items[CR::MetadataKey] = "{\"schema\":99}";
    CHECK(CR::load_recipe(last, recipe) == CR::LoadStatus::Unreadable);
    last.model_info->metadata_items.erase(CR::MetadataKey);
    CHECK(CR::load_recipe(last, recipe) == CR::LoadStatus::NoRecipe);
}

// Optional: RECUT_PROJECT is a project with cut objects, RECUT_SOURCES a list of STL files, separated by '|'.
TEST_CASE("Pieces of a given project are derived from given sources", "[recut_3mf][project]")
{
    const char *project_path = std::getenv("RECUT_PROJECT"), *source_paths = std::getenv("RECUT_SOURCES");
    if (!project_path || !source_paths) {
        std::printf("skipped: RECUT_PROJECT or RECUT_SOURCES is not set\n");
        return;
    }
    TempDir dir;
    Model   model;
    REQUIRE(load(project_path, model));
    std::vector<std::string>          names;
    std::vector<indexed_triangle_set> sources;
    std::stringstream                 list(source_paths);
    for (std::string path; std::getline(list, path, '|');) {
        TriangleMesh mesh;
        REQUIRE(mesh.ReadSTLFile(path.c_str()));
        names.push_back(boost::filesystem::path(path).stem().string());
        sources.push_back(mesh.its);
        std::printf("source %zu [%s] facets %zu volume %.1f\n", sources.size() - 1, names.back().c_str(), mesh.its.indices.size(), CR::mesh_volume(mesh.its));
    }
    for (size_t i = 0; i < sources.size(); ++i)
        for (size_t k = i + 1; k < sources.size(); ++k)
            std::printf("source %zu to %zu: fit %.3f, same shape %d\n", i, k, CR::source_fit(sources[i], sources[k]), int(CR::same_shape(CR::fingerprint(sources[i]), CR::fingerprint(sources[k]))));

    for (const ModelObject *o : model.objects)
        for (const ModelVolume *v : o->volumes) {
            if (!is_solid(*v))
                continue;
            const indexed_triangle_set &piece = v->mesh().its;
            std::printf("piece [%s] facets %zu volume %.1f open %zu, guid %d, shift %.2f, input file %d\n", o->name.c_str(), piece.indices.size(), CR::mesh_volume(piece), its_num_open_edges(piece),
                        int(!v->part_guid().empty()), v->source.mesh_offset.norm(), int(!v->source.input_file.empty()));
            for (size_t i = 0; i < sources.size(); ++i) {
                const auto inferred = CR::infer_view(piece, sources[i]);
                if (!inferred || inferred->matched < 0.3)
                    continue;
                const indexed_triangle_set again = CR::apply_view(inferred->view, inferred->solid);
                const CR::Deviation        dev   = CR::compare(piece, again);
                std::printf("    source %zu: matched %.3f, poses %d, planes %zu, deviation %.4f mm, volume %.1e, shells %zu of %zu -> %s\n", i, inferred->matched, inferred->poses, inferred->view.cells.front().size(), dev.max_dev,
                            dev.volume_rel, its_number_of_patches(again), its_number_of_patches(piece), dev.within(5e-3, 1e-3) ? "reproduced" : "NOT reproduced");
                if (!dev.within(5e-3, 1e-3))
                    continue;
                for (const CR::HalfSpace &h : inferred->view.cells.front())
                    std::printf("        plane normal %.5f %.5f %.5f at %.4f\n", h.n.x(), h.n.y(), h.n.z(), h.d);
                for (size_t k = 0; k < sources.size(); ++k)
                    if (k != i && CR::source_fit(sources[i], sources[k]) > 0.7) {
                        const indexed_triangle_set fresh = CR::apply_view(inferred->view, sources[k]);
                        std::printf("        refreshed from source %zu: volume %.1f (was %.1f), open %zu, shells %zu, differs by %.4f mm\n", k, CR::mesh_volume(fresh), CR::mesh_volume(piece), its_num_open_edges(fresh),
                                    its_number_of_patches(fresh), CR::compare(piece, fresh).max_dev);
                    }
            }
        }

    // The old source is gone and the given one is newer: the cut plane is the one that both halves have, with
    // opposite normals. Each half finds its pose on its own, so agreement here is a check as well.
    for (const ModelObject *a : model.objects)
        for (const ModelObject *b : model.objects) {
            const std::string &na = a->name, &nb = b->name;
            if (na.size() < 2 || nb.size() != na.size() || na.compare(na.size() - 2, 2, "_A") != 0 || nb.compare(nb.size() - 2, 2, "_B") != 0 || na.compare(0, na.size() - 2, nb, 0, nb.size() - 2) != 0)
                continue;
            auto solid = [](const ModelObject &o) { for (const ModelVolume *v : o.volumes) if (is_solid(*v)) return v; return (const ModelVolume *) nullptr; };
            const ModelVolume *va = solid(*a), *vb = solid(*b);
            if (!va || !vb)
                continue;
            for (size_t i = 0; i < sources.size(); ++i) {
                const auto ia = CR::infer_view(va->mesh().its, sources[i]), ib = CR::infer_view(vb->mesh().its, sources[i]);
                if (!ia || !ib || ia->matched < 0.5 || ib->matched < 0.5)
                    continue;
                int shared = 0;
                for (const CR::HalfSpace &ha : ia->view.cells.front())
                    for (const CR::HalfSpace &hb : ib->view.cells.front()) {
                        if (ha.n.dot(hb.n) > -0.99999 || std::abs(ha.d + hb.d) > 0.02)
                            continue;
                        ++shared;
                        std::printf("siblings [%s] source %zu: common plane normal %.5f %.5f %.5f at %.4f and %.4f\n", na.c_str(), i, ha.n.x(), ha.n.y(), ha.n.z(), ha.d, -hb.d);
                        for (const auto &[v, inferred, h] : { std::make_tuple(va, &*ia, ha), std::make_tuple(vb, &*ib, hb) }) {
                            CR::View view = inferred->view;
                            view.cells    = { { h } };
                            const indexed_triangle_set fresh = CR::apply_view(view, sources[i]), &old = v->mesh().its;
                            std::printf("    refreshed: volume %.1f (was %.1f), open %zu, shells %zu (was %zu), old surface still there %.4f, new surface from old %.4f, largest deviation %.4f mm\n", CR::mesh_volume(fresh), CR::mesh_volume(old),
                                        its_num_open_edges(fresh), its_number_of_patches(fresh), its_number_of_patches(old), CR::surface_agreement(old, fresh, 0.05), CR::surface_agreement(fresh, old, 0.05), CR::compare(old, fresh).max_dev);
                        }
                    }
                std::printf("siblings [%s] source %zu: %d common planes\n", na.c_str(), i, shared);
            }
        }

    // As "Reload from disk" does it: the user picks one of the files for a part, then the file is another one.
    std::vector<const ModelVolume *> all;
    for (const ModelObject *o : model.objects)
        for (const ModelVolume *v : o->volumes)
            if (is_solid(*v))
                all.push_back(v);
    for (size_t i = 0; i < sources.size(); ++i) {
        CR::Recipe          recipe;
        const CR::OldPieces old = CR::adopt_old_pieces(model, recipe, all, "/x/" + names[i] + ".stl", sources[i], {});
        std::printf("pick source %zu: found %zu, equal %zu, missing %zu\n", i, old.found.size(), old.equal.size(), old.missing.size());
        for (size_t k = 0; k < sources.size(); ++k)
            if (!old.found.empty()) {
                const CR::RefreshPlan plan = CR::plan_refresh(model, recipe, { { old.source, sources[k] } });
                std::string           reasons;
                for (const CR::Finding &f : plan.findings)
                    reasons += std::string(" ") + CR::to_string(f.reason);
                std::printf("    then source %zu: level %s, ask %d, pieces %zu |%s\n", k, CR::to_string(plan.level), int(CR::question(plan, recipe).ask), plan.pieces.size(), reasons.c_str());
            }
        CR::take_back(old);
    }
}

TEST_CASE("Three updates, saved and opened: one mesh file for each link", "[recut_3mf][links]")
{
    TempDir             dir;
    Project             project;
    const auto          part = [](double x) { return box({ 5., 5., 0. }, { 5. + x, 35., 20. }) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(15., 22., -10.)); };
    Model &             model = project.model;
    const std::string   aux   = model.get_auxiliary_file_temp_path();
    std::string         links;
    auto write = [&](const std::string &name, const indexed_triangle_set &mesh) {
        const std::string path = (dir.path / name).string();
        REQUIRE(CR::write_solid(path, mesh));
        return path;
    };
    for (const std::string id : { "whole", "halves" }) {
        const std::string name   = id + ".stl";
        ModelObject *     object = project.import(name, { part(40.) });
        object->volumes[0]->name = name;
        object->volumes[0]->source.input_file = write(name, part(40.));
        std::string error;
        REQUIRE(CR::set_link(model, project.recipe.journal, links, "{\"id\":\"" + id + "\",\"mesh_file\":\"" + name + "\"}", { model.objects.size() - 1 }, "p_0123456789abcdef", error, aux));
        project.files = { { name, part(40.) } };
        object->volumes[0]->source.input_file = name;
    }
    CR::CutCall call;
    call.C          = plane_at(Vec3d(25., 20., 10.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op          = -1;
    project.cut(model.objects.back(), call, op);
    REQUIRE(project.recorded.can_refresh);
    set_metadata(model, "OnslicerProjectId", "p_0123456789abcdef");
    for (double x : { 43., 46., 49. }) {
        std::set<ObjectID> changed;
        const auto r = CR::apply_links(model, project.recipe, links,
            CR::plan_links(model, project.recipe, links, { { "whole", write("whole.stl", part(x)), "" }, { "halves", write("halves.stl", part(x)), "" } }, {}, [](const std::string &path) { return CR::read_source(path); }, aux),
            changed, aux);
        for (const CR::LinkResult &one : r) {
            INFO(one.message);
            REQUIRE(one.status == CR::LinkStatus::Updated);
        }
        REQUIRE(CR::save_recipe(model, project.recipe).ok);
        REQUIRE(CR::write_link_file(model, links));
    }
    CR::remove_unneeded_files(model); // the program does this when it saves

    Model out;
    REQUIRE(round_trip(dir, model, out));
    std::set<std::string>         files;
    const boost::filesystem::path root = out.get_auxiliary_file_temp_path();
    for (const auto &f : boost::filesystem::recursive_directory_iterator(root))
        if (boost::filesystem::is_regular_file(f.path()))
            files.insert(boost::filesystem::relative(f.path(), root).generic_string());
    CR::Recipe recipe;
    REQUIRE(CR::load_recipe(out, recipe) == CR::LoadStatus::Loaded);
    REQUIRE(recipe.journal.solids.size() == 1);
    CHECK(files == std::set<std::string>{ "Onshape/link.json", "Onshape/src/whole.stl", "Onshape/src/halves.stl", ".recut/src-" + recipe.journal.solids[0].versions.back().id + ".stl" });
    CHECK(CR::read_link_file(out) == std::optional<std::string>(links));
    for (const char *id : { "whole", "halves" }) {
        CHECK(CR::compare(*CR::read_source((root / "Onshape" / "src" / (std::string(id) + ".stl")).string()), part(49.)).within(1e-4, 1e-6));
        CHECK(CR::find_link(out, recipe.journal, links, id).size() == (std::string(id) == "whole" ? 1 : 2));
    }
    // For a try with onslicer-cli.
    if (const char *copy = std::getenv("RECUT_SAVE_LINKED"))
        boost::filesystem::copy_file(dir.path / "project.3mf", copy);
}

// Projects that take more than clicks to make, for somebody who tests the app by hand. RECUT_SAMPLES is an empty folder.
TEST_CASE("Sample projects for tests by hand", "[recut_3mf][samples]")
{
    const char *to = std::getenv("RECUT_SAMPLES");
    if (!to) {
        std::printf("skipped: RECUT_SAMPLES is not set\n");
        return;
    }
    TempDir    dir;
    const auto root  = boost::filesystem::path(to);
    const auto write = [&root](const std::string &name, const indexed_triangle_set &mesh) {
        const auto file = (root / name).make_preferred();
        boost::filesystem::create_directories(file.parent_path());
        REQUIRE(CR::write_solid(file.string(), mesh));
        return file.string();
    };
    const auto save = [&root](Model &model, const std::string &name) {
        const std::string  path = (root / name).make_preferred().string();
        boost::filesystem::create_directories((root / name).parent_path());
        DynamicPrintConfig config;
        StoreParams        params;
        params.path     = path.c_str();
        params.model    = &model;
        params.config   = &config;
        params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::ShareMesh | SaveStrategy::FullPathSources;
        REQUIRE(store_bbs_3mf(params));
    };

    // A part that names the full path of its file, which is not beside the project.
    {
        const auto   part = box({ 0., 0., 0. }, { 50., 20., 20. });
        Project      project;
        ModelObject *object = project.import("part.stl", { part });
        object->volumes[0]->name              = "part.stl";
        object->volumes[0]->source.input_file = write("full-path/cad/part.stl", part);
        object->instances[0]->set_offset(Vec3d(120., 120., 10.));
        write("full-path/part-changed.stl", box({ 0., 0., 0. }, { 50., 26., 20. }));
        save(project.model, "full-path/project/full-path.3mf");
    }
    // Pieces of a cut that nobody recorded, of a bar that looks the same after half a turn.
    const auto bar  = box({ -30., 0., 0. }, { 30., 20., 12. }) - box({ -31., 7., 8. }, { 31., 13., 13. });
    const auto knob = bar + box({ 24., 1., 11. }, { 28., 4., 15. });
    for (const bool turned : { false, true }) {
        Project      project;
        ModelObject *object = project.import("bar.stl", { bar });
        if (turned)
            object->instances[0]->set_rotation(Vec3d(0., 0., 0.4));
        CR::CutCall call;
        call.C          = plane_at(object->instance_bounding_box(0, true).center() + Vec3d(10., 0., 0.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        int        op   = -1;
        const auto live = project.cut(object, call, op);
        project.recipe  = CR::Recipe();
        for (size_t i = 0; i < live.size(); ++i) {
            ModelVolume &v = *live[i]->volumes[0];
            v.set_part_guid("");
            const auto inferred = CR::infer_view(v.mesh().its, bar);
            REQUIRE(inferred);
            CHECK(CR::has_likely(inferred->readings) == !turned);
            REQUIRE(CR::adopt_piece(project.recipe, v, *inferred, "bar.stl").can_refresh);
            live[i]->instances[0]->set_offset(Vec3d(90. + 60. * double(i), 120., live[i]->instances[0]->get_offset().z()));
        }
        REQUIRE(CR::save_recipe(project.model, project.recipe).ok);
        const std::string name = turned ? "readings-turned" : "readings-likely";
        write(name + "/bar.stl", bar);
        write(name + "/bar-changed.stl", knob);
        save(project.model, name + "/" + name + ".3mf");
    }
}

TEST_CASE("A clone of a linked part is updated with it, whole and when each was cut", "[recut_3mf][links][clone]")
{
    const std::string run = GENERATE(as<std::string>(), "whole", "cut", "cut, saved and opened again");
    const bool        whole_run = run == "whole";
    INFO(run);
    TempDir           dir;
    const auto        part = [](double x, double z) { return box({ 5., 5., 0. }, { 5. + x, 35., z }) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(15., 22., -10.)); };
    const std::string file = (dir.path / "part.stl").string(), saved = (dir.path / "project.3mf").string(); // beside each other
    const auto        write = [&](const indexed_triangle_set &mesh) { REQUIRE(CR::write_solid(file, mesh)); CR::note_opened(file); };
    CR::Recipe        recipe;
    std::string       links;
    std::vector<std::unique_ptr<Model>> models;
    const auto        next = [&]() -> Model & { models.push_back(std::make_unique<Model>()); return *models.back(); };
    const auto        save_and_open = [&](Model &model) -> Model & {
        if (!recipe.journal.ops.empty())
            REQUIRE(CR::save_recipe(model, recipe).ok);
        REQUIRE(CR::write_link_file(model, links));
        set_metadata(model, "OnslicerProjectId", "p_0123456789abcdef");
        Model &out = next();
        REQUIRE(round_trip(dir, model, out));
        links = CR::read_link_file(out).value_or("");
        REQUIRE_FALSE(links.empty());
        if (!recipe.journal.ops.empty()) {
            recipe = CR::Recipe();
            REQUIRE(CR::load_recipe(out, recipe) == CR::LoadStatus::Loaded);
        }
        return out;
    };

    Model &first = next();
    write(part(40., 20.));
    ModelObject *whole = first.add_object();
    ModelVolume *v     = whole->add_volume(TriangleMesh(part(40., 20.)));
    whole->name = v->name = "part.stl";
    v->source.input_file  = file;
    v->ensure_part_guid();
    whole->add_instance();
    std::string error;
    const bool  linked = CR::set_link(first, recipe.journal, links, "{\"id\":\"l_a\",\"mesh_file\":\"part.stl\"}", { 0 }, "p_0123456789abcdef", error, first.get_auxiliary_file_temp_path());
    INFO(error);
    REQUIRE(linked);
    // As Selection::paste_objects_from_clipboard() does it: the mesh is shared, the id is a new one.
    ModelObject *clone = first.add_object(*whole);
    copied(*whole->volumes[0], *clone->volumes[0]);
    clone->instances[0]->set_offset(Vec3d(0., 60., 0.));
    REQUIRE(clone->volumes[0]->mesh_ptr() == whole->volumes[0]->mesh_ptr());

    Model *model = &save_and_open(first);
    REQUIRE(model->objects.size() == 2);
    {
        const ModelVolume &a = *model->objects[0]->volumes[0], &b = *model->objects[1]->volumes[0];
        REQUIRE(a.mesh_ptr() == b.mesh_ptr()); // the reader does this only when the file has the mesh once
        REQUIRE_FALSE(a.part_guid().empty());
        REQUIRE_FALSE(b.part_guid().empty());
        REQUIRE(a.part_guid() != b.part_guid());
        REQUIRE(b.source.input_file == "part.stl"); // the default setting: no folder
    }

    for (ModelObject *object : whole_run ? ModelObjectPtrs() : ModelObjectPtrs(model->objects)) {
        CR::CutCall call;
        call.C          = plane_at(object->volumes[0]->get_offset() + Vec3d(2., 0., 0.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        Cut             tool(object, 0, call.C, call.attributes);
        tool.set_offset_for_two_part = true;
        ModelObjectPtrs live;
        for (const ModelObject *r : tool.perform_with_plane())
            live.push_back(model->add_object(*r));
        REQUIRE(live.size() == 2);
        const CR::CutSources sources = CR::sources_at_cut(*object, [&](const std::string &name) { return CR::file_of_part(name, saved); });
        REQUIRE(CR::record_cut(recipe, *object, call, live, sources).can_refresh);
        model->delete_object(object);
    }
    if (run == "cut, saved and opened again")
        model = &save_and_open(*model);

    for (const auto &[x, z] : { std::pair(38., 22.), std::pair(37., 23.) }) {
        const indexed_triangle_set fresh = part(x, z);
        write(fresh);
        const std::string  aux = model->get_auxiliary_file_temp_path();
        std::set<ObjectID> changed;
        const auto r = CR::apply_links(*model, recipe, links, CR::plan_links(*model, recipe, links, { { "l_a", file, "" } }, {}, [](const std::string &path) { return CR::read_source(path); }, aux), changed, aux);
        REQUIRE(r.size() == 1);
        INFO("size " << x << ", status " << int(r[0].status) << " " << r[0].message);
        CHECK(r[0].status == CR::LinkStatus::Updated);
        CHECK(r[0].parts == (whole_run ? 2 : 0));
        CHECK(r[0].pieces == (whole_run ? 0 : 4));
        std::vector<double> volumes; // the two halves, each of them twice
        for (const ModelObject *o : model->objects)
            for (const ModelVolume *piece : o->volumes)
                volumes.push_back(CR::mesh_volume(piece->mesh().its));
        std::printf("clone, %s, %.0f x %.0f: status %d, %d whole, %d pieces, %d warnings, volumes", run.c_str(), x, z, int(r[0].status), r[0].parts, r[0].pieces, int(r[0].warnings.size()));
        for (double volume : volumes)
            std::printf(" %.1f", volume);
        std::printf(", the new file %.1f\n", CR::mesh_volume(fresh));
        if (whole_run) {
            REQUIRE(volumes.size() == 2);
            for (double volume : volumes)
                CHECK(volume == Approx(CR::mesh_volume(fresh)));
            continue;
        }
        REQUIRE(volumes.size() == 4);
        std::sort(volumes.begin(), volumes.end());
        CHECK(volumes[0] == Approx(volumes[1]));
        CHECK(volumes[2] == Approx(volumes[3]));
        CHECK(volumes[0] + volumes[2] == Approx(CR::mesh_volume(fresh)));
    }
}

TEST_CASE("A copy of a cut half follows after the project was saved and opened", "[recut_3mf][recipe][copies]")
{
    const int  times = GENERATE(1, 2);
    INFO("saved " << times << " times");
    TempDir    dir;
    const auto part = [](double x, double z) { return box({ 5., 5., 0. }, { 5. + x, 35., z }) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(15., 22., -10.)); };
    Project    project;
    CR::CutCall call;
    call.C          = plane_at(Vec3d(25., 20., 10.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int          op     = -1;
    const auto   pieces = project.cut(project.import("part", { part(40., 20.) }), call, op);
    REQUIRE(project.recorded.can_refresh);
    // As copy and paste does it.
    ModelObject *copy = project.model.add_object(*pieces[0]);
    copied(*pieces[0]->volumes[0], *copy->volumes[0]);
    copy->instances[0]->set_offset(Vec3d(0., 200., 0.));

    std::vector<std::unique_ptr<Model>> models;
    Model *     model  = &project.model;
    CR::Recipe  recipe = project.recipe;
    for (int i = 0; i < times; ++i) {
        REQUIRE(CR::save_recipe(*model, recipe).ok);
        CR::remove_unneeded_files(*model); // as before every save
        models.push_back(std::make_unique<Model>());
        REQUIRE(round_trip(dir, *model, *models.back()));
        model  = models.back().get();
        recipe = CR::Recipe();
        REQUIRE(CR::load_recipe(*model, recipe) == CR::LoadStatus::Loaded);
    }
    REQUIRE(model->objects.size() == 3);
    // The next start of the program knows it, too.
    const auto &outputs = recipe.journal.ops.front().outputs;
    CHECK(std::count_if(outputs.begin(), outputs.end(), [&](const CR::Output &o) { return o.copies == std::vector<std::string> { model->objects[2]->volumes[0]->part_guid() }; }) == 1);
    const CR::RefreshPlan plan = CR::plan_refresh(*model, recipe, { { "part#0.stl", part(40., 21.) } });
    const double          before = CR::mesh_volume(model->objects[2]->volumes[0]->mesh().its);
    CHECK(plan.pieces.size() == 3);
    REQUIRE(CR::apply_refresh(*model, recipe, plan).ok);
    REQUIRE(CR::mesh_volume(model->objects[0]->volumes[0]->mesh().its) > before + 1.);
    CHECK(CR::mesh_volume(model->objects[2]->volumes[0]->mesh().its) == Approx(CR::mesh_volume(model->objects[0]->volumes[0]->mesh().its)));
}
