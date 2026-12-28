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
    const std::string filler(50 * 1024 * 1024, 'x'), stl = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl";
    std::string       settings = settings_json();
    settings.insert(settings.rfind('}'), ",\"x\":\"" + filler + "\"");
    const std::string link = "{\"schema\":\"onslicer.link/1\",\"links\":[],\"x\":\"" + filler + "\"}";
    const auto [entry, text] = GENERATE_REF(table<std::string, std::string>({ { "Metadata/layer_config_ranges.xml", "<objects><!--" + filler + "--></objects>" }, { "Metadata/project_settings.config", settings }, { "Auxiliaries/Onshape/link.json", link } }));
    const std::string project = changed_project(folder, "long.3mf", { { entry, text } }), hash = sha256(read_file(project));
    const Run         update  = run({ "update", project, "--add", stl }, folder);
    INFO(entry);
    CHECK(update.code == 1);
    CHECK(update.json.value("error", "").find("too long or nested too deeply") != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
    CHECK(run({ "inspect", project }, folder).code == 0);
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
    const std::string xml = "<a></a>", mark32(2, '\0');
    const auto        named = [&xml](const std::string &encoding) { return "<?xml version=\"1.0\" encoding=" + encoding + "?>\n" + xml; };
    const auto [form, text] = GENERATE_REF(table<std::string, std::string>({
        { "UTF-16, low byte first", "\xff\xfe" + wide(xml, 2, true) },
        { "UTF-16, high byte first", "\xfe\xff" + wide(xml, 2, false) },
        { "UTF-16, low byte first, no mark", wide(xml, 2, true) },
        { "UTF-16, high byte first, no mark", wide(xml, 2, false) },
        { "UTF-16 after a space", wide(" " + xml, 2, true) },
        { "UTF-32, low byte first", "\xff\xfe" + mark32 + wide(xml, 4, true) },
        { "UTF-32, high byte first", mark32 + "\xfe\xff" + wide(xml, 4, false) },
        { "UTF-32, low byte first, no mark", wide(xml, 4, true) },
        { "UTF-32, high byte first, no mark", wide(xml, 4, false) },
        { "a mark that is not known", "\x84\x31\x95\x33" + xml },
        { "UTF-16 by name", named("\"UTF-16\"") },
        { "Latin by name", named("\"ISO-8859-1\"") },
        { "a code page by name", named("'windows-1252'") },
        { "by name, after the mark of UTF-8", "\xef\xbb\xbf" + named(" = \"UTF-16\"") },
        { "no name", named("") },
    }));
    const std::string entry = GENERATE("Metadata/layer_config_ranges.xml", "Metadata/slice_info.config", "Metadata/PROCESS_settings_1");
    const Folder      folder;
    const std::string project = changed_project(folder, "p.3mf", { { entry, text } }), hash = sha256(read_file(project));
    INFO(form << "\n" << entry);
    CHECK_THROWS_WITH(check_limits(ZipReader(project)), Catch::Contains("encoding") && Catch::Contains(entry));
    const Run result = run({ "update", project, "--add", std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl" }, folder);
    CHECK(result.code == 1);
    CHECK(result.json.value("error", "").find("encoding") != std::string::npos);
    CHECK(sha256(read_file(project)) == hash);
}

TEST_CASE("Project data in UTF-8 is read with and without a mark", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string mark = GENERATE(as<std::string>(), "", "\xef\xbb\xbf"), xml = "<objects></objects>";
    const std::string text = GENERATE_COPY(as<std::string>(), xml, "\n" + xml, "<?xml version=\"1.0\"?>\n" + xml, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" + xml, "<?xml version='1.0' encoding = 'utf-8' ?>" + xml);
    INFO(mark.size() << "\n" << text);
    // A picture and a text have an encoding of their own.
    const std::string project = changed_project(folder, "p.3mf", { { "Metadata/layer_config_ranges.xml", mark + text }, { "Metadata/empty.xml", mark }, { "Metadata/picture.jpg", std::string("\xff\xd8\xff\0\0", 5) }, { "Metadata/notes.txt", "\xe4" } });
    CHECK_NOTHROW(check_limits(ZipReader(project)));
    CHECK(run({ "strip", project }, folder).code == 0);
}

TEST_CASE("The parts of a project that the tool reads itself have a limit, too", "[onslicer][strip][cli]")
{
    const Folder      folder;
    const std::string deep = nested("<a>", "", "</a>", 100000), stl = std::string(ONSLICER_SAMPLE_DIR) + "/bracket.stl";
    const std::string entry   = GENERATE("Metadata/model_settings.config", "Metadata/cut_information.xml", "3D/3dmodel.model", "_rels/.rels");
    const std::string project = changed_project(folder, "own.3mf", { { entry, deep } });
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{ { "update", project, "--add", stl }, { "strip", project }, { "create", folder.file("created.3mf"), "--template", project, "--mesh", stl } }) {
        const Run result = run(args, folder);
        INFO(entry << "\n" << args.front() << "\n" << result.json.dump(1));
        CHECK(result.code == 1);
        CHECK(result.json.value("error", "").find("nested too deeply") != std::string::npos);
    }
    CHECK(run({ "inspect", project }, folder).code == 1);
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
    for (const char *broken : { "", "<", "</", "<a", "<a b=", "<a b='", "<!--", "<?", "text" })
        CHECK(is_within_xml_limits(broken));
}
