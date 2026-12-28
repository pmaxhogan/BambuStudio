// The fork's code reads projects within fixed limits: which files it opens, and how long and deep its data may be.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/Json.hpp"
#include "libslic3r/onslicer/OpenedFiles.hpp"
#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <sstream>

using namespace RecutTest;
namespace CR = Slic3r::Recut;
namespace fs = boost::filesystem;
using json   = nlohmann::json;

namespace {

struct Folder
{
    fs::path path { test_folder() };
    Folder() { fs::create_directories(path); set_temporary_dir(path.string()); }
    ~Folder() { boost::system::error_code ec; fs::remove_all(path, ec); }
    std::string file(const std::string &name) const { return (path / name).make_preferred().string(); }
    std::string write(const std::string &name, const indexed_triangle_set &its) const
    {
        fs::create_directories(fs::path(file(name)).parent_path());
        REQUIRE(CR::write_solid(file(name), its));
        return file(name);
    }
};

std::string nested(const std::string &open, const std::string &inside, const std::string &close, int depth)
{
    std::string out;
    for (int i = 0; i < depth; ++i)
        out += open;
    out += inside;
    for (int i = 0; i < depth; ++i)
        out += close;
    return out;
}

// A project as this program writes it, with a cut.
struct CutProject
{
    Folder      dir;
    Model       model;
    CR::Recipe  recipe;
    std::string aux;

    CutProject()
    {
        model.set_backup_path(dir.file("project"));
        aux = model.get_auxiliary_file_temp_path();
        ModelObject *object = model.add_object();
        ModelVolume *volume = object->add_volume(TriangleMesh(box({ 0., 0., 0. }, { 20., 20., 20. })));
        volume->source.input_file = "part.stl";
        object->add_instance();
        CR::CutCall call;
        call.C          = plane_at(Vec3d(0., 0., 1.), Transform3d::Identity());
        call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
        Cut             tool(object, 0, call.C, call.attributes);
        ModelObjectPtrs live;
        for (const ModelObject *r : tool.perform_with_plane())
            live.push_back(model.add_object(*r));
        const auto sources = CR::sources_at_cut(*object);
        REQUIRE(CR::record_cut(recipe, *object, call, live, sources.files).op == 0);
        model.delete_object(object);
        REQUIRE(CR::save_recipe(model, recipe).ok);
    }
    std::string &text() { return model.model_info->metadata_items.at(CR::MetadataKey); }
};

} // namespace

TEST_CASE("A cut does not open a file that only the project names", "[untrusted][files]")
{
    Folder                     dir;
    const indexed_triangle_set shape = box({ 5., 5., 5. }, { 25., 25., 25. });
    const std::string          elsewhere = dir.write("private/part.stl", shape), project = dir.file("shared/one.3mf");
    fs::create_directories(dir.path / "shared");

    Model        model;
    ModelVolume *volume = model.add_object()->add_volume(TriangleMesh(shape));
    volume->source.input_file = elsewhere;
    const auto sources = [&](const std::map<std::string, std::string> &known = {}) {
        return CR::sources_at_cut(*model.objects[0], [&](const std::string &file) { return CR::file_of_part(file, project, known); }, known);
    };

    // The part in the project is what the cut is recorded with.
    CHECK_FALSE(CR::was_opened(elsewhere));
    CR::CutSources out = sources();
    CHECK(out.paths.empty());
    CHECK(out.files.at("part.stl").indices.size() == shape.indices.size());
    CHECK_FALSE(CR::was_opened(elsewhere));
    CHECK(CR::sources_at_cut(*model.objects[0]).paths.empty()); // nor without anybody who finds files

    // A path that this computer remembers for the project.
    CHECK(sources({ { "part.stl", elsewhere } }).paths.at("part.stl") == elsewhere);

    // Of a path from a project the name counts, beside the project.
    const std::string beside = dir.write("shared/part.stl", shape);
    volume->source.input_file = dir.write("not opened/part.stl", shape);
    CHECK(sources().paths.at("part.stl") == beside);
    fs::remove(beside);
    CHECK(sources().paths.empty());

    // The user imports the file: the way it has always been.
    volume->source.input_file = elsewhere;
    Model::read_from_file(elsewhere, nullptr, nullptr, LoadStrategy::LoadModel);
    CHECK(CR::was_opened(elsewhere));
    CHECK(sources().paths.at("part.stl") == elsewhere);
}

