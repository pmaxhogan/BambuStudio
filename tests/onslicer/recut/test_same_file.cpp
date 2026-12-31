// Several parts of one file name in a project, each step recorded as the program does it: sources_at_cut(), record_cut() or
// record_split(). The record names a file once, and the links may say that one of the parts is another one.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/OpenedFiles.hpp"
#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/algorithm/string/join.hpp>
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
    std::string                        aux; // the folder with the meshes that the links keep
    std::map<std::string, char>        who; // a letter for the part that a volume comes from, by guid
    bool                               recorded { true };

    SameFile()
    {
        memory = { [this](const std::string &key) { return settings.count(key) ? settings[key] : std::string(); }, [this](const std::string &key, const std::string &path) { settings[key] = path; } };
        for (const char *name : { "cad", "other", "project", "beside" })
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
        return CR::sources_at_cut(before, [&](const std::string &path) { return CR::file_of_part(path, project(), known); }, known, {}, &recipe.journal, CR::named_paths(memory, recipe.journal));
    }
    void store(const CR::CutSources &used, const CR::RecordResult &result, size_t first)
    {
        recorded = result.can_refresh;
        for (size_t op = first; op < recipe.journal.ops.size(); ++op)
            for (const CR::Input &input : recipe.journal.ops[op].inputs)
                if (input.solid >= 0) {
                    if (const auto it = used.paths.find(recipe.journal.solids[input.solid].file); it != used.paths.end())
                        CR::remember_path(memory, recipe.journal, { input.solid }, it->second);
                    if (const auto named = used.named.find(recipe.journal.solids[input.solid].file); named != used.named.end())
                        CR::remember_named(memory, recipe.journal, { input.solid }, named->second);
                }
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
        CR::name_links(recipe.journal, links, aux); // as load_recipe() does it
        const CR::CutSources   used   = sources(*object);
        const size_t           first  = recipe.journal.ops.size();
        const CR::RecordResult result = CR::record_cut(recipe, *object, call, live, used);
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
        CR::name_links(recipe.journal, links, aux);
        const CR::CutSources             used   = sources(before);
        const size_t                     first  = recipe.journal.ops.size();
        const CR::RecordResult           result = CR::record_split(recipe, *before.volumes[index], pieces, used);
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
        const CR::RefreshPlan plan = CR::plan_refresh(model, recipe, files, options);
        for (const CR::Finding &f : plan.findings)
            UNSCOPED_INFO(CR::to_string(f.reason) << " " << int(f.level) << " " << f.object_name);
        REQUIRE(CR::apply_refresh(model, recipe, plan).ok);
        return path.path;
    }
    // Apart from the parts of which somebody said that they are none of the link.
    bool one_name() const
    {
        return std::all_of(recipe.journal.solids.begin(), recipe.journal.solids.end(), [](const CR::Solid &solid) { return solid.file == "a.stl" || !solid.not_of.empty(); });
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
    // The link says that "B" is another part. "X" was cut as a part that is none of the link.
    CHECK(p.changed(was) == "1:1/1 2:1/1 B:0/2 X:0/2");
    p.cut(p.one);
    REQUIRE(p.recorded);
    was = p.volumes();
    CHECK(p.update(part(37., 23.)).status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:2/2 2:1/1 B:0/2 X:0/2");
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
    // Somebody said that "B" is none of the link. Whether "1" or "C" is its part nobody can tell.
    CHECK(r.status == LinkStatus::Declined);
    CHECK(r.code == CR::SameName);
    CHECK(p.changed(was) == "1:0/1 B:0/2 C:0/1");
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
    p.who[copied(*pieces.front()->volumes.front(), *copy->volumes.front())] = 'C';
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
    const bool marked = GENERATE(false, true); // somebody said that "B" is another part than the linked one
    INFO("marked " << marked);
    WithAnother p;
    if (!marked) {
        json data = json::parse(p.links);
        data["links"][0]["bind"]["not_this"] = json::array();
        p.links = data.dump();
    }
    p.cut(p.one);
    p.cut(p.join_both());
    REQUIRE(p.recorded);
    CHECK(p.recipe.journal.solids.size() == (marked ? 2 : 1));
    // The old file is still there, and it is remembered. With two files of one name in the record that counts more than the place.
    p.write("project/a.stl", part(38., 22.));
    if (marked)
        p.write("cad/a.stl", part(38., 22.));
    const auto was = p.volumes();
    CHECK(p.reload('1') == p.file(marked ? "cad/a.stl" : "project/a.stl"));
    CHECK(p.changed(was) == (marked ? "1:2/2 2:2/2 B:0/2" : "1:2/2 2:2/2 B:2/2")); // all pieces of the file, as the question says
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

TEST_CASE("A reload takes other recorded parts along only when they come from the same file", "[recut][reload][same_file][two_files]")
{
    // Two parts whose files had one name are cut one by one. Their files are gone, so the record has both as a.stl.
    SameFile     p;
    const auto   first = block(40.), second = block(45., 18.);
    p.write("cad/a.stl", first);
    p.write("other/a.stl", second);
    ModelObject *a = p.add('1', "cad/a.stl", first), *b = p.add('X', "other/a.stl", second);
    for (const ModelObject *o : { a, b })
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o == a ? first : second).center();
    boost::filesystem::remove(p.file("cad/a.stl"));
    boost::filesystem::remove(p.file("other/a.stl"));
    const auto mine = p.cut(a);
    REQUIRE(p.recorded);
    p.settings.clear(); // as on another computer: it does not know the paths
    const auto theirs = p.cut(b);
    REQUIRE(p.recorded);
    p.settings.clear();
    REQUIRE(p.recipe.journal.solids.size() == 2);
    REQUIRE(p.recipe.journal.solids[0].file == p.recipe.journal.solids[1].file);
    p.model.set_backup_path(p.file("backup"));
    const auto look = [&] { return CR::files_of_reload(p.model, p.recipe.journal, p.memory, CR::find_pieces(p.recipe.journal, { mine.front()->volumes.front() })); };
    using Solids    = std::vector<int>;

    auto files = look();
    REQUIRE(files.size() == 1);
    CHECK(files[0].solids == Solids { 0 });
    CHECK(files[0].unsure == Solids { 1 });
    CHECK(files[0].parts.size() == 1);
    const std::string asked = CR::same_file_question(p.model, p.recipe.journal, files[0]);
    INFO(asked);
    CHECK(asked.find("also come") != std::string::npos);
    CHECK(asked.find(" from a file named a.stl. Is it the same file? If it is, ") != std::string::npos);

    SECTION("a No is kept in the record")
    {
        CR::name_apart(p.recipe.journal, files[0].unsure);
        const auto read = CR::from_json(CR::to_json(p.recipe.journal));
        REQUIRE(read);
        CHECK(read->solids[0].file == "a.stl");
        CHECK(read->solids[1].file == "a.stl~2");
        files = look();
        CHECK(files[0].solids == Solids { 0 });
        CHECK(files[0].unsure.empty());
        // Only the selected part gets the new shape.
        const auto length = [](const std::vector<ModelObject *> &of) { double out = 0.; for (const ModelObject *o : of) out += CR::mesh_volume(o->volumes.front()->mesh().its); return out; };
        const double was = length(theirs);
        const CR::RefreshPlan plan = CR::plan_refresh(p.model, p.recipe, std::vector<CR::RefreshEntry> { { block(42.), { 0 } } });
        REQUIRE(CR::apply_refresh(p.model, p.recipe, plan).ok);
        CHECK(length(mine) == Approx(CR::mesh_volume(block(42.))));
        CHECK(length(theirs) == Approx(was));
    }
    SECTION("the same path for both, after a Yes")
    {
        p.write("cad/a.stl", first);
        CR::remember_path(p.memory, p.recipe.journal, { 0, 1 }, p.file("cad/a.stl"));
        files = look();
        CHECK(files[0].solids == Solids { 0, 1 });
        CHECK(files[0].unsure.empty());
    }
    SECTION("two paths")
    {
        p.write("cad/a.stl", first);
        p.write("other/a.stl", second);
        CR::remember_path(p.memory, p.recipe.journal, { 0 }, p.file("cad/a.stl"));
        CR::remember_path(p.memory, p.recipe.journal, { 1 }, p.file("other/a.stl"));
        files = look();
        CHECK(files[0].solids == Solids { 0 });
        CHECK(files[0].unsure.empty());
        // Both selected: two files, each with its own.
        files = CR::files_of_reload(p.model, p.recipe.journal, p.memory, CR::find_pieces(p.recipe.journal, { mine.front()->volumes.front(), theirs.front()->volumes.front() }));
        REQUIRE(files.size() == 2);
        CHECK(files[0].key != files[1].key);
        CHECK(CR::file_name_of(files[1].key) == "a.stl");
        CHECK(files[1].solids == Solids { 1 });
    }
    SECTION("two links")
    {
        const auto guid = [&](int op) { return p.recipe.journal.ops[size_t(op)].outputs[0].guid; };
        const json data = { { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", { { { "id", "l_a" }, { "mesh_file", "a.stl" }, { "bind", { { "guids", json::array() }, { "pieces", { { { "guid", guid(0) } } } } } } },
                                                                                               { { "id", "l_b" }, { "mesh_file", "b.stl" }, { "bind", { { "guids", json::array() }, { "pieces", { { { "guid", guid(1) } } } } } } } } } };
        REQUIRE(CR::write_link_file(p.model, data.dump()));
        files = look();
        CHECK(files[0].solids == Solids { 0 });
        CHECK(files[0].unsure.empty());
    }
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

TEST_CASE("Two parts that name two files of one name are recorded apart, also when the files are gone", "[recut][reload][same_file][gone]")
{
    const bool one_left = GENERATE(false, true);
    INFO("one of the files is still there: " << one_left);
    SameFile     p;
    const auto   first = block(40.), second = block(45., 18.);
    p.write("cad/a.stl", first);
    p.write("other/a.stl", second);
    ModelObject *a = p.add('1', "cad/a.stl", first), *b = p.add('X', "other/a.stl", second);
    for (const ModelObject *o : { a, b })
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o == a ? first : second).center();
    if (!one_left)
        boost::filesystem::remove(p.file("cad/a.stl"));
    boost::filesystem::remove(p.file("other/a.stl"));
    p.cut(p.join(a, b));
    REQUIRE(p.recorded);
    const CR::Journal &journal = p.recipe.journal;
    const auto &       inputs  = journal.ops.back().inputs;
    REQUIRE(inputs.size() == 2);
    const CR::Solid &one = journal.solids.at(size_t(inputs[0].solid)), &two = journal.solids.at(size_t(inputs[1].solid));
    CHECK(one.file != two.file);
    CHECK(CR::file_name_of(one.file) == "a.stl");
    CHECK(CR::file_name_of(two.file) == "a.stl");
    CHECK(one.versions.back().id != two.versions.back().id);
}

