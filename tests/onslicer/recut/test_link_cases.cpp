// plan_links() against the rows of link_cases.hpp, and what it says about each part against what an update does.
#include "link_cases.hpp"

#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/replace.hpp>

#include <algorithm>
#include <tuple>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
using CR::LinkStatus;
using CR::Verdict;

namespace {
std::string text_of(const CR::LinkPart &part)
{
    static const char *const names[] = { "written", "up to date", "asked", "waits", "left", "refused", "none" };
    return names[int(part.verdict)] + (part.code.empty() ? "" : " " + part.code);
}
// "1: written, X: left same-name"
std::string said(const CaseProject &p, const std::vector<CR::LinkPart> &parts)
{
    std::map<char, std::set<std::string>> of;
    for (const CR::LinkPart &part : parts)
        of[p.who.at(p.model.objects[part.at.object]->volumes[part.at.volume]->part_guid())].insert(text_of(part));
    std::set<std::string> lines;
    for (const auto &[letter, texts] : of)
        lines.insert(std::string(1, letter) + ": " + boost::algorithm::join(texts, " / "));
    return boost::algorithm::join(lines, ", ");
}
std::string sorted(const std::string &text)
{
    std::set<std::string> parts;
    for (size_t at = 0; at <= text.size();) {
        const size_t end = std::min(text.find(", ", at), text.size());
        parts.insert(text.substr(at, end - at));
        at = end + 2;
    }
    return boost::algorithm::join(parts, ", ");
}
} // namespace

TEST_CASE("An update does with each part of a project what the rules say", "[recut][links][cases]")
{
    const std::vector<LinkCase> &all = link_cases();
    REQUIRE(all.size() > 40);
    const CR::WhenUnsure unsure = GENERATE(CR::WhenUnsure::Ask, CR::WhenUnsure::Apply, CR::WhenUnsure::Skip);
    INFO("when unsure " << int(unsure));
    for (const LinkCase &one : all) {
        INFO(one.name);
        const char *const by_answer = unsure == CR::WhenUnsure::Apply ? one.apply : unsure == CR::WhenUnsure::Skip ? one.skip : nullptr;
        const std::string want      = sorted(by_answer ? by_answer : one.want);
        CaseProject p;
        one.make(p);
        std::string          links = p.links();
        const CR::MeshReader read  = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
        const auto           plan  = [&](const std::string &file) { return CR::plan_links(p.model, p.recipe, links, { { "l_a", file, "" } }, { CR::WhenMoved::Ask, unsure }, read, p.aux); };
        const std::string    file  = (p.dir / "new" / "a.stl").string();
        auto                 plans = plan(file);
        REQUIRE(plans.size() == 1);
        INFO("status " << int(plans[0].result.status) << " " << plans[0].result.code << " " << plans[0].result.message);
        const auto parts = CR::all_parts(p.model, plans[0]);
        CHECK(said(p, parts) == want);
        const auto by_place = [](const CR::LinkPart &a, const CR::LinkPart &b) { return std::tie(a.at.object, a.at.volume) < std::tie(b.at.object, b.at.volume); };
        CHECK(std::is_sorted(plans[0].parts.begin(), plans[0].parts.end(), by_place)); // the same in every run
        size_t solid = 0;
        for (const ModelObject *o : p.model.objects)
            solid += std::count_if(o->volumes.begin(), o->volumes.end(), [](const ModelVolume *v) { return v->is_model_part(); });
        CHECK(parts.size() == solid);
        for (const CR::LinkPart &part : parts)
            CHECK(part.link == "l_a");

        // Without a new mesh the same is said, only that nothing is written.
        std::string waits = sorted(one.before ? one.before : one.want);
        boost::algorithm::replace_all(waits, "written", "waits");
        boost::algorithm::replace_all(waits, "up to date", "waits");
        boost::algorithm::replace_all(waits, "asked cut-record-other-file", "waits cut-record-other-file");
        boost::algorithm::replace_all(waits, "asked moved", "waits");
        boost::algorithm::replace_all(waits, "left body-gone", "waits");
        const auto without = plan("");
        CHECK(said(p, CR::all_parts(p.model, without[0])) == waits);
        CHECK(without[0].result.status != LinkStatus::Updated);

        // What is changed is what is called written.
        std::map<const ModelVolume *, double> was;
        for (const ModelObject *o : p.model.objects)
            for (const ModelVolume *v : o->volumes)
                was[v] = CR::mesh_volume(v->mesh().its);
        boost::filesystem::create_directories(p.dir / "new");
        REQUIRE(CR::write_solid(file, p.fresh));
        std::vector<const ModelVolume *> volumes;
        for (const CR::LinkPart &part : parts)
            volumes.push_back(p.model.objects[part.at.object]->volumes[part.at.volume]);
        std::set<ObjectID> changed;
        const bool updated = plans[0].result.status == LinkStatus::Updated;
        CR::apply_links(p.model, p.recipe, links, std::move(plans), changed, p.aux);
        for (size_t i = 0; i < parts.size(); ++i)
            CHECK((std::abs(CR::mesh_volume(volumes[i]->mesh().its) - was.at(volumes[i])) > 0.5) == (parts[i].verdict == Verdict::Written));
        // The link lists what is its own, and forgets no No.
        const nlohmann::json  bind = nlohmann::json::parse(links)["links"][0]["bind"];
        std::set<std::string> listed;
        for (const auto &guid : bind["guids"])
            listed.insert(guid.get<std::string>());
        for (const auto &piece : bind["pieces"])
            listed.insert(piece["guid"].get<std::string>());
        CHECK(bind["not_this"] == nlohmann::json(p.not_this));
        for (size_t i = 0; i < parts.size() && updated; ++i) {
            const bool own = parts[i].verdict == Verdict::Written || parts[i].verdict == Verdict::UpToDate || parts[i].code == CR::to_string(CR::Reason::BodyGone);
            CHECK((listed.count(volumes[i]->part_guid()) == 1) == own);
        }
    }
}

