// A record of cuts and splits is stored only when it can be read again.
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"
#include "recut_utils.hpp"

#include <array>
#include <chrono>
#include <cstdio>

using namespace Slic3r;
using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::Reason;

namespace {

const char *const Full = "The record of cuts and splits in this project is full.";

CR::CutCall a_cut(double z)
{
    CR::CutCall call;
    call.C          = plane_at({ 40., 20., z }, Rng(3).rotation());
    call.attributes = ModelObjectCutAttributes(ModelObjectCutAttribute::KeepUpper) | ModelObjectCutAttribute::KeepLower;
    call.connectors = { connector(CutConnectorType::Plug, { 40., 20., z }, 2., 5., 0.1) };
    return call;
}

void check_not_stored(Project &project, const CR::Journal &journal)
{
    REQUIRE(CR::save_recipe(project.model, project.recipe).ok);
    const std::string &stored = project.model.model_info->metadata_items.at(CR::MetadataKey), before = stored;
    CR::Recipe         recipe = project.recipe;
    recipe.journal            = journal;
    int                  ready  = 0;
    const CR::SaveResult result = CR::save_recipe(project.model, recipe, [&ready] { ++ready; });
    CHECK_FALSE(result.ok);
    CHECK(result.full);
    CHECK(ready == 0);
    const bool as_before = stored == before;
    CHECK(as_before);
}

} // namespace

