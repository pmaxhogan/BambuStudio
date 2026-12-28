// Several parts of one file name in a project, each step recorded as the program does it: sources_at_cut(), record_cut() or
// record_split(). The record names a file once, and the links may say that one of the parts is another one.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/OpenedFiles.hpp"
#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
namespace fs = boost::filesystem;
using CR::LinkStatus;
using json = nlohmann::json;

namespace {

indexed_triangle_set block(double x, double z = 20.) { return box({ 5., 5., 0. }, { 5. + x, 35., z }); }
// Two bodies, so that it can be split, too.
indexed_triangle_set part(double x, double z = 20.) { return block(x, z) + box({ 60., 5., 0. }, { 80., 30., z }); }

struct SameFile
{
    fs::path                           dir { test_folder() };
    std::map<std::string, std::string> settings; // of this computer
    CR::PathMemory                     memory;
    Model                              model;
    CR::Recipe                         recipe;
    std::string                        links;
    std::map<std::string, char>        who; // a letter for the part that a volume comes from, by guid
    bool                               recorded { true };

    SameFile()
    {
        memory = { [this](const std::string &key) { return settings.count(key) ? settings[key] : std::string(); }, [this](const std::string &key, const std::string &path) { settings[key] = path; } };
        for (const char *name : { "cad", "other", "project" })
            fs::create_directories(dir / name);
        set_temporary_dir(dir.string());
        recipe.journal.id = "0a";
    }
    ~SameFile() { boost::system::error_code ec; fs::remove_all(dir, ec); }

    std::string file(const std::string &name) const { return (dir / name).make_preferred().string(); }
    std::string project() const { return file("project/p.3mf"); }
    void        write(const std::string &name, const indexed_triangle_set &its) const { REQUIRE(CR::write_solid(file(name), its)); }
    ModelObject *add(char letter, const std::string &name, const indexed_triangle_set &its)
    {
        CR::note_opened(file(name));
        ModelObject *object = model.add_object();
        ModelVolume *volume = object->add_volume(TriangleMesh(its));
        volume->source.input_file = file(name);
        volume->name = object->name = fs::path(name).filename().string();
        object->center_around_origin();
        object->add_instance();
        object->instances.front()->set_offset(Vec3d(100., 100., 10.));
        who[volume->ensure_part_guid()] = letter;
        return object;
    }
    // Both parts in the first object.
    ModelObject *join(ModelObject *a, ModelObject *b)
    {
        const std::string guid   = b->volumes.front()->part_guid();
        ModelVolume *     volume = a->add_volume(*b->volumes.front());
        volume->set_part_guid(guid);
        volume->set_offset(volume->get_offset() + Vec3d(0., 60., 0.));
        model.delete_object(b);
        return a;
    }
    // The link has the parts `mine`, and somebody said that `other` is not its part.
    void link(const std::vector<ModelObject *> &mine, const ModelObject *other)
    {
        if (!links.empty()) {
            json data = json::parse(links);
            data["links"][0]["bind"]["not_this"] = json::array({ other->volumes.front()->part_guid() });
            links                                = data.dump();
            return;
        }
        std::string error;
        const size_t first = std::find(model.objects.begin(), model.objects.end(), mine.front()) - model.objects.begin();
        REQUIRE(CR::set_link(model, recipe.journal, links, json { { "id", "l_a" }, { "mesh_file", "a.stl" }, { "applied", { { "mid", "m1" } } } }.dump(), { first }, "p_1", error));
        json data = json::parse(links);
        json &bind = data["links"][0]["bind"];
        for (const ModelObject *object : mine)
            if (object != mine.front())
                bind["guids"].push_back(object->volumes.front()->part_guid());
        bind["not_this"] = json::array({ other->volumes.front()->part_guid() });
        links            = data.dump();
    }