TEST_CASE("Two files of one name in one object are each recorded for their own part", "[recut][reload][same_file]") { cut_two_files(block(40.), block(45., 18.), GENERATE(false, true)); }

TEST_CASE("Two files of one name and one shape in one object are each recorded for their own part", "[recut][reload][same_file]")
{
    const bool away = GENERATE(false, true), swapped = GENERATE(false, true);
    INFO((away ? "at two places" : "at one place"));
    cut_two_files(block(40.), away ? moved(block(40.), Vec3d(70., 0., 0.)) : block(40.), swapped);
}

// ---- Projects with the mesh that the link keeps --------------------------------------------------

namespace {
// "1" is the linked part. "X" comes from another a.stl.
struct Kept : SameFile
{
    ModelObject *one, *x;
    Kept(const indexed_triangle_set &mine, const indexed_triangle_set &another)
    {
        model.set_backup_path((dir / "backup").string());
        aux = model.get_auxiliary_file_temp_path();
        fs::create_directories(dir / "new");
        write("cad/a.stl", mine);
        write("other/a.stl", another);
        one = add('1', "cad/a.stl", mine);
        x   = add('X', "other/a.stl", another);
        links = with_link("l_a", one);
    }
    std::string with_link(const std::string &id, const ModelObject *object, const std::string &mesh_file = "a.stl")
    {
        std::string  out = links, error;
        const size_t at  = std::find(model.objects.begin(), model.objects.end(), object) - model.objects.begin();
        const bool   ok  = CR::set_link(model, recipe.journal, out, json { { "id", id }, { "mesh_file", mesh_file }, { "applied", { { "mid", "m1" } } } }.dump(), { at }, "p_1", error, aux);
        INFO(error);
        REQUIRE(ok);
        return out;
    }
    std::vector<std::string> guids(char letter) const
    {
        std::vector<std::string> out;
        for (const ModelObject *o : model.objects)
            for (const ModelVolume *v : o->volumes)
                if (who.count(v->part_guid()) != 0 && who.at(v->part_guid()) == letter)
                    out.push_back(v->part_guid());
        return out;
    }
    CR::LinkResult update(const indexed_triangle_set &mesh, const std::string &id = "l_a", CR::WhenUnsure unsure = CR::WhenUnsure::Ask)
    {
        write("new/a.stl", mesh);
        std::set<ObjectID> ids;
        return CR::apply_links(model, recipe, links, CR::plan_links(model, recipe, links, { { id, file("new/a.stl"), "" } }, { CR::WhenMoved::Stay, unsure }, [](const std::string &path) { return CR::read_source(path); }, aux), ids, aux).front();
    }
};
} // namespace

// Not yet: waits for the mark on each solid, which tells whose it is.
TEST_CASE("Pieces of another part that once got the shape of the linked one are asked about", "[recut][links][same_file][origins][!shouldfail]")
{
    const bool cut_too = GENERATE(false, true), old_meshes = GENERATE(true, false); // the linked part is cut, too; the meshes from before are there
    INFO((cut_too ? "the linked part is cut" : "the linked part is whole") << (old_meshes ? "" : ", the older meshes are gone"));
    const auto second = block(42., 21.);
    Kept       p(cut_too ? block(40.) : second, block(45., 18.));
    if (cut_too) {
        p.cut(p.one);
        json data = json::parse(p.links);
        data["links"][0]["bind"]["guids"] = p.guids('1');
        p.links = data.dump();
    }
    p.cut(p.x);
    REQUIRE(p.recorded);
    for (CR::Solid &solid : p.recipe.journal.solids)
        solid.file = "a.stl"; // one name for all
    // What an older version did: all pieces of this name got the new file.
    CR::Options options;
    options.same_part  = true;
    options.moved_part = CR::MovedPart::KeepPlane;
    REQUIRE(CR::apply_refresh(p.model, p.recipe, CR::plan_refresh(p.model, p.recipe, { { "a.stl", second } }, options)).ok);
    REQUIRE(p.recipe.journal.solids.back().versions.size() == 2);
    if (!old_meshes)
        for (const CR::Solid &solid : p.recipe.journal.solids)
            if (solid.versions.size() > 1)
                p.recipe.solids.erase(solid.versions.front().id);
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38., 22.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::NeedsDecision);
    CHECK(p.changed(was) == (cut_too ? "1:0/2 X:0/2" : "1:0/1 X:0/2"));
}

// `listed`: the link says that it was left. Else its shape was another one all the time.
static void left_once(bool listed)
{
    INFO((listed ? "the link says that it was left" : "it never had the shape of the linked part"));
    const auto shape = block(38.);
    Kept       p(listed ? shape : block(40.), shape);
    p.cut(p.x);
    REQUIRE(p.recorded);
    if (listed) {
        json data = json::parse(p.links);
        for (const std::string &guid : p.guids('X'))
            data["links"][0]["bind"]["left"].push_back({ { "guid", guid }, { "name", "a.stl" }, { "reason", "refused" }, { "solid", "0" } });
        p.links = data.dump();
    }
    const auto was  = p.volumes();
    int        step = 0;
    for (const indexed_triangle_set &next : { block(42., 21.), shape, block(36., 23.) }) {
        const CR::LinkResult r = p.update(next);
        INFO("update " << ++step << ", status " << int(r.status) << " " << r.code << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(CR::mesh_volume(p.one->volumes.front()->mesh().its) == Approx(CR::mesh_volume(next)));
        CHECK(p.changed(was).find("X:0/2") != std::string::npos);
    }
}

// Not yet, both: wait for the mark on each solid, and for the list of the parts that were left.
TEST_CASE("A part that was left once stays as it is when the linked one goes back to its shape", "[recut][links][same_file][left][!shouldfail]") { left_once(true); }
TEST_CASE("A part of another shape stays as it is when the linked one gets this shape", "[recut][links][same_file][left][!shouldfail]") { left_once(false); }

TEST_CASE("A record with the id of a link belongs to this link only", "[recut][links][same_file][id]")
{
    // Two links of one file name. The record of the pieces has the id of the first one, as older versions wrote it.
    const std::string which = GENERATE(as<std::string>(), "its own link", "the other link", "the other link, its own is gone");
    INFO("update of " << which);
    Kept p(block(40.), block(40.));
    ModelObject *second = p.x;
    p.links             = p.with_link("l_b", second, "b.stl");
    p.cut(p.one);
    REQUIRE(p.recorded);
    p.recipe.journal.solids.front().file = "l_a";
    json data = json::parse(p.links);
    data["links"][0]["bind"]["guids"] = json::array();
    data["links"][1]["mesh_file"]     = "a.stl";
    if (which.find("gone") != std::string::npos)
        data["links"].erase(0);
    p.links = data.dump();
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38., 22.), which == "its own link" ? "l_a" : "l_b");
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(p.changed(was) == (which == "its own link" ? "1:2/2 X:0/1" : "1:0/2 X:1/1"));
}