TEST_CASE("A record is read up to its limits, and one above them is not stored", "[recut][json][full]")
{
    Project project;
    int     op = -1;
    project.cut(project.import("part", { bracket() }), a_cut(7.), op);
    REQUIRE(op == 0);
    const CR::Journal original = project.recipe.journal;

    struct Limit { const char *what; size_t most; std::function<void(CR::Journal &, size_t)> grow; };
    CR::Reading reading;
    reading.planes = { { Vec3d::UnitZ(), 1., true } };
    const Limit limits[] = {
        { "solids", 10000, [](CR::Journal &j, size_t n) { j.solids.resize(n, j.solids.front()); } },
        { "outputs", 10000, [](CR::Journal &j, size_t n) { j.ops[0].outputs.resize(n, j.ops[0].outputs.front()); } },
        { "inputs", 10000, [](CR::Journal &j, size_t n) { j.ops[0].inputs.resize(n, j.ops[0].inputs.front()); } },
        { "connectors", 10000, [](CR::Journal &j, size_t n) { j.ops[0].connectors.resize(n, j.ops[0].connectors.front()); } },
        { "readings", 10000, [&reading](CR::Journal &j, size_t n) { j.ops[0].readings.assign(n, reading); } },
        { "bytes of a file name", 1024, [](CR::Journal &j, size_t n) { j.solids[0].file = std::string(n, 'a'); } },
        { "bytes of a guid", 1024, [](CR::Journal &j, size_t n) { j.ops[0].outputs[0].guid = std::string(n, 'a'); } },
    };
    for (const Limit &limit : limits) {
        INFO(limit.what);
        CR::Journal journal = original;
        limit.grow(journal, limit.most);
        const std::string text  = CR::to_json(journal);
        const auto        start = std::chrono::steady_clock::now();
        const auto        read  = CR::from_json(text);
        std::printf("%zu %s: %zu bytes, read in %.3f s\n", limit.most, limit.what, text.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        REQUIRE(read);
        const bool the_same = CR::to_json(*read) == text;
        CHECK(the_same);
        limit.grow(journal, limit.most + 1);
        CHECK_FALSE(CR::from_json(CR::to_json(journal)));
        check_not_stored(project, journal);
    }
    // In all of the record, not in each cut.
    CR::Journal two = original;
    two.ops[0].connectors.resize(5000, two.ops[0].connectors.front());
    two.ops.push_back(two.ops[0]);
    CHECK(CR::from_json(CR::to_json(two)));
    two.ops[1].connectors.push_back(two.ops[1].connectors.front());
    CHECK_FALSE(CR::from_json(CR::to_json(two)));

    // The length of the text.
    CR::Journal long_one = original;
    almost_full(long_one, 0);
    CHECK(CR::to_json(long_one).size() == CR::MaxJsonBytes);
    const auto start = std::chrono::steady_clock::now();
    CHECK(CR::has_room(long_one));
    std::printf("the longest record: looked at in %.3f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    CHECK(CR::from_json(CR::to_json(long_one)));
    long_one.ops[0].outputs[0].object_name += "x";
    CHECK_FALSE(CR::from_json(CR::to_json(long_one)));
    check_not_stored(project, long_one);

    CR::Journal noted = original;
    noted.ops[0].notes = { Reason::InferredCut, Reason::OldSourceMissing, Reason::InferredCut };
    const auto read = CR::from_json(CR::to_json(noted));
    REQUIRE(read);
    CHECK((read->ops[0].notes == std::vector<Reason> { Reason::InferredCut, Reason::OldSourceMissing }));
}

TEST_CASE("A cut or split that the record has no room for is told and leaves the record as it was", "[recut][full]")
{
    const bool split = GENERATE(false, true), room = GENERATE(false, true);
    INFO("split " << split << ", room " << room);
    Project project;
    int     op = -1;
    project.cut(project.import("part", { bracket() }), a_cut(7.), op);
    REQUIRE(op == 0);
    almost_full(project.recipe.journal, room ? 100000 : 300);
    const std::string before = CR::to_json(project.recipe.journal);
    const size_t      solids = project.recipe.solids.size();
    ModelObject *     object = project.import("other", { split ? box({ 0., 0., 0. }, { 20., 30., 10. }) + box({ 40., 0., 0. }, { 55., 12., 25. }) : box({ 0., 0., 0. }, { 80., 40., 14. }) });
    Model             keep;
    const ModelObject &part = *keep.add_object(*object);
    if (split)
        CHECK(project.split(object).size() == 2);
    else
        CHECK(project.cut(object, a_cut(7.), op).size() == 2); // the cut itself is done
    if (room) {
        CHECK(project.recorded.op == 1);
        CHECK(project.recorded.can_refresh);
        CHECK(CR::save_recipe(project.model, project.recipe).ok);
        return;
    }
    CHECK(project.recorded.op == -1);
    CHECK_FALSE(project.recorded.can_refresh);
    CHECK((project.recorded.reasons == std::vector<Reason> { Reason::RecordFull }));
    CHECK(std::string(CR::to_string(Reason::RecordFull)) == "record-full");
    CHECK(CR::default_level(Reason::RecordFull) == CR::Level::Refuse);
    const bool as_before = CR::to_json(project.recipe.journal) == before && project.recipe.solids.size() == solids;
    CHECK(as_before);
    CHECK(CR::not_recorded(part, { project.recorded }) == std::string("\"Reload from disk\" will not work for these pieces: ") + Full);
}

TEST_CASE("Saving a project with copies leaves a record that can be read", "[recut][full][copies]")
{
    const bool room = GENERATE(true, false);
    INFO("room " << room);
    Project    project;
    int        op     = -1;
    const auto halves = project.cut(project.import("part", { bracket() }), a_cut(7.), op);
    REQUIRE(op == 0);
    almost_full(project.recipe.journal, room ? 1000 : 10);
    REQUIRE(CR::save_recipe(project.model, project.recipe).ok);
    const std::string &stored = project.model.model_info->metadata_items.at(CR::MetadataKey), before = stored;
    ModelVolume &      copy   = *project.model.add_object(*halves.front())->volumes.front();
    copied(*halves.front()->volumes.front(), copy);
    CR::remove_unneeded_files(project.model); // the program does this when it saves
    const bool as_before = stored == before;
    CHECK(as_before != room); // without room the note is lost
    const auto read = CR::from_json(stored);
    REQUIRE(read);
    size_t noted = 0;
    for (const CR::Output &out : read->ops[0].outputs)
        noted += out.guid == halves.front()->volumes.front()->part_guid() ? std::count(out.copies.begin(), out.copies.end(), copy.part_guid()) : 0;
    CHECK(noted == size_t(room));
}

// No number is a round one, as those are shorter.
static indexed_triangle_set for_room(double z) { return box({ -z / 700., -z / 1100., -z / 1300. }, { 80. + z / 70., 40. + z / 110., z + z / 130. }); }

// All pieces of the project change in each update. How many of these fit into its record.
static size_t updates_with_room(Project &project, size_t pieces, double z)
{
    const auto entries = [](const CR::Journal &j) {
        std::array<size_t, 5> out { j.solids.size(), 0, 0, 0, 0 };
        for (const CR::Op &op : j.ops) {
            out[1] += op.outputs.size();
            out[2] += op.inputs.size();
            out[3] += op.connectors.size();
            out[4] += op.readings.size();
        }
        return out;
    };
    const auto    counted = entries(project.recipe.journal);
    const size_t  first   = CR::to_json(project.recipe.journal).size();
    constexpr int Updates = 5;
    for (int i = 1; i <= Updates; ++i) {
        CR::SourceFiles files;
        for (const CR::Solid &solid : project.recipe.journal.solids)
            files[solid.file] = for_room(z + i);
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, files);
        REQUIRE(plan.pieces.size() == pieces);
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
    }
    const size_t each = (CR::to_json(project.recipe.journal).size() - first) / Updates;
    CHECK(entries(project.recipe.journal) == counted); // an update adds to none of the five
    const size_t most = (CR::MaxJsonBytes - first) / each;
    std::printf("record: %zu solids, %zu cuts, %zu pieces: %zu bytes, %zu more for each update, %zu for each piece, room for %zu updates\n", project.recipe.journal.solids.size(), project.recipe.journal.ops.size(),
                pieces, first, each, each / pieces, most);
    return most;
}

TEST_CASE("An update of a project whose record is nearly full leaves out old states of pieces", "[recut][full][dropped]")
{
    // The part is split, one of its bodies is cut after that, and then it is updated many times.
    const bool split = GENERATE(false, true);
    INFO("split first " << split);
    Project    project;
    const auto file = [split](int i) {
        const indexed_triangle_set one = for_room(30. + i);
        return split ? together(one, moved(box({ 0., 0., 0. }, { 12. + i, 15., 9. }), Vec3d(200., 0., 0.))) : one;
    };
    CR::CutCall call = a_cut(15.);
    call.connectors.clear();
    ModelObject *object = project.import("part", { file(0) });
    if (split) {
        REQUIRE(project.split(object).size() == 2);
        object = project.split_to_objects(object)[0];
        if (object->volumes[0]->mesh().bounding_box().size().x() < 50.)
            object = project.model.objects.back();
    }
    int op = -1;
    REQUIRE(project.cut(object, call, op).size() == 2);
    REQUIRE(project.recorded.can_refresh);
    const size_t pieces = split ? 3 : 2;
    const auto   update = [&](int i) {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", file(i) } });
        INFO(CR::report(plan, project.recipe));
        CHECK(plan.pieces.size() == pieces);
        CR::SaveResult saved;
        const bool     ok = CR::apply_refresh(project.model, project.recipe, plan, {}, [&](const CR::Recipe &next) { return (saved = CR::save_recipe(project.model, next)).ok; }).ok;
        CHECK_FALSE(saved.full);
        return ok;
    };
    // The place in the record for it: the output of the cut. Copies of what it showed after the second and the third update.
    const auto gens = [&] { return project.recipe.journal.ops.back().outputs[0].gens; };
    const auto size = [&] {
        size_t out = 0;
        for (const ModelObject *o : project.model.objects)
            out += o->volumes[0]->mesh().its.indices.size();
        return out;
    };
    const std::string own = project.recipe.journal.ops.back().outputs[0].guid;
    const auto        piece = [&]() -> ModelObject * {
        for (ModelObject *o : project.model.objects)
            if (o->volumes[0]->part_guid() == own)
                return o;
        return nullptr;
    };
    Model keep;
    for (int i = 1; i <= 6; ++i) {
        REQUIRE(update(i));
        if (i == 2 || i == 3)
            keep.add_object(*piece());
    }
    REQUIRE(gens().size() == 7);
    REQUIRE_FALSE(project.recipe.journal.ops.back().outputs[0].dropped);
    // One part still shows the third state, and nobody noted that it is a copy: it only has the shape.
    ModelObject *alike = project.model.add_object(*keep.objects[1]);
    alike->volumes[0]->ensure_part_guid(true);
    const double third = CR::mesh_volume(alike->volumes[0]->mesh().its);

    almost_full(project.recipe.journal, 200);
    const std::string before = CR::to_json(project.recipe.journal);
    REQUIRE(CR::from_json(before));
    Model             was(project.model); // what Undo puts back, together with the record
    REQUIRE(update(7));
    CHECK(size() > 0);
    const auto read = CR::from_json(CR::to_json(project.recipe.journal));
    REQUIRE(read);
    CHECK(CR::to_json(*read) == CR::to_json(project.recipe.journal));
    CHECK(read->ops.back().outputs[0].dropped);
    std::vector<int> versions;
    for (const CR::Generation &g : gens())
        versions.push_back(g.version);
    CHECK(versions == std::vector<int> { 0, 3, 7 });
    CHECK(project.recipe.journal.solids[0].versions.size() + project.recipe.journal.solids.back().versions.size() >= 9);
    CHECK(CR::mesh_volume(alike->volumes[0]->mesh().its) == Approx(third));
    CHECK(CR::origins_of(project.model, project.recipe.journal).alike.size() == 1);

    // The next updates go on from there.
    REQUIRE(update(8));
    REQUIRE(update(9));

    // A piece comes back with a shape that is no longer in the record: told, left, and nobody waits for it.
    ModelObject *late = project.model.add_object(*keep.objects[0]);
    late->name = late->volumes[0]->name = "late";
    const double second = CR::mesh_volume(late->volumes[0]->mesh().its);
    CHECK(CR::piece_of(project.recipe.journal, *late->volumes[0]).how == CR::Match::How::Stale);
    const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", file(10) } });
    CHECK_FALSE(plan.has(Reason::PieceEdited));
    const auto lines = CR::left_lines(plan, project.recipe);
    CHECK(std::count(lines.begin(), lines.end(), "late is from a version that the project no longer has a record of, and stays as it is.") == 1);
    REQUIRE(update(10));
    CHECK(CR::mesh_volume(late->volumes[0]->mesh().its) == Approx(second));

    // After Undo all states are there again, as the record is a text that Undo keeps.
    project.recipe.journal = *CR::from_json(before);
    CHECK(gens().size() == 7);
    const CR::Origins undone = CR::origins_of(was, project.recipe.journal);
    CHECK(undone.changed.empty());
    CHECK(undone.live.size() == pieces);
}

TEST_CASE("With room for all states an update leaves out none", "[recut][full][dropped]")
{
    Project     project;
    CR::CutCall call = a_cut(15.);
    call.connectors.clear();
    int op = -1;
    project.cut(project.import("part", { for_room(30.) }), call, op);
    REQUIRE(project.recorded.can_refresh);
    for (int i = 1; i <= 4; ++i) {
        if (i == 4)
            almost_full(project.recipe.journal, 20000);
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", for_room(30. + i) } });
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan, {}, [&](const CR::Recipe &next) { return CR::save_recipe(project.model, next).ok; }).ok);
    }
    for (const CR::Output &out : project.recipe.journal.ops[0].outputs) {
        CHECK(out.gens.size() == 5);
        CHECK_FALSE(out.dropped);
    }
    CHECK(CR::to_json(project.recipe.journal).find("dropped") == std::string::npos);
}

