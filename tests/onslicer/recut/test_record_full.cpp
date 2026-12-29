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
