// Parts of which only the shape says that they are pieces: nothing is updated for them without a yes, and a no is kept.
#include "equal_parts.hpp"

using namespace RecutTest;
using CR::Level;
using CR::Reason;

namespace {

const std::string ByShape = CR::to_string(Reason::FoundByShape);

void lose_ids(Model &model)
{
    for (ModelObject *o : model.objects)
        for (ModelVolume *v : o->volumes)
            v->ensure_part_guid(true);
}
double volume_of(const ModelObject &object) { return CR::mesh_volume(object.volumes[0]->mesh().its); }
CR::RefreshPlan plan_of(Parts &p, char c, const indexed_triangle_set &now) { return CR::plan_refresh(p.project.model, p.project.recipe, { { Parts::file_of(c), now } }); }
void yes(Parts &p, const CR::RefreshPlan &plan) { CR::confirm_shapes(p.project.model, p.project.recipe.journal, plan); }
bool no(Parts &p, char c, const CR::RefreshPlan &plan) { return CR::leave_by_shape(p.project.model, p.project.recipe.journal, p.links, Parts::link_of(c), plan); }
std::string all_of(const CR::LinkResult &r)
{
    std::string out = r.message;
    for (const std::string &w : r.warnings)
        out += " | " + w;
    return out;
}

// a.stl is linked and cut, and no part has an id that somebody knows.
struct Lost
{
    Parts                      p { { "1", "Y" }, false };
    std::vector<ModelObject *> halves { cut(p, p.object_of('1')) };
    Lost() { lose_ids(p.project.model); }
};

} // namespace

TEST_CASE("Pieces that only their shape tells are asked about, and a yes is kept", "[recut][links][by_shape]")
{
    Lost         t;
    const double were = volume_of(*t.halves[0]) + volume_of(*t.halves[1]);
    // An answer about something else is none about this.
    CR::UpdateAnswers answers;
    answers.unsure = GENERATE(CR::WhenUnsure::Ask, CR::WhenUnsure::Apply, CR::WhenUnsure::Skip);
    const std::string path = "/new/a.stl";
    const auto        read = [](const std::string &) { return std::optional<indexed_triangle_set>(block(38., 22.)); };
    const auto        plan = [&] { return CR::plan_links(t.p.project.model, t.p.project.recipe, t.p.links, { { "l_a", path, "" } }, answers, read); };
    const auto        plans = plan();
    REQUIRE(plans.size() == 1);
    INFO(all_of(plans[0].result));
    CHECK(plans[0].result.status == LinkStatus::Declined);
    CHECK(plans[0].result.code == ByShape);
    CHECK(plans[0].result.message.find(" have the shape of pieces of a.stl, but the project does not know them as such. Are they pieces of it? Yes gives them the new shape.") != std::string::npos);
    CHECK(plans[0].refresh.by_shape.size() == 2);
    std::set<ObjectID> changed;
    CR::apply_links(t.p.project.model, t.p.project.recipe, t.p.links, plans, changed);
    CHECK(changed.empty());
    CHECK(volume_of(*t.halves[0]) + volume_of(*t.halves[1]) == Approx(were));

    yes(t.p, plans[0].refresh);
    for (const char *step : { "first", "second" }) {
        INFO(step);
        const auto again = CR::from_json(CR::to_json(t.p.project.recipe.journal));
        REQUIRE(again);
        t.p.project.recipe.journal = *again;
        const CR::LinkResult r = t.p.update('1', *step == 'f' ? block(38., 22.) : block(39., 23.));
        INFO(all_of(r));
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.pieces == 2);
        CHECK(volume_of(*t.halves[0]) + volume_of(*t.halves[1]) == Approx(CR::mesh_volume(*step == 'f' ? block(38., 22.) : block(39., 23.))));
    }
}