TEST_CASE("How many updates the record of a project has room for", "[recut][full][room]")
{
    Project project;
    SECTION("as large as the largest real project: three cuts, four pieces, six connectors") {
        std::vector<ModelObject *> pieces { project.import("part", { for_room(60.) }) };
        for (double z : { 15., 30., 45. }) {
            CR::CutCall call = a_cut(z);
            call.C           = plane_at({ 40., 20., z }, Transform3d::Identity());
            call.connectors  = { connector(CutConnectorType::Plug, { 20., 20., z }, 2., 5., 0.1), connector(CutConnectorType::Plug, { 60., 20., z }, 2., 5., 0.1) };
            const auto of    = std::max_element(pieces.begin(), pieces.end(), [](const ModelObject *a, const ModelObject *b) { return a->bounding_box().max.z() < b->bounding_box().max.z(); });
            ModelObject *top = *of;
            pieces.erase(of);
            int op = -1;
            for (ModelObject *piece : project.cut(top, call, op))
                pieces.push_back(piece);
            REQUIRE(op == int(project.recipe.journal.ops.size()) - 1);
            REQUIRE(project.recorded.can_refresh);
        }
        REQUIRE(pieces.size() == 4);
        CHECK(updates_with_room(project, 4, 60.) > 5000);
    }
    SECTION("a hundred pieces, each part cut once") {
        for (int i = 0; i < 50; ++i) {
            int op = -1;
            CR::CutCall call = a_cut(15.);
            call.connectors.clear();
            project.cut(project.import("part" + std::to_string(i), { for_room(30.) }), call, op);
            REQUIRE(op == i);
            REQUIRE(project.recorded.can_refresh);
        }
        CHECK(updates_with_room(project, 100, 30.) > 200);
    }
}