TEST_CASE("What is said about the parts of a link holds for the whole call", "[recut][links][cases]")
{
    CaseProject        p;
    const ModelObject *one = p.whole('1'), *x = p.whole('X'), *two = p.whole('2', "b.stl", 50.);
    p.lists(one);
    p.more.push_back({ { "id", "l_b" }, { "mesh_file", "b.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", { two->volumes.front()->part_guid() } }, { "pieces", nlohmann::json::array() } } } });
    const CR::MeshReader read = [](const std::string &path) {
        return path.find("none") != std::string::npos ? std::nullopt : std::optional<indexed_triangle_set>(path.find("a.stl") != std::string::npos ? CaseProject::new_mesh() : CR::translated(case_block(50., 21.), Vec3d(9., 0., 0.)));
    };
    const auto plan = [&](const std::vector<CR::LinkUpdate> &updates) { return CR::plan_links(p.model, p.recipe, p.links(), updates, {}, read, p.aux); };
    SECTION("another link has a question, so nothing is written")
    {
        const auto plans = plan({ { "l_a", "/new/a.stl", "" }, { "l_b", "/new/b.stl", "" } });
        REQUIRE(plans[0].result.status == LinkStatus::Waiting);
        CHECK(said(p, CR::all_parts(p.model, plans[0])) == "1: waits, 2: none, X: left same-name");
        CHECK(said(p, CR::all_parts(p.model, plans[1])) == "1: none, 2: asked moved, X: none");
    }
    SECTION("an update that fails before the parts are looked at")
    {
        const std::string why = GENERATE(as<std::string> {}, "a file of another name", "a file that cannot be read", "an entry of another link");
        const bool        first = GENERATE(true, false);
        INFO(why << ", it is the first link " << first);
        const CR::LinkUpdate bad { "l_a", why == "a file of another name" ? "/new/c.stl" : why == "a file that cannot be read" ? "/none/a.stl" : "/new/a.stl",
                                   why == "an entry of another link" ? nlohmann::json { { "id", "l_z" }, { "mesh_file", "a.stl" } }.dump() : "" };
        const CR::LinkUpdate good { "l_b", "", "" };
        const auto           plans = plan(first ? std::vector<CR::LinkUpdate> { bad, good } : std::vector<CR::LinkUpdate> { good, bad });
        const CR::LinkPlan & of    = plans[first ? 0 : 1];
        REQUIRE(of.result.status == LinkStatus::Failed);
        CHECK(said(p, CR::all_parts(p.model, of)) == "1: refused update-failed, 2: none, X: left same-name");
    }
}