TEST_CASE("A part with the shape of a deleted piece is asked about", "[recut][links][by_shape]")
{
    // Both halves are gone. A copy of one that nobody noted has a name of its own.
    Parts        p({ "1" }, false);
    const auto   halves = cut(p, p.object_of('1'));
    ModelObject *thing  = p.project.model.add_object(*halves[0]);
    thing->name = thing->volumes[0]->name = "thing";
    thing->volumes[0]->ensure_part_guid(true);
    for (ModelObject *o : halves)
        p.project.model.delete_object(o);
    const double         was = volume_of(*thing);
    const CR::LinkResult r   = p.update('1', block(38., 22.));
    INFO(all_of(r));
    CHECK(r.status == LinkStatus::Declined);
    CHECK(r.code == ByShape);
    CHECK(r.message == "thing has the shape of a piece of a.stl, but the project does not know it as one. Is it a piece of it? Yes gives it the new shape.");
    CHECK(volume_of(*thing) == Approx(was));
}

TEST_CASE("The update of one link does not make a part a known piece of another one", "[recut][links][by_shape]")
{
    // b.stl was cut and its halves are gone, but for a part with the shape of one. No part has an id that somebody knows.
    Parts        p({ "1", "2" }, block(), block(55.));
    const auto   halves = cut(p, p.object_of('2'));
    ModelObject *thing  = p.project.model.add_object(*halves[0]);
    thing->name = thing->volumes[0]->name = "thing";
    for (ModelObject *o : halves)
        p.project.model.delete_object(o);
    lose_ids(p.project.model);
    json data = json::parse(p.links); // this link never listed an id, so its part follows by the name
    data["links"][0]["bind"]["guids"] = json::array();
    p.links = data.dump();
    const CR::LinkResult first = p.update('1', block(42.));
    INFO(all_of(first));
    REQUIRE(first.status == LinkStatus::Updated);
    const double         was = volume_of(*thing);
    const CR::LinkResult r   = p.update('2', block(57.));
    INFO(all_of(r));
    CHECK(r.status == LinkStatus::Declined);
    CHECK(r.code == ByShape);
    CHECK(volume_of(*thing) == Approx(was));
}

TEST_CASE("After a no the parts stay as they are and are not asked about again", "[recut][links][by_shape][not_this]")
{
    const bool one = GENERATE(false, true); // the other half is known by its id
    INFO("only one of the halves is asked about: " << one);
    Lost t;
    if (one) {
        CR::follow_ids(t.p.project.model, t.p.project.recipe.journal);
        t.p.project.recipe.journal.ops[0].outputs[1].by_shape = false;
    }
    const std::string  before = CR::to_json(t.p.project.recipe.journal), links = t.p.links;
    const double       was[]  = { volume_of(*t.halves[0]), volume_of(*t.halves[1]) };
    const CR::RefreshPlan plan = plan_of(t.p, '1', block(38., 22.));
    REQUIRE(plan.by_shape.size() == (one ? 1 : 2));
    CHECK(CR::shape_no(plan, t.p.project.recipe, one) ==
          (one ? "It stays as it is and no longer belongs to a.stl. You will not be asked about it again. Other parts of a.stl are updated. If these are the other half of a cut, the halves may no longer fit." :
                 "They stay as they are and no longer belong to a.stl. You will not be asked about them again."));
    REQUIRE(no(t.p, '1', plan));
    CHECK(CR::shape_left(plan, t.p.project.recipe, one).find(one ? ": left as it is. Other parts of a.stl were updated, so this may no longer fit them." : ": left as they are.") != std::string::npos);
    const json said = json::parse(t.p.links)["links"][0]["bind"]["not_this"];
    CHECK(said.size() == plan.by_shape.size());
    for (const char *step : { "first", "second" }) {
        INFO(step);
        const auto again = CR::from_json(CR::to_json(t.p.project.recipe.journal));
        REQUIRE(again);
        t.p.project.recipe.journal = *again;
        t.p.name_links();
        const CR::LinkResult r = t.p.update('1', *step == 'f' ? block(38., 22.) : block(39., 23.));
        INFO(all_of(r));
        CHECK(r.status == (one ? LinkStatus::Updated : LinkStatus::NotFound));
        CHECK(r.code.empty());
        CHECK(r.pieces == int(one));
        CHECK(all_of(r).find("It was deleted") == std::string::npos);
        CHECK(volume_of(*t.halves[0]) == Approx(was[0]));
        if (one)
            CHECK(std::abs(volume_of(*t.halves[1]) - was[1]) > 10.);
        else
            CHECK(volume_of(*t.halves[1]) == Approx(was[1]));
    }
    // Undo puts both texts back, and then it is asked again.
    t.p.project.recipe.journal = *CR::from_json(before);
    t.p.links                  = links;
    t.p.name_links();
    t.halves[1]->volumes[0]->set_mesh(t.halves[1]->volumes[0]->mesh());
    CHECK(plan_of(t.p, '1', block(38., 22.)).by_shape.size() >= 1);
}