    CR::CutSources sources(const ModelObject &before) const
    {
        const auto known = CR::known_paths(memory, project(), recipe.journal);
        return CR::sources_at_cut(before, [&](const std::string &path) { return CR::file_of_part(path, project(), known); }, known);
    }
    void store(const CR::CutSources &used, const CR::RecordResult &result, size_t first)
    {
        recorded = result.can_refresh;
        for (size_t op = first; op < recipe.journal.ops.size(); ++op)
            for (const CR::Input &input : recipe.journal.ops[op].inputs)
                if (input.solid >= 0)
                    if (const auto it = used.paths.find(recipe.journal.solids[input.solid].file); it != used.paths.end())
                        CR::remember_path(memory, recipe.journal, { input.solid }, it->second);
    }
    // How a cut is recorded: so that it can be repeated, or not.
    enum class Record { Full, Contour, Different };
    std::vector<ModelObject *> cut(ModelObject *object, bool across = false, Record how = Record::Full)
    {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(0., 0., 1.), rotation_to(across ? Vec3d::UnitY() : Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        Cut             tool(object, 0, call.C, call.attributes);
        ModelObjectPtrs live;
        for (const ModelObject *r : tool.perform_with_plane())
            live.push_back(model.add_object(*r));
        if (how != Record::Full)
            call.C = plane_at(Vec3d(2., 0., 1.), rotation_to(Vec3d::UnitX())); // not where the pieces were made
        call.by_contour = how == Record::Contour;
        const CR::CutSources   used   = sources(*object);
        const size_t           first  = recipe.journal.ops.size();
        const CR::RecordResult result = CR::record_cut(recipe, *object, call, live, used.files);
        for (ModelObject *piece : live)
            for (ModelVolume *volume : piece->volumes) {
                const auto from = std::min_element(object->volumes.begin(), object->volumes.end(), [volume](const ModelVolume *a, const ModelVolume *b) {
                    return std::abs(a->get_offset().y() - volume->get_offset().y()) < std::abs(b->get_offset().y() - volume->get_offset().y());
                });
                const char letter = who[(*from)->part_guid()];
                who[volume->ensure_part_guid()] = letter;
            }
        store(used, result, first);
        model.delete_object(object);
        return live;
    }
    void split(ModelObject *object, size_t index)
    {
        Model              copy;
        const ModelObject &before = *copy.add_object(*object);
        const char         letter = who[before.volumes[index]->part_guid()];
        object->volumes[index]->split(1);
        REQUIRE(object->volumes.size() == before.volumes.size() + 1);
        const std::vector<ModelVolume *> pieces(object->volumes.begin() + long(index), object->volumes.begin() + long(index) + 2);
        const CR::CutSources             used   = sources(before);
        const size_t                     first  = recipe.journal.ops.size();
        const CR::RecordResult           result = CR::record_split(recipe, *before.volumes[index], pieces, used.files);
        for (ModelVolume *volume : pieces)
            who[volume->ensure_part_guid()] = letter;
        store(used, result, first);
    }
    void remove(char letter)
    {
        for (size_t o = model.objects.size(); o-- > 0;) {
            ModelObject &object = *model.objects[o];
            for (size_t i = object.volumes.size(); i-- > 0;)
                if (who[object.volumes[i]->part_guid()] == letter) {
                    if (object.volumes.size() == 1) {
                        model.delete_object(o);
                        break;
                    }
                    object.delete_volume(i);
                }
        }
    }

    // "1:2/2" for a part "1" with two volumes that both have another shape than `was`.
    std::map<std::string, double> volumes() const
    {
        std::map<std::string, double> out;
        for (const ModelObject *object : model.objects)
            for (const ModelVolume *volume : object->volumes)
                out[volume->part_guid()] = CR::mesh_volume(volume->mesh().its);
        return out;
    }
    std::string changed(const std::map<std::string, double> &was)
    {
        std::map<char, std::pair<int, int>> count;
        const auto                          now = volumes();
        for (const auto &[guid, volume] : was) {
            auto &[different, all] = count[who[guid]];
            ++all;
            different += now.count(guid) == 0 || std::abs(now.at(guid) - volume) > 0.5;
        }
        std::string out;
        for (const auto &[letter, n] : count)
            out += (out.empty() ? "" : " ") + std::string(1, letter) + ":" + std::to_string(n.first) + "/" + std::to_string(n.second);
        return out;
    }
    CR::LinkResult update(const indexed_triangle_set &mesh)
    {
        const CR::MeshReader read = [&mesh](const std::string &) { return std::optional<indexed_triangle_set>(mesh); };
        std::set<ObjectID>   ids;
        return CR::apply_links(model, recipe, links, CR::plan_links(model, recipe, links, { { "l_a", file("new/a.stl"), "" } }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply }, read), ids).front();
    }
    // "Reload from disk" on one piece, and Yes to its question. Gives the file that was used.
    std::string reload(char letter)
    {
        const ModelVolume *selected = nullptr;
        for (const ModelObject *object : model.objects)
            for (const ModelVolume *volume : object->volumes)
                if (selected == nullptr && who[volume->part_guid()] == letter)
                    selected = volume;
        REQUIRE(selected);
        const CR::PiecesFound found = CR::find_pieces(recipe.journal, { selected });
        REQUIRE(found.solids.size() == 1);
        const auto &[name, solids]  = *found.solids.begin();
        const CR::SourcePath path   = CR::find_source_file(memory, project(), recipe.journal, name, solids);
        REQUIRE_FALSE(path.path.empty());
        const CR::SourceFiles files { { name, *CR::read_source(path.path) } };
        CR::Options           options;
        options.moved_part   = CR::MovedPart::KeepPlane;
        options              = CR::overridden(options, CR::plan_refresh(model, recipe, files, options));
        REQUIRE(CR::apply_refresh(model, recipe, CR::plan_refresh(model, recipe, files, options)).ok);
        return path.path;
    }
    bool one_name() const
    {
        return std::all_of(recipe.journal.solids.begin(), recipe.journal.solids.end(), [](const CR::Solid &solid) { return solid.file == "a.stl"; });
    }
};

// "1" and "2" are the linked part. "B" has the same file, and somebody said that it is another part.
struct WithAnother : SameFile
{
    ModelObject *one, *two, *other;
    // `saved`: what the file holds
    WithAnother(const indexed_triangle_set &mine, const indexed_triangle_set &another, const indexed_triangle_set &saved)
    {
        write("cad/a.stl", saved);
        one   = add('1', "cad/a.stl", mine);
        two   = add('2', "cad/a.stl", mine);
        other = add('B', "cad/a.stl", another);
        link({ one, two }, other);
    }
    WithAnother() : WithAnother(part(40.), part(40.), part(40.)) {}
    ModelObject *join_both(bool other_first = false) { return other_first ? join(other, two) : join(two, other); }
};

} // namespace