// ---- A cut that cannot be repeated: the copy of the part stays, the others are updated -----------

// The warnings about copies that stay.
static std::vector<std::string> stays(const CR::LinkResult &r)
{
    std::vector<std::string> out;
    std::copy_if(r.warnings.begin(), r.warnings.end(), std::back_inserter(out), [](const std::string &w) { return w.find("This copy stays as it is: ") != std::string::npos; });
    return out;
}

// All pieces of the part that went into the first cut belong together: with one of them left behind, the halves would not fit.
TEST_CASE("A cut of one half with another part that cannot be repeated stops the update of both halves", "[recut][links][same_file][contour]")
{
    const bool old_record = GENERATE(true, false); // all pieces of such a cut are on its first part
    INFO("an old record " << old_record);
    Kept p(block(40.), block(45., 18.));
    const auto halves = p.cut(p.one);
    REQUIRE(p.recorded);
    json data = json::parse(p.links);
    data["links"][0]["bind"]["guids"] = p.guids('1');
    p.links = data.dump();
    p.cut(p.join(halves.front(), p.x), true, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    if (old_record)
        for (CR::Output &out : p.recipe.journal.ops.back().outputs)
            out.input = 0;
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38., 22.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.code == CR::to_string(CR::Reason::ContourCut));
    CHECK(r.message.find("Such a cut cannot be repeated.") != std::string::npos);
    CHECK(p.changed(was) == "1:0/3 X:0/1");
}

TEST_CASE("A copy with a cut that cannot be repeated stays and is named, and the other copy is updated", "[recut][links][same_file][contour]")
{
    const auto how   = GENERATE(SameFile::Record::Contour, SameFile::Record::Different);
    const bool again = GENERATE(false, true); // the first cut can be repeated, only that of one half cannot
    INFO("by contour " << (how == SameFile::Record::Contour) << ", one half was cut again " << again);
    WithAnother p;
    p.remove('B');
    p.cut(p.one);
    REQUIRE(p.recorded);
    if (again) {
        const auto halves = p.cut(p.two);
        REQUIRE(p.recorded);
        p.cut(halves.front(), true, how);
    } else
        p.cut(p.two, false, how);
    REQUIRE_FALSE(p.recorded);
    const std::string none = again ? " 2:0/3" : " 2:0/2", text = how == SameFile::Record::Contour ? "it was cut by its contours, and such a cut cannot be repeated." : "its cut could not be reproduced when it was made, so it cannot be repeated.";
    int               step = 0;
    for (const indexed_triangle_set &next : { part(40.), part(38., 22.), part(38., 22.), part(37., 23.) }) {
        const bool           same = step == 0 || step == 2;
        const auto           was  = p.volumes();
        const CR::LinkResult r    = p.update(next);
        INFO("update " << ++step << ", status " << int(r.status) << " " << r.code << " " << r.message);
        CHECK(r.status == (same ? LinkStatus::Unchanged : LinkStatus::Updated));
        if (same)
            CHECK(r.message == "The part is up to date.");
        CHECK(p.changed(was) == (same ? "1:0/2" : "1:2/2") + none);
        // As long as the file has its shape there is nothing to say.
        const std::vector<std::string> said = stays(r);
        REQUIRE(said.size() == (step == 1 ? 0 : 1));
        if (step > 1) {
            INFO(said.front());
            CHECK(said.front().find(text + " To update it, delete its pieces, add the part again, and cut it again.") != std::string::npos);
            CHECK(said.front().find("a.stl") == 0);
        }
    }
}