TEST_CASE("One answer settles whose pieces with the kept mesh and another name in the record are", "[recut][links][cases]")
{
    const bool  yes = GENERATE(true, false);
    INFO("yes " << yes);
    CaseProject p;
    p.guids = { "gone" };
    p.keeps_mesh();
    p.cut(p.whole('1'), CaseProject::Record::Full, "a.stl~2");
    std::string          links = p.links();
    const CR::MeshReader read  = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
    const auto           plan  = [&] { return CR::plan_links(p.model, p.recipe, links, { { "l_a", "/new/a.stl", "" } }, {}, read, p.aux); };
    auto                 plans = plan();
    REQUIRE(plans[0].result.code == CR::SameName);
    CHECK(plans[0].result.message.find(": this has the name of the file a.stl, but the project does not know whether it is the linked part. Is it? Yes gives it the new shape.") != std::string::npos);
    CHECK(plans[0].by_name.volumes.size() == 2);
    REQUIRE(CR::answer_name(p.model, links, "l_a", plans[0].by_name, yes, p.recipe.journal));
    plans = plan();
    CHECK(said(p, CR::all_parts(p.model, plans[0])) == (yes ? "1: written" : "1: left not-this"));
}

TEST_CASE("The kept mesh does not decide when only a piece has it and no piece has an id", "[recut][links][cases]")
{
    CaseProject p;
    p.guids           = { "gone" };
    const auto pieces = p.cut(p.whole('1'), CaseProject::Record::NoId);
    p.keeps_mesh(CR::translated(pieces[0]->volumes.front()->mesh().its, Vec3d(15., 20., 10.)));
    for (ModelObject *piece : pieces)
        p.loses_id(piece);
    const CR::MeshReader read = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
    for (const std::string file : { "/new/a.stl", "" }) {
        INFO("the file " << file);
        const auto plans = CR::plan_links(p.model, p.recipe, p.links(), { { "l_a", file, "" } }, {}, read, p.aux);
        INFO(plans[0].result.message);
        CHECK(plans[0].result.status == LinkStatus::Declined);
        CHECK(plans[0].result.code == CR::SameNameOtherShape);
        CHECK(plans[0].swaps.empty());
    }
}

TEST_CASE("A link is not without a part while pieces with its mesh are in doubt", "[recut][links][cases][gone]")
{
    const bool  kept = GENERATE(true, false);
    INFO("they have the kept mesh " << kept);
    CaseProject p;
    p.guids = { "gone" };
    p.keeps_mesh(kept ? 40. : 44.);
    p.cut(p.whole('1'), CaseProject::Record::Full, "a.stl~2");
    CHECK(CR::links_without_part(p.model, p.recipe.journal, p.links(), p.aux) == (kept ? std::vector<std::string>() : std::vector<std::string> { "l_a" }));
}

