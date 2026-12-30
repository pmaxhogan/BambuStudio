// Which part of a project is which recorded piece: by its id, as a noted copy, or not at all.
#include "equal_parts.hpp"

#include "libslic3r/onslicer/Copies.hpp"
#include "libslic3r/onslicer/RecutRemember.hpp"

using namespace RecutTest;
using How = CR::Match::How;

namespace {

struct Pieces
{
    Parts                      p { { "1" }, false };
    std::vector<ModelObject *> halves { cut(p, p.object_of('1')) };
    Model &                    model() { return p.project.model; }
    CR::Journal &              journal() { return p.project.recipe.journal; }

    ModelVolume &copy(const ModelVolume &of, bool noted = true)
    {
        ModelObject *object = model().add_object(*of.get_object());
        copied(of, *object->volumes.front(), noted);
        return *object->volumes.front();
    }
    ModelVolume &half(size_t i) { return *halves[i]->volumes.front(); }
};

} // namespace

TEST_CASE("A piece is known by its id and a copy by a note", "[recut][identity][origins]")
{
    Pieces             t;
    const CR::OutputId first { 0, 0 };
    const CR::Match    own = CR::piece_of(t.journal(), t.half(0));
    CHECK(own.how == How::Guid);
    CHECK(CR::OutputId(own.op, own.output) == first);

    SECTION("a copy, and a copy of a copy that is gone")
    {
        ModelVolume &one = t.copy(t.half(0));
        ModelVolume &two = t.copy(one);
        t.model().delete_object(one.get_object());
        t.model().delete_object(t.halves[0]);
        const CR::Match match = CR::piece_of(t.journal(), two);
        CHECK(match.how == How::Copy);
        CHECK(match.found());
        CHECK(CR::OutputId(match.op, match.output) == first);
    }
    SECTION("a copy keeps its place in the record without the note")
    {
        ModelVolume &copy = t.copy(t.half(0), false);
        CHECK(CR::piece_of(t.journal(), copy).how == How::None);
        t.journal().ops[0].outputs[0].copies.push_back(copy.part_guid());
        const auto again = CR::from_json(CR::to_json(t.journal()));
        REQUIRE(again);
        CHECK(CR::piece_of(*again, copy).how == How::Copy);
    }
    SECTION("a changed copy")
    {
        ModelVolume &copy = t.copy(t.half(0));
        copy.set_mesh(TriangleMesh(box({ 0., 0., 0. }, { 9., 9., 9. })));
        const CR::Match match = CR::piece_of(t.journal(), copy);
        CHECK(match.how == How::Stale);
        CHECK_FALSE(match.found());
        CHECK(CR::OutputId(match.op, match.output) == first);
    }
    SECTION("a whole part of a link is no piece, whatever it is a copy of")
    {
        ModelVolume &copy = t.copy(t.half(0));
        json         data = json::parse(t.p.links);
        data["links"][0]["bind"]["guids"] = json::array({ copy.part_guid() });
        CR::name_links(t.journal(), data.dump());
        CHECK(CR::links_with(t.journal(), copy.part_guid()) == std::set<std::string> { "l_a" });
        CHECK(CR::piece_of(t.journal(), copy).how == How::None);
        CHECK(CR::piece_of(t.journal(), t.half(0)).how == How::Guid);
    }
    SECTION("no id is not equal to no id")
    {
        t.journal().ops[0].outputs[0].guid.clear();
        t.half(0).set_part_guid("");
        CHECK(CR::piece_of(t.journal(), t.half(0)).how == How::None);
    }
}

TEST_CASE("A part with only the shape of a piece is listed apart from the pieces", "[recut][identity][origins]")
{
    Pieces             t;
    ModelVolume &      copy = t.copy(t.half(0), false);
    CR::Origins        all  = CR::origins_of(t.model(), t.journal());
    CHECK_FALSE(all.lost);
    CHECK(all.live.size() == 2);
    REQUIRE(all.alike.size() == 1);
    CHECK(all.alike[0].v == &copy);
    REQUIRE(all.alike[0].of.size() == 1);
    CHECK(all.alike[0].of[0].output == 0);
    CHECK(CR::match_of(t.journal(), copy).how == How::None);
    // It says itself that it is another part.
    copy.source.input_file = "/cad/b.stl";
    CHECK(CR::origins_of(t.model(), t.journal()).alike.empty());
    copy.source.input_file.clear();
    copy.name = "b.stl_2";
    CHECK(CR::origins_of(t.model(), t.journal()).alike.empty());
}