TEST_CASE("Adding a link stores only a file that was opened", "[untrusted][files][links]")
{
    Folder                     dir;
    const indexed_triangle_set shape = box({ 5., 5., 5. }, { 25., 25., 25. });
    const std::string          elsewhere = dir.write("private/part.stl", shape);
    Model                      model;
    model.set_backup_path(dir.file("project"));
    const std::string aux = model.get_auxiliary_file_temp_path();
    ModelVolume *     volume = model.add_object()->add_volume(TriangleMesh(shape));
    volume->source.input_file = elsewhere;
    std::string links, error;
    const std::string entry = json { { "id", "l_1" }, { "mesh_file", "part.stl" } }.dump();
    REQUIRE(CR::set_link(model, {}, links, entry, { 0 }, "p_1", error, aux));
    CHECK(json::parse(links)["links"][0]["applied"]["src_entry"].is_null());
    CHECK_FALSE(fs::exists(fs::path(aux) / CR::LinkSources / "l_1.stl"));
    CR::note_opened(elsewhere);
    REQUIRE(CR::set_link(model, {}, links, entry, { 0 }, "p_1", error, aux));
    CHECK(json::parse(links)["links"][0]["applied"]["src_entry"] == "Auxiliaries/Onshape/src/l_1.stl");
}

TEST_CASE("A record of cuts names files, not paths", "[untrusted][files]")
{
    CutProject p;
    const auto with = [&p](const std::string &file) {
        json data = json::parse(p.text());
        data["solids"][0]["file"] = file;
        return CR::from_json(data.dump());
    };
    REQUIRE(with("part.stl"));
    CHECK(with("a..b.stl"));
    CHECK(with("Part 1:2.stl")); // a slash in a name on a Mac
    for (const char *bad : { "../private/part.stl", "..\\private\\part.stl", "sub/part.stl", "/etc/part.stl", "C:\\part.stl", "\\\\host.example\\share\\part.stl", "..", "." }) {
        INFO(bad);
        CHECK_FALSE(with(bad));
    }

    // The search does not leave the folder either.
    const std::string outside = p.dir.write("private/part.stl", box({ 0., 0., 0. }, { 20., 20., 20. })), project = p.dir.file("shared/one.3mf");
    fs::create_directories(p.dir.path / "shared" / "sub");
    REQUIRE(fs::exists(fs::path(project).parent_path() / "../private/part.stl"));
    for (const std::string bad : { std::string("../private/part.stl"), std::string("..\\private\\part.stl"), outside })
        CHECK(CR::find_source_file(project, bad).path.empty());
    p.dir.write("shared/sub/part.stl", box({ 0., 0., 0. }, { 20., 20., 20. }));
    CHECK(CR::find_source_file(project, "sub/part.stl").path.empty());
}

TEST_CASE("link.json names mesh files in one folder only", "[untrusted][files][links]")
{
    CHECK(CR::stored_mesh("Auxiliaries/Onshape/src/l_1.stl") == "Onshape/src/l_1.stl");
    for (const char *bad : { "", "l_1.stl", "Auxiliaries/Onshape/src/", "Auxiliaries/Onshape/src/..", "Auxiliaries/Onshape/src/../../x.stl", "Auxiliaries/Onshape/src/a/b.stl", "Auxiliaries/Onshape/src/a\\b.stl",
                             "Auxiliaries/Onshape/src//etc/x.stl", "Auxiliaries/Onshape/src/C:x.stl", "Auxiliaries//etc/x.stl", "Auxiliaries/C:/x.stl", "Auxiliaries/.recut/src-1.stl", "/etc/x.stl" }) {
        INFO(bad);
        CHECK(CR::stored_mesh(bad).empty());
    }
}

namespace {
// Stands for a reader that goes by the limits alone: it takes each text that gets to it.
struct GetsThrough
{
    enum class value_t { discarded };
    bool yes { false };
    explicit GetsThrough(value_t) {}
    static GetsThrough parse(const std::string &, std::nullptr_t, bool)
    {
        GetsThrough out(value_t::discarded);
        out.yes = true;
        return out;
    }
};
}