TEST_CASE("A linked part that was split beside another part is updated with the others", "[recut][links][same_file][split]")
{
    const bool  cut = GENERATE(true, false);
    WithAnother p;
    if (cut)
        p.cut(p.one);
    else
        p.split(p.one, 0);
    REQUIRE(p.recorded);
    p.split(p.join_both(), 0);
    REQUIRE(p.recorded);
    CHECK(p.one_name());
    const auto was = p.volumes();
    CHECK(p.update(part(38., 22.)).status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:2/2 2:2/2 B:0/1");
}

TEST_CASE("A linked part that is cut after an update is updated with the others", "[recut][links][same_file]")
{
    WithAnother p;
    p.cut(p.join_both());
    REQUIRE(p.recorded);
    p.remove('B');
    auto was = p.volumes();
    REQUIRE(p.update(part(39., 21.)).status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:1/1 2:2/2");
    p.write("cad/a.stl", part(39., 21.));
    p.cut(p.one);
    REQUIRE(p.recorded);
    CHECK(p.one_name());
    was = p.volumes();
    CHECK(p.update(part(38., 22.)).status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:2/2 2:2/2");
}

TEST_CASE("A linked part that is cut after an update gets the new shape, also beside parts of the same name", "[recut][links][same_file]")
{
    // "X" is an a.stl from another folder. It is cut after the other part.
    const bool split = GENERATE(false, true);
    INFO("the others are split " << split);
    WithAnother p;
    p.write("other/a.stl", part(45., 18.));
    ModelObject *x = p.add('X', "other/a.stl", part(45., 18.));
    for (ModelObject *object : { p.other, x }) {
        if (split)
            p.split(object, 0);
        else
            p.cut(object);
        REQUIRE(p.recorded);
    }
    auto was = p.volumes();
    CHECK(p.update(part(38., 22.)).status == LinkStatus::Updated);
    // The record has "B" under the name of the link's file. That the link calls it another part is only kept.
    CHECK(p.changed(was) == "1:1/1 2:1/1 B:2/2 X:0/2");
    p.cut(p.one);
    REQUIRE(p.recorded);
    was = p.volumes();
    CHECK(p.update(part(37., 23.)).status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:2/2 2:1/1 B:2/2 X:0/2");
}

TEST_CASE("A cut of another a.stl that cannot be repeated does not stop the update of a link that was cut before", "[recut][links][same_file][contour]")
{
    const auto how        = GENERATE(SameFile::Record::Contour, SameFile::Record::Different);
    const bool same_shape = GENERATE(false, true);
    INFO("by contour " << (how == SameFile::Record::Contour) << ", same shape " << same_shape);
    const auto  shape = same_shape ? part(40.) : part(45., 18.);
    WithAnother p;
    p.remove('B');
    p.write("other/a.stl", shape);
    ModelObject *x = p.add('X', "other/a.stl", shape);
    p.cut(p.one);
    REQUIRE(p.recorded);
    p.cut(x, false, how);
    REQUIRE_FALSE(p.recorded);
    CHECK_FALSE(p.one_name());
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(part(38., 22.));
    INFO(r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:2/2 2:1/1 X:0/2");
}

TEST_CASE("A part with another shape stays when the linked one has a new guid and another part of that name is cut", "[recut][links][same_file]")
{
    const double size = GENERATE(20., 44.);
    INFO("size " << size);
    WithAnother p(block(40.), block(41.), block(40.));
    p.remove('2');
    p.add('C', "other/a.stl", block(size));
    p.who[p.one->volumes.front()->ensure_part_guid(true)] = '1';
    p.cut(p.other);
    REQUIRE(p.recorded);
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38., 22.));
    INFO(r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    // The pieces of "B" are what the project knows of this file. The whole parts of its name stay, and a warning names them.
    CHECK(p.changed(was) == "1:0/1 B:2/2 C:0/1");
    CHECK(r.warnings.size() > 0);
}

TEST_CASE("A copy of a piece is updated when the piece was cut again and is gone", "[recut][links][same_file][copies]")
{
    const bool other_first = GENERATE(false, true);
    INFO("the other part is cut first " << other_first);
    WithAnother p(block(40.), block(40.), block(40.));
    for (const ModelObject *object : p.model.objects)
        object->volumes.front()->source.mesh_offset = Vec3d::Zero(); // as in an opened project
    std::vector<ModelObject *> pieces;
    if (other_first)
        p.cut(p.other);
    pieces = p.cut(p.one);
    if (!other_first)
        p.cut(p.other);
    ModelObject *copy = p.model.add_object(*pieces.front());
    copy->volumes.front()->source.mesh_offset = Vec3d::Zero();
    p.who[copy->volumes.front()->ensure_part_guid(true)] = 'C';
    p.cut(pieces.front(), true);
    REQUIRE(p.recorded);
    p.remove('1');
    p.remove('B');
    const auto was = p.volumes();
    CHECK(p.update(block(38., 22.)).status == LinkStatus::Updated);
    CHECK(p.changed(was) == "2:1/1 C:1/1");
}

TEST_CASE("A reload takes the file beside the project, also with another part of its name", "[recut][reload][same_file]")
{
    WithAnother p;
    p.cut(p.one);
    p.cut(p.join_both());
    REQUIRE(p.recorded);
    p.write("project/a.stl", part(38., 22.)); // the old one is still there, and it is remembered
    const auto was = p.volumes();
    CHECK(p.reload('1') == p.file("project/a.stl"));
    CHECK(p.changed(was) == "1:2/2 2:2/2 B:2/2"); // all pieces of the file, as the question says
}

TEST_CASE("Equal files from two folders are each remembered for their own part", "[recut][reload][same_file]")
{
    const bool one_name = GENERATE(true, false);
    SameFile   p;
    const std::string second = one_name ? "other/a.stl" : "other/b.stl";
    p.write("cad/a.stl", block(40.));
    p.write(second, block(40.));
    ModelObject *a = p.add('1', "cad/a.stl", block(40.)), *b = p.add('2', second, block(40.));
    p.cut(a);
    p.cut(b);
    REQUIRE(p.recorded);
    INFO((one_name ? "one name" : "two names") << ", solids " << p.recipe.journal.solids.size());
    REQUIRE(p.recipe.journal.solids.size() == 2);
    CHECK(CR::find_source_file(p.memory, p.project(), p.recipe.journal, p.recipe.journal.solids[0].file, { 0 }).path == p.file("cad/a.stl"));
    CHECK(CR::find_source_file(p.memory, p.project(), p.recipe.journal, p.recipe.journal.solids[1].file, { 1 }).path == p.file(second));
}

TEST_CASE("A path that an older version remembered is still found", "[recut][reload][same_file]")
{
    SameFile p;
    p.write("cad/a.stl", block(40.));
    ModelObject *a = p.add('1', "cad/a.stl", block(40.));
    p.cut(a);
    REQUIRE(p.recipe.journal.solids.size() == 1);
    // The form of the key at that time: the id of the project and the first version of the solid.
    p.settings = { { p.recipe.journal.id + "-" + p.recipe.journal.solids[0].versions[0].id, p.file("cad/a.stl") } };
    CHECK(CR::find_source_file(p.memory, p.project(), p.recipe.journal, "a.stl", { 0 }).path == p.file("cad/a.stl"));
    CHECK(CR::known_paths(p.memory, p.project(), p.recipe.journal) == std::map<std::string, std::string> { { "a.stl", p.file("cad/a.stl") } });
}

static void cut_two_files(const indexed_triangle_set &first, const indexed_triangle_set &second, bool swapped)
{
    SameFile p;
    p.write("cad/a.stl", first);
    p.write("other/a.stl", second);
    ModelObject *a = p.add('1', "cad/a.stl", first), *b = p.add('X', "other/a.stl", second);
    for (const ModelObject *o : { a, b })
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o == a ? first : second).center(); // as the program imports it
    const std::vector<std::string> paths = swapped ? std::vector<std::string> { "other/a.stl", "cad/a.stl" } : std::vector<std::string> { "cad/a.stl", "other/a.stl" };
    p.cut(swapped ? p.join(b, a) : p.join(a, b));
    REQUIRE(p.recorded);
    const CR::Journal &journal = p.recipe.journal;
    const auto &       inputs  = journal.ops.back().inputs;
    REQUIRE(inputs.size() == 2);
    INFO("the second file " << (swapped ? "first" : "second") << ", solids of the inputs " << inputs[0].solid << " and " << inputs[1].solid);
    CHECK(inputs[0].solid != inputs[1].solid);
    for (size_t i = 0; i < 2; ++i) {
        const CR::Solid &solid = journal.solids.at(size_t(inputs[i].solid));
        INFO("part " << i << " has the name " << solid.file);
        CHECK(CR::find_source_file(p.memory, p.project(), journal, solid.file, { inputs[i].solid }).path == p.file(paths[i]));
        CHECK(solid.versions.back().id == CR::content_id(CR::normalized(*CR::read_source(p.file(paths[i])))));
    }
}

TEST_CASE("Two files of one name in one object are each recorded for their own part", "[recut][reload][same_file]") { cut_two_files(block(40.), block(45., 18.), GENERATE(false, true)); }
