// Parts of the same shape: each keeps its own file in the record, and an update changes the parts of its own link only.
#include "equal_parts.hpp"

#include "libslic3r/onslicer/RecutStore.hpp"
#include "libslic3r/QuadricEdgeCollapse.hpp"

#include <chrono>
#include <cstdlib>

using namespace RecutTest;

TEST_CASE("An update after a split to objects changes the part of its own link", "[recut][links][equal]")
{
    // Which parts are in which object. The first object is split.
    const auto objects = GENERATE(std::vector<std::string> { "12" }, std::vector<std::string> { "21" }, std::vector<std::string> { "1Y", "2" }, std::vector<std::string> { "2Y", "1" },
                                  std::vector<std::string> { "1P" }, std::vector<std::string> { "P1" }, std::vector<std::string> { "PY", "1" });
    const bool away  = GENERATE(false, true);
    const bool split = GENERATE(false, true);
    Parts      p(objects, away);
    if (split)
        p.project.split_to_objects(p.object_of(objects.front().front()));
    const indexed_triangle_set grown = block(38., 22.);
    for (char c : { '1', '2' }) {
        if (p.mesh.count(c) == 0)
            continue;
        Parts                      q       = p; // each link on its own
        const indexed_triangle_set fresh   = c == '2' && away ? moved(grown, Away) : grown;
        std::map<char, double>     volumes;
        std::map<char, Vec3d>      corners;
        for (const auto &[d, its] : q.mesh) {
            REQUIRE(q.find(d) != nullptr);
            volumes[d] = CR::mesh_volume(q.find(d)->mesh().its);
            corners[d] = q.corner(d);
        }
        const CR::LinkResult r = q.update(c, fresh);
        INFO("object " << objects.front() << ", equal parts at " << (away ? "two places" : "one place") << (split ? ", split" : "") << ", update of " << Parts::file_of(c) << " gives status " << int(r.status) << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        for (const auto &[d, its] : q.mesh) {
            INFO("part of " << Parts::file_of(d));
            REQUIRE(q.find(d) != nullptr);
            CHECK(CR::mesh_volume(q.find(d)->mesh().its) == Approx(d == c ? CR::mesh_volume(fresh) : volumes[d]));
            CHECK((q.corner(d) - corners[d]).norm() < 1e-3);
        }
    }
}

TEST_CASE("Each of two equal parts that are split off has a record with its own file", "[recut][links][equal]")
{
    const std::string names = GENERATE(as<std::string>(), "12", "21");
    const bool        away  = GENERATE(false, true);
    Parts             p({ names }, away);
    p.project.split_to_objects(p.object_of('1'));
    INFO("object " << names << ", equal parts at " << (away ? "two places" : "one place"));
    CHECK(p.project.recipe.journal.ops.size() == 2);
    CHECK(p.recorded_file('1') == "a.stl");
    CHECK(p.recorded_file('2') == "b.stl");
}

TEST_CASE("A split of an equal part starts from its own file and not from the piece of the other part", "[recut][links][equal]")
{
    const bool    away = GENERATE(false, true);
    Parts         p({ "12" }, away);
    ModelObject * object  = p.object_of('1');
    CR::Recipe &  recipe  = p.project.recipe;
    // Recorded one after the other, without a look at what is recorded already.
    for (ModelVolume *v : ModelVolumePtrs(object->volumes)) {
        const CR::RecordResult r = CR::record_split(recipe, *v, { v }, p.project.files);
        REQUIRE(r.can_refresh);
    }
    INFO("equal parts at " << (away ? "two places" : "one place"));
    REQUIRE(recipe.journal.ops.size() == 2);
    for (const CR::Op &op : recipe.journal.ops) {
        REQUIRE(op.inputs.size() == 1);
        CHECK(op.inputs.front().op < 0); // a solid
    }
    CHECK(recipe.journal.ops[1].outputs.front().guid == p.guid['2']);
    CHECK(p.recorded_file('1') == "a.stl");
    CHECK(p.recorded_file('2') == "b.stl");
}

TEST_CASE("A cut of an equal part starts from its own file and not from the piece of the other part", "[recut][links][equal]")
{
    const bool away       = GENERATE(false, true);
    const bool split_first = GENERATE(false, true); // the other part has a record already
    Parts      p({ "1Y", "2" }, away);
    if (split_first)
        p.project.split_to_objects(p.object_of('1'));
    cut(p, p.object_of('2'));
    INFO("equal parts at " << (away ? "two places" : "one place") << (split_first ? ", the other one split off before" : ""));
    const CR::Input &in = p.project.recipe.journal.ops.back().inputs.front();
    CHECK(in.op < 0); // a solid
    if (in.solid >= 0)
        CHECK(p.project.recipe.journal.solids[in.solid].file == "b.stl");
}

TEST_CASE("An update after a cut of an object with two equal parts changes the pieces of its own link", "[recut][links][equal]")
{
    const std::string names  = GENERATE(as<std::string>(), "12", "21", "1P", "P1");
    const bool        away   = GENERATE(false, true);
    Parts             p({ names }, away);
    const auto        halves = cut(p, p.object_of('1'));
    REQUIRE(halves.size() == 2);
    const CR::Journal &journal = p.project.recipe.journal;
    INFO("object " << names << ", equal parts at " << (away ? "two places" : "one place"));
    REQUIRE(journal.ops.back().inputs.size() == 2);
    for (size_t i = 0; i < 2; ++i)
        CHECK(journal.solids[journal.ops.back().inputs[i].solid].file == Parts::file_of(names[i]));
    // The pieces of a part, by the place that it has in the object, the smaller one first. That is the one below z = 8.
    auto volumes_of = [&](const Parts &q, char c) {
        std::vector<double> out;
        for (const ModelObject *o : q.project.model.objects)
            for (const ModelVolume *v : o->volumes) {
                indexed_triangle_set its = v->mesh().its;
                its_transform(its, v->get_matrix());
                const bool second = bounding_box(its).center().y() > 30.;
                if (second == (names[1] == c))
                    out.push_back(CR::mesh_volume(its));
            }
        std::sort(out.begin(), out.end());
        return out;
    };
    for (char c : { '1', '2' }) {
        if (p.mesh.count(c) == 0)
            continue;
        Parts                      q     = p;
        const indexed_triangle_set fresh = c == '2' && away ? moved(block(38., 22.), Away) : block(38., 22.);
        const CR::LinkResult       r     = q.update(c, fresh);
        INFO("update of " << Parts::file_of(c) << " gives status " << int(r.status) << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        for (char d : names) {
            INFO("part of " << Parts::file_of(d));
            const indexed_triangle_set & whole  = d == c ? fresh : block();
            const double                 volume = CR::mesh_volume(whole), height = CR::used_bounding_box(whole).size().z();
            const std::vector<double>    is     = volumes_of(q, d);
            REQUIRE(is.size() == 2);
            CHECK(is[0] == Approx(volume * 8. / height));
            CHECK(is[1] == Approx(volume * (height - 8.) / height));
        }
    }
}

TEST_CASE("A part grows at the end where it grows in its own file, also beside a part of the same shape", "[recut][links][equal][place]")
{
    // The part of b.stl is split off. Without a part of a.stl in the project this is the plain case.
    const auto   objects = GENERATE(std::vector<std::string> { "2Y" }, std::vector<std::string> { "21" }, std::vector<std::string> { "2Y", "1" });
    const int    axis    = GENERATE(0, 1, 2);
    const bool   far_end = GENERATE(true, false);
    const double by      = 2.;
    const Vec3d  size(60., 40., 20.), step = by * Vec3d::Unit(axis);
    // The two files lie apart by as much as the part grows. So the end that grew is where the part of a.stl ends, and
    // only the old b.stl can tell which end that was. No hole and no edge tells it.
    const Vec3d                from  = far_end ? Vec3d(-step) : step;
    const indexed_triangle_set old   = box(from, from + size);
    const indexed_triangle_set grown = far_end ? box(from, from + size + step) : box(from - step, from + size);
    Parts                      p(objects, box(Vec3d::Zero(), size), old);
    p.project.split_to_objects(p.object_of('2'));
    std::map<char, BoundingBoxf3> before;
    for (const auto &[c, its] : p.mesh) {
        REQUIRE(p.find(c) != nullptr);
        before[c] = p.place(c);
    }
    const CR::LinkResult r = p.update('2', grown);
    INFO("objects " << objects.size() << ", first one " << objects.front() << ", axis " << axis << (far_end ? ", far end" : ", near end") << ", status " << int(r.status) << " " << r.message);
    REQUIRE(r.status == LinkStatus::Updated);
    for (const auto &[c, was] : before) {
        BoundingBoxf3 want = was;
        if (c == '2')
            (far_end ? want.max : want.min) += far_end ? step : Vec3d(-step);
        REQUIRE(p.find(c) != nullptr);
        const BoundingBoxf3 is = p.place(c);
        INFO("part of " << Parts::file_of(c) << " from " << is.min.transpose() << " to " << is.max.transpose() << ", expected from " << want.min.transpose() << " to " << want.max.transpose());
        CHECK((is.min - want.min).norm() < 1e-3);
        CHECK((is.max - want.max).norm() < 1e-3);
    }
}

TEST_CASE("A linked part is updated again after a cut by contour when it is added anew and cut by a plane", "[recut][links][equal][contour]")
{
    const std::string names     = GENERATE(as<std::string>(), "Y1", "1Y");
    const bool        same_link = GENERATE(true, false); // the project still has the entry of the link
    Parts             p({ names }, false);
    Model &           model  = p.project.model;
    ModelObject *     object = p.object_of('1');
    INFO("object " << names << (same_link ? ", same link" : ", new link"));

    CR::CutCall call;
    call.C          = plane_at(Vec3d(0., 0., 8.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    Cut             tool(object, 0, call.C, call.attributes);
    ModelObjectPtrs live;
    for (const ModelObject *r : tool.perform_with_plane())
        live.push_back(model.add_object(*r));
    // The pieces do not come from this plane, as after a cut by contour with parts moved to the other side.
    call.by_contour = true;
    call.C          = plane_at(Vec3d(0., 0., 10.), rotation_to(Vec3d::UnitZ()));
    REQUIRE_FALSE(CR::record_cut(p.project.recipe, *object, call, live, p.project.files).can_refresh);
    model.delete_object(object);
    {
        Parts q = p;
        CHECK(q.update('1', block(38., 22.)).status != LinkStatus::Updated);
    }

    while (!model.objects.empty())
        model.delete_object(model.objects.front());
    if (!same_link)
        p.links.clear();
    REQUIRE(cut(p, p.add('1')).size() == 2);
    for (const indexed_triangle_set &fresh : { block(38., 22.), block(37., 23.) }) {
        const CR::LinkResult r = p.update('1', fresh);
        INFO("status " << int(r.status) << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.pieces == 2);
        double volume = 0.;
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                volume += CR::mesh_volume(v->mesh().its);
        CHECK(volume == Approx(CR::mesh_volume(fresh)));
    }
}

// ---- "Reload from disk" ----------------------------------------------------------------------

TEST_CASE("Only the parts that were split off are pieces, and each one of its own file", "[recut][reload][equal]")
{
    const bool away = GENERATE(false, true);
    INFO("equal parts at " << (away ? "two places" : "one place"));
    SECTION("the other part was never split")
    {
        const char other = GENERATE('2', 'P');
        INFO("the other part is of " << Parts::file_of(other));
        Parts p({ "1Y", std::string(1, other) }, away);
        p.project.split_to_objects(p.object_of('1'));
        CHECK(CR::find_pieces(p.project.recipe.journal, { p.find('1') }).solids.count("a.stl") == 1);
        CHECK(CR::find_pieces(p.project.recipe.journal, { p.find(other) }).volumes.empty());
        CHECK_FALSE(CR::is_recorded(p.project.recipe.journal, *p.find(other)));
    }
    SECTION("both were split off")
    {
        Parts p({ GENERATE(as<std::string>(), "12", "21") }, away);
        p.project.split_to_objects(p.object_of('1'));
        for (char c : { '1', '2' }) {
            const auto solids = CR::find_pieces(p.project.recipe.journal, { p.find(c) }).solids;
            INFO("part of " << Parts::file_of(c));
            CHECK(solids.size() == 1);
            CHECK(solids.count(Parts::file_of(c)) == 1);
        }
    }
}

TEST_CASE("A reload after a split to objects changes the selected part, and with its own file", "[recut][reload][equal]")
{
    const auto objects = GENERATE(std::vector<std::string> { "12" }, std::vector<std::string> { "21" }, std::vector<std::string> { "1Y", "2" }, std::vector<std::string> { "2Y", "1" },
                                  std::vector<std::string> { "1P" }, std::vector<std::string> { "P1" }, std::vector<std::string> { "PY", "1" });
    const bool away = GENERATE(false, true);
    Parts      p(objects, away);
    p.project.split_to_objects(p.object_of(objects.front().front()));
    for (char c : { '1', '2', 'P' }) {
        if (p.mesh.count(c) == 0)
            continue;
        Parts                                             q       = p; // each part on its own
        const indexed_triangle_set                        fresh   = c != '1' && away ? moved(block(38., 22.), Away) : block(38., 22.);
        std::map<std::string, indexed_triangle_set>       files; // beside the project: only one of them is a new one
        std::map<char, double>                            volumes;
        for (const auto &[d, its] : q.mesh) {
            files[Parts::file_of(d)] = d == c ? fresh : its;
            volumes[d]               = CR::mesh_volume(its);
        }
        const auto found = CR::find_pieces(q.project.recipe.journal, { q.find(c) });
        INFO("object " << objects.front() << ", equal parts at " << (away ? "two places" : "one place") << ", reload of the part of " << Parts::file_of(c) << ", pieces " << found.volumes.size());
        if (found.volumes.empty()) // the program puts the whole file in its place
            const_cast<ModelVolume *>(q.find(c))->set_mesh(TriangleMesh(files.at(q.find(c)->source.input_file)));
        else {
            CR::SourceFiles of_solids;
            for (const auto &[name, solids] : found.solids)
                of_solids[name] = files.at(CR::file_name_of(name));
            const CR::RefreshPlan plan = CR::plan_refresh(q.project.model, q.project.recipe, of_solids);
            CHECK(plan.can_apply());
            if (plan.can_apply())
                CR::apply_refresh(q.project.model, q.project.recipe, plan);
        }
        for (const auto &[d, its] : q.mesh) {
            INFO("part of " << Parts::file_of(d));
            REQUIRE(q.find(d) != nullptr);
            CHECK(CR::mesh_volume(q.find(d)->mesh().its) == Approx(d == c ? CR::mesh_volume(fresh) : volumes[d]));
        }
    }
}

// ---- A part without a link beside a recorded one ---------------------------------------------

TEST_CASE("A part of another file with the shape of a piece does not get into the link", "[recut][links][equal]")
{
    const bool away = GENERATE(false, true);
    Parts      p({ "1Y", "P" }, away);
    p.project.split_to_objects(p.object_of('1'));
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO("equal parts at " << (away ? "two places" : "one place") << ", status " << int(r.status) << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(p.links.find(p.guid['1']) != std::string::npos);
    CHECK(p.links.find(p.guid['P']) == std::string::npos);
}

TEST_CASE("A part of another file with the shape of a deleted piece stays as it is", "[recut][links][equal]")
{
    const bool        away = GENERATE(false, true);
    const std::string name = GENERATE(as<std::string>(), "p.stl", "b.stl_1"); // the second one after a split, without a source
    Parts             p({ "1Y", "P" }, away);
    p.project.split_to_objects(p.object_of('1'));
    p.project.model.delete_object(p.object_of('1'));
    ModelVolume &other = *const_cast<ModelVolume *>(p.find('P'));
    other.name         = name;
    if (name != "p.stl")
        other.source.input_file.clear();
    const double         before = CR::mesh_volume(other.mesh().its);
    const CR::LinkResult r      = p.update('1', block(38., 22.));
    INFO("equal parts at " << (away ? "two places" : "one place") << ", the other part is " << name << ", status " << int(r.status) << " " << r.message);
    CHECK(r.status != LinkStatus::Updated);
    REQUIRE(p.find('P') != nullptr);
    CHECK(CR::mesh_volume(p.find('P')->mesh().its) == Approx(before));
    CHECK(p.links.find(p.guid['P']) == std::string::npos);
}

TEST_CASE("The shape of a linked part does not make a part of the program one of its pieces", "[recut][links][equal]")
{
    // A shape that was made in the program is cut in one object with a linked part.
    const bool    first = GENERATE(false, true);
    Parts         p({ first ? "P1" : "1P" }, false);
    ModelObject * object = p.object_of('1');
    ModelVolume & made   = *const_cast<ModelVolume *>(p.find('P'));
    made.name            = "Cube";
    made.source          = ModelVolume::Source();
    made.source.is_from_builtin_objects = true;
    CR::CutCall call;
    call.C          = plane_at(Vec3d(0., 0., 8.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    p.project.files = { { "a.stl", p.mesh['1'] } };
    int        op   = -1;
    REQUIRE(p.project.cut(object, call, op).size() == 2);
    CHECK(p.project.recorded.can_refresh);
    // The two pieces of a part, by the place that it has in the object.
    const auto volumes_of = [&](bool second) {
        std::vector<double> out;
        for (const ModelObject *o : p.project.model.objects)
            for (const ModelVolume *v : o->volumes) {
                indexed_triangle_set its = v->mesh().its;
                its_transform(its, v->get_matrix());
                if (second == (bounding_box(its).center().y() > 30.))
                    out.push_back(CR::mesh_volume(its));
            }
        return out;
    };
    const std::vector<double> before = volumes_of(!first);
    REQUIRE(before.size() == 2);
    REQUIRE(before[0] + before[1] == Approx(CR::mesh_volume(block())));
    const CR::LinkResult r = p.update('1', block(38., 22.));
    CHECK(r.status == LinkStatus::Updated); // the control: the linked part follows
    const std::vector<double> linked = volumes_of(first);
    REQUIRE(linked.size() == 2);
    CHECK(linked[0] + linked[1] == Approx(CR::mesh_volume(block(38., 22.))));
    INFO("the shape of the program is " << (first ? "first" : "second") << ", status " << int(r.status) << " " << r.message);
    const std::vector<double> now = volumes_of(!first);
    REQUIRE(now.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
        INFO("piece " << i);
        CHECK(now[i] == Approx(before[i]));
    }
}

// ---- Which file a cut or a split starts from -------------------------------------------------

TEST_CASE("A part that was converted from inches is not recorded with the file of an equal part", "[recut][reload][equal]")
{
    const bool    first  = GENERATE(false, true);
    Parts         p({ first ? "21" : "12" }, false);
    ModelObject * object = p.object_of('1');
    const_cast<ModelVolume *>(p.find('2'))->source.is_converted_from_inches = true;
    CR::CutCall call;
    call.C          = plane_at(Vec3d(0., 0., 8.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    Model keep;
    keep.add_object(*object);
    p.project.files = CR::sources_at_cut(*object).files;
    CHECK(p.project.files.size() == 1);
    int op = -1;
    REQUIRE(p.project.cut(object, call, op).size() == 2);
    INFO("the converted part is " << (first ? "first" : "second"));
    CHECK_FALSE(p.project.recorded.can_refresh);
    CHECK(CR::not_recorded(*keep.objects.front(), { p.project.recorded }).find("another unit") != std::string::npos);
}

TEST_CASE("A cut of a part with the shape of a piece starts from the file of the part", "[recut][links][equal]")
{
    // The link has the id of the other part among its pieces, as an update can have written it.
    const bool away = GENERATE(false, true), listed = GENERATE(false, true);
    Parts      p({ "1Y", "P" }, away);
    p.project.split_to_objects(p.object_of('1'));
    if (listed) {
        json data = json::parse(p.links);
        data["links"][0]["bind"]["pieces"] = json::array({ { { "guid", p.guid['P'] }, { "journal_op", 0 }, { "output", 0 } } });
        p.links = data.dump();
    }
    const auto halves = cut(p, p.object_of('P'));
    INFO("equal parts at " << (away ? "two places" : "one place") << (listed ? ", in the list of the link" : ""));
    const CR::Journal &journal = p.project.recipe.journal;
    for (const ModelObject *o : halves) {
        const CR::Match match = CR::resolve(journal, *o->volumes.front());
        REQUIRE(match.op >= 0);
        CHECK(journal.solids[CR::root_solid(journal, match.op, match.output)].file == "p.stl");
    }
}

TEST_CASE("A part whose id is in two links is cut with the file that it names, or is not recorded", "[recut][links][equal]")
{
    const bool named = GENERATE(true, false);
    Parts      p({ "1Y", "2" }, false);
    p.project.split_to_objects(p.object_of('1'));
    json data = json::parse(p.links);
    data["links"][0]["bind"]["guids"] = json::array({ p.guid['1'], p.guid['2'] });
    p.links                           = data.dump();
    p.name_links();
    ModelObject *object = p.object_of('2');
    if (!named)
        object->volumes.front()->source.input_file.clear();
    if (!named)
        object->volumes.front()->name = "renamed";
    CR::CutCall call;
    call.C          = plane_at(Vec3d(0., 0., 8.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    p.project.files = named ? CR::SourceFiles { { "b.stl", p.mesh['2'] } } : CR::SourceFiles();
    int        op   = -1;
    const auto live = p.project.cut(object, call, op);
    REQUIRE(live.size() == 2);
    INFO((named ? "with" : "without") << " a file of its own");
    CHECK(p.project.recorded.can_refresh == named);
    if (named)
        for (const ModelObject *o : live) {
            const CR::Match match = CR::resolve(p.project.recipe.journal, *o->volumes.front());
            REQUIRE(match.op >= 0);
            CHECK(p.project.recipe.journal.solids[CR::root_solid(p.project.recipe.journal, match.op, match.output)].file == "b.stl");
        }
}

TEST_CASE("A recorded piece that was changed in the program is not recorded when it is cut again", "[recut][reload][equal]")
{
    const bool alone = GENERATE(false, true); // no other part in its object
    INFO((alone ? "alone in its object" : "beside a piece of another part"));
    Parts      p({ alone ? "1" : "1Y", "2" }, false);
    const auto halves = cut(p, p.object_of('1'));
    ModelObject *object = halves.front();
    ModelVolume &v      = *object->volumes.front();
    // What "Simplify" does to a part: another mesh with the same id.
    indexed_triangle_set coarse = v.mesh().its;
    uint32_t             wanted = uint32_t(coarse.indices.size() / 2);
    its_quadric_edge_collapse(coarse, wanted);
    REQUIRE(coarse.indices.size() < v.mesh().its.indices.size());
    v.set_mesh(TriangleMesh(coarse));
    Model keep;
    keep.add_object(*object);
    CR::CutCall call;
    call.C          = plane_at(without_offset(object->instances.front()->get_matrix()) * v.get_matrix() * v.mesh().bounding_box().center(), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    p.project.files = CR::sources_at_cut(*object).files;
    int         op  = -1;
    REQUIRE(p.project.cut(object, call, op).size() == 2);
    CHECK_FALSE(p.project.recorded.can_refresh);
    const std::string why = "These pieces are not recorded, because the part was changed after it was cut or split.";
    CHECK(CR::not_recorded(*keep.objects.front(), { p.project.recorded }) == why);
    // The same in a split.
    CR::Recipe next = p.project.recipe;
    const auto split = CR::record_split(next, *keep.objects.front()->volumes.front(), { keep.objects.front()->volumes.front() }, p.project.files);
    CHECK(CR::not_recorded({ keep.objects.front()->volumes.front() }, { split }) == why);
    // What "Reload from disk" does with them later. So the text says no more than that they are not recorded.
    {
        std::vector<ModelVolume *> edited;
        for (ModelObject *o : p.project.model.objects)
            if (o->name.find("a.stl_A") == 0)
                edited.push_back(o->volumes.front());
        REQUIRE(edited.size() == 2);
        CR::keep_origin(*keep.objects.front(), edited);
        for (const ModelVolume *e : edited) { // nothing to reload
            CHECK_FALSE(CR::lacks_file(*e));
            CHECK(CR::find_pieces(p.project.recipe.journal, { e }).volumes.empty());
        }
        for (ModelVolume *e : edited) // as the reader of project files does for a part without a name
            e->source.input_file = "/somewhere/project.3mf";
        size_t found = 0;
        for (const ModelVolume *e : edited) { // the file is asked for, and one of the two is found in it
            CR::Recipe copy = p.project.recipe;
            CHECK(CR::lacks_file(*e));
            const CR::OldPieces old = CR::adopt_old_pieces(p.project.model, copy, { e }, "/somewhere/a.stl", p.mesh['1']);
            CHECK(old.missing.size() == 1);
            found += old.found.size();
        }
        CHECK(found == 1);
        for (ModelVolume *e : edited)
            e->source.input_file.clear();
    }
    // An update leaves its two pieces as they are.
    const auto pieces = [&p] {
        std::map<std::string, double> out;
        for (const ModelObject *o : p.project.model.objects)
            if (o->name.find("a.stl_A") == 0)
                out[o->name] = CR::mesh_volume(o->volumes.front()->mesh().its);
        return out;
    };
    const auto before = pieces();
    REQUIRE(before.size() == 2);
    const CR::LinkResult r = p.update('1', block(38., 22.));
    std::string          text = r.message;
    for (const std::string &w : r.warnings)
        text += " | " + w;
    INFO("status " << int(r.status) << " " << text);
    for (const auto &[name, volume] : pieces()) {
        INFO(name);
        CHECK(volume == Approx(before.at(name)));
    }
    // The cut was made here, and both pieces are in the project.
    CHECK(text.find("a.stl_A") != std::string::npos);
    CHECK(text.find("outside Onslicer") == std::string::npos);
    CHECK(text.find("no longer in the project") == std::string::npos);
}

TEST_CASE("The links of one call have a limit together, and the rest can be updated after that", "[recut][links][work]")
{
    Parts p({ "1", "2" }, block(), block(55.));
    cut(p, p.object_of('1'));
    cut(p, p.object_of('2'));
    const std::vector<CR::LinkUpdate> both { { "l_a", "/new/a.stl", "" }, { "l_b", "/new/b.stl", "" } };
    const auto read = [](const std::string &path) { return std::optional<indexed_triangle_set>(path.find("a.stl") != std::string::npos ? block(42.) : block(57.)); };
    const auto plan = [&](const std::vector<CR::LinkUpdate> &updates, const CR::Options &options) { return CR::plan_links(p.project.model, p.project.recipe, p.links, updates, {}, read, {}, options); };
    CR::Options options;
    const auto  free = plan(both, options);
    REQUIRE(free.size() == 2);
    for (const CR::LinkPlan &one : free) {
        INFO(one.result.message);
        REQUIRE(one.result.status == LinkStatus::Updated);
        REQUIRE(one.refresh.work.done > 0.);
        REQUIRE(one.refresh.work.kept > 0.);
    }
    // One that is too large alone has the text of its own.
    CR::Options small;
    small.max_work = 1.;
    CHECK(plan({ both[1] }, small).front().result.message.find("A file with fewer triangles may help.") != std::string::npos);
    // Exactly what both take is enough, less is not.
    options.max_work_of_call = free[0].refresh.work.done + free[1].refresh.work.done;
    options.max_kept_of_call = free[0].refresh.work.kept + free[1].refresh.work.most_kept;
    for (const CR::LinkPlan &one : plan(both, options))
        CHECK(one.result.status == LinkStatus::Updated);
    const bool by_work = GENERATE(true, false);
    INFO("by work: " << by_work);
    (by_work ? options.max_work_of_call : options.max_kept_of_call) -= 1.;
    auto plans = plan(both, options);
    CHECK(plans[0].result.status == LinkStatus::Updated);
    CHECK(plans[1].result.status == LinkStatus::Refused);
    CHECK(plans[1].result.code == CR::to_string(CR::Reason::TooLarge));
    CHECK(plans[1].result.message == "Repeating the cuts and splits of all these parts at once would take too much work. Update the project again to go on with the rest.");
    std::set<ObjectID> changed;
    const auto done = CR::apply_links(p.project.model, p.project.recipe, p.links, std::move(plans), changed);
    CHECK(done[0].status == LinkStatus::Updated);
    CHECK(done[1].status == LinkStatus::Refused);
    // The way out that the text names: the next call has only the rest.
    auto rest = plan({ both[1] }, options);
    CHECK(rest.front().result.status == LinkStatus::Updated);
    CHECK(CR::apply_links(p.project.model, p.project.recipe, p.links, std::move(rest), changed).front().status == LinkStatus::Updated);
    CHECK(CR::Options().max_work_of_call == 10. * CR::Options().max_work);
    CHECK(CR::Options().max_kept_of_call == 4. * CR::Options().max_kept);
}

TEST_CASE("A new file with very many triangles at one edge stops its own link only", "[recut][links][work][untrusted]")
{
    // A fan around one edge, every second triangle wound the other way: 16 million pairs.
    indexed_triangle_set fan;
    fan.vertices = { Vec3f(0.f, 0.f, 0.f), Vec3f(0.f, 0.f, 10.f) };
    for (int i = 0; i < 8000; ++i) {
        fan.vertices.emplace_back(Vec3d(20. * std::cos(2. * PI * i / 8000.), 20. * std::sin(2. * PI * i / 8000.), 5.).cast<float>());
        fan.indices.emplace_back(i % 2, 1 - i % 2, i + 2);
    }
    const bool split = GENERATE(false, true); // of "1"
    INFO("split " << split);
    Parts p({ "1", "2" }, split ? together(block(), moved(block(20.), Vec3d(80., 0., 0.))) : block(), block(55.));
    cut(p, p.object_of('1'));
    cut(p, p.object_of('2'));
    const auto read  = [&](const std::string &path) { return std::optional<indexed_triangle_set>(path.find("a.stl") != std::string::npos ? fan : block(57.)); };
    auto       plans = CR::plan_links(p.project.model, p.project.recipe, p.links, { { "l_a", "/new/a.stl", "" }, { "l_b", "/new/b.stl", "" } }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply }, read);
    REQUIRE(plans.size() == 2);
    INFO(plans[0].result.message << " | " << plans[1].result.message);
    CHECK(plans[0].result.status == LinkStatus::Refused);
    CHECK(plans[0].result.code == CR::to_string(CR::Reason::TooLarge));
    CHECK(plans[0].result.message.find("would take too much work. A file with fewer triangles may help.") != std::string::npos);
    CHECK(plans[1].result.status == LinkStatus::Updated);
}

TEST_CASE("In a cut that cannot be repeated each piece hangs on the part that it came from", "[recut][links][equal][contour]")
{
    const std::string names  = GENERATE(as<std::string>(), "1Y", "Y1", "12", "21");
    Parts             p({ names }, false);
    ModelObject *     object = p.object_of('1');
    CR::CutCall       call;
    call.C          = plane_at(Vec3d(0., 0., 8.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    Cut             tool(object, 0, call.C, call.attributes);
    ModelObjectPtrs live;
    for (const ModelObject *r : tool.perform_with_plane())
        live.push_back(p.project.model.add_object(*r));
    call.by_contour = true;
    call.C          = plane_at(Vec3d(0., 0., 10.), rotation_to(Vec3d::UnitZ())); // not where the pieces were made
    REQUIRE_FALSE(CR::record_cut(p.project.recipe, *object, call, live, p.project.files).can_refresh);
    const CR::Op &op = p.project.recipe.journal.ops.back();
    REQUIRE(op.mode == CR::Mode::Unsupported);
    REQUIRE(op.outputs.size() == 4);
    for (const ModelObject *o : live)
        for (const ModelVolume *v : o->volumes) {
            const auto out = std::find_if(op.outputs.begin(), op.outputs.end(), [v](const CR::Output &x) { return x.guid == v->part_guid(); });
            REQUIRE(out != op.outputs.end());
            indexed_triangle_set its = v->mesh().its;
            its_transform(its, v->get_matrix());
            const int from = bounding_box(its).center().y() > 30. ? 1 : 0;
            INFO("object " << names << ", a piece of part " << from);
            CHECK(out->input == from);
        }
}

// ---- Records of today, with the file of the other part ---------------------------------------

// Splits off one part on its own and then gives its solid the file name `file`: such records are in projects already.
static void record_under(Parts &p, char c, const std::string &file)
{
    ModelVolume *v = const_cast<ModelVolume *>(p.find(c));
    CR::Journal &journal = p.project.recipe.journal;
    journal.links.clear(); // no link speaks for the part, so that it is recorded with the file that it names
    journal.bound.clear();
    CR::CutSources sources({ { "other.stl", p.mesh.at(c) } });
    sources.names = { { v->source.input_file, "other.stl" } };
    REQUIRE(CR::record_split(p.project.recipe, *v, { v }, sources).can_refresh);
    CR::Input &  in      = journal.ops.back().inputs.front();
    REQUIRE(journal.ops.back().outputs.front().guid == p.guid[c]);
    in.op = in.output = -1; // also where it was taken for a piece of the other part
    journal.solids.push_back({ file, true, { { CR::content_id(CR::normalized(p.mesh.at(c))), Vec3d::Zero() } } });
    p.project.recipe.solids[journal.solids.back().versions.front().id] = CR::normalized(p.mesh.at(c));
    in.solid = int(journal.solids.size()) - 1;
    p.name_links();
}

TEST_CASE("A part that is recorded with the file of another link belongs to the link that has its id", "[recut][links][equal]")
{
    const bool away = GENERATE(false, true);
    INFO("equal parts at " << (away ? "two places" : "one place"));
    Parts p({ "2", "1" }, away);
    record_under(p, '2', "a.stl");
    SECTION("an update of either link")
    {
        const char                 c     = GENERATE('1', '2');
        const indexed_triangle_set fresh = c == '2' && away ? moved(block(38., 22.), Away) : block(38., 22.);
        const std::string          links = p.links;
        const CR::LinkResult       r     = p.update(c, fresh);
        INFO("update of " << Parts::file_of(c) << " gives status " << int(r.status) << " " << r.message);
        for (char d : { '1', '2' }) {
            INFO("part of " << Parts::file_of(d));
            CHECK(CR::mesh_volume(p.find(d)->mesh().its) == Approx(CR::mesh_volume(d == c && r.status == LinkStatus::Updated ? fresh : block())));
        }
        CHECK(r.status == LinkStatus::Updated);
    }
    SECTION("a cut")
    {
        for (const ModelObject *o : cut(p, p.object_of('2'))) {
            const CR::Match match = CR::resolve(p.project.recipe.journal, *o->volumes.front());
            REQUIRE(match.op >= 0);
            CHECK(p.project.recipe.journal.solids[CR::root_solid(p.project.recipe.journal, match.op, match.output)].file == "b.stl");
        }
    }
}

TEST_CASE("Parts of two links on one solid are not updated, and the text names both", "[recut][links][equal]")
{
    const char c = GENERATE('1', '2');
    Parts      p({ "1", "2" }, false);
    record_under(p, '1', "a.stl");
    record_under(p, '2', "a.stl");
    CR::Journal &journal = p.project.recipe.journal;
    journal.ops[1].inputs.front().solid = journal.ops[0].inputs.front().solid;
    const std::string    before = CR::to_json(journal), links = p.links;
    const CR::LinkResult r      = p.update(c, block(38., 22.));
    INFO("update of " << Parts::file_of(c) << " gives status " << int(r.status) << " " << r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.message.find("a.stl") != std::string::npos);
    CHECK(r.message.find("b.stl") != std::string::npos);
    for (char d : { '1', '2' })
        CHECK(CR::mesh_volume(p.find(d)->mesh().its) == Approx(CR::mesh_volume(block())));
    CHECK(CR::to_json(journal) == before);
    CHECK(p.links == links);
}

TEST_CASE("A linked part that is recorded with a file that no link has is asked about", "[recut][links][equal]")
{
    Parts p({ "2", "1" }, false);
    record_under(p, '2', "c.stl");
    SECTION("an update")
    {
        const CR::LinkResult r = p.update('2', block(38., 22.));
        INFO("status " << int(r.status) << " " << r.message);
        CHECK(r.status == LinkStatus::NeedsDecision);
        CHECK(CR::mesh_volume(p.find('2')->mesh().its) == Approx(CR::mesh_volume(block())));
    }
    SECTION("a cut")
    {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(0., 0., 8.), rotation_to(Vec3d::UnitZ()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        p.project.files = { { "b.stl", p.mesh['2'] } };
        int op          = -1;
        REQUIRE(p.project.cut(p.object_of('2'), call, op).size() == 2);
        CHECK_FALSE(p.project.recorded.can_refresh);
    }
}

// ---- What is right today and must stay so ----------------------------------------------------

TEST_CASE("A linked part counts once as a piece in an update right after a split to objects", "[recut][links][equal]")
{
    Parts p({ "1Y" }, false);
    p.project.split_to_objects(p.object_of('1'));
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.pieces == 1);
    CHECK(r.parts == 0);
}

TEST_CASE("Two instances that became objects of their own are split and both follow", "[recut][links][equal]")
{
    Parts        p({ "1Y" }, false);
    ModelObject *one = p.object_of('1');
    ModelObject *two = p.project.model.add_object(*one);
    REQUIRE(one->volumes.front()->part_guid() == two->volumes.front()->part_guid());
    p.project.split_to_objects(one);
    p.project.split_to_objects(two);
    REQUIRE(p.project.model.objects.size() == 4);
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.pieces == 2);
    int followed = 0, stayed = 0;
    for (const ModelObject *o : p.project.model.objects) {
        const double volume = CR::mesh_volume(o->volumes.front()->mesh().its);
        followed += volume == Approx(CR::mesh_volume(block(38., 22.)));
        stayed += volume == Approx(CR::mesh_volume(Parts::other_shape()));
    }
    CHECK(followed == 2);
    CHECK(stayed == 2);
}

TEST_CASE("A part without an id is not the piece of an output without an id", "[recut][infer][equal]")
{
    // The halves of a cut that is worked out from the parts alone. What lies between two cuts has no id in the record.
    Project      project;
    ModelObject *object = project.import("part", { bracket() });
    int          op     = -1;
    CR::CutCall  call;
    call.C          = plane_at(Vec3d(28., 0., 0.), rotation_to(Vec3d::UnitX()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    const auto   first  = project.cut(object, call, op);
    ModelObject *whole  = project.model.add_object(*first.front()); // as it was before the second cut
    call.C              = plane_at(Vec3d(0., 0., 5.), rotation_to(Vec3d::UnitZ()));
    const auto   second = project.cut(first.front(), call, op);
    project.recipe      = CR::Recipe();
    ModelVolume &between = *whole->volumes.front();
    between.set_part_guid("");
    int adopted = 0, empty = 0;
    for (ModelObject *o : second) {
        ModelVolume &v = *o->volumes.front();
        v.set_part_guid("");
        const auto inferred = CR::infer_view(v.mesh().its, bracket());
        if (inferred && inferred->reproduced && inferred->view.cells.front().size() == 2)
            adopted += CR::adopt_piece(project.recipe, v, *inferred, "part#0.stl").can_refresh;
    }
    REQUIRE(adopted > 0);
    for (const CR::Op &o : project.recipe.journal.ops)
        for (const CR::Output &out : o.outputs)
            empty += out.guid.empty();
    REQUIRE(empty > 0);
    CHECK_FALSE(CR::is_recorded(project.recipe.journal, between));
}

// Somebody says that the parts are the pieces that they look like.
static void say_yes(Parts &p)
{
    CHECK(p.update('1', block(38., 22.)).code == CR::to_string(CR::Reason::FoundByShape));
    CR::confirm_shapes(p.project.model, p.project.recipe.journal, CR::plan_refresh(p.project.model, p.project.recipe, { { "a.stl", block(38., 22.) } }));
}

TEST_CASE("Pieces that all got new ids are found by their shape", "[recut][links][equal]")
{
    Parts      p({ "1", "Y" }, false);
    const auto halves = cut(p, p.object_of('1'));
    for (ModelObject *o : p.project.model.objects)
        for (ModelVolume *v : o->volumes) { // what the program does with a project in which no part has an id
            v->ensure_part_guid(true);
            v->source.mesh_offset = Vec3d::Zero();
        }
    std::vector<std::string> were, are;
    for (const ModelObject *o : halves)
        were.push_back(o->volumes.front()->part_guid());
    say_yes(p);
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.pieces == 2);
    for (const ModelObject *o : halves)
        are.push_back(o->volumes.front()->part_guid());
    CHECK(are == were); // the record follows the parts, and not the other way round
    for (size_t i : { 0, 1 })
        CHECK(p.project.recipe.journal.ops[0].outputs[i].guid == were[i]);
    double volume = 0.;
    for (const ModelObject *o : halves)
        volume += CR::mesh_volume(o->volumes.front()->mesh().its);
    CHECK(volume == Approx(CR::mesh_volume(block(38., 22.))));
}

// What the program does with a project in which no part has an id that somebody knows.
static void lose_ids(Model &model)
{
    for (ModelObject *o : model.objects)
        for (ModelVolume *v : o->volumes)
            v->ensure_part_guid(true);
}

TEST_CASE("A piece that is cut again after all ids were lost is still a piece of its part", "[recut][links][equal]")
{
    Parts      p({ "1", "Y" }, false);
    const auto halves = cut(p, p.object_of('1'));
    lose_ids(p.project.model);
    // As the program does it: the pieces are in the project already, the object from before is a copy.
    Model        was;
    ModelObject &before = *was.add_object(*halves[0]);
    CR::CutCall  call;
    call.C          = plane_at(Vec3d(0., 0., 14.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    Cut again(&before, 0, call.C, call.attributes);
    std::vector<ModelObject *> made;
    for (const ModelObject *o : again.perform_with_plane())
        made.push_back(p.project.model.add_object(*o));
    REQUIRE(made.size() == 2);
    p.project.model.delete_object(halves[0]);
    std::vector<ModelVolume *> pieces { made[0]->volumes.front(), made[1]->volumes.front() };
    const std::string own = halves[1]->volumes.front()->part_guid();
    CHECK(CR::follow_ids(p.project.model, before, pieces, p.project.recipe.journal));
    CHECK(halves[1]->volumes.front()->part_guid() == own);
    CHECK(halves[1]->volumes.front()->part_guid() == p.project.recipe.journal.ops[0].outputs[1].guid);
    const CR::RecordResult recorded = CR::record_cut(p.project.recipe, before, call, made, CR::CutSources({ { "a.stl", block() } }));
    CHECK(recorded.can_refresh);
    CHECK_FALSE(CR::follow_ids(p.project.model, before, pieces, p.project.recipe.journal));

    say_yes(p);
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.pieces == 3);
    double volume = CR::mesh_volume(halves[1]->volumes.front()->mesh().its);
    for (const ModelVolume *v : pieces)
        volume += CR::mesh_volume(v->mesh().its);
    CHECK(volume == Approx(CR::mesh_volume(block(38., 22.))));
}

TEST_CASE("A part that is added after all ids were lost does not make the pieces unknown", "[recut][links][equal]")
{
    Parts      p({ "1", "Y" }, false);
    const auto halves = cut(p, p.object_of('1'));
    lose_ids(p.project.model);
    p.mesh['2'] = box({ 0., 0., 0. }, { 21., 12., 9. });
    p.add('2');
    say_yes(p);
    const CR::LinkResult r = p.update('1', block(38., 22.));
    INFO(r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(r.pieces == 2);
    CHECK(halves[0]->volumes.front()->part_guid() == p.project.recipe.journal.ops[0].outputs[0].guid);
}

// ---- What the project keeps ------------------------------------------------------------------

namespace {
struct InFolder
{
    boost::filesystem::path path { test_folder() };
    std::string             aux;
    explicit InFolder(Model &model)
    {
        model.set_backup_path((path / "project").string());
        aux = model.get_auxiliary_file_temp_path();
    }
    ~InFolder() { boost::system::error_code ec; boost::filesystem::remove_all(path, ec); }
};
}

TEST_CASE("The stored mesh of a part stays when the part was renamed and looks like a piece of another file", "[recut][links][equal][store]")
{
    Parts    p({ GENERATE(as<std::string>(), "1P", "P1") }, false);
    Model &  model = p.project.model;
    InFolder folder(model);
    p.project.split_to_objects(p.object_of('1'));
    ModelVolume &v = *const_cast<ModelVolume *>(p.find('P'));
    v.name = v.get_object()->name = "renamed";
    v.source.input_file.clear();
    REQUIRE(CR::save_recipe(model, p.project.recipe).ok);
    REQUIRE(CR::write_link_file(model, p.links));
    const auto file = boost::filesystem::path(folder.aux) / CR::LinkSources / "p.stl", other = file.parent_path() / "other.stl";
    boost::filesystem::create_directories(file.parent_path());
    for (const auto &f : { file, other })
        REQUIRE(CR::write_solid(f.string(), p.mesh['P']));
    CR::remove_unneeded_files(model);
    CHECK_FALSE(boost::filesystem::exists(other));
    CHECK(boost::filesystem::exists(file));
}

namespace {
// A model with a record in it, of which only some of the signs are left.
CR::Recipe read_again(bool one_mesh, bool one_id, std::string &links, std::string *written = nullptr)
{
    Parts      p({ "1" }, false);
    Model &    model = p.project.model;
    InFolder   folder(model);
    cut(p, p.object_of('1'));
    p.project.recipe.solids[CR::content_id(bracket())] = bracket();
    p.project.recipe.journal.solids.push_back({ "c.stl", true, { { CR::content_id(bracket()), Vec3d::Zero() } } });
    REQUIRE(CR::save_recipe(model, p.project.recipe).ok);
    bool first = true;
    for (const ModelObject *o : model.objects)
        for (const ModelVolume *v : o->volumes) {
            if (!(one_id && first))
                const_cast<ModelVolume *>(v)->ensure_part_guid(true);
            first = false;
        }
    size_t left = 0;
    const auto below = boost::filesystem::path(folder.aux) / ".recut";
    std::vector<boost::filesystem::path> files;
    for (const auto &f : boost::filesystem::directory_iterator(below))
        files.push_back(f.path());
    REQUIRE(files.size() == 2);
    for (const auto &f : files)
        if (!(one_mesh && left++ == 0))
            boost::filesystem::remove(f);
    if (!one_mesh)
        boost::filesystem::remove(below); // as after opening the file of another program: nothing of the fork but the metadata
    CR::Recipe out;
    CR::load_recipe(model, out);
    links = p.links;
    if (written) {
        CR::save_recipe(model, out);
        *written = model.model_info->metadata_items[CR::MetadataKey];
    }
    return out;
}
}

TEST_CASE("The record of another project is not applied, and the next write leaves it out", "[recut][equal][store]")
{
    std::string      links, written;
    const CR::Recipe recipe = read_again(false, false, links, &written);
    CHECK(recipe.journal.ops.empty());
    const auto journal = CR::from_json(written);
    CHECK((!journal || journal->ops.empty()));
}

TEST_CASE("A record with one of its meshes or with one of its parts is applied", "[recut][equal][store]")
{
    const bool one_mesh = GENERATE(false, true), one_id = GENERATE(false, true);
    if (!one_mesh && !one_id)
        return; // the case before
    INFO("a mesh " << one_mesh << ", an id " << one_id);
    std::string links;
    CHECK(read_again(one_mesh, one_id, links).journal.ops.size() == 1);
}

TEST_CASE("A part that took the shape of the linked one in a reload follows later updates", "[recut][links][names][equal]")
{
    // Another part whose file had the same name. The user is asked, says Yes, and the program puts the file in its place.
    const bool with_id = GENERATE(false, true); // of the new part
    INFO("the new part has " << (with_id ? "an id" : "no id"));
    Parts        p({ "1", "Y" }, false);
    Model &      model  = p.project.model;
    ModelObject *object = p.object_of('Y');
    ModelVolume &other  = *object->volumes.front();
    other.name = other.source.input_file = "a.stl";

    const auto folder = test_folder();
    boost::filesystem::create_directories(folder);
    const std::string file = (folder / "a.stl").string(), project = (folder / "one.3mf").string();
    REQUIRE(CR::write_solid(file, p.mesh['1']));
    model.set_backup_path((folder / "project").string());
    REQUIRE(CR::write_link_file(model, p.links));
    CHECK(CR::whose_files(model, p.project.recipe.journal, project, { { file, { &other } } }).front().linked.has_value()); // the question
    {
        Parts                q = p; // without the reload it stays
        const CR::LinkResult r = q.update('1', block(38., 22.));
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.parts == 1);
        CHECK(CR::mesh_volume(q.find('Y')->mesh().its) == Approx(CR::mesh_volume(Parts::other_shape())));
    }

    // Yes: the program adds a new volume and deletes the old one.
    ModelVolume *fresh = object->add_volume(TriangleMesh(*CR::read_source(file)));
    fresh->name        = "a.stl";
    fresh->source.input_file = file;
    object->delete_volume(0);
    REQUIRE(object->volumes.size() == 1);
    if (with_id)
        object->volumes.front()->ensure_part_guid();
    for (const indexed_triangle_set &next : { block(38., 22.), block(37., 23.) }) {
        const CR::LinkResult r = p.update('1', next);
        INFO("status " << int(r.status) << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(r.parts == 2);
        CHECK(CR::mesh_volume(object->volumes.front()->mesh().its) == Approx(CR::mesh_volume(next)));
        CHECK(CR::mesh_volume(p.find('1')->mesh().its) == Approx(CR::mesh_volume(next)));
    }
    boost::filesystem::remove_all(folder);
}

// ---- The place that a record tells ------------------------------------------------------------

namespace {
// The project keeps the mesh of the link of '2', and an update takes its place there, as in the program.
struct KeptMesh
{
    Parts &     p;
    InFolder    folder;
    std::string name { "Onshape/src/b.stl" };
    KeptMesh(Parts &p, const indexed_triangle_set &its) : p(p), folder(p.project.model)
    {
        json data = json::parse(p.links);
        for (json &entry : data["links"])
            if (entry["id"] == "l_b")
                entry["applied"]["src_entry"] = "Auxiliaries/" + name;
        p.links = data.dump();
        keep(its);
    }
    void keep(const indexed_triangle_set &its)
    {
        const auto path = boost::filesystem::path(folder.aux) / name;
        boost::filesystem::create_directories(path.parent_path());
        REQUIRE(CR::write_solid(path.string(), its));
    }
    CR::LinkResult update(const indexed_triangle_set &its, CR::WhenMoved moved)
    {
        CR::UpdateAnswers  answers;
        std::set<ObjectID> changed;
        answers.moved  = moved;
        const auto read = [&its](const std::string &) { return std::make_optional(its); };
        const auto out  = CR::apply_links(p.project.model, p.project.recipe, p.links, CR::plan_links(p.project.model, p.project.recipe, p.links, { { "l_b", "/new/b.stl", "" } }, answers, read, folder.aux), changed);
        REQUIRE(out.size() == 1);
        if (out[0].status == LinkStatus::Updated)
            keep(its);
        return out[0];
    }
};
int said(const CR::LinkResult &r)
{
    return int(std::count_if(r.warnings.begin(), r.warnings.end(), [](const std::string &w) { return w.find("b.stl: ") == 0 && w.find("may be about another part") != std::string::npos; }));
}
}

TEST_CASE("A split part whose record has another place than its own file is named once", "[recut][links][equal][place]")
{
    const bool away = GENERATE(false, true), twice = GENERATE(false, true); // twice: the file has a second body like it
    const auto answer = GENERATE(CR::WhenMoved::Stay, CR::WhenMoved::Follow);
    auto       file   = [&](double z) {
        const indexed_triangle_set its = away ? moved(block(40., z), Away) : block(40., z);
        return twice ? together(its, moved(its, Vec3d(0., 90., 0.))) : its;
    };
    Parts p({ "2", "1" }, false);
    record_under(p, '2', "a.stl");
    KeptMesh             kept(p, file(20.));
    const CR::LinkResult first = kept.update(file(22.), answer);
    INFO("away " << away << ", twice " << twice << ", status " << int(first.status) << " " << first.message);
    CHECK(said(first) == (away && !twice ? 1 : 0));
    if (!twice)
        CHECK(first.status == LinkStatus::Updated);
    // From now on the record is about the right file.
    if (first.status == LinkStatus::Updated)
        CHECK(said(kept.update(file(24.), answer)) == 0);
}

TEST_CASE("The place of a recorded piece is no news after an answer about a move", "[recut][links][equal][place]")
{
    const auto answer = GENERATE(CR::WhenMoved::Stay, CR::WhenMoved::Follow);
    const int  what   = GENERATE(0, 1, 2); // split with its own file, split with the name of the other file, cut
    Parts      p({ "2", "1" }, false);
    if (what == 0)
        REQUIRE(CR::record_split(p.project.recipe, *p.find('2'), { const_cast<ModelVolume *>(p.find('2')) }, CR::CutSources({ { "b.stl", block() } })).can_refresh);
    else if (what == 1)
        record_under(p, '2', "a.stl");
    else
        cut(p, p.object_of('2'));
    KeptMesh kept(p, block());
    for (int i = 1; i < 5; ++i) {
        const CR::LinkResult r = kept.update(moved(block(40., 20. + 2. * (i / 2)), Vec3d(9. * i, 0., 0.)), answer);
        INFO("record " << what << ", update " << i << ": " << int(r.status) << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(said(r) == 0);
    }
}

TEST_CASE("A link that is too large alone does not stop the links after it", "[recut][links][work][alone]")
{
    Parts      p({ "1", "2" }, block(), block(55.));
    const auto halves = cut(p, p.object_of('1'));
    cut(p, p.object_of('2'));
    CR::CutCall call;
    call.C          = plane_at(Vec3d(0., 0., 14.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    int op          = -1;
    p.project.cut(halves[0], call, op);
    REQUIRE(p.project.recorded.can_refresh);
    const auto read = [](const std::string &path) { return std::optional<indexed_triangle_set>(path.find("a.stl") != std::string::npos ? block(42.) : block(57.)); };
    const auto plan = [&](const CR::Options &options) { return CR::plan_links(p.project.model, p.project.recipe, p.links, { { "l_a", "/new/a.stl", "" }, { "l_b", "/new/b.stl", "" } }, {}, read, {}, options); };
    CR::Options options;
    const auto  free = plan(options);
    REQUIRE(free.size() == 2);
    REQUIRE(free[0].refresh.work.done > free[1].refresh.work.done);
    options.max_work         = free[1].refresh.work.done;
    options.max_work_of_call = options.max_work * 1.1;
    const auto plans = plan(options);
    INFO(plans[0].result.message << " / " << plans[1].result.message);
    CHECK(plans[0].result.status == LinkStatus::Refused);
    CHECK(plans[0].result.message.find("A file with fewer triangles may help.") != std::string::npos);
    CHECK(plans[1].result.status == LinkStatus::Updated);
}

TEST_CASE("Comparing the bodies of two versions counts as work", "[recut][work][bodies]")
{
    const int  n    = 400;
    const auto file = [n](double z) {
        indexed_triangle_set out;
        for (int i = 0; i < n; ++i)
            its_merge(out, box({ 3. * (i % 20), 3. * (i / 20), 0. }, { 3. * (i % 20) + 2., 3. * (i / 20) + 2., z + 0.01 * i }));
        return out;
    };
    Project project;
    REQUIRE(project.split(project.import("part", { file(4.) })).size() == size_t(n));
    REQUIRE(project.recorded.can_refresh);
    const indexed_triangle_set now = file(5.);
    CHECK(CR::plan_refresh(project.model, project.recipe, { { "part#0.stl", now } }).work.done > double(n) * n);
}

// By hand, with LINK_BODIES = how many: the time for equal bodies that all moved.
TEST_CASE("How long the comparison of equal bodies takes", "[.][measure][bodies]")
{
    const char *n = std::getenv("LINK_BODIES");
    std::vector<indexed_triangle_set> old, now;
    for (int i = 0; i < (n ? std::atoi(n) : 100); ++i) {
        old.push_back(box({ 3. * (i % 100), 3. * (i / 100), 0. }, { 3. * (i % 100) + 2., 3. * (i / 100) + 2., 2. }));
        now.push_back(moved(old.back(), Vec3d(1000., 0., 0.)));
    }
    const auto           start = std::chrono::steady_clock::now();
    const CR::ShellLinks links = CR::link_shells(old, now);
    WARN("LINK " << old.size() << " bodies: " << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s");
    CHECK(links.ambiguous.size() == old.size());
}
