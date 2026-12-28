// Removing everything that Onslicer wrote into a project, and projects that somebody made to do harm.
#include <catch2/catch.hpp>

#include "cli.hpp"

#include "onslicer/Files.hpp"
#include "onslicer/Inspect.hpp"
#include "onslicer/OpenProjects.hpp"
#include "onslicer/Strip.hpp"
#include "onslicer/Verify.hpp"
#include "onslicer/Xml.hpp"

#include <boost/algorithm/string.hpp>

using namespace Fixtures;

static std::string sample(const Folder &folder)
{
    const std::string out = folder.file("cut.3mf");
    write_file(out, read_file(std::string(ONSLICER_SAMPLE_DIR) + "/cut.3mf"));
    return out;
}
static bool is_ours(const std::string &name) { return boost::algorithm::icontains(name, "onshape") || boost::algorithm::icontains(name, "recut") || boost::algorithm::icontains(name, "onslicer"); }

// The project with other entries, as somebody could make it by hand.
static std::string changed_project(const Folder &folder, const std::string &name, const std::map<std::string, std::string> &entries)
{
    const std::string from = sample(folder), out = folder.file(name);
    ZipChanges        changes;
    changes.add = entries;
    rewrite_zip(ZipReader(from), out, changes);
    return out;
}

TEST_CASE("A stripped project has nothing of ours left, and all the rest", "[onslicer][strip]")
{
    const Folder      folder;
    const std::string project = sample(folder);
    const auto        before  = contents(project);
    const std::string hash    = sha256(read_file(project));
    const bool        in_place = GENERATE(true, false);
    StripOptions      options;
    if (!in_place)
        options.output = folder.file("out.3mf");

    options.dry_run = true;
    const Json plan = strip(project, options);
    CHECK(plan["status"] == "planned");
    CHECK(sha256(read_file(project)) == hash);
    options.dry_run   = false;
    const Json result = strip(project, options);
    INFO(result.dump(1));
    REQUIRE(result["status"] == "written");
    CHECK(result["level"] == "silent");
    CHECK(result["removed"] == plan["removed"]);
    CHECK(result["removed"]["entries"].size() == 3);
    CHECK(result["removed"]["metadata"] == Json::array({ "OnslicerRecut", "OnslicerProjectId" }));
    const std::string stripped = in_place ? project : options.output;
    CHECK(sha256(read_file(stripped)) == result["sha256_after"]);
    if (in_place)
        CHECK(sha256(read_file(result["backup"])) == hash);
    else {
        CHECK(result.count("backup") == 0);
        CHECK(sha256(read_file(project)) == hash);
    }

    const auto after = contents(stripped);
    size_t     same  = 0;
    for (const auto &[name, data] : after) {
        INFO(name);
        CHECK_FALSE(is_ours(name));
        CHECK_FALSE(boost::algorithm::icontains(data, "onslicer"));
        same += before.at(name) == data;
    }
    CHECK(same + 1 == after.size()); // all but the root model
    CHECK(after.size() + 3 == before.size());
    // Also not in what is no entry.
    CHECK_FALSE(boost::algorithm::contains(read_file(stripped), "Onshape"));

    const Json shown = inspect(stripped, {});
    CHECK(shown["link_data"].is_null());
    CHECK(shown["links"].empty());
    CHECK(shown["cut_record"].is_null());
    CHECK(shown["auxiliaries"].empty());
    const Loaded was(folder.file("cut.3mf") == stripped ? result["backup"].get<std::string>() : project), is(stripped);
    REQUIRE(is.model.objects.size() == was.model.objects.size());
    for (size_t o = 0; o < is.model.objects.size(); ++o)
        CHECK(is.model.objects[o]->volumes.size() == was.model.objects[o]->volumes.size());

    // Again: nothing to do. With --output there is a new file all the same, because that is what somebody shares.
    CHECK(strip(stripped, {})["status"] == "unchanged");
    StripOptions copy;
    copy.output = folder.file("copy.3mf");
    CHECK(strip(stripped, copy)["status"] == "written");
    CHECK(contents(copy.output) == after);
    CHECK_THROWS_AS(strip(stripped, copy), Error); // it is there already
}

TEST_CASE("Files of others stay, and ours go whatever they are called", "[onslicer][strip]")
{
    const Folder      folder;
    const std::string project = changed_project(folder, "p.3mf", { { "Auxiliaries/Others/onshape.txt", "a" }, { "Auxiliaries/Onshape notes.txt", "b" }, { "Onshape/other.txt", "e" }, { "Auxiliaries/ONSHAPE/later/x.bin", "c" }, { "Auxiliaries/.recut/later.json", "d" } });
    const Json result = strip(project, {});
    REQUIRE(result["status"] == "written");
    const auto after = contents(project);
    CHECK(after.count("Auxiliaries/Others/onshape.txt") == 1);
    CHECK(after.count("Auxiliaries/Onshape notes.txt") == 1);
    CHECK(after.count("Onshape/other.txt") == 1);
    CHECK(after.count("Auxiliaries/ONSHAPE/later/x.bin") == 0);
    CHECK(after.count("Auxiliaries/.recut/later.json") == 0);
    CHECK(result["removed"]["entries"].size() == 5);
}

TEST_CASE("Strip has the exit codes and the safety rules of update", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string project = sample(folder), hash = sha256(read_file(project));
    CHECK(run({ "strip", project, "--dry-run" }, folder).code == 0);
    CHECK(run({ "strip", project, "--mesh", project }, folder).code == 2);
    CHECK(run({ "strip", project, "--set", "paint=keep" }, folder).code == 2);
    CHECK(run({ "strip", folder.file("none.3mf") }, folder).code == 1);
    CHECK(run({ "strip", project, "--output", project }, folder).code == 1);

    const std::string session = folder.folder("tmp/bamboo_model/Mon_Jan_01/00_00_00#1#1");
    write_file(session + "/lock.txt", std::to_string(boost::this_process::get_id()));
    write_file(session + "/origin.txt", project);
    const Run open = run({ "strip", project }, folder);
    CHECK(open.code == 5);
    CHECK(open.json["status"] == "project-open");
    CHECK(sha256(read_file(project)) == hash);
    boost::filesystem::remove_all(session);

    // Somebody saves it in the last moment.
    StripOptions options;
    options.before_replace = [&project] { write_file(project, "saved"); };
    CHECK_THROWS_AS(strip(project, options), ProjectChangedError);
    CHECK(read_file(project) == "saved");
    write_file(project, read_file(std::string(ONSLICER_SAMPLE_DIR) + "/cut.3mf"));

    const Run done = run({ "strip", project, "--backup-dir", folder.folder("kept") }, folder);
    CHECK(done.code == 0);
    CHECK(done.json["backup"].get<std::string>().find("kept") != std::string::npos);
}