TEST_CASE("A part that cannot be compared stops no other link", "[recut][links][cases][untrusted]")
{
    // The part of the link is a fan around one edge with 16 million pairs. One with only the name has the same box and fewer
    // triangles, so both would have to be taken apart to compare them.
    const auto fan = [](int n) {
        indexed_triangle_set out;
        out.vertices = { Vec3f(0.f, 0.f, -5.f), Vec3f(0.f, 0.f, 5.f) };
        for (int i = 0; i < n; ++i) {
            out.vertices.emplace_back(Vec3d(20. * std::cos(2. * PI * i / n), 20. * std::sin(2. * PI * i / n), 0.).cast<float>());
            out.indices.emplace_back(i % 2, 1 - i % 2, i + 2);
        }
        return out;
    };
    CaseProject  p;
    ModelObject *one = p.whole('1'), *x = p.whole('X');
    p.lists(one);
    one->volumes.front()->set_mesh(TriangleMesh(fan(8000)));
    x->volumes.front()->set_mesh(TriangleMesh(fan(4000)));
    const ModelObject *two = p.whole('2', "b.stl", 50.);
    p.more.push_back({ { "id", "l_b" }, { "mesh_file", "b.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", { two->volumes.front()->part_guid() } }, { "pieces", nlohmann::json::array() } } } });
    const CR::MeshReader read = [](const std::string &path) { return std::optional<indexed_triangle_set>(path.find("a.stl") != std::string::npos ? CaseProject::new_mesh() : case_block(50., 21.)); };
    std::vector<CR::LinkPlan> plans;
    REQUIRE_NOTHROW(plans = CR::plan_links(p.model, p.recipe, p.links(), { { "l_a", "/new/a.stl", "" }, { "l_b", "/new/b.stl", "" } }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply }, read, p.aux));
    REQUIRE(plans.size() == 2);
    INFO(plans[0].result.message);
    CHECK(plans[0].result.status == LinkStatus::Updated);
    CHECK(plans[1].result.status == LinkStatus::Updated);
    // What cannot be compared is not the same: it stays as it is and is named.
    const std::string parts = said(p, CR::all_parts(p.model, plans[0]));
    CHECK(parts == "1: written, 2: none, X: left same-name");
    CHECK(CR::links_without_part(p.model, p.recipe.journal, p.links(), p.aux).empty());
}

TEST_CASE("After a yes about pieces the record and the link agree, and the next plan goes on", "[recut][links][cases][two_plans]")
{
    // `lost`: no part has an id that somebody knows, as after an older version saved the project.
    const bool split = GENERATE(true, false), lost = GENERATE(true, false), emptied = GENERATE(false, true);
    INFO("split " << split << ", the ids are lost " << lost << ", the record has no id for the pieces " << emptied);
    if (emptied && !lost)
        return;
    CaseProject  p;
    ModelObject *part = p.whole('1');
    std::vector<ModelVolume *> pieces;
    if (split) {
        indexed_triangle_set both = case_block(40.);
        its_merge(both, CaseProject::second_body());
        const Vec3d c = CR::used_bounding_box(both).center();
        part->volumes.front()->set_mesh(TriangleMesh(CR::translated(both, -c)));
        part->volumes.front()->source.mesh_offset = c;
        p.fresh = CaseProject::new_mesh();
        its_merge(p.fresh, CaseProject::second_body(21.));
        p.split(part);
        pieces = { part->volumes[0], part->volumes[1] };
    } else
        for (ModelObject *o : p.cut(part, CaseProject::Record::NoId))
            pieces.push_back(o->volumes.front());
    p.recipe.journal.ops[0].inputs[0].guid.clear();
    p.other_link("a.stl");
    if (lost)
        for (ModelVolume *v : pieces)
            v->set_part_guid("");
    if (emptied)
        for (CR::Output &o : p.recipe.journal.ops[0].outputs)
            o.guid.clear();
    double was = 0.;
    for (const ModelVolume *v : pieces)
        was += CR::mesh_volume(v->mesh().its);

    std::string          links = p.links();
    const CR::MeshReader read  = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
    boost::filesystem::create_directories(p.dir / "new");
    const std::string    file  = (p.dir / "new" / "a.stl").string();
    REQUIRE(CR::write_solid(file, p.fresh));
    const auto plan = [&] { return CR::plan_links(p.model, p.recipe, links, { { "l_a", file, "" } }, {}, read, p.aux); };
    auto       plans = plan();
    REQUIRE(plans[0].result.code == CR::SameName);
    CHECK(plans[0].by_name.volumes.size() == 2);
    REQUIRE(CR::answer_name(p.model, links, "l_a", plans[0].by_name, true, p.recipe.journal));
    const auto again = CR::from_json(CR::to_json(p.recipe.journal));
    REQUIRE(again);
    p.recipe.journal = *again;
    CHECK(CR::find_pieces(p.recipe.journal, { pieces[0], pieces[1] }).volumes.size() == 2);

    // They are pieces still. Of parts that were found by their shape that is asked, and then they are updated.
    plans = plan();
    INFO("then " << int(plans[0].result.status) << " " << plans[0].result.code << " " << plans[0].result.message);
    CHECK(plans[0].swaps.empty());
    if (lost) {
        REQUIRE(plans[0].result.code == CR::to_string(CR::Reason::FoundByShape));
        CHECK(plans[0].refresh.by_shape.size() == 2);
        CR::confirm_shapes(p.model, p.recipe.journal, plans[0].refresh);
        plans = plan();
    }
    REQUIRE(plans[0].result.status == LinkStatus::Updated);
    CHECK(plans[0].refresh.pieces.size() == 2);
    std::set<ObjectID> changed;
    REQUIRE(CR::apply_links(p.model, p.recipe, links, std::move(plans), changed, p.aux)[0].status == LinkStatus::Updated);
    double now = 0.;
    for (const ModelVolume *v : pieces)
        now += CR::mesh_volume(v->mesh().its);
    CHECK(now == Approx(CR::mesh_volume(p.fresh)).epsilon(1e-4)); // each its own part of the file, not the whole one
    CHECK(now != Approx(was).epsilon(1e-4));
    const nlohmann::json bind = nlohmann::json::parse(links)["links"][0]["bind"];
    CHECK(bind["pieces"].size() == 2);
    CHECK(bind["guids"].empty());
    CHECK(plan()[0].result.status == LinkStatus::Unchanged);
}

