// Several parts of one file name in a project, each step recorded as the program does it: sources_at_cut(), record_cut() or
// record_split(), carry_not_this(). The record names a file once, also when somebody said that one of the parts is another one.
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

enum class By { Plane, Contour, OtherPlace }; // OtherPlace: the pieces do not come from the plane that is recorded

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
        CR::carry_not_this(links, { result });
        for (size_t op = first; op < recipe.journal.ops.size(); ++op)
            for (const CR::Input &input : recipe.journal.ops[op].inputs)
                if (input.solid >= 0)
                    if (const auto it = used.paths.find(recipe.journal.solids[input.solid].file); it != used.paths.end())
                        CR::remember_path(memory, recipe.journal, { input.solid }, it->second);
    }
    void cut(ModelObject *object, By by = By::Plane)
    {
        CR::CutCall call;
        call.C          = plane_at(Vec3d(0., 0., 1.), rotation_to(Vec3d::UnitX()));
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        Cut             tool(object, 0, call.C, call.attributes);
        ModelObjectPtrs live;
        for (const ModelObject *r : tool.perform_with_plane())
            live.push_back(model.add_object(*r));
        if (by != By::Plane) // the pieces do not come from this plane
            call.C = plane_at(Vec3d(2., 0., 1.), rotation_to(Vec3d::UnitX()));
        call.by_contour            = by == By::Contour;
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

std::string code_of(By by) { return by == By::Contour ? std::string("contour-cut") : by == By::OtherPlace ? std::string("self-check-failed") : std::string(CR::CutWithAnother); }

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

TEST_CASE("A linked part that was cut together with another one is not updated alone", "[recut][links][same_file][not_this]")
{
    const By   by         = GENERATE(By::Plane, By::Contour, By::OtherPlace);
    const bool same_shape = GENERATE(true, false), saved_other = GENERATE(false, true), other_first = GENERATE(false, true);
    INFO("cut " << int(by) << ", same shape " << same_shape << ", the file has the other shape " << saved_other << ", the other part is first " << other_first);
    const indexed_triangle_set another = block(same_shape ? 40. : 41.);
    WithAnother                p(block(40.), another, saved_other ? another : block(40.));
    p.cut(p.one);
    p.cut(p.join_both(other_first), by);
    CHECK(p.recorded == (by == By::Plane));
    CHECK(p.one_name());
    auto           was = p.volumes();
    CR::LinkResult r   = p.update(block(38., 22.));
    INFO(r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Refused);
    CHECK(r.code == code_of(by));
    CHECK(p.changed(was) == "1:0/2 2:0/2 B:0/2");

    p.remove('B');
    was = p.volumes();
    r   = p.update(block(38., 22.));
    CHECK(r.status == (by == By::Plane ? LinkStatus::Updated : LinkStatus::Refused));
    CHECK(p.changed(was) == (by == By::Plane ? "1:2/2 2:2/2" : "1:0/2 2:0/2"));
}

TEST_CASE("Pieces of another part never get the shape of the linked one", "[recut][links][same_file][not_this]")
{
    // The other part is cut or split alone, or together with the linked one, whose pieces are deleted then.
    const std::string how   = GENERATE("plane", "contour", "split", "together");
    const bool        whole = GENERATE(true, false);
    INFO(how << ", one is whole " << whole);
    WithAnother p;
    if (!whole)
        p.cut(p.one);
    if (how == "split")
        p.split(p.other, 0);
    else if (how == "together") {
        p.cut(p.join_both());
        p.remove('2');
    } else
        p.cut(p.other, how == "contour" ? By::Contour : By::Plane);
    CHECK(p.recorded == (how != "contour"));
    const std::string  two = how == "together" ? "" : whole ? " 2:1/1" : " 2:0/1";
    const auto         was = p.volumes();
    const CR::LinkResult r = p.update(part(38., 22.));
    INFO(r.code << " " << r.message);
    CHECK(r.status == (whole ? LinkStatus::Updated : LinkStatus::Refused));
    CHECK(r.code == (whole ? std::string() : code_of(how == "contour" ? By::Contour : By::Plane)));
    CHECK(p.changed(was) == (whole ? "1:1/1" + two : "1:0/2" + two) + " B:0/2");
}

TEST_CASE("Parts of the same file name from another folder keep their shape and do not stop an update", "[recut][links][same_file][not_this]")
{
    // "X" and "Z" are another a.stl, "Y" is c.stl.
    const By          by     = GENERATE(By::Plane, By::Contour, By::OtherPlace);
    const std::string beside = GENERATE("", "Y", "Z");
    const bool        about  = GENERATE(false, true); // somebody said it of X, not of B
    INFO("cut " << int(by) << ", beside " << beside << ", about X " << about);
    WithAnother p;
    p.write("other/a.stl", part(45., 18.));
    p.write("other/c.stl", part(33., 17.));
    p.cut(p.one);
    ModelObject *x = p.add('X', "other/a.stl", part(45., 18.));
    if (about)
        p.link({ p.two }, x);
    if (!beside.empty())
        x = p.join(x, beside == "Y" ? p.add('Y', "other/c.stl", part(33., 17.)) : p.add('Z', "other/a.stl", part(45., 18.)));
    p.cut(x, by);
    CHECK(p.recorded == (by == By::Plane));
    const auto           was = p.volumes();
    const CR::LinkResult r   = p.update(part(38., 22.));
    INFO(r.code << " " << r.message);
    CHECK(r.status == LinkStatus::Updated);
    CHECK(p.changed(was) == std::string("1:2/2 2:1/1 B:") + (about ? "1/1" : "0/1") + " X:0/2" + (beside.empty() ? "" : " " + beside + ":0/2"));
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