TEST_CASE("The limits of JSON hold for a text that closes more than it opened", "[untrusted][json]")
{
    const auto        passes = [](const std::string &text) { return CR::parse_json<GetsThrough>(text).yes; };
    const std::string deep   = nested("[", "", "]", CR::MaxJsonDepth + 1);
    CHECK(passes("{}"));
    CHECK(passes(nested("[", "", "]", CR::MaxJsonDepth)));
    CHECK(passes("[\"]]]]\"]")); // in a text they close nothing
    CHECK_FALSE(passes(deep));
    CHECK_FALSE(passes("{}]"));
    CHECK_FALSE(passes("}"));
    CHECK_FALSE(passes("{}" + std::string(1000, ']') + deep));
    CHECK_FALSE(passes("[]" + std::string(1000, '}') + "{}"));
}

TEST_CASE("The text of a JSON file is always one that can be read again", "[untrusted][json]")
{
    using nlohmann::json;
    CHECK(CR::json_file_text(json { { "a", 1 } }) == "{\n  \"a\": 1\n}\n");
    CHECK(CR::json_file_text(nlohmann::ordered_json::parse("{\"b\":1,\"a\":2}")) == "{\n  \"b\": 1,\n  \"a\": 2\n}\n");
    const auto bad = CR::json_file_text(json { { "a", "\xff" } }); // no UTF-8
    REQUIRE(bad);
    CHECK(CR::parse_json(*bad)["a"] == "\xEF\xBF\xBD");
    // [0,0,0] and its line end: two bytes for each number and one more, or five and four more with spaces.
    const auto zeros = [](size_t count) { return CR::json_file_text(json(std::vector<int>(count, 0))); };
    const size_t with = (CR::MaxJsonBytes - 3) / 5, without = (CR::MaxJsonBytes - 2) / 2;
    const std::optional<std::string> spaces = zeros(with), none = zeros(with + 1), last = zeros(without);
    REQUIRE(spaces);
    REQUIRE(none);
    REQUIRE(last);
    CHECK(spaces->size() > none->size());
    CHECK(std::count(none->begin(), none->end(), '\n') == 1);
    CHECK(CR::is_within_json_limits(*spaces));
    CHECK(CR::is_within_json_limits(*last));
    CHECK_FALSE(zeros(without + 1));
    json deep = 1;
    for (int i = 0; i < CR::MaxJsonDepth; ++i)
        deep = json::array({ deep });
    CHECK(CR::json_file_text(deep));
    CHECK_FALSE(CR::json_file_text(json::array({ deep })));
}

TEST_CASE("JSON that is nested without end is refused", "[untrusted][json]")
{
    CHECK(CR::parse_json(nested("[", "", "]", CR::MaxJsonDepth)).is_array());
    CHECK(CR::parse_json(nested("[", "", "]", CR::MaxJsonDepth + 1)).is_discarded());
    CHECK(CR::parse_json(nested("{\"a\":", "1", "}", CR::MaxJsonDepth + 1)).is_discarded());
    CHECK(CR::parse_json("[\"" + nested("[", "", "", 1000) + "\\\"" + nested("[", "", "", 1000) + "\"]").is_array()); // in a text it is no nesting
    CHECK(CR::parse_json("[\"\\\\\"," + nested("[", "", "]", CR::MaxJsonDepth) + "]").is_discarded());                 // the text ends at its second quote
    CHECK(CR::parse_json(nested("[],", "", "", 1000).insert(0, "[") + "1]").is_array());
    CHECK(CR::parse_json("[1").is_discarded());
    CHECK(CR::parse_json("").is_discarded());
    CHECK(CR::parse_json("[" + std::string(CR::MaxJsonBytes - 2, ' ') + "]").is_array());
    CHECK(CR::parse_json("[" + std::string(CR::MaxJsonBytes - 1, ' ') + "]").is_discarded());
    CHECK(CR::parse_json<nlohmann::ordered_json>("{\"b\":1,\"a\":2}").dump() == "{\"b\":1,\"a\":2}");

    // Everywhere a project is read. Without the limit each of these ends the program.
    const std::string deep = GENERATE(nested("[", "", "]", 200000), nested("{\"a\":", "1", "}", 200000));
    CutProject        p;
    std::string &     text = p.text();
    const size_t      at   = text.find("\"notes\":[]");
    REQUIRE(at != std::string::npos);
    text.replace(at, 10, "\"notes\":" + deep);
    CHECK_FALSE(CR::from_json(text));
    CR::Recipe recipe;
    CHECK(CR::load_recipe(p.model, recipe) == CR::LoadStatus::Unreadable);

    std::string       links = "{\"schema\":\"" + std::string(CR::LinkSchema) + "\",\"links\":[{\"id\":\"l_1\",\"mesh_file\":\"part.stl\",\"x\":" + deep + "}]}", error;
    const std::string entry = "{\"id\":\"l_1\",\"mesh_file\":\"part.stl\",\"x\":" + deep + "}";
    CHECK(CR::find_link(p.model, {}, links, "l_1").empty());
    CHECK_FALSE(CR::set_link(p.model, {}, links, "{\"id\":\"l_2\",\"mesh_file\":\"part.stl\"}", { 0 }, "p_1", error));
    std::string none;
    CHECK_FALSE(CR::set_link(p.model, {}, none, entry, { 0 }, "p_1", error));
    REQUIRE(CR::write_link_file(p.model, links));
    const auto state = CR::project_state(p.model);
    REQUIRE(state);
    CHECK(CR::restore_project_state(p.model, state.get()));
    CHECK(CR::read_link_file(p.model) == std::optional<std::string>(links));
    CHECK(CR::remove_unneeded_files(p.model) == 0); // what cannot be read may still need them
}