TEST_CASE("Equal pieces that nothing tells apart are refused before anybody is asked whose they are", "[recut][links][cases][two_plans]")
{
    const bool emptied = GENERATE(false, true), one_object = GENERATE(true, false);
    INFO("the record has no id for the pieces " << emptied << ", they are in one object " << one_object);
    CaseProject          p;
    ModelObject *        part = p.whole('1');
    indexed_triangle_set both = case_block(20.);
    its_merge(both, CR::translated(case_block(20.), Vec3d(60., 0., 0.)));
    const Vec3d c = CR::used_bounding_box(both).center();
    part->volumes.front()->set_mesh(TriangleMesh(CR::translated(both, -c)));
    part->volumes.front()->source.mesh_offset = c;
    p.fresh = case_block(20., 21.);
    its_merge(p.fresh, CR::translated(case_block(24., 21.), Vec3d(60., 0., 0.)));
    ModelVolume *volume = part->volumes.front();
    Model              copy;
    const ModelObject &before = *copy.add_object(*part);
    volume->split(1);
    REQUIRE(part->volumes.size() == 2);
    REQUIRE(CR::record_split(p.recipe, *before.volumes.front(), { part->volumes[0], part->volumes[1] }, CR::SourceFiles { { "a.stl", both } }).can_refresh);
    p.recipe.journal.ops[0].inputs[0].guid.clear();
    p.other_link("a.stl");
    std::vector<ModelVolume *> pieces { part->volumes[0], part->volumes[1] };
    if (!one_object) {
        ModelObject *second = p.model.add_object();
        second->name        = "a.stl";
        second->add_volume(*pieces[1]);
        second->add_instance();
        part->delete_volume(1);
        pieces = { part->volumes[0], second->volumes[0] };
    }
    // As from a file of an older version.
    for (ModelVolume *v : pieces) {
        v->set_part_guid("");
        v->name = "a.stl";
        v->source.mesh_offset.setZero();
    }
    if (emptied)
        for (CR::Output &o : p.recipe.journal.ops[0].outputs)
            o.guid.clear();
    const std::string    links = p.links(), record = CR::to_json(p.recipe.journal);
    const CR::MeshReader read  = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
    const auto           plan  = CR::plan_links(p.model, p.recipe, links, { { "l_a", "/new/a.stl", "" } }, {}, read, p.aux)[0];
    INFO(int(plan.result.status) << " " << plan.result.code << " " << plan.result.message);
    CHECK(plan.result.status == LinkStatus::Refused);
    CHECK(plan.result.code == CR::to_string(CR::Reason::PieceAmbiguous));
    for (const CR::LinkPart &part_of : plan.parts)
        CHECK(part_of.verdict == Verdict::Refused);
    // Who asks all the same gets no answer stored.
    CR::NameOnly about;
    about.file = "a.stl";
    for (const ModelVolume *v : pieces)
        about.volumes.push_back(v->id());
    std::string text = links;
    CHECK_FALSE(CR::answer_name(p.model, text, "l_a", about, true, p.recipe.journal));
    CHECK(text == links);
    CHECK(CR::to_json(p.recipe.journal) == record);
    for (const ModelVolume *v : pieces)
        CHECK(v->part_guid().empty());
}

