#ifndef slic3r_test_link_cases_hpp_
#define slic3r_test_link_cases_hpp_

// What an update of one link does with each part of a project, written by hand from the rules, not from what the code does. Each
// program that decides whose a part is has to agree with these rows. The link is "l_a", its file a.stl. "1" is its part.
//
// The rules about two files of one name in a cut or a reload are not about this. They have tests of their own: "Two selected parts
// whose files only have one name", "A file beside the project does not make one file of two that parts name", "The user is asked once
// for a file", and "After answers that could not be stored nothing is applied".
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"

#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

namespace RecutTest {

inline indexed_triangle_set case_block(double x, double z = 20.) { return box({ 5., 5., 0. }, { 5. + x, 35., z }); }

struct CaseProject
{
    boost::filesystem::path          dir { test_folder() };
    Model                            model;
    Slic3r::Recut::Recipe            recipe;
    std::string                      aux;    // the folder with the meshes that the links keep
    std::map<std::string, char>      who;    // which part a volume comes from, by guid
    std::vector<std::string>         guids, pieces, not_this; // what the link lists
    nlohmann::json                   more = nlohmann::json::array(); // other links
    indexed_triangle_set             fresh { new_mesh() }; // what the update brings

    CaseProject()
    {
        boost::filesystem::create_directories(dir);
        model.set_backup_path(dir.string());
        aux               = model.get_auxiliary_file_temp_path();
        recipe.journal.id = "0a";
    }