TEST_CASE("A no that the record has no room for changes nothing, and says why", "[recut][links][by_shape][full]")
{
    Lost t;
    CR::follow_ids(t.p.project.model, t.p.project.recipe.journal);
    const CR::RefreshPlan plan = plan_of(t.p, '1', block(38., 22.));
    REQUIRE(plan.by_shape.size() == 2);
    CR::Journal full = t.p.project.recipe.journal;
    full.ops[0].outputs[0].object_name.assign(CR::MaxJsonBytes, 'x');
    const std::string links = t.p.links;
    const std::string guid  = full.ops[0].outputs[0].guid;
    bool              said  = false;
    CHECK_FALSE(CR::leave_by_shape(t.p.project.model, full, t.p.links, "l_a", plan, {}, &said));
    CHECK(said);
    CHECK(t.p.links == links);
    CHECK(full.ops[0].outputs[0].guid == guid);
    // Another cause is not called full.
    CHECK_FALSE(CR::leave_by_shape(t.p.project.model, t.p.project.recipe.journal, t.p.links, "no such link", plan, {}, &said));
    CHECK_FALSE(said);
    CHECK(CR::leave_by_shape(t.p.project.model, t.p.project.recipe.journal, t.p.links, "l_a", plan, {}, &said));
    CHECK_FALSE(said);
}

TEST_CASE("A no is about one link and one part", "[recut][links][by_shape][not_this]")
{
    // Another link says that it is not its part.
    Lost t;
    json data = json::parse(t.p.links);
    json more = data["links"][0];
    more["id"]        = "l_z";
    more["mesh_file"] = "z.stl";
    more["bind"]      = { { "guids", json::array() }, { "not_this", { t.halves[0]->volumes[0]->part_guid() } } };
    data["links"].push_back(more);
    t.p.links = data.dump();
    t.p.name_links();
    const CR::RefreshPlan plan = plan_of(t.p, '1', block(38., 22.));
    CHECK(plan.by_shape.size() == 2);
    yes(t.p, plan);
    CHECK(t.p.update('1', block(38., 22.)).pieces == 2);
}

TEST_CASE("A whole part with a no is none of the link, and one that is sent again is", "[recut][links][by_shape][not_this]")
{
    Parts        p({ "1" }, false);
    Model &      model = p.project.model;
    ModelObject *other = model.add_object(*p.object_of('1'));
    const std::string guid = other->volumes[0]->ensure_part_guid(true);
    const auto   mark  = [&](bool on) {
        json data = json::parse(p.links);
        data["links"][0]["bind"]["not_this"] = on ? json::array({ guid }) : json::array();
        p.links = data.dump();
        p.name_links();
    };
    CHECK(CR::find_link(model, p.project.recipe.journal, p.links, "l_a").size() == 2);
    mark(true);
    CHECK(CR::find_link(model, p.project.recipe.journal, p.links, "l_a").size() == 1);
    // Also when nothing else is left.
    model.delete_object(size_t(0));
    CHECK(CR::find_link(model, p.project.recipe.journal, p.links, "l_a").empty());
    CHECK(CR::links_without_part(model, p.project.recipe.journal, p.links, "").size() == 1);
    const json  entry = { { "id", "l_a" }, { "mesh_file", "a.stl" }, { "applied", { { "mid", "m2" } } } };
    std::string error;
    REQUIRE(CR::set_link(model, p.project.recipe.journal, p.links, entry.dump(), { 0 }, "p_1", error));
    CHECK(json::parse(p.links)["links"][0]["bind"]["not_this"].empty());
    CHECK(CR::find_link(model, p.project.recipe.journal, p.links, "l_a").size() == 1);
}