TEST_CASE("A yes about pieces needs room in the record", "[recut][links][cases][two_plans][full]")
{
    CaseProject p;
    const auto  pieces = p.cut(p.whole('1'), CaseProject::Record::NoId);
    p.other_link("a.stl");
    for (ModelObject *o : pieces)
        o->volumes.front()->set_part_guid("");
    std::string          links = p.links();
    const std::string    before = links;
    const CR::MeshReader read  = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
    const auto           plan  = CR::plan_links(p.model, p.recipe, links, { { "l_a", "/new/a.stl", "" } }, {}, read, p.aux)[0];
    REQUIRE(plan.result.code == CR::SameName);
    almost_full(p.recipe.journal, 5);
    const std::string record = CR::to_json(p.recipe.journal);
    CHECK_FALSE(CR::answer_name(p.model, links, "l_a", plan.by_name, true, p.recipe.journal));
    CHECK(links == before);
    const bool same = CR::to_json(p.recipe.journal) == record;
    CHECK(same);
    for (const ModelObject *o : pieces)
        CHECK(o->volumes.front()->part_guid().empty());
}

TEST_CASE("The id that a dropped answer gave to a part goes back with the answer", "[recut][links][cases][two_plans]")
{
    CaseProject p;
    ModelObject *x = p.whole('X');
    p.loses_id(x);
    p.other_link("a.stl");
    const std::string    before = p.links();
    std::string          links  = before;
    REQUIRE(CR::write_link_file(p.model, before));
    const CR::MeshReader read = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
    const auto           plan = [&] { return CR::plan_links(p.model, p.recipe, links, { { "l_a", "/new/a.stl", "" } }, {}, read, p.aux); };
    const CR::Recipe     known = p.recipe;
    const CR::NewIds     ids(p.model);
    auto                 plans = plan();
    REQUIRE(plans[0].result.code == CR::SameName);
    REQUIRE(CR::answer_name(p.model, links, "l_a", plans[0].by_name, false, p.recipe.journal));
    CHECK_FALSE(x->volumes.front()->part_guid().empty());
    boost::filesystem::create_directories((boost::filesystem::path(p.aux) / "Onshape" / "link.json").string() + ".part/x"); // it cannot be stored
    std::set<ObjectID> changed;
    REQUIRE(CR::apply_answered(p.model, p.recipe, links, known, before, ids, plan(), changed, p.aux).refused);
    CHECK(x->volumes.front()->part_guid().empty());
    CHECK(links == before);
    CHECK(plan()[0].result.code == CR::SameName); // asked again, not written
}