    // The part of the link has the length 40, others another one.
    ModelObject *whole(char letter, const std::string &name = "a.stl", double length = 0.)
    {
        const indexed_triangle_set its = case_block(length > 0. ? length : letter == '1' ? 40. : 40. + 2. * (letter - 'W'));
        ModelObject *object = model.add_object();
        ModelVolume *volume = object->add_volume(TriangleMesh(its));
        volume->source.input_file  = name;
        volume->source.mesh_offset = Slic3r::Recut::used_bounding_box(its).center();
        volume->name = object->name = name;
        object->center_around_origin();
        object->add_instance();
        object->instances.front()->set_offset(Vec3d(100., 100., 10.));
        who[volume->ensure_part_guid()] = letter;
        return object;
    }
    enum class Record { Full, NoId, None };
    std::vector<ModelObject *> cut(ModelObject *object, Record how = Record::Full, const std::string &file = "a.stl")
    {
        Slic3r::Recut::CutCall call;
        call.C          = plane_at(Vec3d(0., 0., 1.), rotation_to(Vec3d::UnitX()));
        call.attributes = Slic3r::ModelObjectCutAttributes(Slic3r::ModelObjectCutAttribute::KeepUpper) | Slic3r::ModelObjectCutAttribute::KeepLower;
        const char                 letter = who.at(object->volumes.front()->part_guid());
        Slic3r::Cut                tool(object, 0, call.C, call.attributes);
        std::vector<ModelObject *> out;
        for (const ModelObject *r : tool.perform_with_plane())
            out.push_back(model.add_object(*r));
        if (how != Record::None) {
            const ModelVolume &v = *object->volumes.front();
            const auto result = Slic3r::Recut::record_cut(recipe, *object, call, out, Slic3r::Recut::SourceFiles { { Slic3r::Recut::source_name(v.source.input_file), Slic3r::Recut::translated(v.mesh().its, v.source.mesh_offset) } });
            REQUIRE(result.can_refresh);
            Slic3r::Recut::Input &in = recipe.journal.ops.back().inputs[0];
            recipe.journal.solids[size_t(in.solid)].file = file;
            if (how == Record::NoId)
                in.guid.clear();
        } else {
            std::vector<ModelVolume *> volumes;
            for (ModelObject *piece : out)
                volumes.push_back(piece->volumes.front());
            Slic3r::Recut::keep_origin(*object, volumes);
        }
        for (ModelObject *piece : out)
            who[piece->volumes.front()->ensure_part_guid()] = letter;
        model.delete_object(object);
        return out;
    }
    // A part of two bodies that is split in its object. The second body is "G".
    ModelObject *split(ModelObject *object)
    {
        ModelVolume *              v  = object->volumes.front();
        const indexed_triangle_set in = Slic3r::Recut::translated(v->mesh().its, v->source.mesh_offset);
        Model                      copy;
        const ModelObject &        before = *copy.add_object(*object);
        const char                 letter = who.at(v->part_guid());
        v->split(1);
        REQUIRE(object->volumes.size() == 2);
        REQUIRE(Slic3r::Recut::record_split(recipe, *before.volumes.front(), { object->volumes[0], object->volumes[1] }, Slic3r::Recut::SourceFiles { { "a.stl", in } }).can_refresh);
        for (ModelVolume *piece : object->volumes)
            who[piece->ensure_part_guid()] = piece->mesh().bounding_box().size().x() > 30. ? letter : 'G';
        return object;
    }
    // The part "2" of the link "l_b", so that the project knows a part.
    void another_known()
    {
        const ModelObject *other = whole('2', "b.stl", 50.);
        more.push_back({ { "id", "l_b" }, { "mesh_file", "b.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", { other->volumes.front()->part_guid() } }, { "pieces", nlohmann::json::array() } } } });
    }
    // A part of two bodies was split and recorded, and both are gone. One of them had the length 40, as the part of the link has.
    void had_two_bodies(const std::string &file = "a.stl")
    {
        ModelObject *        o    = whole('Z');
        indexed_triangle_set both = case_block(40.);
        its_merge(both, second_body());
        const Vec3d c = Slic3r::Recut::used_bounding_box(both).center();
        o->volumes.front()->set_mesh(TriangleMesh(Slic3r::Recut::translated(both, -c)));
        o->volumes.front()->source.mesh_offset = c;
        split(o);
        recipe.journal.solids.back().file = file;
        model.delete_object(o);
    }
    static indexed_triangle_set second_body(double z = 20.) { return box({ 80., 5., 0. }, { 95., 20., z }); }
    ModelObject *copy(ModelObject *object, bool noted = true)
    {
        ModelObject *out      = model.add_object(*object);
        const std::string was = object->volumes.front()->part_guid(), now = out->volumes.front()->ensure_part_guid(true);
        who[now] = who.at(was);
        if (noted)
            for (Slic3r::Recut::Op &op : recipe.journal.ops)
                for (Slic3r::Recut::Output &o : op.outputs)
                    if (o.guid == was)
                        o.copies.push_back(now);
        return out;
    }
    // As "Reload from disk" of the program leaves a part, or an older version. Only one part of a project can have none here.
    void loses_id(ModelObject *object)
    {
        who[""] = who.at(object->volumes.front()->part_guid());
        object->volumes.front()->set_part_guid("");
    }
    // Somebody has given it the new shape already.
    static ModelObject *is_new(ModelObject *object)
    {
        const Vec3d c = Slic3r::Recut::used_bounding_box(new_mesh()).center();
        object->volumes.front()->set_mesh(TriangleMesh(Slic3r::Recut::translated(new_mesh(), -c)));
        object->volumes.front()->source.mesh_offset = c;
        return object;
    }
    void rename(ModelObject *object, const std::string &name) { object->name = object->volumes.front()->name = name; }
    void lists(const ModelObject *object) { guids.push_back(object->volumes.front()->part_guid()); }
    void lists(const std::vector<ModelObject *> &objects)
    {
        for (const ModelObject *o : objects)
            pieces.push_back(o->volumes.front()->part_guid());
    }
    // "l_b", which lists a part that is gone.
    void other_link(const std::string &file)
    {
        more.push_back({ { "id", "l_b" }, { "mesh_file", file }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", { "gone too" } }, { "pieces", nlohmann::json::array() } } } });
    }
    void refuses(const ModelObject *object) { not_this.push_back(object->volumes.front()->part_guid()); }
    void keeps_mesh(double length = 40.) { keeps_mesh(case_block(length)); }
    void keeps_mesh(const indexed_triangle_set &mesh)
    {
        boost::filesystem::create_directories(boost::filesystem::path(aux) / "Onshape" / "src");
        REQUIRE(Slic3r::Recut::write_solid((boost::filesystem::path(aux) / "Onshape" / "src" / "l_a.stl").string(), mesh));
        m_keeps = true;
    }
    std::string links() const
    {
        using nlohmann::json;
        json bind { { "guids", guids }, { "pieces", json::array() }, { "not_this", not_this } };
        for (const std::string &guid : pieces)
            bind["pieces"].push_back({ { "guid", guid }, { "journal_op", 0 }, { "output", 0 } });
        json all = json::array({ { { "id", "l_a" }, { "mesh_file", "a.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", bind } } });
        if (m_keeps)
            all[0]["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_a.stl";
        for (const json &link : more)
            all.push_back(link);
        return json { { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", all } }.dump();
    }
    static indexed_triangle_set new_mesh() { return case_block(40., 21.); }

private:
    bool m_keeps { false };
};

struct LinkCase
{
    const char *name;
    const char *want; // for each letter: what happens to all that comes from it, and the code
    std::function<void(CaseProject &)> make;
    // The same when somebody has said before that all that is unsure shall be applied, or left. Else it is no other than `want`: an
    // answer in advance is never a Yes to the question whose a part is.
    const char *apply { nullptr }, *skip { nullptr };
    // The same before there is a new mesh. Else it follows from `want`.
    const char *before { nullptr };
};

inline const std::vector<LinkCase> &link_cases()
{
    using P = CaseProject;
    using R = CaseProject::Record;
    static const std::vector<LinkCase> all {
        // What the link knows.
        { "a whole part that the link lists", "1: written", [](P &p) { p.lists(p.whole('1')); } },
        { "a part of another file", "1: written, X: none", [](P &p) { p.lists(p.whole('1')); p.whole('X', "b.stl"); } },
        { "pieces of the part that the link lists", "1: written", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); p.cut(o); } },
        { "pieces that the link lists", "1: written", [](P &p) { p.lists(p.cut(p.whole('1'), R::NoId)); } },
        { "a part that is up to date", "1: up to date", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); o->volumes.front()->set_mesh(TriangleMesh(Slic3r::Recut::translated(P::new_mesh(), -Slic3r::Recut::used_bounding_box(P::new_mesh()).center()))); o->volumes.front()->source.mesh_offset = Slic3r::Recut::used_bounding_box(P::new_mesh()).center(); } },
        // Another part of the same name beside a known one: left and named.
        { "a whole part beside the known one", "1: written, X: left same-name", [](P &p) { p.lists(p.whole('1')); p.whole('X'); } },
        { "a part without an id and with another shape beside the known one", "1: written, X: left same-name", [](P &p) { p.keeps_mesh(); p.lists(p.whole('1')); p.loses_id(p.whole('X')); } },
        { "a part without an id that has the kept mesh beside the known one", "1: written, S: written", [](P &p) { p.keeps_mesh(); p.lists(p.whole('1')); p.loses_id(p.whole('S', "a.stl", 40.)); } },
        { "a part without an id beside the known one, and no mesh is kept", "1: written, X: left same-name", [](P &p) { p.lists(p.whole('1')); p.loses_id(p.whole('X')); } },
        { "a part without an id beside known pieces, and no mesh is kept", "1: written, X: left same-name", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); p.cut(o); p.loses_id(p.whole('X')); } },
        { "pieces of another part beside the known one", "1: written, X: left same-name", [](P &p) { p.lists(p.whole('1')); p.cut(p.whole('X')); } },
        { "two recorded parts of one name, one is of the link", "1: written, X: left same-name", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); p.cut(o); p.cut(p.whole('X')); } },
        { "pieces of nobody knows whom beside the known part", "1: written, X: left same-name", [](P &p) { p.lists(p.whole('1')); p.cut(p.whole('X'), R::NoId); } },
        { "pieces of a.stl~2 beside the known part", "1: written, X: left same-name", [](P &p) { p.lists(p.whole('1')); p.cut(p.whole('X'), R::Full, "a.stl~2"); } },
        { "only copies are left of the pieces of another part", "1: written, X: left same-name", [](P &p) {
             p.lists(p.whole('1'));
             const auto pieces = p.cut(p.whole('X'));
             p.copy(pieces[0]);
             for (ModelObject *o : pieces)
                 p.model.delete_object(o);
         } },
        // The part of the link is gone.
        { "the known part is gone, pieces of another one are there", "X: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.cut(p.whole('X')); } },
        { "the same, recorded as a.stl~2", "X: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.cut(p.whole('X'), R::Full, "a.stl~2"); } },
        { "the known part is gone, pieces of nobody knows whom", "X: asked same-name", [](P &p) { p.guids = { "gone" }; p.cut(p.whole('X'), R::NoId); } },
        { "the known pieces are gone, a whole part has another shape than the kept mesh", "X: asked same-name-other-shape", [](P &p) { p.pieces = { "gone" }; p.keeps_mesh(); p.whole('X'); } },
        { "the known part is gone, one whole part is there", "X: asked same-name", [](P &p) { p.guids = { "gone" }; p.whole('X'); } },
        { "the known part is gone, one whole part without an id is there", "X: asked same-name", [](P &p) { p.guids = { "gone" }; p.loses_id(p.whole('X')); } },
        { "the known part is gone, a whole part has the kept mesh", "1: written, X: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.whole('1'); p.whole('X'); } },
        { "the same, and the other part has no id", "1: written, X: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.whole('1'); p.loses_id(p.whole('X')); } },
        { "the same, and the part with the kept mesh has no id", "1: written, X: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.loses_id(p.whole('1')); p.whole('X'); } },
        { "the known part is gone, a whole part has the kept mesh, and a piece of another one has no id", "1: written, X: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.whole('1'); p.loses_id(p.cut(p.whole('X'), R::NoId)[0]); } },
        { "the known part is gone, pieces have the kept mesh", "1: written", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.cut(p.whole('1'), R::NoId); } },
        // One part has the new mesh already. That says nothing about the others, so they are a question.
        { "the known part is gone, a whole part has the new mesh, and the other part has no id", "1: waits same-name-other-shape, X: asked same-name-other-shape", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); P::is_new(p.whole('1')); p.loses_id(p.whole('X')); }, nullptr, nullptr, "1: asked same-name-other-shape, X: asked same-name-other-shape" },
        { "the same, and the other part has an id", "1: waits same-name-other-shape, X: asked same-name-other-shape", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); P::is_new(p.whole('1')); p.whole('X'); }, nullptr, nullptr, "1: asked same-name-other-shape, X: asked same-name-other-shape" },
        { "the same, and no mesh is kept", "1: waits same-name, X: asked same-name", [](P &p) { p.guids = { "gone" }; P::is_new(p.whole('1')); p.loses_id(p.whole('X')); }, nullptr, nullptr, "1: asked same-name, X: asked same-name" },
        { "a new link, a whole part has the new mesh, and the other part has no id", "1: waits same-name, X: asked same-name", [](P &p) { P::is_new(p.whole('1')); p.loses_id(p.whole('X')); }, nullptr, nullptr, "1: asked same-name, X: asked same-name" },
        { "pieces of nobody knows whom, and one of them equals the new mesh", "1: asked same-name / waits same-name", [](P &p) {
             p.guids           = { "gone" };
             const auto pieces = p.cut(p.whole('1'), R::NoId);
             p.fresh           = Slic3r::Recut::translated(pieces[0]->volumes.front()->mesh().its, Vec3d(15., 20., 10.));
         }, nullptr, nullptr, "1: asked same-name" },
        // A new link: it never listed anything and keeps no mesh. The name counts when nothing else has it.
        { "a new link and one whole part", "1: written", [](P &p) { p.whole('1'); } },
        { "a new link and one whole part without an id", "1: written", [](P &p) { p.loses_id(p.whole('1')); } },
        { "a new link, a whole part and one without an id", "1: asked same-name, X: asked same-name", [](P &p) { p.whole('1'); p.loses_id(p.whole('X')); } },
        { "a new link that keeps another mesh, and one whole part without an id", "X: asked same-name-other-shape", [](P &p) { p.keeps_mesh(); p.loses_id(p.whole('X')); } },
        { "a new link that keeps the mesh of one part, and another part without an id", "1: written, X: left same-name", [](P &p) { p.keeps_mesh(); p.whole('1'); p.loses_id(p.whole('X')); } },
        { "a new link, one whole part without an id, and another link to a file of this name", "X: asked same-name", [](P &p) { p.loses_id(p.whole('X')); p.other_link("a.stl"); } },
        { "a new link, one whole part with an id, and another link to a file of this name", "1: written", [](P &p) { p.whole('1'); p.other_link("a.stl"); } },
        { "a new link, pieces of nobody knows whom, and another link to a file of this name", "X: asked same-name", [](P &p) { p.cut(p.whole('X'), R::NoId); p.other_link("a.stl"); } },
        { "a new link and pieces of nobody knows whom", "1: written", [](P &p) { p.cut(p.whole('1'), R::NoId); } },
        { "a new link and pieces of another part", "X: left same-name", [](P &p) { p.cut(p.whole('X')); } },
        { "a new link that keeps another mesh", "X: asked same-name-other-shape", [](P &p) { p.keeps_mesh(); p.whole('X'); } },
        { "a new link and two whole parts", "1: asked same-name, X: asked same-name", [](P &p) { p.whole('1'); p.whole('X'); } },
        { "a new link, a whole part and pieces", "1: asked same-name, X: asked same-name", [](P &p) { p.whole('1'); p.cut(p.whole('X'), R::NoId); } },
        { "a new link, a whole part and pieces of another part", "1: asked same-name, X: left same-name", [](P &p) { p.whole('1'); p.cut(p.whole('X')); } },
        { "a new link, pieces and pieces of a.stl~2", "1: asked same-name, X: left same-name", [](P &p) { p.cut(p.whole('1'), R::NoId); p.cut(p.whole('X'), R::NoId, "a.stl~2"); } },
        { "a new link, pieces and pieces of A.STL", "1: asked same-name, X: asked same-name", [](P &p) { p.cut(p.whole('1'), R::NoId); p.cut(p.whole('X'), R::NoId, "A.STL"); } },
        { "a new link, a whole part and one that is called a.stl_1", "1: asked same-name, X: left split-not-recorded", [](P &p) { p.whole('1'); p.rename(p.whole('X', ""), "a.stl_1"); } },
        { "a new link, pieces and one that is called a.stl_1", "1: asked same-name, X: left split-not-recorded", [](P &p) { p.cut(p.whole('1'), R::NoId); p.rename(p.whole('X', ""), "a.stl_1"); } },
        { "a new link, a whole part and a renamed piece without a record", "1: asked same-name, X: left same-name", [](P &p) {
             p.whole('1');
             for (ModelObject *o : p.cut(p.whole('X'), R::None)) {
                 p.rename(o, "lid");
                 o->cut_id = Slic3r::CutObjectBase();
             }
         } },
        // Somebody said No.
        { "a no, and nothing else", "X: left not-this", [](P &p) { p.refuses(p.whole('X')); } },
        { "a no, and another whole part", "1: asked same-name, X: left not-this", [](P &p) { p.whole('1'); p.refuses(p.whole('X')); } },
        { "a no about a part that is renamed", "1: asked same-name, X: left not-this", [](P &p) { p.whole('1'); ModelObject *o = p.whole('X', "b.stl"); p.refuses(o); p.rename(o, "lid"); } },
        { "a no, and pieces of nobody knows whom", "1: asked same-name, X: left not-this", [](P &p) { p.cut(p.whole('1'), R::NoId); p.refuses(p.whole('X')); } },
        { "a no about pieces that go on being pieces", "1: written, X: left not-this", [](P &p) {
             p.lists(p.whole('1'));
             for (ModelObject *o : p.cut(p.whole('X'), R::NoId))
                 p.refuses(o);
             p.recipe.journal.solids.front().not_of = "l_a";
         } },
        // Copies.
        { "a noted copy of a known piece", "1: written", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); p.copy(p.cut(o)[0]); } },
        { "a noted copy that was changed", "1: written, C: left changed-copy", [](P &p) {
             ModelObject *o = p.whole('1');
             p.lists(o);
             ModelObject *copy = p.copy(p.cut(o)[0]);
             copy->volumes.front()->set_mesh(TriangleMesh(case_block(11.)));
             p.who[copy->volumes.front()->part_guid()] = 'C';
         } },
        { "a part with the shape of a known piece", "1: written, C: left same-shape", [](P &p) {
             ModelObject *o = p.whole('1');
             p.lists(o);
             ModelObject *copy = p.copy(p.cut(o)[0], false);
             p.rename(copy, "thing");
             copy->volumes.front()->source.input_file.clear();
             p.who[copy->volumes.front()->part_guid()] = 'C';
         } },
        { "a yes for a copy after a no for the piece", "C: written, 1: left not-this", [](P &p) {
             const auto   pieces = p.cut(p.whole('1'));
             ModelObject *copy   = p.copy(pieces[0], false);
             p.guids             = { p.recipe.journal.ops[0].inputs[0].guid };
             for (const ModelObject *o : pieces)
                 p.refuses(o);
             p.recipe.journal.ops[0].outputs[0].guid = copy->volumes.front()->part_guid();
             p.recipe.journal.ops[0].outputs[1].guid.clear();
             p.who[copy->volumes.front()->part_guid()] = 'C';
         } },
        { "pieces that only their shape tells", "1: asked found-by-shape", [](P &p) {
             ModelObject *o = p.whole('1');
             p.lists(o);
             for (ModelObject *piece : p.cut(o))
                 p.who[piece->volumes.front()->ensure_part_guid(true)] = '1';
         } },
        // What cannot be updated is refused with all of the link: nothing is taken beside it.
        { "a known part that is cut without a record", "1: refused cut-not-recorded", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); p.cut(o, R::None); } },
        { "a cut without a record beside a whole part", "1: refused cut-not-recorded, X: refused cut-not-recorded", [](P &p) { p.whole('X'); p.cut(p.whole('1'), R::None); } },
        { "a known part that is split without a record", "1: refused split-not-recorded", [](P &p) {
             p.guids = { "gone" };
             for (const char *name : { "a.stl_1", "a.stl_2" })
                 p.rename(p.whole('1', "", name[6] == '1' ? 11. : 12.), name);
         } },
        { "a body that is called a.stl in an object a.stl_1", "1: refused split-not-recorded", [](P &p) { p.whole('1')->name = "a.stl_1"; } },
        { "a part in another unit", "1: refused converted-unit", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); o->volumes.front()->source.is_converted_from_inches = true; } },
        { "a part in another unit beside a whole one", "1: refused converted-unit, X: refused converted-unit", [](P &p) { p.whole('1')->volumes.front()->source.is_converted_from_inches = true; p.whole('X'); } },
        { "pieces that two links know", "1: refused cut-record-shared", [](P &p) {
             ModelObject *o = p.whole('1');
             p.lists(o);
             const auto pieces = p.cut(o);
             p.more.push_back({ { "id", "l_b" }, { "mesh_file", "b.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", nlohmann::json::array() }, { "pieces", { { { "guid", pieces[0]->volumes.front()->part_guid() }, { "journal_op", 0 }, { "output", 0 } } } } } } });
         } },
        { "known pieces that are recorded with another file", "1: asked cut-record-other-file", [](P &p) { ModelObject *o = p.whole('1'); p.lists(o); p.cut(o, R::Full, "c.stl"); }, "1: written", "1: left skipped" },
        // What only the kept mesh or the shape tells.
        { "pieces of a part with another id that have the kept mesh", "1: written", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.cut(p.whole('1')); } },
        { "pieces of a.stl~2 that have the kept mesh", "1: asked same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.cut(p.whole('1'), R::Full, "a.stl~2"); } },
        { "the same beside a known part", "1: written, S: left same-name", [](P &p) { p.keeps_mesh(); p.lists(p.whole('1')); p.cut(p.whole('S', "a.stl", 40.), R::Full, "a.stl~2"); } },
        { "the same beside a whole part that has the kept mesh", "1: written, S: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.whole('1'); p.cut(p.whole('S', "a.stl", 40.), R::Full, "a.stl~2"); } },
        { "the same, and a piece has no id", "1: written, S: left same-name", [](P &p) { p.guids = { "gone" }; p.keeps_mesh(); p.whole('1'); p.loses_id(p.cut(p.whole('S', "a.stl", 40.), R::Full, "a.stl~2")[0]); } },
        { "a no, and a whole part that has the kept mesh", "1: written, X: left not-this", [](P &p) { p.keeps_mesh(); p.whole('1'); p.refuses(p.whole('X')); } },
        { "a part with the shape of a deleted piece, and nothing is known", "C: asked found-by-shape", [](P &p) {
             ModelObject *o = p.whole('1');
             p.lists(o);
             const auto   pieces = p.cut(o);
             ModelObject *thing  = p.copy(pieces[0], false);
             p.rename(thing, "thing");
             thing->volumes.front()->source.input_file.clear();
             p.who[thing->volumes.front()->part_guid()] = 'C';
             for (ModelObject *piece : pieces)
                 p.model.delete_object(piece);
         } },
        { "the same, and another link knows its part", "2: none, C: left same-shape", [](P &p) {
             ModelObject *o = p.whole('1');
             p.lists(o);
             const auto   pieces = p.cut(o);
             ModelObject *thing  = p.copy(pieces[0], false);
             p.rename(thing, "thing");
             thing->volumes.front()->source.input_file.clear();
             p.who[thing->volumes.front()->part_guid()] = 'C';
             for (ModelObject *piece : pieces)
                 p.model.delete_object(piece);
             const ModelObject *other = p.whole('2', "b.stl", 50.);
             p.more.push_back({ { "id", "l_b" }, { "mesh_file", "b.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", { other->volumes.front()->part_guid() } }, { "pieces", nlohmann::json::array() } } } });
         } },
        // The whole file has the shape of one body of an older version now.
        { "a part with the kept mesh, which has the shape of a recorded body", "1: written, 2: none", [](P &p) { p.another_known(); p.guids = { "gone" }; p.keeps_mesh(); p.had_two_bodies(); p.whole('1'); } },
        { "the same, and the body is recorded as a.stl~2", "1: written, 2: none", [](P &p) { p.another_known(); p.guids = { "gone" }; p.keeps_mesh(); p.had_two_bodies("a.stl~2"); p.whole('1'); } },
        { "the same, and no mesh is kept", "1: left same-name, 2: none", [](P &p) { p.another_known(); p.guids = { "gone" }; p.had_two_bodies(); p.whole('1'); } },
        { "a copy of the known part, which has the shape of a recorded body", "1: written, C: written", [](P &p) {
             p.had_two_bodies();
             ModelObject *o = p.whole('1');
             p.lists(o);
             p.who[p.copy(o, false)->volumes.front()->part_guid()] = 'C';
         } },
        // What the new file does.
        { "one body of a split part is gone from the new file", "1: written, G: left body-gone", [](P &p) {
             ModelObject *o = p.whole('1');
             indexed_triangle_set both = case_block(40.);
             its_merge(both, P::second_body());
             const Vec3d c = Slic3r::Recut::used_bounding_box(both).center();
             o->volumes.front()->set_mesh(TriangleMesh(Slic3r::Recut::translated(both, -c)));
             o->volumes.front()->source.mesh_offset = c;
             p.lists(o);
             p.split(o);
         } },
        { "the part has moved in its file", "1: asked moved", [](P &p) { p.lists(p.whole('1')); p.fresh = Slic3r::Recut::translated(P::new_mesh(), Vec3d(9., 0., 0.)); } },
    };
    return all;
}

} // namespace RecutTest

#endif // slic3r_test_link_cases_hpp_