TEST_CASE("A file that cannot be read gives nothing, whatever the reader throws", "[untrusted]")
{
    struct Other {}; // no std::exception
    CHECK_FALSE(CR::solids_of([]() -> Model { throw std::runtime_error("no"); }));
    CHECK_FALSE(CR::solids_of([]() -> Model { throw Other(); }));
    CHECK_FALSE(CR::solids_of([] { return Model(); }));
    const auto cube = CR::solids_of([] {
        Model model;
        model.add_object()->add_volume(TriangleMesh(its_make_cube(10., 10., 10.)));
        return model;
    });
    REQUIRE(cube);
    CHECK(cube->indices.size() == 12);

    const fs::path file = fs::temp_directory_path() / fs::unique_path("onslicer-%%%%%%%%.step");
    boost::nowide::ofstream(file.string()) << "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=NO_SUCH_THING(#2);\n";
    CHECK_FALSE(CR::read_source(file.string()));
    fs::remove(file);
}

TEST_CASE("A file that ends too early or too late is not read", "[untrusted][files]")
{
    // A disk that gives an error half way looks like the end of the file. The size of the file tells the two apart.
    const auto read = [](const std::string &bytes, uintmax_t size) {
        std::istringstream from(bytes);
        return CR::read_whole(from, size);
    };
    const std::string text("ab\0\n\r\n\xff", 7);
    CHECK(read(text, 7) == std::optional<std::string>(text));
    CHECK(read("", 0) == std::optional<std::string>(""));
    CHECK_FALSE(read(text, 8));
    CHECK_FALSE(read("", 7));
    CHECK_FALSE(read(text, 6));
    CHECK_FALSE(read(text, 0));
    std::istringstream broken(text);
    broken.setstate(std::ios::badbit);
    CHECK_FALSE(CR::read_whole(broken, 7));
}

TEST_CASE("Link data that is there and cannot be opened is told from none", "[untrusted][links]")
{
    CutProject     p;
    const fs::path path     = fs::path(p.aux) / "Onshape" / "link.json";
    bool           readable = false;
    CHECK_FALSE(CR::read_link_file(p.model, &readable));
    CHECK(readable);
    REQUIRE(CR::write_link_file(p.model, std::string("{}")));
    CHECK(CR::read_link_file(p.model, &readable) == std::optional<std::string>("{}"));
    CHECK(readable);
    fs::remove(path);
    fs::create_directory(path); // cannot be opened as a file on any system
    CHECK(CR::read_link_file(p.model, &readable).value_or("").empty());
    CHECK_FALSE(readable);
    // Undo to this state leaves alone what is there then.
    const auto state = CR::project_state(p.model);
    REQUIRE(state);
    fs::remove(path);
    REQUIRE(CR::write_link_file(p.model, std::string("{ }")));
    CHECK_FALSE(CR::restore_project_state(p.model, state.get()));
    CHECK(CR::read_link_file(p.model) == std::optional<std::string>("{ }"));
}