TEST_CASE("\"Reload from disk\" names the copy that stays, also when the other one is up to date", "[recut][reload][same_file][contour]")
{
    WithAnother p;
    p.remove('B');
    p.cut(p.one);
    p.cut(p.two, false, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    const std::string stays = "a.stl_A, a.stl_B: This copy stays as it is: ";
    CR::Options       options;
    options.moved_part = CR::MovedPart::KeepPlane;
    const auto ask = [&](const indexed_triangle_set &file) {
        const CR::RefreshPlan plan = CR::plan_refresh(p.model, p.recipe, { { "a.stl", file } }, options);
        return std::make_pair(CR::question(plan, p.recipe, {}), plan);
    };
    CHECK(ask(part(40.)).first.ask == CR::Ask::Unchanged);
    CHECK(ask(part(40.)).first.text.empty());
    const auto [question, plan] = ask(part(38., 22.));
    INFO(question.text);
    CHECK(question.ask == CR::Ask::Confirm);
    CHECK(question.text.find("- " + stays) != std::string::npos);
    CHECK(plan.pieces.size() == 2);
    CHECK(plan.staying.size() == 2);
    REQUIRE(CR::apply_refresh(p.model, p.recipe, plan, options).ok);
    // The message after it names the copy again, as the question before it can leave out lines.
    CHECK(CR::report(plan, p.recipe, {}).find(" " + stays) != std::string::npos);
    CHECK(CR::report(plan, p.recipe, {}, false).find(stays) == std::string::npos); // there it is a warning
    const CR::Question again = ask(part(38., 22.)).first;
    CHECK(again.ask == CR::Ask::Stays);
    CHECK(again.text.find(stays) == 0);
    // Each thing on a line of its own.
    ModelObject *look_alike = p.model.add_object(*p.model.objects.back());
    look_alike->volumes.front()->ensure_part_guid(true);
    look_alike->name = look_alike->volumes.front()->name = "look-alike";
    const auto [both, left] = ask(part(38., 22.));
    INFO(both.text);
    CHECK(both.ask == CR::Ask::Stays);
    REQUIRE(left.left.size() == 1);
    CHECK(both.text.find("\n" + stays) != std::string::npos);
    CHECK(both.text.find("look-alike") == 0);
}

TEST_CASE("\"Reload from disk\" of a copy that was never cut goes on beside one that stays", "[recut][reload][same_file][contour]")
{
    WithAnother p;
    p.write("beside/a.stl", part(40.));
    p.cut(p.two, false, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    ModelVolume *whole = p.one->volumes.front(), *piece = p.model.objects.back()->volumes.front();
    const std::string file  = p.file("cad/a.stl");
    const auto        counts = [&](const std::vector<const ModelVolume *> &selected) { return CR::has_whole_copy(p.recipe.journal, selected, file); };
    CHECK(counts({ piece, whole }));
    CHECK_FALSE(counts({ piece })); // the normal reload does not touch the other one
    // Where the normal reload looks when the full path is gone: beside the file of the object.
    whole->source.input_file = p.file("gone/a.stl");
    CHECK_FALSE(counts({ whole }));
    p.one->input_file = p.file("cad/project.3mf");
    CHECK(counts({ whole }));
    whole->source.input_file = p.file("beside/a.stl"); // another file of this name
    CHECK_FALSE(counts({ whole }));

    // Solid 0 is that of the linked part.
    REQUIRE(CR::root_solid(p.recipe.journal, 0, 0) == 0);
    const auto ask = [&](const indexed_triangle_set &mesh, bool whole_copy) { return CR::question(CR::plan_refresh(p.model, p.recipe, std::vector<CR::RefreshEntry> { { mesh, { 0 }, whole_copy } }), p.recipe, {}); };
    CHECK(ask(part(38., 22.), false).ask == CR::Ask::Refuse);
    const CR::Question stays = ask(part(38., 22.), true);
    CHECK(stays.ask == CR::Ask::Stays);
    CHECK(stays.text == "a.stl_A, a.stl_B: This copy stays as it is: it was cut by its contours, and such a cut cannot be repeated. To update it, delete its pieces, add the part again, and cut it again.");
    CHECK(ask(part(40.), true).ask == CR::Ask::Unchanged);
    CHECK(ask(part(40.), true).text.empty());

    // With pieces of another file that did not change: the file of this copy did, and its whole copy gets the new shape.
    p.write("other/b.stl", part(50.));
    p.cut(p.add('C', "other/b.stl", part(50.)));
    REQUIRE(p.recorded);
    const int            other = CR::root_solid(p.recipe.journal, int(p.recipe.journal.ops.size()) - 1, 0);
    const CR::RefreshPlan two  = CR::plan_refresh(p.model, p.recipe, std::vector<CR::RefreshEntry> { { part(38., 22.), { 0 }, true }, { part(50.), { other } } });
    CHECK(two.has(CR::Reason::Unchanged));
    CHECK(CR::question(two, p.recipe, {}).ask == CR::Ask::Stays);
    CHECK(CR::question(two, p.recipe, {}).text == stays.text);
}

TEST_CASE("\"Reload from disk\" knows the copies of one link under two names in the record", "[recut][reload][same_file][contour]")
{
    WithAnother p;
    p.remove('B');
    p.cut(p.two, false, SameFile::Record::Contour);
    p.recipe.journal.solids.front().file = "l_a";
    p.cut(p.one);
    REQUIRE(p.recorded);
    REQUIRE(p.recipe.journal.solids.size() == 2);
    REQUIRE(CR::write_link_file(p.model, p.links));
    std::vector<const ModelVolume *> selected;
    for (const ModelObject *o : p.model.objects)
        selected.push_back(o->volumes.front());
    const auto files = CR::files_of_reload(p.model, p.recipe.journal, p.memory, CR::find_pieces(p.recipe.journal, selected));
    REQUIRE(files.size() == 2);
    CHECK(files[0].link == "l_a");
    CHECK(files[1].link == "l_a");
    // As the program numbers the entries of one link and path.
    const auto ask = [&](int part_number) {
        std::vector<CR::RefreshEntry> entries;
        for (const CR::ReloadFile &file : files)
            entries.push_back({ part(38., 22.), { file.solids.begin(), file.solids.end() }, false, part_number });
        CR::Options options;
        options.moved_part = CR::MovedPart::KeepPlane;
        return CR::plan_refresh(p.model, p.recipe, entries, options);
    };
    CHECK(ask(-1).level == CR::Level::Refuse);
    CHECK(ask(0).level == CR::Level::Warn);
    CHECK(ask(0).pieces.size() == 2);
    CHECK(ask(0).staying.size() == 2);
}

TEST_CASE("A copy that stays is named with all of its pieces", "[recut][reload][same_file][contour]")
{
    WithAnother p;
    p.remove('B');
    p.cut(p.one);
    // Split into its two bodies, each cut across, and the halves cut again by contours.
    p.split(p.two, 0);
    const auto halves = p.cut(p.two, true);
    REQUIRE(p.recorded);
    std::vector<std::string> names;
    for (ModelObject *half : halves)
        for (ModelObject *object : p.cut(half, false, SameFile::Record::Contour))
            for (ModelVolume *volume : object->volumes) {
                names.push_back("piece" + std::to_string(names.size()));
                volume->name = names.back();
                if (object->volumes.size() == 1)
                    object->name = names.back();
            }
    REQUIRE_FALSE(p.recorded);
    REQUIRE(names.size() > 4);
    const CR::LinkResult r = p.update(part(38., 22.));
    INFO(r.message);
    REQUIRE(r.status == LinkStatus::Updated);
    REQUIRE(stays(r).size() == 1);
    INFO(stays(r).front());
    for (const std::string &name : names)
        CHECK(stays(r).front().find(name) < stays(r).front().find(": This copy"));
}

TEST_CASE("A copy whose cut plane moves with the size of the part stays, and the other copy is updated", "[recut][links][same_file][contour]")
{
    WithAnother p;
    p.remove('B');
    p.cut(p.one);
    p.cut(p.two);
    REQUIRE(p.recorded);
    p.recipe.journal.ops.back().anchor = CR::Anchor::Proportional;
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(part(38., 22.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:2/2 2:0/2");
    REQUIRE(stays(r).size() == 1);
    CHECK(stays(r).front().find("its cut plane is set to move with the size of the part, which is not supported yet. To update it,") != std::string::npos);
}

TEST_CASE("Undo of an update that left a copy gives the project of before, and the next update leaves it again", "[recut][links][same_file][contour][store]")
{
    Kept p(block(40.), block(45., 18.));
    p.model.delete_object(p.x);
    ModelObject *two = p.add('2', "cad/a.stl", block(40.));
    json         data = json::parse(p.links);
    data["links"][0]["bind"]["guids"].push_back(two->volumes.front()->part_guid());
    p.links = data.dump();
    p.cut(p.one);
    REQUIRE(p.recorded);
    p.cut(two, false, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    const auto store = [&p] {
        REQUIRE(CR::save_recipe(p.model, p.recipe).ok);
        REQUIRE(CR::write_link_file(p.model, p.links));
    };
    // The undo stack belongs to the app. What it puts back is a copy of the model that keeps the ids, and the state.
    const auto back_to = [&p](const Model &model, const CR::ProjectState *state) {
        p.model = model;
        REQUIRE(CR::restore_project_state(p.model, state));
        REQUIRE(CR::load_recipe(p.model, p.recipe) == CR::LoadStatus::Loaded);
        p.links = CR::read_link_file(p.model).value();
    };
    const auto update = [&](const indexed_triangle_set &mesh) {
        const auto           was = p.volumes();
        const CR::LinkResult r   = p.update(mesh);
        INFO("status " << int(r.status) << " " << r.code << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        CHECK(p.changed(was) == "1:2/2 2:0/2");
        CHECK(stays(r).size() == 1);
        store();
    };
    store();
    const Model       before(p.model);
    const auto        state = CR::project_state(p.model);
    const auto        was   = p.volumes();
    const std::string record = CR::to_json(p.recipe.journal), links = p.links;
    update(block(38., 22.));
    const Model       after(p.model);
    const auto        next = CR::project_state(p.model);
    const auto        is   = p.volumes();
    const std::string newer = CR::to_json(p.recipe.journal);
    REQUIRE(newer != record);

    back_to(before, state.get());
    CHECK(p.volumes() == was);
    CHECK(CR::to_json(p.recipe.journal) == record);
    CHECK(p.links == links);
    SECTION("redo")
    {
        back_to(after, next.get());
        CHECK(p.volumes() == is);
        CHECK(CR::to_json(p.recipe.journal) == newer);
        update(block(37., 23.));
    }
    SECTION("another file") { update(block(37., 23.)); }
}

TEST_CASE("The bodies of one part stay at one version when one of them has a cut that cannot be repeated", "[recut][links][same_file][contour]")
{
    // The part is there once, as two parts with one body of its file each, as after a split that was not recorded.
    const auto  body = [](double z) { return box({ 60., 5., 0. }, { 80., 30., z }); };
    WithAnother p(block(40.), block(40.), part(40.));
    p.remove('B');
    p.remove('2');
    ModelVolume *second = p.one->add_volume(TriangleMesh(body(20.)));
    second->source.input_file = p.one->volumes.front()->source.input_file;
    second->name              = "a.stl";
    p.who[second->ensure_part_guid()] = '2';
    json data = json::parse(p.links);
    data["links"][0]["bind"]["guids"].push_back(second->part_guid());
    p.links = data.dump();
    const auto halves = p.cut(p.one, true);
    REQUIRE(p.recorded);
    REQUIRE(p.recipe.journal.ops.back().inputs.size() == 2);
    // Half of the first body becomes an object of its own, and is cut by contours.
    ModelObject *half = halves.front();
    REQUIRE(half->volumes.size() == 2);
    ModelObject *alone = p.model.add_object(*half);
    alone->delete_volume(1);
    half->delete_volume(0);
    p.cut(alone, false, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38., 22.) + body(22.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.code == CR::to_string(CR::Reason::ContourCut));
    CHECK(p.changed(was) == "1:0/3 2:0/1");
}

TEST_CASE("Beside a cut or split that was not recorded no copy is left, and an older one that was left is named", "[recut][links][same_file][contour]")
{
    // The notes are those of adopt_piece() and adopt_split().
    const std::string how = GENERATE(as<std::string>(), "the other copy, cut", "the other copy, split", "a third copy");
    INFO("not recorded: " << how);
    WithAnother p;
    p.remove('B');
    if (how == "the other copy, split")
        p.split(p.one, 0);
    else
        p.cut(p.one);
    if (how != "a third copy")
        p.recipe.journal.ops.back().notes.push_back(how == "the other copy, cut" ? CR::Reason::InferredCut : CR::Reason::InferredSplit);
    const auto halves = p.cut(p.two);
    REQUIRE(p.recorded);
    p.cut(halves.front(), true, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    if (how == "a third copy") {
        // An update leaves the second copy. Then a third one comes in, made from the file of today.
        auto                 was  = p.volumes();
        const auto           now  = part(38., 22.);
        const CR::LinkResult left = p.update(now);
        CHECK(left.status == LinkStatus::Updated);
        CHECK(p.changed(was) == "1:2/2 2:0/3");
        p.write("cad/a.stl", now);
        ModelObject *third = p.add('3', "cad/a.stl", now);
        json         data  = json::parse(p.links);
        data["links"][0]["bind"]["guids"].push_back(third->volumes.front()->part_guid());
        p.links = data.dump();
        p.cut(third);
        REQUIRE(p.recorded);
        p.recipe.journal.ops.back().notes.push_back(CR::Reason::InferredCut);
        REQUIRE(p.recipe.journal.solids.size() == 1);
        // The same file: the second copy is still old, with both of its halves, and that is said.
        was                       = p.volumes();
        const CR::LinkResult same = p.update(now);
        INFO("status " << int(same.status) << " " << same.code << " " << same.message);
        CHECK(same.status == LinkStatus::Unchanged);
        CHECK(p.changed(was) == "1:0/2 2:0/3 3:0/2");
        CHECK(stays(same).size() == 3); // one for each of its pieces
    }
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(part(37., 23.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.code == CR::to_string(CR::Reason::ContourCut));
    CHECK(stays(r).empty());
    CHECK(p.changed(was) == (how == "a third copy" ? "1:0/2 2:0/3 3:0/2" : "1:0/2 2:0/3"));
}

TEST_CASE("Without a copy that can be updated a cut that cannot be repeated is refused", "[recut][links][same_file][contour]")
{
    WithAnother p;
    p.remove('B');
    p.cut(p.one, false, SameFile::Record::Contour);
    p.cut(p.two, false, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(part(38., 22.));
    INFO("status " << int(r.status) << " " << r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.code == CR::to_string(CR::Reason::ContourCut));
    CHECK(stays(r).empty());
    CHECK(p.changed(was) == "1:0/2 2:0/2");
}

TEST_CASE("In an old record all pieces of a cut that cannot be repeated stay together", "[recut][links][same_file][contour]")
{
    // The second copy was cut together with another part, and the record has all pieces on the first part of that cut.
    WithAnother p;
    p.cut(p.one);
    REQUIRE(p.recorded);
    p.cut(p.join_both(), false, SameFile::Record::Contour);
    REQUIRE_FALSE(p.recorded);
    REQUIRE(p.recipe.journal.ops.back().inputs.size() == 2);
    for (CR::Output &out : p.recipe.journal.ops.back().outputs)
        out.input = 0;
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(part(38., 22.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(p.changed(was) == "1:2/2 2:0/2 B:0/2");
    CHECK(stays(r).size() == 1);
}

TEST_CASE("Pieces that could be of either copy are refused as long as one copy cannot be updated", "[recut][reload][same_file][contour]")
{
    // Two copies were cut at the same place, one of them by contours. A third one was cut across, so its pieces are known.
    const bool contour_first = GENERATE(true, false);
    INFO("the cut by contours is the first one " << contour_first);
    WithAnother p;
    p.cut(p.one, false, contour_first ? SameFile::Record::Contour : SameFile::Record::Full);
    p.cut(p.two, false, contour_first ? SameFile::Record::Full : SameFile::Record::Contour);
    p.cut(p.other, true);
    for (ModelObject *o : p.model.objects) { // as an older program saves them: without ids
        ModelVolume &v = *o->volumes.front();
        v.set_part_guid("");
        v.source.mesh_offset = Vec3d::Zero();
        v.name = o->name = "piece";
    }
    const auto live  = CR::origins_of(p.model, p.recipe.journal).live;
    const auto count = [&live](bool ambiguous) { return std::count_if(live.begin(), live.end(), [ambiguous](const CR::Live &l) { return ambiguous ? l.match.how == CR::Match::How::Ambiguous : l.match.found(); }); };
    REQUIRE(count(true) == 4);
    REQUIRE(count(false) == 2);
    const CR::RefreshPlan plan = CR::plan_refresh(p.model, p.recipe, std::vector<CR::RefreshEntry> { { part(38., 22.), { 0, 1 } } });
    CHECK(plan.level == CR::Level::Refuse);
    CHECK(plan.has(CR::Reason::PieceAmbiguous));
    CHECK(plan.staying.empty());
}

TEST_CASE("A linked part without a stored shift is cut and updated at the right place", "[recut][links][same_file][shift]")
{
    const std::string disk = GENERATE(as<std::string>(), "the same file", "a newer file", "no file");
    INFO("on the disk is " << disk);
    std::vector<BoundingBoxf3> places[2];
    for (const bool stored : { true, false }) {
        Kept p(block(40.), block(45., 18.));
        if (!stored) // as in an opened project
            p.one->volumes.front()->source.mesh_offset = Vec3d::Zero();
        else
            p.one->volumes.front()->source.mesh_offset = CR::used_bounding_box(block(40.)).center();
        if (disk == "a newer file")
            p.write("cad/a.stl", block(38., 22.));
        else if (disk == "no file")
            fs::remove(p.dir / "cad/a.stl");
        const auto halves = p.cut(p.one);
        CHECK(p.recorded);
        const CR::LinkResult r = p.update(block(38., 22.));
        INFO("a shift is stored " << stored << ", status " << int(r.status) << " " << r.code << " " << r.message);
        CHECK(r.status == LinkStatus::Updated);
        for (const ModelObject *o : halves)
            places[stored].push_back(o->instance_bounding_box(0));
    }
    REQUIRE(places[0].size() == places[1].size());
    for (size_t i = 0; i < places[0].size(); ++i) {
        INFO("piece " << i << " is from " << places[0][i].min.transpose() << " to " << places[0][i].max.transpose() << ", expected from " << places[1][i].min.transpose() << " to " << places[1][i].max.transpose());
        CHECK((places[0][i].min - places[1][i].min).norm() < 1e-3);
        CHECK((places[0][i].max - places[1][i].max).norm() < 1e-3);
    }
}

TEST_CASE("Pieces of another part do not get the shape of a link whose own part is gone", "[recut][links][same_file][gone][another]")
{
    const bool said_no = GENERATE(false, true), older = GENERATE(false, true);
    INFO("the record has a name of its own for the other file: " << said_no << ", the link was updated before: " << older);
    Kept p(block(40.), block(42.));
    if (older)
        REQUIRE(p.update(block(41.)).status == LinkStatus::Updated);
    p.cut(p.x);
    REQUIRE(p.recorded);
    if (said_no)
        p.recipe.journal.solids[0].file = "a.stl~2";
    p.remove('1');
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(p.changed(was) == "X:0/2");
    CHECK(r.status != LinkStatus::Updated);
    CHECK(json::parse(p.links)["links"][0]["bind"].value("pieces", json::array()).empty());
}

TEST_CASE("A part that only has the name does not follow a link whose pieces are gone", "[recut][links][same_file][gone][listed]")
{
    const bool cut = GENERATE(true, false); // else the link never listed an id, and only the mesh that it keeps says who it was
    INFO("the linked part was cut " << cut);
    Kept p(block(40.), block(29.));
    if (cut)
        p.cut(p.one);
    REQUIRE(p.update(block(41.)).status == LinkStatus::Updated);
    p.remove('1');
    if (!cut) {
        json data = json::parse(p.links);
        data["links"][0]["bind"]["guids"] = json::array();
        p.links = data.dump();
    }
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(44.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(p.changed(was) == "X:0/1");
    CHECK(r.status == LinkStatus::Declined);
    CHECK(r.code == CR::SameNameOtherShape);
    CHECK(r.message == "a.stl: this has the name of the file a.stl, but not the shape that the project kept for the linked part. Is it the linked part? Yes gives it the new shape.");
}

TEST_CASE("Two selected parts whose files only have one name are asked about, too", "[recut][reload][same_file][selected]")
{
    SameFile     p;
    ModelObject *a = p.add('1', "cad/a.stl", block(40.)), *b = p.add('X', "other/a.stl", block(45., 18.));
    for (ModelObject *o : { a, b })
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o == a ? block(40.) : block(45., 18.)).center();
    const auto mine = p.cut(a), theirs = p.cut(b);
    REQUIRE(p.recorded);
    REQUIRE(p.recipe.journal.solids.size() == 2);
    p.recipe.journal.solids[1].file = p.recipe.journal.solids[0].file; // as an older version recorded them
    p.settings.clear();
    p.model.set_backup_path(p.file("backup"));
    const auto files = CR::files_of_reload(p.model, p.recipe.journal, p.memory, CR::find_pieces(p.recipe.journal, { mine.front()->volumes.front(), theirs.front()->volumes.front() }));
    REQUIRE(files.size() == 1);
    CHECK(files[0].solids == std::vector<int> { 0 });
    CHECK(files[0].unsure == std::vector<int> { 1 });
}

TEST_CASE("Each recorded part goes to one file of a reload, whatever the user answers", "[recut][reload][same_file][selected][answers]")
{
    // The second part is known to come from another file than the first one. Nobody knows about the third.
    const bool   yes = GENERATE(true, false);
    INFO("the first answer: " << yes);
    SameFile     p;
    ModelObject *parts[] = { p.add('1', "cad/a.stl", block(40.)), p.add('2', "other/a.stl", block(45., 18.)), p.add('3', "project/a.stl", block(50., 16.)) };
    std::vector<const ModelVolume *> selected;
    for (ModelObject *o : parts) {
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o->volumes.front()->mesh().its).center();
        const auto pieces = p.cut(o);
        REQUIRE(p.recorded);
        if (o != parts[2])
            selected.push_back(pieces.front()->volumes.front());
    }
    CR::Journal &journal = p.recipe.journal;
    REQUIRE(journal.solids.size() == 3);
    for (CR::Solid &solid : journal.solids)
        solid.file = "a.stl";
    p.settings.clear();
    p.write("cad/a.stl", block(40.));
    p.write("other/a.stl", block(45., 18.));
    CR::remember_path(p.memory, journal, { 0 }, p.file("cad/a.stl"));
    CR::remember_path(p.memory, journal, { 1 }, p.file("other/a.stl"));
    p.model.set_backup_path(p.file("backup"));
    std::vector<std::set<int>> same;
    auto files = CR::files_of_reload(p.model, journal, p.memory, CR::find_pieces(journal, selected), same);
    REQUIRE(files.size() == 2);
    CHECK(files[0].unsure == std::vector<int> { 2 });
    CHECK(files[1].unsure.empty()); // asked about once at a time
    if (yes)
        same.push_back({ 0, 2 });
    else
        CR::name_apart(journal, files[0].unsure);
    files = CR::files_of_reload(p.model, journal, p.memory, CR::find_pieces(journal, selected), same);
    REQUIRE(files.size() == 2);
    CHECK(files[0].solids == (yes ? std::vector<int> { 0, 2 } : std::vector<int> { 0 }));
    CHECK(files[1].solids == std::vector<int> { 1 });
    CHECK(files[0].unsure.empty());
    CHECK(files[1].unsure.empty());
}

TEST_CASE("The refusal of a file with very many triangles at one edge says nothing about cuts to a part without one", "[recut][links][work][untrusted][uncut]")
{
    indexed_triangle_set fan;
    fan.vertices = { Vec3f(0.f, 0.f, 0.f), Vec3f(0.f, 0.f, 10.f) };
    for (int i = 0; i < 8000; ++i) {
        fan.vertices.emplace_back(Vec3d(20. * std::cos(2. * PI * i / 8000.), 20. * std::sin(2. * PI * i / 8000.), 5.).cast<float>());
        fan.indices.emplace_back(i % 2, 1 - i % 2, i + 2);
    }
    Kept p(block(40.), block(45., 18.));
    REQUIRE(p.update(block(41.)).status == LinkStatus::Updated);
    // The mesh that the project keeps for the link is such a file.
    const std::string entry = json::parse(p.links)["links"][0]["applied"].value("src_entry", "");
    REQUIRE(entry.find("Auxiliaries/") == 0);
    REQUIRE(CR::write_solid((fs::path(p.aux) / entry.substr(12)).string(), fan));
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(42.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.message == "a.stl has too many triangles at one edge to be taken apart.");
    CHECK(p.changed(was) == "1:0/1 X:0/1");
}

TEST_CASE("Two parts that name two files of one name are recorded apart in two cuts, also when the files are gone", "[recut][reload][same_file][gone][two_cuts]")
{
    const bool   equal = GENERATE(false, true);
    SameFile     p;
    const auto   first = block(40.), second = equal ? block(40.) : block(45., 18.);
    ModelObject *a = p.add('1', "cad/a.stl", first), *b = p.add('X', "other/a.stl", second);
    for (ModelObject *o : { a, b })
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o == a ? first : second).center();
    p.cut(a);
    REQUIRE(p.recorded);
    p.cut(b);
    REQUIRE(p.recorded);
    const CR::Journal &journal = p.recipe.journal;
    CHECK(journal.solids.at(size_t(journal.ops[0].inputs[0].solid)).file == "a.stl");
    CHECK(journal.solids.at(size_t(journal.ops[1].inputs[0].solid)).file == "a.stl~2");
}

TEST_CASE("One file that two parts of an object spell in two ways is recorded once", "[recut][reload][same_file][spelled]")
{
    // The bare name is that of a part from a saved project, whose file is found beside it. The other part was added later.
    const bool bare = GENERATE(true, false);
    INFO("the name alone: " << bare);
    SameFile p;
    p.write("project/a.stl", block(40.));
    ModelObject *a = p.add('1', "project/a.stl", block(40.)), *b = p.add('2', "project/a.stl", block(40.));
    b->volumes.front()->source.input_file = bare ? "a.stl" : (p.dir / "cad" / ".." / "project" / "a.stl").string();
    for (ModelObject *o : { a, b })
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(block(40.)).center();
    p.cut(p.join(a, b));
    REQUIRE(p.recorded);
    for (const CR::Solid &solid : p.recipe.journal.solids)
        CHECK(solid.file == "a.stl");
}

TEST_CASE("A file beside the project does not make one file of two that parts name", "[recut][reload][same_file][beside]")
{
    // "1" has a bare name, names the file beside the project, or a full path that is gone, too. That file stands in for "X".
    const std::string first = GENERATE(as<std::string> {}, "a.stl", "project/a.stl", "cad/a.stl");
    const bool        bare = first == "a.stl", together = GENERATE(true, false);
    INFO("the first one names " << first << ", one cut: " << together);
    SameFile p;
    p.write("project/a.stl", block(40.));
    ModelObject *a = p.add('1', bare ? "project/a.stl" : first, block(40.)), *x = p.add('X', "other/a.stl", block(42.));
    if (bare)
        a->volumes.front()->source.input_file = "a.stl";
    for (ModelObject *o : { a, x })
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o == a ? block(40.) : block(42.)).center();
    if (together)
        p.cut(p.join(a, x));
    else {
        p.cut(a);
        REQUIRE(p.recorded);
        p.cut(x);
    }
    REQUIRE(p.recorded);
    const CR::Journal &journal = p.recipe.journal;
    REQUIRE(journal.solids.size() == 2);
    CHECK(journal.solids[0].file != journal.solids[1].file);
}

TEST_CASE("Pieces of a part without an id do not follow a link by the name of its file", "[recut][links][same_file][no_id]")
{
    // "Reload from disk" records old pieces like this: nobody knows which part was cut.
    const bool mine_is_there = GENERATE(true, false);
    INFO("the linked part is there: " << mine_is_there);
    Kept p(block(40.), block(42.));
    p.cut(p.x);
    REQUIRE(p.recorded);
    p.recipe.journal.ops[0].inputs[0].guid = "";
    if (!mine_is_there)
        p.remove('1');
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    CHECK(p.changed(was) == (mine_is_there ? "1:1/1 X:0/2" : "X:0/2"));
    CHECK(json::parse(p.links)["links"][0]["bind"].value("pieces", json::array()).empty());
    if (mine_is_there) {
        CHECK(r.status == LinkStatus::Updated);
        const std::string said = boost::algorithm::join(r.warnings, " | ");
        INFO(said);
        CHECK(said.find("Another part named a.stl was not updated") != std::string::npos);
    } else {
        CHECK(r.status == LinkStatus::Declined);
        CHECK(r.code == CR::SameNameOtherShape); // the link keeps its mesh
    }
}

TEST_CASE("A new link takes pieces of a part without an id by the name when nothing else has it", "[recut][links][same_file][no_id][new_link]")
{
    // The link never listed an id and keeps no mesh. Its part was cut before.
    const std::string beside = GENERATE(as<std::string> {}, "nothing", "a whole part", "pieces of another part", "pieces of a.stl~2", "pieces of A.STL", "a part a.stl_1", "a renamed piece without a record", "a renamed part with a no", "it was linked before", "it keeps a mesh");
    INFO("beside them: " << beside);
    Kept p(block(40.), block(42.));
    if (beside == "it keeps a mesh")
        REQUIRE(p.update(block(41.)).status == LinkStatus::Updated);
    p.cut(p.x);
    REQUIRE(p.recorded);
    p.recipe.journal.ops[0].inputs[0].guid = "";
    if (beside == "a part a.stl_1") {
        ModelObject *split = p.add('2', "other/b.stl", block(45., 18.));
        split->name = split->volumes.front()->name = "a.stl_1";
        split->volumes.front()->source.input_file.clear();
    }
    if (beside == "a renamed piece without a record") {
        ModelObject *piece = p.add('2', "other/b.stl", block(45., 18.));
        piece->name = piece->volumes.front()->name = "lid";
        piece->volumes.front()->source.input_file = "a.stl.3mf"; // as keep_origin() writes it
    }
    if (beside == "a renamed part with a no") {
        ModelObject *other = p.add('2', "other/b.stl", block(45., 18.));
        json         data  = json::parse(p.links);
        data["links"][0]["bind"]["not_this"] = json::array({ other->volumes.front()->part_guid() });
        p.links = data.dump();
    }
    if (beside.find("pieces of") == 0) {
        p.cut(p.add('2', "other/a.stl", block(45., 18.)));
        REQUIRE(p.recorded);
        REQUIRE(p.recipe.journal.solids.size() == 2);
        p.recipe.journal.ops[1].inputs[0].guid = "";
        p.recipe.journal.solids[1].file        = beside == "pieces of another part" ? "a.stl" : beside.substr(10);
    }
    if (beside != "a whole part")
        p.remove('1');
    json data = json::parse(p.links);
    if (beside != "it was linked before")
        data["links"][0]["bind"]["guids"] = json::array();
    if (beside != "it keeps a mesh")
        data["links"][0]["applied"]["src_entry"] = nullptr;
    p.links = data.dump();
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(block(38.));
    INFO("status " << int(r.status) << " " << r.code << " " << r.message);
    if (beside == "nothing") {
        CHECK(r.status == LinkStatus::Updated);
        CHECK(p.changed(was) != "X:0/2");
        CHECK(json::parse(p.links)["links"][0]["bind"]["pieces"].size() == 2);
        return;
    }
    CHECK(r.status == LinkStatus::Declined);
    CHECK(r.code == (beside == "it keeps a mesh" ? CR::SameNameOtherShape : CR::SameName));
    CHECK(p.changed(was).find("1/") == std::string::npos);
    if (beside != "it was linked before")
        return;
    // A Yes is about all pieces of this part, and is kept.
    CHECK(r.message.find("a.stl") != std::string::npos);
    const CR::MeshReader read  = [](const std::string &) { return std::optional<indexed_triangle_set>(block(38.)); };
    const auto           plans = CR::plan_links(p.model, p.recipe, p.links, { { "l_a", p.file("new/a.stl"), "" } }, {}, read, p.aux);
    CHECK(plans[0].by_name.volumes.size() == 2);
    const bool yes = GENERATE(true, false);
    INFO("the answer: " << yes);
    REQUIRE(CR::answer_name(p.model, p.links, "l_a", plans[0].by_name, yes, p.recipe.journal));
    const CR::LinkResult after = p.update(block(38.));
    INFO("then status " << int(after.status) << " " << after.code << " " << after.message);
    CHECK(after.status == (yes ? LinkStatus::Updated : LinkStatus::NotFound));
    CHECK(after.pieces == (yes ? 2 : 0));
}

TEST_CASE("A selected part is in one of the files of a reload, also when nothing fits it", "[recut][reload][same_file][selected][none_lost]")
{
    // The first part has no path. A third one has its mesh and another path than the second one.
    SameFile     p;
    ModelObject *parts[] = { p.add('1', "cad/a.stl", block(40.)), p.add('2', "other/a.stl", block(45., 18.)), p.add('3', "project/a.stl", block(40.)) };
    std::vector<const ModelVolume *> selected;
    for (ModelObject *o : parts) {
        o->volumes.front()->source.mesh_offset = CR::used_bounding_box(o == parts[1] ? block(45., 18.) : block(40.)).center();
        const auto pieces = p.cut(o);
        REQUIRE(p.recorded);
        if (o != parts[2])
            selected.push_back(pieces.front()->volumes.front());
    }
    CR::Journal &journal = p.recipe.journal;
    REQUIRE(journal.solids.size() == 3);
    p.settings.clear();
    p.write("project/a.stl", block(40.));
    p.write("other/a.stl", block(45., 18.));
    CR::remember_path(p.memory, journal, { 1 }, p.file("other/a.stl"));
    CR::remember_path(p.memory, journal, { 2 }, p.file("project/a.stl"));
    // As an older version recorded them, with the paths that this computer knows.
    const std::vector<std::string>     known { "", p.file("other/a.stl"), p.file("project/a.stl") };
    for (CR::Solid &solid : journal.solids)
        solid.file = "a.stl";
    p.settings.clear();
    // Two solids of one mesh and one name have one key, so the third one gets a version of its own in front.
    journal.solids[2].versions.insert(journal.solids[2].versions.begin(), journal.solids[1].versions.front());
    journal.solids[2].versions.front().id += "0";
    for (int i : { 1, 2 })
        CR::remember_path(p.memory, journal, { i }, known[size_t(i)]);
    p.model.set_backup_path(p.file("backup"));
    const auto       files = CR::files_of_reload(p.model, journal, p.memory, CR::find_pieces(journal, selected));
    std::vector<int> all;
    for (const CR::ReloadFile &f : files)
        for (const std::vector<int> *of : { &f.solids, &f.unsure })
            all.insert(all.end(), of->begin(), of->end());
    std::sort(all.begin(), all.end());
    CHECK(all == std::vector<int> { 0, 1, 2 });
}

TEST_CASE("After a no about pieces the record still knows them", "[recut][links][same_file][no_id][not_this][reload]")
{
    Kept p(block(40.), block(42.));
    const auto pieces = p.cut(p.x);
    REQUIRE(p.recorded);
    p.recipe.journal.ops[0].inputs[0].guid = "";
    p.remove('1');
    const CR::MeshReader read  = [](const std::string &) { return std::optional<indexed_triangle_set>(block(38.)); };
    const auto           plans = CR::plan_links(p.model, p.recipe, p.links, { { "l_a", p.file("new/a.stl"), "" } }, {}, read, p.aux);
    REQUIRE(plans[0].by_name.volumes.size() == 2);
    REQUIRE(CR::answer_name(p.model, p.links, "l_a", plans[0].by_name, false, p.recipe.journal));
    CR::name_links(p.recipe.journal, p.links, p.aux);
    CHECK(CR::is_recorded(p.recipe.journal, *pieces[0]->volumes[0]));
    CHECK(p.update(block(38.)).status == LinkStatus::NotFound); // and it is none of the link
    // A reload gives them the new shape of their own file.
    const CR::RefreshPlan plan = CR::plan_refresh(p.model, p.recipe, { { "a.stl", block(43.) } });
    CHECK(plan.pieces.size() == 2);
}

TEST_CASE("After answers that could not be stored nothing is applied", "[recut][links][same_file][answers][store]")
{
    // The first part has the new shape already, the second one only has the name of the file. The link knows neither.
    const bool fails = GENERATE(true, false);
    INFO("the links cannot be written: " << fails);
    Kept p(block(38.), block(42.));
    json data = json::parse(p.links);
    data["links"][0]["bind"]["guids"]        = json::array();
    data["links"][0]["applied"]["src_entry"] = nullptr;
    const std::string before = data.dump(), entry = json { { "id", "l_a" }, { "mesh_file", "a.stl" }, { "applied", { { "mid", "m2" } } } }.dump();
    REQUIRE(CR::write_link_file(p.model, before));
    const CR::Recipe     known = p.recipe;
    const CR::NewIds     ids(p.model);
    std::string          links = before;
    const CR::MeshReader read  = [](const std::string &) { return std::optional<indexed_triangle_set>(block(38.)); };
    const auto           plan  = [&] { return CR::plan_links(p.model, p.recipe, links, { { "l_a", p.file("new/a.stl"), entry } }, {}, read, p.aux); };
    p.write("new/a.stl", block(38.));
    auto plans = plan();
    REQUIRE(plans[0].result.code == CR::SameName);
    REQUIRE(CR::answer_name(p.model, links, "l_a", plans[0].by_name, false, p.recipe.journal));
    plans = plan();
    REQUIRE(plans[0].result.status == LinkStatus::Unchanged);
    const fs::path file = fs::path(p.aux) / "Onshape" / "link.json", kept = fs::path(p.aux) / "Onshape" / "src" / "l_a.stl";
    const auto     size = [&kept] { return fs::exists(kept) ? fs::last_write_time(kept) : std::time_t(0); };
    const auto     was  = size();
    if (fails)
        fs::create_directories(file.string() + ".part/x");
    int                      begun = 0;
    std::set<ObjectID>       changed;
    const CR::AnswersApplied done = CR::apply_answered(p.model, p.recipe, links, known, before, ids, std::move(plans), changed, p.aux, [&] {
        ++begun;
        CHECK(CR::read_link_file(p.model).value() == before); // an undo step keeps the project as it was
        CHECK(size() == was);
    });
    REQUIRE(done.results.size() == 1);
    INFO(done.results[0].message);
    CHECK(done.refused == fails);
    CHECK(begun == int(!fails));
    CHECK(changed.empty());
    const std::string guid = p.x->volumes.front()->part_guid();
    if (fails) {
        CHECK(links == before);
        CHECK(CR::read_link_file(p.model).value() == before);
        CHECK(CR::to_json(p.recipe.journal) == CR::to_json(known.journal));
        CHECK(done.results[0].link == "l_a");
        CHECK(done.results[0].status == LinkStatus::Failed);
        CHECK(done.results[0].message == "The links of the parts could not be stored in the project. No part was changed. You will be asked again.");
    } else {
        CHECK(done.results[0].status == LinkStatus::Unchanged);
        const json bind = json::parse(links)["links"][0]["bind"];
        CHECK(bind["not_this"] == json::array({ guid }));
        CHECK(bind["guids"] == json::array({ p.one->volumes.front()->part_guid() }));
    }
}

TEST_CASE("Answers are stored with the first update that changes a part", "[recut][links][same_file][answers]")
{
    // Two links. One is updated, and a No is about a part that only has the name of the other one.
    Kept p(block(40.), block(42.));
    ModelObject *b = p.add('2', "other/b.stl", block(50.));
    p.links        = p.with_link("l_b", b, "b.stl");
    json data = json::parse(p.links);
    data["links"][0]["bind"]["guids"] = json::array();
    data["links"][0]["applied"]["src_entry"] = nullptr;
    p.links = data.dump();
    REQUIRE(CR::write_link_file(p.model, p.links));
    p.remove('1');
    const std::string    before = p.links;
    const CR::Recipe     known  = p.recipe;
    const CR::NewIds     ids(p.model);
    const CR::MeshReader read   = [](const std::string &path) { return std::optional<indexed_triangle_set>(path.find("a.stl") != std::string::npos ? block(44.) : block(55.)); };
    data["links"][0]["bind"]["not_this"] = json::array({ p.x->volumes.front()->part_guid() });
    std::string links = data.dump();
    auto        plans = CR::plan_links(p.model, p.recipe, links, { { "l_a", p.file("new/a.stl"), "" }, { "l_b", p.file("new/b.stl"), "" } }, {}, read, p.aux);
    REQUIRE(plans[0].result.status == LinkStatus::NotFound);
    REQUIRE(plans[1].result.status == LinkStatus::Updated);
    p.write("new/b.stl", block(55.));
    int                      begun = 0, started = 0;
    std::set<ObjectID>       changed;
    const CR::AnswersApplied done = CR::apply_answered(p.model, p.recipe, links, known, before, ids, std::move(plans), changed, p.aux, [&] { ++begun; }, [&](const CR::LinkPlan &) { ++started; });
    REQUIRE(done.results.size() == 2);
    CHECK_FALSE(done.refused);
    CHECK(done.results[0].link == "l_a");
    CHECK(done.results[0].status == LinkStatus::NotFound);
    CHECK(done.results[1].link == "l_b");
    CHECK(done.results[1].status == LinkStatus::Updated);
    CHECK(begun == 1);
    CHECK(started == 1);
    CHECK(changed.size() == 1);
    CHECK(links.find(p.x->volumes.front()->part_guid()) != std::string::npos); // the caller stores it with the rest
}

TEST_CASE("Whose the parts of a link are is told as an update decides it", "[recut][links][same_file][whose]")
{
    // All ways in which a link can know its part "1", beside another a.stl.
    const std::string mine = GENERATE(as<std::string> {}, "whole", "cut", "gone"), another = GENERATE(as<std::string> {}, "none", "whole", "cut", "cut, no id", "cut, no id, a.stl~2");
    const std::string lists = GENERATE(as<std::string> {}, "its id", "nothing", "a no", "only pieces of the other one");
    const bool        keeps = GENERATE(true, false);
    INFO("the part: " << mine << ", another one: " << another << ", the link lists " << lists << " and keeps a mesh: " << keeps);
    Kept p(block(40.), block(42.));
    if (mine == "cut")
        p.cut(p.one);
    if (another.find("cut") == 0) {
        p.cut(p.x);
        CR::Journal &journal = p.recipe.journal;
        if (another != "cut")
            journal.ops.back().inputs[0].guid = "";
        if (another == "cut, no id, a.stl~2")
            journal.solids[size_t(journal.ops.back().inputs[0].solid)].file = "a.stl~2";
        else
            journal.solids[size_t(journal.ops.back().inputs[0].solid)].file = "a.stl";
    }
    REQUIRE(p.recorded);
    json  data = json::parse(p.links);
    json &bind = data["links"][0]["bind"];
    if (lists != "its id")
        bind["guids"] = json::array();
    if (lists == "a no" && !p.guids('X').empty())
        bind["not_this"] = p.guids('X');
    if (lists == "only pieces of the other one")
        for (const std::string &guid : p.guids('X'))
            bind["pieces"].push_back({ { "guid", guid }, { "journal_op", 0 }, { "output", 0 } });
    if (!keeps)
        data["links"][0]["applied"]["src_entry"] = nullptr;
    p.links = data.dump();
    if (mine == "gone")
        p.remove('1');
    if (another == "none")
        p.remove('X');

    const indexed_triangle_set now   = block(38., 22.);
    const CR::MeshReader       read  = [&now](const std::string &) { return std::optional<indexed_triangle_set>(now); };
    const auto                 plans = CR::plan_links(p.model, p.recipe, p.links, { { "l_a", p.file("new/a.stl"), "" } }, { CR::WhenMoved::Stay, CR::WhenUnsure::Apply }, read, p.aux);
    std::set<ObjectID>    own, asked, other;
    std::set<int>         solids;
    std::set<std::string> own_guids;
    for (const CR::LinkPart &part : plans[0].parts) {
        const ModelVolume *v = p.model.objects[part.at.object]->volumes[part.at.volume];
        (part.verdict == CR::Verdict::Asked ? asked : part.verdict == CR::Verdict::Left ? other : own).insert(v->id());
        CHECK((part.solid >= 0) == part.at.piece);
        if (part.verdict != CR::Verdict::Asked && part.verdict != CR::Verdict::Left) {
            own_guids.insert(v->part_guid());
            if (part.solid >= 0)
                solids.insert(part.solid);
        }
    }
    CHECK(own.size() + asked.size() + other.size() == plans[0].parts.size());

    const CR::LinkResult &r    = plans[0].result;
    INFO("status " << int(r.status) << " " << r.code << " " << r.message << "; own " << own.size() << ", asked " << asked.size() << ", other " << other.size());
    const bool by_name = r.code == CR::SameName || r.code == CR::SameNameOtherShape;
    CHECK(by_name == !asked.empty());
    if (by_name) {
        for (const ObjectID &id : plans[0].by_name.volumes)
            CHECK(asked.count(id) == 1);
        return;
    }
    CHECK((r.status == LinkStatus::NotFound) == own.empty());
    if (own.empty())
        return;
    REQUIRE(r.status == LinkStatus::Updated);
    for (const ObjectID &id : plans[0].others)
        CHECK(other.count(id) == 1);
    std::set<int> planned;
    for (const CR::RefreshEntry &entry : plans[0].entries)
        planned.insert(entry.solids.begin(), entry.solids.end());
    CHECK(planned == solids);
    // What the update changes is what was told.
    const auto was = p.volumes();
    p.write("new/a.stl", now);
    std::set<ObjectID> changed;
    REQUIRE(CR::apply_links(p.model, p.recipe, p.links, plans, changed, p.aux)[0].status == LinkStatus::Updated);
    std::set<std::string> different;
    for (const auto &[guid, volume] : p.volumes())
        if (std::abs(volume - was.at(guid)) > 0.5)
            different.insert(guid);
    // The link lists all that it changed, so the next update knows them.
    const json            after = json::parse(p.links)["links"][0]["bind"];
    std::set<std::string> listed;
    for (const json &guid : after["guids"])
        listed.insert(guid.get<std::string>());
    for (const json &piece : after["pieces"])
        listed.insert(piece["guid"].get<std::string>());
    for (const std::string &guid : different) {
        CHECK(own_guids.count(guid) == 1);
        CHECK(listed.count(guid) == 1);
    }
    CHECK_FALSE(different.empty());
}