TEST_CASE("A part with a no that is cut has a record of its own, which the link does not touch", "[recut][links][by_shape][not_this]")
{
    // Two equal parts from files of one name. Somebody said that the second one is not the linked one.
    Parts             p({ "1", "P" }, false);
    Model &           model  = p.project.model;
    ModelObject *     object = p.object_of('P');
    ModelVolume &     v      = *object->volumes[0];
    const std::string file   = "a.stl";
    p.project.files.erase("p.stl");
    v.name = v.source.input_file = object->name = file;
    json data = json::parse(p.links);
    data["links"][0]["bind"]["not_this"] = json::array({ v.part_guid() });
    p.links = data.dump();
    p.name_links();
    const auto halves = cut(p, object);
    REQUIRE(p.project.recipe.journal.solids.size() == 1);
    CHECK(p.project.recipe.journal.solids[0].file == "a.stl~2");
    CHECK(p.project.recipe.journal.solids[0].not_of == "l_a");
    const auto read = CR::from_json(CR::to_json(p.project.recipe.journal));
    REQUIRE(read);
    CHECK(read->solids[0].not_of == "l_a");
    const double         was = volume_of(*halves[0]) + volume_of(*halves[1]);
    const CR::LinkResult r   = p.update('1', block(44.));
    INFO(all_of(r));
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.parts == 1);
    CHECK(r.pieces == 0);
    CHECK(volume_of(*halves[0]) + volume_of(*halves[1]) == Approx(was));
    // The note alone is no answer: without the "no" the pieces are those of a file of this name.
    data = json::parse(p.links);
    CHECK(data["links"][0]["bind"]["not_this"].size() == 1);
}

TEST_CASE("\"Reload from disk\" asks about parts that only their shape tells", "[recut][reload][by_shape]")
{
    Lost            t;
    CR::RefreshPlan plan = plan_of(t.p, '1', block(40., 21.));
    const CR::Question q = CR::question(plan, t.p.project.recipe);
    CHECK(q.ask == CR::Ask::Shape);
    CHECK(q.question == CR::shape_question(plan, t.p.project.recipe));
    CHECK_FALSE(plan.can_apply());
    CHECK(CR::overridden({}, plan).levels.count(Reason::FoundByShape) == 0);
    CR::Options all;
    for (Level level : { Level::Silent, Level::Warn }) {
        all.levels[Reason::FoundByShape] = level;
        CHECK(CR::plan_refresh(t.p.project.model, t.p.project.recipe, { { "a.stl", block(40., 21.) } }, all).level == Level::Ask);
    }
    yes(t.p, plan);
    plan = plan_of(t.p, '1', block(40., 21.));
    CHECK(plan.by_shape.empty());
    CHECK(plan.can_apply());
    // Nothing to change, nothing to ask.
    lose_ids(t.p.project.model);
    CHECK(CR::question(plan_of(t.p, '1', block()), t.p.project.recipe).ask == CR::Ask::Unchanged);
}