TEST_CASE("Link data that is far too long is not read, and not lost", "[untrusted][json][links]")
{
    CutProject  p;
    std::string links = "{\"schema\":\"" + std::string(CR::LinkSchema) + "\",\"links\":[]}" + std::string(CR::MaxJsonBytes, ' ');
    REQUIRE(CR::write_link_file(p.model, links));
    bool readable = true;
    CHECK(CR::read_link_file(p.model, &readable) == std::optional<std::string>(""));
    CHECK_FALSE(readable);
    const auto state = CR::project_state(p.model);
    REQUIRE(state);
    CHECK_FALSE(CR::restore_project_state(p.model, state.get()));
    CHECK(fs::file_size(fs::path(p.aux) / "Onshape" / "link.json") == links.size());
    // Undo to a step whose links are known, and to one without any: what cannot be read is not replaced.
    CR::ProjectState good = *state;
    good.links_known      = true;
    good.links            = "{\"schema\":\"" + std::string(CR::LinkSchema) + "\",\"links\":[]}";
    CHECK_FALSE(CR::restore_project_state(p.model, &good));
    CHECK(fs::file_size(fs::path(p.aux) / "Onshape" / "link.json") == links.size());
    good.links.reset();
    CHECK_FALSE(CR::restore_project_state(p.model, &good));
    CHECK_FALSE(CR::restore_project_state(p.model, nullptr));
    REQUIRE(fs::exists(fs::path(p.aux) / "Onshape" / "link.json"));
    CHECK(fs::file_size(fs::path(p.aux) / "Onshape" / "link.json") == links.size());
}

TEST_CASE("Everything that the fork wrote can be taken out of a project", "[untrusted][own]")
{
    for (const char *own : { "Auxiliaries/Onshape/link.json", "Auxiliaries/Onshape/src/l_1.stl", "Onshape/link.json", "/Auxiliaries/.recut/src-1.stl", "auxiliaries\\ONSHAPE\\link.json", ".recut/src-1.stl" }) {
        INFO(own);
        CHECK(CR::is_own_auxiliary(own));
    }
    for (const char *other : { "", "Auxiliaries/", "Auxiliaries/Model Pictures/a.png", "Auxiliaries/Onshape.txt", "Auxiliaries/Others/Onshape/a.txt", "Onshape", "3D/3dmodel.model", "Auxiliaries/.recuts/a.stl" }) {
        INFO(other);
        CHECK_FALSE(CR::is_own_auxiliary(other));
    }
    CHECK(CR::is_own_metadata("OnslicerRecut"));
    CHECK(CR::is_own_metadata("OnslicerProjectId"));
    CHECK_FALSE(CR::is_own_metadata("Title"));
    CHECK_FALSE(CR::is_own_metadata(""));

    CutProject     p;
    const fs::path aux  = p.aux;
    const auto     put  = [&aux](const std::string &name) {
        fs::create_directories((aux / name).parent_path());
        boost::nowide::ofstream((aux / name).string()) << "x";
    };
    put("Onshape/src/l_1.stl");
    put("Onshape/a/b/later.bin");
    put("Model Pictures/a.png");
    put("Onshape.txt");
    REQUIRE(CR::write_link_file(p.model, std::string("{}")));
    p.model.model_info->metadata_items["OnslicerProjectId"] = "1";
    p.model.model_info->metadata_items["Title"]             = "mine";
    const std::string solid = "Auxiliaries/.recut/src-" + p.recipe.journal.solids[0].versions[0].id + ".stl";

    const CR::RemovedData done = CR::remove_own_data(p.model);
    CHECK(done.failed.empty());
    std::set<std::string> removed(done.removed.begin(), done.removed.end());
    CHECK(removed == std::set<std::string> { "Auxiliaries/Onshape/link.json", "Auxiliaries/Onshape/src/l_1.stl", "Auxiliaries/Onshape/a/b/later.bin", solid, "OnslicerRecut", "OnslicerProjectId" });
    CHECK(fs::exists(aux / "Model Pictures" / "a.png"));
    CHECK(fs::exists(aux / "Onshape.txt"));
    CHECK_FALSE(fs::exists(aux / "Onshape"));
    CHECK_FALSE(fs::exists(aux / ".recut"));
    CHECK(p.model.model_info->metadata_items.size() == 1);
    CHECK_FALSE(CR::project_state(p.model));
    CR::Recipe recipe;
    CHECK(CR::load_recipe(p.model, recipe) == CR::LoadStatus::NoRecipe);
    // The parts stay as they are.
    CHECK(p.model.objects.size() == 2);
    CHECK(CR::remove_own_data(p.model).removed.empty());
}