TEST_CASE("Bodies of a recorded split are never offered as whole parts of the file", "[recut][links][cases][two_plans]")
{
    // Two equal bodies that nothing tells apart. After a Yes for another link of the command the project knows a part.
    const bool named = GENERATE(true, false), equal = GENERATE(true, false);
    INFO("the bodies still have the name of their file as their source " << named << ", equal " << equal);
    CaseProject          p;
    ModelObject *        part   = p.whole('1');
    indexed_triangle_set both   = case_block(20.);
    its_merge(both, CR::translated(case_block(equal ? 20. : 26.), Vec3d(60., 0., 0.)));
    const Vec3d c = CR::used_bounding_box(both).center();
    part->volumes.front()->set_mesh(TriangleMesh(CR::translated(both, -c)));
    part->volumes.front()->source.mesh_offset = c;
    Model              copy;
    const ModelObject &before = *copy.add_object(*part);
    part->volumes.front()->split(1);
    REQUIRE(part->volumes.size() == 2);
    REQUIRE(CR::record_split(p.recipe, *before.volumes.front(), { part->volumes[0], part->volumes[1] }, CR::SourceFiles { { "a.stl", both } }).can_refresh);
    p.recipe.journal.ops[0].inputs[0].guid.clear();
    for (ModelVolume *v : part->volumes) {
        v->set_part_guid("");
        v->name = "a.stl";
        v->source.mesh_offset.setZero();
        v->source.input_file = named ? "a.stl" : "";
    }
    ModelObject *other = p.whole('2', "c.stl", 50.);
    other->volumes.front()->set_part_guid("");
    p.other_link("a.stl");
    p.more.push_back({ { "id", "l_c" }, { "mesh_file", "c.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", { "gone" } }, { "pieces", nlohmann::json::array() } } } });
    std::string          links = p.links();
    const CR::MeshReader read  = [](const std::string &path) { return std::optional<indexed_triangle_set>(path.find("c.stl") != std::string::npos ? case_block(50., 21.) : case_block(20., 21.)); };
    const auto           plan  = [&] { return CR::plan_links(p.model, p.recipe, links, { { "l_a", "/new/a.stl", "" }, { "l_c", "/new/c.stl", "" } }, {}, read, p.aux); };
    auto                 plans = plan();
    REQUIRE(plans[1].result.code == CR::SameName);
    REQUIRE(CR::answer_name(p.model, links, "l_c", plans[1].by_name, true, p.recipe.journal));
    plans = plan();
    INFO(int(plans[0].result.status) << " " << plans[0].result.code << " " << plans[0].result.message);
    CHECK(plans[1].result.status == LinkStatus::Updated);
    CHECK(plans[0].swaps.empty());
    if (equal) {
        CHECK(plans[0].by_name.volumes.empty());
        CHECK(plans[0].result.code != CR::SameName);
    }
    std::set<ObjectID> bodies;
    for (const ModelVolume *v : part->volumes)
        bodies.insert(v->id());
    for (const CR::LinkPart &of : CR::all_parts(p.model, plans[0])) {
        const ModelVolume *v = p.model.objects[of.at.object]->volumes[of.at.volume];
        if (bodies.count(v->id()) == 0)
            continue;
        // Those that can be told apart are pieces again since the Yes, and whose they are can be asked. The equal ones stay as they are.
        CHECK(of.verdict == (equal ? Verdict::Left : Verdict::Asked));
        CHECK((of.solid >= 0) == !equal);
    }
}

TEST_CASE("When a link has no part, those that only have its name are named", "[recut][links][cases][gone]")
{
    CaseProject p;
    p.guids = { "gone" };
    const std::string    what  = GENERATE(as<std::string> {}, "the shape of a recorded body", "pieces of another part", "nothing");
    if (what == "the shape of a recorded body") {
        p.another_known();
        p.had_two_bodies();
        p.whole('1');
    } else if (what == "pieces of another part")
        p.cut(p.whole('X'));
    INFO(what);
    const CR::MeshReader read  = [&p](const std::string &) { return std::optional<indexed_triangle_set>(p.fresh); };
    const auto           plans = CR::plan_links(p.model, p.recipe, p.links(), { { "l_a", "/new/a.stl", "" } }, {}, read, p.aux);
    CHECK(plans[0].result.status == LinkStatus::NotFound);
    const std::string names = what == "nothing" ? "" : what == "pieces of another part" ? "a.stl_A, a.stl_B" : "a.stl";
    CHECK(plans[0].result.message == "No part of this project is known to come from a.stl." +
                                         (names.empty() ? "" : " Another part named a.stl was not updated, because nothing tells whether it is the same part: " + names + "."));
}