TEST_CASE("Text that is nested without end is refused and does not crash", "[onslicer][strip][cli]")
{
    const Folder folder;
    const auto   deep = [](const std::string &open, const std::string &inside, const std::string &close) {
        std::string out;
        for (int i = 0; i < 100000; ++i)
            out += open;
        out += inside;
        for (int i = 0; i < 100000; ++i)
            out += close;
        return out;
    };
    const std::string stl  = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl";
    const std::string text = GENERATE_COPY(deep("[", "", "]"), deep("{\"a\":", "1", "}"), "{\"schema\":\"onslicer.link/1\",\"links\":[],\"x\":" + deep("[", "", "]") + "}");
    const std::string project = changed_project(folder, "p.3mf", { { "Auxiliaries/Onshape/link.json", text } });
    const std::string hash    = sha256(read_file(project));
    CHECK(run({ "inspect", project }, folder).code == 0);
    const Run update = run({ "update", project, "--add", stl }, folder);
    CHECK(update.code == 1);
    CHECK(update.json["error"].get<std::string>().find("nested too deeply") != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
    // The way out.
    CHECK(run({ "strip", project }, folder).code == 0);
    CHECK(run({ "update", project, "--add", stl }, folder).json["status"] == "written");

    CHECK(parse_json("[\"" + deep("[", "", "") + "\\\"[\"]").is_array()); // in a text it is no nesting
    CHECK(parse_json("[1").is_discarded());
}

// The sample with another record of its cut.
static std::string changed_record(const Folder &folder, const std::string &name, const std::function<void(Json &)> &change)
{
    const std::string from  = sample(folder), out = folder.file(name);
    const Project     project(from);
    const std::string &text = project.root_text();
    TextEdits         edits;
    for (const XmlElement *m : project.root().all("metadata"))
        if (m->value("name") == "OnslicerRecut") {
            Json record = Json::parse(project.metadata("OnslicerRecut"));
            change(record);
            edits.replace(m->whole, "<metadata name=\"OnslicerRecut\">" + xml_escape(record.dump()) + "</metadata>");
        }
    ZipChanges changes;
    changes.replace[project.root_entry()] = edits.apply(text);
    rewrite_zip(project.zip(), out, changes);
    return out;
}

TEST_CASE("A record of a cut cannot name files outside of the project", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string part = std::string(ONSLICER_SAMPLE_DIR) + "/part.stl", sub = folder.folder("sub");
    const std::string file = GENERATE("../part.stl", "..", "..\\part.stl", "sub/../../part.stl", "absolute");
    const std::string name = file == "absolute" ? folder.file("part.stl") : file;
    const std::string project = changed_record(folder, "sub/p.3mf", [&name](Json &record) {
        REQUIRE_FALSE(record["solids"].empty());
        for (Json &solid : record["solids"])
            solid["file"] = name;
    });
    const std::string hash  = sha256(read_file(project));
    const auto        calls = [&] {
        std::vector<std::string> out;
        const std::string        mesh = folder.stl("part.stl", block({ 0, 0, 0 }, { 40, 30, 20 }));
        for (const std::vector<std::string> &args : { std::vector<std::string>{ "inspect", project }, { "update", project, "--mesh", mesh, "--when-moved", "stay", "--dry-run" }, { "update", project, "--mesh", mesh, "--when-moved", "stay" } }) {
            const Run result = run(args, folder);
            INFO(result.json.dump(1));
            if (args.front() == "inspect")
                CHECK(result.code == 0);
            else {
                CHECK(result.code == 3);
                CHECK(result.json["status"] == "refused");
                CHECK(finding(result.json, "cut-record-unreadable"));
            }
            out.push_back(result.json.dump());
        }
        return out;
    };
    // The same with a file there and without one.
    const auto without = calls();
    write_file(folder.file("part.stl"), read_file(part));
    CHECK(calls() == without);
    CHECK(sha256(read_file(project)) == hash);
    CHECK(run({ "strip", project }, folder).code == 0);
}

TEST_CASE("A record of a cut that is nested without end is refused", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string marker = "NESTED", nested(100000, '['), closed(100000, ']');
    const std::string shallow = changed_record(folder, "shallow.3mf", [&](Json &record) { record["notes"] = marker; });
    // Not by the JSON library: it calls itself for each level, too.
    const Project project(shallow);
    std::string   text = project.root_text();
    boost::algorithm::replace_all(text, "&quot;" + marker + "&quot;", nested + closed);
    REQUIRE(text.find(nested) != std::string::npos);
    const std::string deep = folder.file("deep.3mf");
    ZipChanges        changes;
    changes.replace[project.root_entry()] = text;
    rewrite_zip(project.zip(), deep, changes);
    CHECK(run({ "inspect", deep }, folder).code == 0);
    const Run update = run({ "update", deep, "--mesh", folder.stl("part.stl", block({ 0, 0, 0 }, { 40, 30, 20 })) }, folder);
    INFO(update.json.dump(1));
    CHECK(update.code == 3);
    CHECK(finding(update.json, "cut-record-unreadable"));
    CHECK(run({ "strip", deep }, folder).code == 0);
}

static std::string nested(const std::string &open, const std::string &inside, const std::string &close, int levels)
{
    std::string out;
    for (int i = 0; i < levels; ++i)
        out += open;
    out += inside;
    for (int i = 0; i < levels; ++i)
        out += close;
    return out;
}

// The sample with one entry that this many lists or elements are nested in.
static std::string nested_entry(const Folder &folder, const std::string &entry, int levels)
{
    std::string text = nested("<a>", "", "</a>", levels);
    if (!boost::algorithm::iends_with(entry, ".xml")) {
        text = nested("[", "\"1\"", "]", levels);
        if (entry.find("_settings") == std::string::npos)
            text = "{\"x\":" + text + "}";
        else {
            std::string settings = settings_json();
            text                 = settings.insert(settings.rfind('}'), ",\"x\":" + text);
        }
    }
    return changed_project(folder, "nested.3mf", { { entry, text } });
}

TEST_CASE("Project data that is nested too deeply is refused", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string entry   = GENERATE("Metadata/layer_config_ranges.xml", "Metadata/custom_gcode_per_layer.xml", "Metadata/project_settings.config", "Metadata/process_settings_1.config", "Metadata/filament_sequence.json",
                                         "Metadata/assembly_step.json", "Metadata/LAYER_config_ranges.XML");
    const int         levels  = GENERATE(100, 100000);
    const std::string project = nested_entry(folder, entry, levels), hash = sha256(read_file(project));
    const std::string stl     = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl", created = folder.file("created.3mf");
    std::vector<std::vector<std::string>> calls{ { "update", project, "--add", stl }, { "strip", project } };
    calls.push_back({ "create", created, "--template", project, "--mesh", stl });
    CHECK_THROWS_AS(LoadedProject(project), Error); // so also not in a finished file
    for (const std::vector<std::string> &args : calls) {
        const Run result = run(args, folder);
        INFO(entry << "\n" << levels << "\n" << args.front() << "\n" << result.json.dump(1));
        CHECK(result.code == 1);
        CHECK(result.json.value("error", "").find("nested too deeply") != std::string::npos);
        CHECK(result.json.value("error", "").find(entry) != std::string::npos);
    }
    CHECK(sha256(read_file(project)) == hash);
    CHECK_FALSE(boost::filesystem::exists(created));
    CHECK(run({ "inspect", project }, folder).code == 0);
}

TEST_CASE("Project data that is too long is refused", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string filler(17 * 1024 * 1024, 'x'), stl = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl";
    std::string       settings = settings_json();
    settings.insert(settings.rfind('}'), ",\"x\":\"" + filler + "\"");
    const std::string link = "{\"schema\":\"onslicer.link/1\",\"links\":[],\"x\":\"" + filler + "\"}";
    const auto [entry, text] = GENERATE_REF(table<std::string, std::string>({ { "Metadata/layer_config_ranges.xml", "<objects><!--" + filler + "--></objects>" }, { "Metadata/project_settings.config", settings }, { "Auxiliaries/Onshape/link.json", link } }));
    const std::string project = changed_project(folder, "long.3mf", { { entry, text } }), hash = sha256(read_file(project));
    const Run         update  = run({ "update", project, "--add", stl }, folder);
    INFO(entry);
    CHECK(update.code == 1);
    CHECK(update.json.value("error", "").find("too long") != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
    const Run shown = run({ "inspect", project }, folder);
    CHECK(shown.code == 0);
    CHECK(shown.json.dump().size() < 1000000); // the text is not in it
    if (entry == "Auxiliaries/Onshape/link.json")
        CHECK(shown.json["link_data"].dump().find("too long") != std::string::npos);
    if (entry == "Metadata/project_settings.config")
        CHECK(shown.json["presets"].empty());
    if (entry != "Auxiliaries/Onshape/link.json") // nothing of ours is taken from a template
        CHECK(run({ "create", folder.file("created.3mf"), "--template", project, "--mesh", stl }, folder).code == 1);
}

// Each letter in so many bytes, the letter itself first or last.
static std::string wide(const std::string &text, size_t bytes, bool first)
{
    std::string out;
    for (const char c : text) {
        std::string letter(bytes, '\0');
        letter[first ? 0 : bytes - 1] = c;
        out += letter;
    }
    return out;
}

TEST_CASE("Project data in an encoding that the tool does not read is refused", "[onslicer][strip][cli]")
{
    const std::string xml = "<a></a>", mark32(2, '\0'), named_other = "names an encoding", place = "is not at its start";
    const auto        named = [&xml](const std::string &encoding) { return "<?xml version=\"1.0\" encoding=" + encoding + "?>\n" + xml; };
    const auto        byte  = [](int at) { return "is not valid UTF-8 at byte " + std::to_string(at) + ":"; };
    const auto [text, what] = GENERATE_REF(table<std::string, std::string>({
        { "\xff\xfe" + wide(xml, 2, true), byte(0) }, // UTF-16
        { "\xfe\xff" + wide(xml, 2, false), byte(0) },
        { wide(xml, 2, true), byte(1) },
        { wide(xml, 2, false), byte(0) },
        { wide(" " + xml, 2, true), byte(1) },
        { wide(named("\"UTF-8\""), 2, true), byte(1) },
        { wide("{\"x\":[]}", 2, true), byte(1) },
        { "\xff\xfe" + wide("{\"x\":[]}", 2, true), byte(0) },
        { "\xff\xfe" + mark32 + wide(xml, 4, true), byte(0) }, // UTF-32
        { mark32 + "\xfe\xff" + wide(xml, 4, false), byte(0) },
        { wide(xml, 4, true), byte(1) },
        { wide(xml, 4, false), byte(0) },
        { "\x84\x31\x95\x33" + xml, byte(0) }, // a mark that is not known
        { "\xbb" + xml, byte(0) }, // a part of the mark of UTF-8
        { "<a b=\"\xe4\"/>", byte(6) },
        { "<?xml version=\"1.0\" encoding=\"UTF-8\"?><a b=\"\xe4\"/>", byte(44) },
        { "{\"x\":\"\xe4\"}", byte(6) },
        { "\xc0\xbc" + ("a>" + xml), byte(0) }, // forms that are longer than needed
        { "<a b=\"\xe0\x80\xbc\"/>", byte(6) },
        { "<a b=\"\xf0\x80\x80\xbc\"/>", byte(6) },
        { "<a b=\"\xed\xa0\x80\"/>", byte(6) }, // half of a pair
        { "<a b=\"\xf4\x90\x80\x80\"/>", byte(6) }, // above 10FFFF
        { "<a b=\"\xe2\x82\"/>", byte(6) },
        { "<a/>\xe2\x82", byte(4) },
        { xml + std::string(1, '\0') + xml, byte(7) },
        { named("\"UTF-16\""), named_other },
        { named("\"ISO-8859-1\""), named_other },
        { named("'windows-1252'"), named_other },
        { "\xef\xbb\xbf" + named(" = \"UTF-16\""), named_other },
        { named(""), named_other },
        { named("\"US-ASCII\""), named_other }, // it could be read, but only one name is accepted, on purpose
        { named("\"UTF8\""), named_other },
        { "<?xml version=\"encoding='UTF-8'\" encoding=\"UTF-16\"?>\n" + xml, named_other },
        { "\n" + named("\"UTF-16\""), place },
        { "\n" + named("\"UTF-8\""), place },
        { "<!-- a -->" + named("\"UTF-16\""), place },
        { "<a>" + named("\"UTF-16\"") + "</a>", place },
    }));
    const std::string entry = GENERATE("Metadata/layer_config_ranges.xml", "Metadata/slice_info.config", "Metadata/PROCESS_settings_1");
    const Folder      folder;
    const std::string project = changed_project(folder, "p.3mf", { { entry, text } }), hash = sha256(read_file(project));
    INFO(what << "\n" << entry);
    CHECK_THROWS_WITH(check_limits(ZipReader(project)), Catch::Contains(what) && Catch::Contains(entry));
    if (entry != "Metadata/layer_config_ranges.xml")
        return; // once is enough for the program
    const Run result = run({ "update", project, "--add", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, folder);
    CHECK(result.code == 1);
    CHECK(result.json.value("error", "").find(what) != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("Project data in UTF-8 is read with and without a mark", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string mark = GENERATE(as<std::string>(), "", "\xef\xbb\xbf"), xml = "<objects></objects>";
    const std::string text = GENERATE_COPY(as<std::string>(), xml, "\n" + xml, "<?xml version=\"1.0\"?>\n" + xml, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" + xml, "<?xml version='1.0' encoding = 'utf-8' ?>" + xml,
                                                  "<?xml version=\"1.0\"?><?xml-stylesheet encoding=\"UTF-16\"?>" + xml, "<objects a=\"\xc3\xa4 \xe2\x82\xac \xed\x9f\xbf \xf4\x8f\xbf\xbf\"></objects>");
    INFO(mark.size() << "\n" << text);
    // A picture and a text have an encoding of their own.
    const std::string project = changed_project(folder, "p.3mf", { { "Metadata/layer_config_ranges.xml", mark + text }, { "Metadata/empty.xml", mark }, { "Metadata/picture.jpg", std::string("\xff\xd8\xff\0\0", 5) }, { "Metadata/notes.txt", "\xe4" },
                                                                             { "Metadata/plate_settings_1.png", "\x89PNG\r\n" }, { "Metadata/plate_settings_1.gcode", "; a \xe4\n" } });
    CHECK_NOTHROW(check_limits(ZipReader(project)));
    CHECK(run({ "strip", project }, folder).code == 0);
}

TEST_CASE("Project data that is neither XML nor JSON stays as it is", "[onslicer][strip][cli]")
{
    const Folder folder;
    const auto [entry, text] = GENERATE(table<std::string, std::string>({
        { "Metadata/print_profile.config", "; settings of another program\nlayer_height = 0.2\nstart_gcode = {if a<b}G1{endif}\n" },
        { "Metadata/print_profile.config", "; the encoding is its own\nauthor = J\xe4ger\n" },
        { "Metadata/notes.json", "x{\"x\":[1]}" },
        { "Metadata/notes.txt", "</b> is not closed <a><a>" },
        { "Metadata/page.html", "<!DOCTYPE html><html><br></html>" },
    }));
    const std::string project = changed_project(folder, "p.3mf", { { entry, text } });
    INFO(entry);
    CHECK(run({ "strip", project }, folder).code == 0);
    CHECK(ZipReader(project).read(entry) == text);
    const std::string before = sha256(read_file(project));
    const Run         result = run({ "update", project, "--add", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, folder);
    INFO(result.json.dump(1));
    CHECK((result.code == 0 || result.code == 6));
    CHECK(sha256(read_file(project)) != before); // so it was really written
    CHECK(ZipReader(project).read(entry) == text);
}

TEST_CASE("The XML that the tool reads itself has nothing in front of it", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string entry = GENERATE("Metadata/model_settings.config", "Metadata/cut_information.xml", "3D/3dmodel.model", "_rels/.rels"), front = GENERATE("x", "J\xe4ger", "x<?xml version=\"1.0\" encoding=\"UTF-16\"?>");
    const ZipReader   zip(sample(folder));
    const std::string project = changed_project(folder, "p.3mf", { { entry, front + (zip.has(entry) ? zip.read(entry) : "<objects></objects>") } }), hash = sha256(read_file(project));
    INFO(entry << "\n" << front.size());
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{ { "inspect", project }, { "update", project, "--add", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, { "strip", project } }) {
        const Run         result = run(args, folder);
        const std::string error  = result.json.value("error", "");
        INFO(args.front() << "\n" << result.json.dump(1));
        CHECK(result.code == 1);
        CHECK(error.find("the project data ") == 0);
        CHECK(error.find(entry) != std::string::npos);
    }
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("The XML that the tool reads itself has one root with the right name", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string entry = GENERATE("Metadata/model_settings.config", "Metadata/cut_information.xml", "3D/3dmodel.model", "_rels/.rels"), from = sample(folder), text = ZipReader(from).read(entry);
    const auto        problem = [&](const std::string &changed) -> std::string {
        const std::string project = changed_project(folder, "p.3mf", { { entry, changed } });
        try {
            Project again(project);
        } catch (const Error &e) {
            return e.what();
        }
        return {};
    };
    const std::string plain = text.substr(text.find("?>") + 2); // a declaration can only be at the start
    REQUIRE(text.find("<?xml") == 0);
    INFO(entry);
    for (const std::string &changed : { "<x/>" + plain, "<![CDATA[any text]]>" + plain, text + "x", text + "<x/>", text + "<![CDATA[]]>", "<a></a>" + std::string() }) {
        INFO(changed.substr(0, 40) << "\n" << changed.substr(changed.size() - std::min<size_t>(changed.size(), 10)));
        const std::string error = problem(changed);
        CHECK(error.find("not well-formed") != std::string::npos);
        CHECK(error.find(entry) != std::string::npos);
    }
    for (const std::string &changed : { "\xef\xbb\xbf\r\n" + plain, "\r\n" + plain, "\xef\xbb\xbf" + text, "<!-- <x/> --><?x <x/>?>\n" + plain, text + "\r\n<!-- <x/> --><?x <x/>?>\n" }) {
        INFO(changed.substr(0, 40));
        CHECK(problem(changed).empty());
    }
}

// The form of an entry counts for a call that has to read it. The others hand it on as it is.
TEST_CASE("An entry that a call does not read can have a second root", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string entry = "Metadata/layer_config_ranges.xml", text = "<objects></objects><x/>";
    const auto        make  = [&](const std::string &name) { return make_project(folder, name, { { "block", { { "block.stl", block({ 0, 0, 0 }, { 30, 20, 10 }) } }, { place({ 60, 60, 5 }) } } }, { { entry, text }, { "Auxiliaries/Onshape/link.json", "{}" } }); };
    const std::string stripped = make("stripped.3mf"), added = make("added.3mf"), higher = make("higher.3mf"), hash = sha256(read_file(higher));
    const Run         strip = run({ "strip", stripped }, folder);
    INFO(strip.json.dump(1));
    CHECK(strip.code == 0);
    CHECK(strip.json["status"] == "written");
    CHECK(ZipReader(stripped).read(entry) == text);
    const Run add = run({ "update", added, "--add", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, folder);
    INFO(add.json.dump(1));
    CHECK(add.json["status"] == "written");
    CHECK(ZipReader(added).read(entry) == text);
    // With another height the update has to know whether the object has such settings.
    const Run update = run({ "update", higher, "--mesh", folder.stl("block.stl", block({ 0, 0, 0 }, { 30, 20, 10.5 })) }, folder);
    INFO(update.json.dump(1));
    CHECK(update.code == 1);
    CHECK(update.json.value("error", "").find("not well-formed") != std::string::npos);
    CHECK(update.json.value("error", "").find(entry) != std::string::npos);
    CHECK(sha256(read_file(higher)) == hash);
}

// Whatever a call does with such a project: nothing of it gets lost.
TEST_CASE("A project with an element in front of its data is not written", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string entry = GENERATE("Metadata/model_settings.config", "3D/3dmodel.model"), front = GENERATE("<x/>", "<![CDATA[any text]]>"), stl = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl", created = folder.file("created.3mf");
    const std::string text = ZipReader(sample(folder)).read(entry), project = changed_project(folder, "p.3mf", { { entry, front + text.substr(text.find("?>") + 2) } }), hash = sha256(read_file(project));
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{ { "update", project, "--add", stl }, { "update", project, "--mesh", stl }, { "strip", project }, { "create", created, "--template", project, "--mesh", stl } }) {
        const Run result = run(args, folder);
        INFO(entry << "\n" << front << "\n" << args.front() << " " << args[2 < args.size() ? 2 : 1] << "\n" << result.json.dump(1));
        CHECK(result.code == 1);
        CHECK(sha256(read_file(project)) == hash);
        CHECK_FALSE(boost::filesystem::exists(created));
    }
}

TEST_CASE("The parts of a project that the tool reads itself have the same limits", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string stl    = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl", created = folder.file("created.3mf");
    const auto [what, text]  = GENERATE_REF(table<std::string, std::string>({
        { "nested too deeply", nested("<a>", "", "</a>", 100000) },
        { "nested too deeply", nested("<a>", "", "</a>", 65) },
        { "too long", "<a><!--" + std::string(17 * 1024 * 1024, 'x') + "--></a>" },
        { "DOCTYPE", "<!DOCTYPE a><a/>" },
        { "encoding", "<?xml version=\"1.0\" encoding=\"UTF-16\"?><a/>" },
        { "not valid UTF-8 at byte 0", "\xff\xfe" + wide("<a/>", 2, true) },
    }));
    const std::string entry = GENERATE("Metadata/model_settings.config", "Metadata/cut_information.xml", "3D/3dmodel.model", "_rels/.rels");
    if (what == "too long" && entry == "3D/3dmodel.model")
        return; // a mesh can be very long
    const std::string project = changed_project(folder, "own.3mf", { { entry, text } }), hash = sha256(read_file(project));
    CHECK_THROWS_WITH(Project(project), Catch::Contains(what) && Catch::Contains(entry));
    std::vector<std::vector<std::string>> calls{ { "inspect", project }, { "strip", project } };
    if (what == "nested too deeply" || what == "too long") { // two are enough for the others
        calls.push_back({ "update", project, "--add", stl });
        calls.push_back({ "create", created, "--template", project, "--mesh", stl });
    }
    for (const std::vector<std::string> &args : calls) {
        const Run result = run(args, folder);
        INFO(entry << "\n" << args.front() << "\n" << result.json.dump(1));
        CHECK(result.code == 1);
        CHECK(result.json.value("error", "").find(what) != std::string::npos);
        CHECK(result.json.value("error", "").find(entry) != std::string::npos);
    }
    CHECK(sha256(read_file(project)) == hash);
    CHECK_FALSE(boost::filesystem::exists(created));
}

TEST_CASE("Attachments of the user are no project data", "[onslicer][strip][cli]")
{
    const Folder folder;
    const auto [entry, text] = GENERATE(table<std::string, std::string>({
        { "Auxiliaries/Others/network.model", "\x80\x02" },
        { "Auxiliaries/Others/notes.rels", "</a>" },
        { "Auxiliaries/Others/plain.model", "a plain text" },
        { "auxiliaries/Others/NETWORK.MODEL", "<!DOCTYPE a><a>" },
    }));
    const std::string project = changed_project(folder, "p.3mf", { { entry, text } });
    INFO(entry);
    CHECK_NOTHROW(check_limits(ZipReader(project)));
    CHECK(run({ "strip", project }, folder).code == 0);
    CHECK(ZipReader(project).read(entry) == text);
}

TEST_CASE("The models of a project have limits by their use", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string deep = nested("<a>", "", "</a>", 100), from = sample(folder);
    SECTION("the root model under another name")
    {
        const std::string rels = "<Relationships><Relationship Target=\"/3D/other.part\" Id=\"rel-1\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/></Relationships>";
        const auto [text, what] = GENERATE_REF(table<std::string, std::string>({ { deep, "nested too deeply" }, { "<a b=\"\xe4\"/>", "not valid UTF-8 at byte 6" } }));
        const std::string project = changed_project(folder, "p.3mf", { { "_rels/.rels", rels }, { "3D/other.part", text } });
        CHECK_THROWS_WITH(Project(project), Catch::Contains(what) && Catch::Contains("3D/other.part"));
        CHECK(run({ "inspect", project }, folder).code == 1);
    }
    SECTION("the model of a part, also in inspect")
    {
        const std::string entry = Project(from).objects().front().parts.front().mesh.entry;
        std::string       text  = ZipReader(from).read(entry);
        REQUIRE(text.find("<mesh>") != std::string::npos);
        const auto [more, what] = GENERATE_REF(table<std::string, std::string>({ { deep, "nested too deeply" }, { "<!-- \xe4 -->", "not valid UTF-8" }, { "", "not well-formed" } }));
        if (more.empty())
            text = GENERATE(as<std::string>(), "x", "<x/>") + text.substr(text.find("?>") + 2);
        text.insert(text.find("<mesh>") + 6, more);
        const std::string project = changed_project(folder, "p.3mf", { { entry, text } });
        const Run         result  = run({ "inspect", project }, folder);
        INFO(entry << "\n" << what);
        CHECK(result.code == 1);
        CHECK(result.json.value("error", "").find(what) != std::string::npos);
        CHECK(result.json.value("error", "").find(entry) != std::string::npos);
    }
    SECTION("the length of everything but the meshes")
    {
        const auto [element, count, what] = GENERATE_REF(table<std::string, int, std::string>({
            { "<a b=\"" + std::string(1000, 'x') + "\"/>", 17 * 1024, "too long" },
            { "<a/>", 1000000, "too many elements" }, // with the one around them there is one more than the limit
        }));
        std::string text = "<model>";
        for (int i = 0; i < count; ++i)
            text += element;
        const std::string project = changed_project(folder, "p.3mf", { { "3D/3dmodel.model", text + "</model>" } });
        INFO(what);
        CHECK_THROWS_WITH(Project(project), Catch::Contains(what) && Catch::Contains("3D/3dmodel.model"));
        CHECK(run({ "inspect", project }, folder).code == 1);
    }
}

TEST_CASE("A broken entry is named", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string entry = "3D/_rels/3dmodel.model.rels", project = changed_project(folder, "p.3mf", { { entry, "<Relationships" } }), hash = sha256(read_file(project));
    const Run         result = run({ "update", project, "--add", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, folder);
    INFO(result.json.dump(1));
    CHECK(result.code == 1);
    CHECK(result.json.value("error", "").find(entry) != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("A broken mesh is named", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string from = make_project(folder, "from.3mf", { { "o", { { "a.stl", block({ 0, 0, 0 }, { 20, 30, 10 }) }, { "b.stl", block({ 0, 0, 0 }, { 10, 10, 10 }) } }, { place({ 50, 50, 5 }) } } });
    const MeshKey     key  = Project(from).objects().front().parts.back().mesh; // the second one
    const std::string text = ZipReader(from).read(key.entry), where = ": object " + std::to_string(key.id) + " in " + key.entry;
    REQUIRE(key.id != Project(from).objects().front().parts.front().mesh.id);
    const auto [old, now, message] = GENERATE_REF(table<std::string, std::string, std::string>({
        { "<vertex ", "<vertex <vertex ", "a mesh row is broken" + where },
        { "v3=\"", "v3=\"9", "a triangle names a vertex that does not exist" + where },
        { "<object id=\"" + std::to_string(key.id) + "\"", "<object id=\"77\"", "a part has no mesh in the archive" + where },
        { "unit=\"millimeter\"", "unit=\"inch\"", "a mesh is not in millimeters: " + key.entry },
    }));
    INFO(message);
    std::string  changed = text;
    const size_t at      = text.find(old, old.compare(0, 2, "un") == 0 ? 0 : text.find("<object id=\"" + std::to_string(key.id) + "\""));
    REQUIRE(at != std::string::npos);
    changed.replace(at, old.size(), now);
    const Run result = run({ "inspect", changed_project(folder, "p.3mf", { { key.entry, changed } }) }, folder);
    CHECK(result.code == 1);
    CHECK(result.json.value("error", "") == message);
}

TEST_CASE("Brim ears without all of their values are refused", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string version = "brim_points_format_version=1\n", ear = "1.0 2.0 -5.0 5.0 0", old_ear = "1.0 2.0 -5.0 5.0";
    const auto        project = [&](const std::string &ears) { return changed_project(folder, "p.3mf", { { "Metadata/brim_ear_points.txt", ears } }); };
    const std::string mesh    = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl", part = folder.stl("part.stl", block({ 0, 0, 0 }, { 40, 30, 20 }));
    const std::vector<std::pair<std::string, int>> broken{
        { version + "object_id=1|" + ear + "\nx object_id=4|\nobject_id=02|" + ear + "\nobject_id=12|" + ear + "\n", 3 },
        { version + "object_id=1|", 2 },
        { version + "object_id=1|" + ear + " \n", 2 },
        { version + "object_id=1|" + ear + " 1.0 2.0 -5.0 5.0", 2 },
        { version + "object_id=1|" + ear + "  " + ear, 2 },
        { version + "object_id=1|" + old_ear, 2 },
        { "object_id=1|" + ear, 1 },
        { "object_id=1|" + old_ear + "\nobject_id=2|\n", 2 },
        { "brim_points_format_version=0\nobject_id=1|" + ear, 2 },
    };
    for (const auto &[ears, line] : broken) {
        const std::string path = project(ears), hash = sha256(read_file(path)), what = "has a brim ear without all of its values in line " + std::to_string(line) + ": Metadata/brim_ear_points.txt";
        INFO(ears);
        CHECK_THROWS_WITH(check_limits(ZipReader(path)), Catch::Contains(what));
        const auto refused = [&](const std::vector<std::string> &args) {
            const Run result = run(args, folder);
            CHECK(result.code == 1);
            CHECK(result.json.value("error", "").find(what) != std::string::npos);
            return result.code == 1;
        };
        // The other calls only when this one is refused.
        REQUIRE(refused({ "update", path, "--add", mesh, "--dry-run" }));
        refused({ "update", path, "--mesh", part, "--dry-run" }); // with a cut
        refused({ "update", path, "--mesh", part });
        refused({ "strip", path });
        refused({ "create", folder.file("new.3mf"), "--template", path, "--mesh", mesh });
        CHECK_FALSE(boost::filesystem::exists(folder.file("new.3mf")));
        CHECK(sha256(read_file(path)) == hash);
    }
    for (const std::string &ears : { std::string(), version, version + "object_id=1|" + ear + " " + ear + "\n", version + "object_id=1|" + ear + "\n\nno ears", "object_id=1|" + old_ear + " " + old_ear, "brim_points_format_version=0\nobject_id=1|" + old_ear }) {
        INFO(ears);
        CHECK_NOTHROW(check_limits(ZipReader(project(ears))));
    }
}

TEST_CASE("Brim ears are taken apart in one way", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string version = "brim_points_format_version=1", values = " has a brim ear without all of its values in line ", bar = " has brim ears with a second bar in line ", number = " has brim ears without the right number of an object in line ";
    const std::string mesh    = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl", part = folder.stl("part.stl", block({ 0, 0, 0 }, { 40, 30, 20 }));
    const auto        project = [&](const std::string &ears) { return changed_project(folder, "p.3mf", { { "Metadata/brim_ear_points.txt", ears } }); };
    // Their count alone would be right.
    const auto [ears, what] = GENERATE_COPY(table<std::string, std::string>({
        { version + "\nobject_id=1| 1.0 2.0 -5.0 5.0", values + "2" },
        { version + "\nobject_id=1|1.0 2.0  -5.0 5.0", values + "2" },
        { version + "\nobject_id=1|1.0 2.0 -5.0 5.0 \n", values + "2" },
        { version + "\nobject_id=1|    ", values + "2" },
        { version + "\nobject_id=1|1.0 2.0 -5.0 5.0 0|6.0 7.0 -5.0 5.0 0", bar + "2" },
        { "object_id=1||1.0 2.0 -5.0 5.0", bar + "1" },
        // An update looks for "object_id=1|".
        { version + "\nobject_id=01|1.0 2.0 -5.0 5.0 0", number + "2" },
        { version + "\nobject_id=1|1.0 2.0 -5.0 5.0 0\nobject_id= 2|1.0 2.0 -5.0 5.0 0", number + "3" },
        { "object_id=1 |1.0 2.0 -5.0 5.0", number + "1" },
        { "object_id=0|1.0 2.0 -5.0 5.0", number + "1" },
        { "object_id=|1.0 2.0 -5.0 5.0", number + "1" },
        { "object_id=1000000000|1.0 2.0 -5.0 5.0", number + "1" },
        { "id=1|1.0 2.0 -5.0 5.0", number + "1" },
        // The end of a line is no value.
        { version + "\r\nobject_id=1|1.0 2.0 -5.0 5.0 0\r\nobject_id=2|1.0 2.0 -5.0 5.0\r\n", values + "3" },
        { version + "\r\nobject_id=1|1.0 2.0 -5.0 5.0 \r\n", values + "2" },
    }));
    INFO(ears);
    const std::string path = project(ears), hash = sha256(read_file(path)), error = "the project data" + what + ": Metadata/brim_ear_points.txt";
    // The other calls only when this one is refused.
    REQUIRE_THROWS_WITH(check_limits(ZipReader(path)), Catch::Contains(error));
    for (const std::vector<std::string> &args : { std::vector<std::string>{ "update", path, "--add", mesh, "--dry-run" }, { "update", path, "--mesh", part }, { "strip", path }, { "create", folder.file("new.3mf"), "--template", path, "--mesh", mesh } }) {
        const Run result = run(args, folder);
        INFO(args.front());
        CHECK(result.code == 1);
        CHECK(result.json.value("error", "") == error);
    }
    CHECK_FALSE(boost::filesystem::exists(folder.file("new.3mf")));
    CHECK(sha256(read_file(path)) == hash);
}

TEST_CASE("Brim ears of a version that the tool does not know are refused", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string key = "brim_points_format_version=", ear = "1.0 2.0 -5.0 5.0 0", four = "1.0 2.0 -5.0 5.0", mesh = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl";
    const std::string part = folder.stl("part.stl", block({ 0, 0, 0 }, { 40, 30, 20 })), what = "has brim ears of a version other than 0 or 1: Metadata/brim_ear_points.txt";
    const auto        project = [&](const std::string &ears) { return changed_project(folder, "p.3mf", { { "Metadata/brim_ear_points.txt", ears } }); };
    for (const std::string &version : { "2", "10", "-1", "", "x", "1x", " 1", "01" }) {
        const std::string path = project(key + version + "\nobject_id=1|" + ear + " " + ear + " " + ear + " " + ear + "\n"), hash = sha256(read_file(path));
        INFO("version \"" << version << "\"");
        CHECK_THROWS_WITH(check_limits(ZipReader(path)), Catch::Contains(what));
        const auto refused = [&](const std::vector<std::string> &args) {
            const Run result = run(args, folder);
            CHECK(result.code == 1);
            CHECK(result.json.value("error", "").find(what) != std::string::npos);
            return result.code == 1;
        };
        // The other calls only when this one is refused.
        REQUIRE(refused({ "update", path, "--add", mesh, "--dry-run" }));
        refused({ "update", path, "--mesh", part });
        refused({ "strip", path });
        refused({ "create", folder.file("new.3mf"), "--template", path, "--mesh", mesh });
        CHECK(sha256(read_file(path)) == hash);
    }
    for (const std::string &ears : { key + "0\nobject_id=1|" + four, key + "1\nobject_id=1|" + ear, key + "1", "object_id=1|" + four, key + "1\r\nobject_id=1|" + ear + "\r\n\r\n", key + "0\r\nobject_id=1|" + four + "\r\n",
                                    // So it ends when an update takes out a last line without a line end.
                                    key + "1\r\nobject_id=1|" + ear + "\r", key + "1\r" }) {
        INFO(ears);
        CHECK_NOTHROW(check_limits(ZipReader(project(ears))));
    }
}

TEST_CASE("Entries that are easily overlooked have the limits, too", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string deep = nested("<a>", "", "</a>", 100), longer(17 * 1024 * 1024, ' ');
    const auto [entry, text, what] = GENERATE_REF(table<std::string, std::string, std::string>({
        { "3D/_rels/3dmodel.model.rels", deep, "nested too deeply" },
        { "3D/_rels/3dmodel.model.rels", "<?xml version=\"1.0\" encoding=\"UTF-16\"?><a/>", "encoding" },
        { "3D/_rels/3dmodel.model.rels", "<a b=\"\xe4\"/>", "not valid UTF-8 at byte 6" },
        { "3D/Objects/nobody names this.model", "<a b=\"\xe4\"/>", "not valid UTF-8 at byte 6" },
        { "Metadata/filament_sequence.json", "{\"x\":\"\xe4\"}", "not valid UTF-8 at byte 6" },
        { "Metadata/filament_sequence.json", wide("{\"x\":[]}", 2, true), "not valid UTF-8 at byte 1" },
        { "Metadata/x.json", "{\"x\":1}]", "its brackets do not match" },
        { "Metadata/x.json", "{}" + std::string(1000, ']') + std::string(1000, '['), "its brackets do not match" },
        { "3D/Objects/nobody names this.model", deep, "nested too deeply" },
        { "3D/Objects/in a mesh.model", "<model><resources><object id=\"1\"><mesh>" + deep + "</mesh></object></resources></model>", "nested too deeply" },
        { "3D\\Objects\\OTHER.MODEL", deep, "nested too deeply" },
        { "/Metadata/layer_config_ranges.xml", deep, "nested too deeply" },
        { "Metadata/x.xml", "x" + deep, "nested too deeply" },
        { "Metadata/x.xml", "<!DOCTYPE a><a/>", "DOCTYPE" },
        { "Metadata/brim_ear_points.txt", longer, "too long (17825792 bytes, the limit is 16777216)" },
        { "Metadata/notes", longer, "too long" },
        { "3D/_rels/3dmodel.model.rels", longer, "too long" },
        { "Metadata/x.xml", "<a b=1><a></a></a>", "not well-formed" },
        { "Metadata/x.xml", "</a><a></a>", "not well-formed" },
        { "Metadata/x.xml", "\x01<a></a>", "not well-formed" },
        { "Metadata/x.xml", "\xef\xbb\xbf\xef\xbb\xbf<a></a>", "not well-formed" }, // one mark is enough
        { "Metadata/x.xml", "\xbf\xef", "not valid UTF-8 at byte 0" }, // bytes of the mark, but no mark
        { "3D/_rels/3dmodel.model.rels", "x<a></a>", "not well-formed" },
        { "Metadata/layer_config_ranges.xml", "x<a></a>", "not well-formed" },
        { "3D/Objects/nobody names this.model", "x<a></a>", "not well-formed" },
        { "Metadata/PROCESS_settings_1.png", nested("[", "1", "]", 100), "nested too deeply" }, // a preset has any ending
        { "Metadata/print_setting_1.gcode", nested("[", "1", "]", 100), "nested too deeply" },
    }));
    // The writer of archives takes no name with a slash in front or a backslash. So those are put in afterwards.
    std::string plain = boost::algorithm::replace_all_copy(entry, "\\", "/");
    if (plain.front() == '/')
        plain.front() = 'x';
    const std::string project = changed_project(folder, "p.3mf", { { plain, text } });
    if (plain != entry) {
        std::string bytes = read_file(project);
        int         found = 0;
        for (size_t at = bytes.find(plain); at != std::string::npos; at = bytes.find(plain, at + 1), ++found)
            bytes.replace(at, entry.size(), entry);
        REQUIRE(found == 2); // before the content, and in the directory of the archive
        write_file(project, bytes);
    }
    INFO(entry << "\n" << what);
    CHECK_THROWS_WITH(check_limits(ZipReader(project)), Catch::Contains(what) && Catch::Contains(entry));
    const std::string hash   = sha256(read_file(project));
    const Run         result = run({ "strip", project }, folder);
    CHECK(result.code == 1);
    CHECK(result.json.value("error", "").find(what) != std::string::npos);
    CHECK((what.find("too long") == 0 || result.json.value("error", "").find("too long") == std::string::npos));
    CHECK(sha256(read_file(project)) == hash);
    const std::string created = folder.file("created.3mf");
    CHECK(run({ "create", created, "--template", project, "--mesh", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, folder).code == 1);
    CHECK_FALSE(boost::filesystem::exists(created));
}

TEST_CASE("The length of an entry is known before it is unpacked", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string entry   = GENERATE("Metadata/layer_config_ranges.xml", "Metadata/project_settings.config", "Auxiliaries/Onshape/link.json"), project = changed_project(folder, "p.3mf", { { entry, "<a>" + std::string(17 * 1024 * 1024, ' ') + "</a>" } });
    std::string       bytes   = read_file(project);
    INFO(entry);
    const size_t      content = bytes.find(entry) + entry.size();
    REQUIRE(content < bytes.size());
    for (size_t i = content + 100; i < content + 200; ++i)
        bytes[i] = '\xff';
    write_file(project, bytes);
    CHECK_THROWS_WITH(ZipReader(project).read(entry), Catch::Contains("cannot unpack"));
    if (entry != "Auxiliaries/Onshape/link.json")
        CHECK_THROWS_WITH(check_limits(ZipReader(project)), Catch::Contains("too long"));
    const Run shown  = run({ "inspect", project }, folder);
    const Run update = run({ "update", project, "--add", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, folder);
    INFO(shown.json.dump(1) << "\n" << update.json.dump(1));
    CHECK(shown.code == 0);
    CHECK(update.code == 1);
    CHECK(update.json.value("error", "").find("too long") != std::string::npos);
    CHECK(update.json.value("error", "").find(entry) != std::string::npos);
    if (entry == "Auxiliaries/Onshape/link.json")
        CHECK(run({ "strip", project }, folder).code == 0); // the way out
}

TEST_CASE("A project has a limit for the number of its entries and for all data together", "[onslicer][strip][cli]")
{
    const Folder folder;
    const auto   with_entries = [&folder](const std::string &name, int count, const std::string &text) {
        std::map<std::string, std::string> entries;
        for (int i = 0; i < count; ++i)
            entries[name + std::to_string(i)] = text;
        return changed_project(folder, "p.3mf", entries);
    };
    // The sample has some entries, too.
    const std::string sample_path = sample(folder);
    const int         all         = int(ZipReader(sample_path).names().size());
    const auto        problem     = [](const std::string &project) -> std::string {
        try {
            check_limits(ZipReader(project));
        } catch (const Error &e) {
            return e.what();
        }
        return {};
    };
    CHECK(problem(with_entries("Metadata/x", 900, "a")).empty());
    CHECK(problem(with_entries("Metadata/x", 1001, "a")).find("too many entries with data (10") != std::string::npos);
    int             data  = 0; // in the sample
    size_t          bytes = 0;
    const ZipReader in_sample(sample_path);
    for (const std::string &name : in_sample.names())
        if (boost::algorithm::ends_with(name, ".rels") || (boost::algorithm::starts_with(name, "Metadata/") && !boost::algorithm::ends_with(name, ".png") && !boost::algorithm::ends_with(name, ".gcode"))) {
            ++data;
            bytes += in_sample.size(name);
        }
    REQUIRE(data > 0);
    CHECK(problem(with_entries("Metadata/x", 1000 - data, "a")).empty());
    CHECK(problem(with_entries("Metadata/x", 1001 - data, "a")).find("too many entries with data (1001,") != std::string::npos);
    const size_t MB = 1024 * 1024;
    CHECK(problem(with_entries("Metadata/x", 1, std::string(16 * MB, ' '))).empty());
    CHECK(problem(with_entries("Metadata/x", 1, std::string(16 * MB + 1, ' '))).find("too long (16777217 bytes, ") != std::string::npos);
    const auto with_sum = [&](size_t sum) {
        std::map<std::string, std::string> entries;
        for (int i = 0; i < 4; ++i)
            entries["Metadata/x" + std::to_string(i)] = std::string(15 * MB, ' ');
        entries["Metadata/y"] = std::string(sum - 60 * MB - bytes, ' ');
        return changed_project(folder, "p.3mf", entries);
    };
    CHECK(problem(with_sum(64 * MB)).empty());
    CHECK(problem(with_sum(64 * MB + 1)).find("all project data together is too long (67108865 bytes") == 0);
    CHECK(problem(with_entries("Auxiliaries/x", 10000 - all, "a")).empty());
    const std::string many = with_entries("Auxiliaries/x", 10001 - all, "a");
    CHECK(problem(many) == "the archive has too many entries (10001, the limit is 10000)");
    CHECK_THROWS_WITH(Project(many), Catch::Contains("too many entries"));
    CHECK(run({ "inspect", many }, folder).code == 1);
    const std::string text(15 * 1024 * 1024, ' ');
    CHECK(problem(with_entries("Metadata/x", 4, text)).empty());
    const std::string longer = with_entries("Metadata/x", 5, text), hash = sha256(read_file(longer));
    CHECK(problem(longer).find("all project data together is too long (786") == 0);
    CHECK(run({ "strip", longer }, folder).code == 1);
    CHECK(sha256(read_file(longer)) == hash);
}

TEST_CASE("Parsed XML has the same limits", "[onslicer][strip]")
{
    CHECK_NOTHROW(parse_xml(nested("<a>", "", "</a>", 64)));
    CHECK_THROWS_WITH(parse_xml(nested("<a>", "", "</a>", 65)), Catch::Contains("nested too deeply") && !Catch::Contains("invalid"));
    const std::string longer = "<a><!--" + std::string(17 * 1024 * 1024, 'x') + "--></a>";
    CHECK_THROWS_WITH(parse_xml(longer), Catch::Contains("too long"));
    CHECK_THROWS_WITH(parse_xml(longer, { "mesh" }), Catch::Contains("too long")); // only the meshes can be longer
    CHECK_NOTHROW(parse_xml("<a><mesh>" + longer + "</mesh><b/></a>", { "mesh" }));
    CHECK_THROWS_WITH(parse_xml("<a><mesh>" + longer + "</mesh><b c=\"" + longer + "\"/></a>", { "mesh" }), Catch::Contains("too long"));
    CHECK_THROWS_AS(parse_xml("<a><?></a>"), Error);
    std::string many;
    for (int i = 0; i < 999999; ++i)
        many += "<b/>";
    CHECK_NOTHROW(parse_xml("<a>" + many + "</a>"));
    CHECK_THROWS_WITH(parse_xml("<a>" + many + "<b/></a>"), Catch::Contains("too many elements"));
    CHECK_NOTHROW(parse_xml("<a><mesh>" + many + "</mesh><b/></a>", { "mesh" }));
    const std::string comment = "<!--" + std::string(17 * 1024 * 1024, 'x') + "-->"; // in front of the root and behind it
    CHECK_THROWS_WITH(parse_xml(comment + "<a/>", { "mesh" }), Catch::Contains("too long"));
    CHECK_THROWS_WITH(parse_xml("<a/>" + comment, { "mesh" }), Catch::Contains("too long"));
    CHECK_THROWS_AS(parse_xml("<a/><!--"), Error);
    CHECK_THROWS_AS(parse_xml("<a/><?"), Error);
}

TEST_CASE("The levels of XML are counted without parsing it", "[onslicer][strip]")
{
    const auto levels = [](const std::string &open, const std::string &close, int count = 64) { return is_within_xml_limits(nested(open, "", close, count)); };
    CHECK(levels("<a>", "</a>"));
    CHECK_FALSE(levels("<a>", "</a>", 65));
    // What looks like an end, or like an element without content, and is none.
    for (const char *open : { "<a b=\"/>\">", "<a b='</a>'>", "<a b = '\"/>' >", "<a\">", "<a'/ >", "<a b\"='/'>", "<a><!--</a>-->", "<a><![CDATA[</a>]]>", "<a><?x </a>?>", "<a><?></a>?>", "\n<a\n>" }) {
        INFO(open);
        CHECK(levels(open, "</a>"));
        CHECK_FALSE(levels(open, "</a>", 65));
    }
    // These have no levels.
    for (const char *flat : { "<a/>", "<a b=\">\"/>", "<a></a>", "<!--<a>-->", "<a b='<a>'/>", "<a><![CDATA[<a>]]></a>" }) {
        INFO(flat);
        CHECK(levels(flat, "", 1000));
    }
    CHECK_FALSE(is_within_xml_limits("<!DOCTYPE a [<!ENTITY b '<a>'>]><a/>"));
    CHECK_FALSE(is_within_xml_limits("<a b=1>" + nested("<a>", "", "</a>", 64) + "<c d=\"1\"/></a>")); // no quote, so the end of the value is not known
    CHECK_FALSE(is_within_xml_limits("</a>" + nested("<a>", "", "</a>", 65)));
    for (const char *broken : { "", "<", "<a", "<a b=", "<a b='", "<!--", "<?", "text" })
        CHECK(is_within_xml_limits(broken));
}