TEST_CASE("A piece that was cut from one that only its shape tells is asked about, too", "[recut][links][by_shape]")
{
    Lost t;
    CR::follow_ids(t.p.project.model, t.p.project.recipe.journal);
    CR::CutCall call;
    call.C          = plane_at(Vec3d(0., 0., 14.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int        op   = -1;
    const auto two  = t.p.project.cut(t.halves[0], call, op);
    REQUIRE(two.size() == 2);
    REQUIRE(t.p.project.recorded.can_refresh);
    const CR::RefreshPlan plan = plan_of(t.p, '1', block(38., 22.));
    CHECK(plan.by_shape.size() == 3);
    yes(t.p, plan);
    CHECK(plan_of(t.p, '1', block(38., 22.)).by_shape.empty());
    CHECK(t.p.update('1', block(38., 22.)).pieces == 3);
}

TEST_CASE("A part that is converted to another unit and back is still the part of its link", "[recut][links][units]")
{
    Parts             p({ "1" }, false);
    Model &           model = p.project.model;
    const std::string guid  = p.guid['1'];
    const auto        convert = [&](ConversionType to) {
        ModelObjectPtrs made;
        model.objects.front()->convert_units(made, to, {});
        REQUIRE(made.size() == 1);
        model.add_object(*made.front()); // a copy: nobody but a model can delete the first one
        model.delete_object(size_t(0));
    };
    convert(ConversionType::CONV_FROM_INCH);
    CHECK(model.objects.front()->volumes[0]->part_guid() == guid);
    CHECK(p.update('1', block(44.)).code == "converted-unit");
    convert(ConversionType::CONV_TO_INCH);
    CHECK(model.objects.front()->volumes[0]->part_guid() == guid);
    CHECK(CR::find_link(model, p.project.recipe.journal, p.links, "l_a").size() == 1);
}

TEST_CASE("The fields about parts that only their shape tells do not change the rest of the record", "[recut][by_shape][store]")
{
    Lost              t;
    const std::string before = CR::to_json(t.p.project.recipe.journal);
    CHECK(before.find("by_shape") == std::string::npos);
    CHECK(before.find("not_of") == std::string::npos);
    CR::Journal journal = t.p.project.recipe.journal;
    for (CR::Output &out : journal.ops[0].outputs)
        out.by_shape = true;
    journal.solids[0].not_of = "l_z";
    const auto read = CR::from_json(CR::to_json(journal));
    REQUIRE(read);
    CHECK(CR::to_json(*read) == CR::to_json(journal));
    json text = json::parse(CR::to_json(journal));
    for (json &out : text["ops"][0]["outputs"])
        CHECK(out.erase("by_shape") == 1);
    CHECK(text["solids"][0].erase("not_of") == 1);
    CHECK(text == json::parse(before));
}

TEST_CASE("A yes for a copy is kept after a no for the piece itself", "[recut][links][by_shape][not_this][yes_after_no]")
{
    Lost t;
    CR::RefreshPlan first = plan_of(t.p, '1', block(38., 22.));
    REQUIRE(first.by_shape.size() == 2);
    REQUIRE(no(t.p, '1', first));
    t.p.name_links();
    ModelObject *copy = t.p.project.model.add_object(*t.halves[0]);
    copy->volumes[0]->ensure_part_guid(true);
    const CR::RefreshPlan second = plan_of(t.p, '1', block(38., 22.));
    REQUIRE(second.by_shape.size() == 1);
    const double was = volume_of(*t.halves[0]);
    yes(t.p, second);
    CHECK(plan_of(t.p, '1', block(38., 22.)).by_shape.empty());
    const CR::LinkResult r = t.p.update('1', block(38., 22.));
    INFO(all_of(r));
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.pieces == 1);
    CHECK(volume_of(*t.halves[0]) == Approx(was));
    CHECK(std::abs(volume_of(*copy) - was) > 10.);
}

TEST_CASE("A question about one part of a link is asked once in a command", "[recut][links][by_shape][once]")
{
    Parts          p({ "1", "2" }, false);
    const ObjectID a = p.object_of('1')->volumes[0]->id(), b = p.object_of('2')->volumes[0]->id();
    CR::AskedOnce  asked;
    CHECK(asked.is_new("l_a", "found-by-shape", { a }));
    CHECK(asked.is_new("l_a", "found-by-shape", { b }));
    CHECK(asked.is_new("l_b", "found-by-shape", { a }));  // another link
    CHECK(asked.is_new("l_a", "same-name", { a }));       // another question
    CHECK_FALSE(asked.is_new("l_a", "found-by-shape", { b, a }));
    CHECK_FALSE(asked.is_new("l_a", "same-name", { a, b }));
    CHECK(asked.is_new("l_a", "same-name", { b }));       // it was not shown the last time
}