TEST_CASE("A piece at a place of a state that was left out does not pass for the newest one", "[recut][full][dropped][place]")
{
    // One body of a split part only moves from update to update, so its shape is the same in all states.
    const bool dropped = GENERATE(true, false);
    INFO("a state was left out: " << dropped);
    const auto file = [](double x) { return together(box({ 0., 0., 0. }, { 40., 30., 10. }), moved(box({ 0., 0., 0. }, { 12., 15., 9. }), Vec3d(200. + x, 0., 0.))); };
    Project    project;
    REQUIRE(project.split(project.import("part", { file(0.) })).size() == 2);
    REQUIRE(project.recorded.can_refresh);
    CR::Options options;
    options.levels[Reason::BodyMissing] = CR::Level::Warn;
    const auto small = [&]() -> const ModelVolume * {
        for (const ModelObject *o : project.model.objects)
            for (const ModelVolume *v : o->volumes)
                if (v->mesh().bounding_box().size().x() < 20.)
                    return v;
        return nullptr;
    };
    Model keep;
    for (double x : { 4., 8. }) {
        const CR::RefreshPlan plan = CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", file(x) } });
        INFO(CR::report(plan, project.recipe));
        REQUIRE(CR::apply_refresh(project.model, project.recipe, plan).ok);
        if (x == 4.) {
            ModelObject *o = keep.add_object();
            o->add_volume(*small());
            o->add_instance();
        }
    }
    CR::Output *of = nullptr;
    for (CR::Output &out : project.recipe.journal.ops[0].outputs)
        if (out.guid == small()->part_guid())
            of = &out;
    REQUIRE(of);
    REQUIRE(of->gens.size() == 3);
    REQUIRE_FALSE(CR::close_abs(of->gens[1].c, of->gens[2].c, 1.));
    ModelObject *back = project.model.add_object(*keep.objects[0]);
    back->volumes[0]->ensure_part_guid(true);
    of->copies.push_back(back->volumes[0]->part_guid());
    if (dropped) {
        of->gens.erase(of->gens.begin() + 1);
        of->dropped = true;
    }
    const CR::Match match = CR::piece_of(project.recipe.journal, *back->volumes[0]);
    CHECK(match.how == (dropped ? CR::Match::How::Stale : CR::Match::How::Copy));
    CHECK(match.generation == (dropped ? -1 : 1));
    CHECK(CR::piece_of(project.recipe.journal, *small()).generation == (dropped ? 1 : 2)); // those that are up to date are not touched by this
}