TEST_CASE("In a project that lost all ids the pieces are found by their shape, and the record takes over their ids", "[recut][identity][origins]")
{
    Pieces                   t;
    std::vector<std::string> were, are;
    for (size_t i : { 0, 1 }) {
        were.push_back(t.half(i).part_guid());
        are.push_back(t.half(i).ensure_part_guid(true));
    }
    SECTION("all of them")
    {
        const bool        nameless = GENERATE(false, true); // one has no id at all
        const CR::Origins all = CR::origins_of(t.model(), t.journal());
        CHECK(all.lost);
        CHECK(all.live.size() == 2);
        CHECK(all.alike.empty());
        CHECK(CR::match_of(t.journal(), t.half(1)).how == How::Lost);
        if (nameless)
            t.half(0).set_part_guid("");
        CHECK(CR::follow_ids(t.model(), t.journal()));
        for (size_t i : { 0, 1 }) {
            CHECK((t.half(i).part_guid() == are[i]) == !(nameless && i == 0)); // the assembly view goes by the ids
            CHECK_FALSE(t.half(i).part_guid().empty());
            CHECK(t.journal().ops[0].outputs[i].guid == t.half(i).part_guid());
            CHECK(t.journal().ops[0].outputs[i].copies == std::vector<std::string> { were[i] });
            CHECK(CR::match_of(t.journal(), t.half(i)).how == How::Guid);
        }
        CHECK_FALSE(CR::follow_ids(t.model(), t.journal()));
        // A part that comes back with the old id is a copy of the piece.
        t.half(1).set_part_guid(were[1]);
        CHECK(CR::match_of(t.journal(), t.half(1)).how == How::Copy);
        CHECK(CR::to_json(*CR::from_json(CR::to_json(t.journal()))) == CR::to_json(t.journal()));
    }
    SECTION("two parts for one piece")
    {
        t.copy(t.half(0), false);
        const CR::Origins all = CR::origins_of(t.model(), t.journal());
        CHECK(all.lost);
        CHECK(all.live.size() == 1);
        CHECK(all.alike.size() == 2);
    }
    SECTION("one part of a link is still known")
    {
        json data = json::parse(t.p.links);
        data["links"][0]["bind"]["guids"] = json::array({ t.half(0).part_guid() });
        CR::name_links(t.journal(), data.dump());
        const CR::Origins all = CR::origins_of(t.model(), t.journal());
        CHECK_FALSE(all.lost);
        CHECK(all.live.empty());
    }
}

TEST_CASE("The record keeps the noted copies of its pieces, and nothing else", "[recut][identity][origins]")
{
    Pieces            t;
    const std::string before = CR::to_json(t.journal());
    CHECK_FALSE(CR::keep_copies(t.journal(), t.model()));
    CHECK(CR::to_json(t.journal()) == before);
    CHECK(before.find("copies") == std::string::npos);
    const ModelVolume &copy  = t.copy(t.half(1));
    t.copy(t.half(1), false);
    ModelObject *other = t.p.project.import("other", { box({ 0., 0., 0. }, { 9., 9., 9. }) });
    other->volumes.front()->ensure_part_guid();
    t.copy(*other->volumes.front());
    CHECK(CR::keep_copies(t.journal(), t.model()));
    CHECK(t.journal().ops[0].outputs[0].copies.empty());
    CHECK(t.journal().ops[0].outputs[1].copies == std::vector<std::string> { copy.part_guid() });
    CHECK_FALSE(CR::keep_copies(t.journal(), t.model()));
    CHECK(CR::to_json(*CR::from_json(CR::to_json(t.journal()))) == CR::to_json(t.journal()));
}

TEST_CASE("The place of a part is not looked for along steps that cannot be repeated", "[recut][identity][origins]")
{
    // Few steps, so that this ends in any case. No plane is worked out for them, so more would not matter.
    const int steps = GENERATE(1, 6);
    INFO(steps << " steps");
    CR::Journal journal;
    journal.solids.push_back({ "part.stl", true, { { "01", Vec3d::Zero() }, { "02", Vec3d::Zero() } } });
    Model        model;
    ModelVolume *part = model.add_object()->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 30., 20., 10. })));
    ModelVolume *next = part->get_object()->add_volume(TriangleMesh(box({ 40., 0., 0. }, { 50., 20., 10. })));
    for (ModelVolume *v : { part, next }) {
        v->source = ModelVolume::Source(); // the place is not known
        v->ensure_part_guid();
    }
    for (int k = 0; k < steps; ++k) {
        CR::Op op;
        op.mode = CR::Mode::Unsupported;
        op.inputs.push_back(k == 0 ? CR::Input { 0, -1, -1, Transform3d::Identity() } : CR::Input { 0, k - 1, 0, Transform3d::Identity() });
        // The shape of the part at two places: it only moved.
        const auto gens = [](const ModelVolume &v) {
            std::vector<CR::Generation> out(2);
            for (int g = 0; g < 2; ++g) {
                out[g].version = g;
                out[g].c       = Vec3d(15. + 5. * g, 10., 5.);
                out[g].fp      = CR::fingerprint(v.mesh().its);
            }
            return out;
        };
        const bool last = k == steps - 1;
        op.outputs.push_back({ 0, false, last ? part->part_guid() : "step-" + std::to_string(k), "part", gens(*part) });
        if (last)
            op.outputs.push_back({ 0, false, next->part_guid(), "next", gens(*next) });
        journal.ops.push_back(std::move(op));
    }
    const auto read = CR::from_json(CR::to_json(journal));
    REQUIRE(read);
    const size_t    before = CR::views_made();
    const CR::Match match  = CR::piece_of(*read, *part);
    CHECK(CR::views_made() == before);
    CHECK(match.how == How::Guid);
    CHECK(match.generation == 1);
    CHECK_FALSE(match.by_arrangement);
}
