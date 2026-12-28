// What may go wrong outside of the tool: a full disk, an end at any moment, odd names, broken files.
#include "cli.hpp"

#include "onslicer/Inspect.hpp"
#include "onslicer/OpenProjects.hpp"
#include "onslicer/Strip.hpp"
#include "onslicer/Update.hpp"
#include "onslicer/Verify.hpp"

#include <boost/algorithm/string/replace.hpp>
#include <boost/process/environment.hpp>
#include <chrono>
#include <ctime>
#include <thread>
#ifdef _WIN32
#include <boost/winapi/process.hpp>
#include <boost/winapi/wait.hpp>
#else
#include <csignal>
#include <sys/resource.h>
#include <sys/stat.h>
#endif

using namespace Fixtures;
namespace fs = boost::filesystem;

static std::string make(const Folder &folder, const std::string &name, std::map<std::string, std::string> extra = {})
{
    return make_project(folder, name, { { "bracket", { { "bracket.stl", bracket() } }, { place({ 40, 40, 5 }) } }, { "block", { { "block.stl", block({ 0, 0, 0 }, { 30, 20, 10 }) } }, { place({ 120, 120, 5 }) } } }, std::move(extra));
}

static UpdateOptions longer(const Folder &folder, float arm, const std::string &name = "bracket.stl")
{
    UpdateOptions options;
    options.replacements = { { folder.stl(name, bracket(arm), "arm" + std::to_string(arm)), {} } };
    return options;
}

static std::vector<std::string> names_in(const std::string &folder)
{
    std::vector<std::string> out;
    if (fs::exists(folder))
        for (fs::directory_iterator it(folder), end; it != end; ++it)
            out.push_back(it->path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

// Changes one entry of a project by hand.
static void edit(const std::string &project, const std::string &entry, const std::function<void(std::string &)> &change)
{
    ZipChanges changes;
    {
        const ZipReader zip(project);
        std::string     text = zip.read(entry);
        change(text);
        changes.replace[entry] = text;
        rewrite_zip(zip, project + ".new", changes);
    }
    fs::rename(project + ".new", project);
}

// Changes the size of the unpacked entry in the directory of the archive only.
static void say_size(const std::string &project, const std::string &entry, unsigned size)
{
    std::string  bytes = read_file(project);
    const size_t at    = bytes.rfind(std::string("PK\x01\x02", 4), bytes.rfind(entry));
    REQUIRE(at != std::string::npos);
    for (int i = 0; i < 4; ++i)
        bytes[at + 24 + size_t(i)] = char(size >> (8 * i));
    write_file(project, bytes);
}

// The same for a size that does not fit into 4 bytes. It stands in a field behind the name then.
static void say_large_size(const std::string &project, const std::string &entry, unsigned long long size)
{
    say_size(project, entry, 0xFFFFFFFFu);
    std::string  bytes = read_file(project);
    const size_t at    = bytes.rfind(std::string("PK\x01\x02", 4), bytes.rfind(entry)), end = bytes.rfind(std::string("PK\x05\x06", 4));
    REQUIRE(end != std::string::npos);
    const auto number = [&](size_t place, int length) {
        unsigned out = 0;
        for (int i = 0; i < length; ++i)
            out |= unsigned(static_cast<unsigned char>(bytes[place + size_t(i)])) << (8 * i);
        return out;
    };
    const auto put = [&](size_t place, int length, unsigned value) {
        for (int i = 0; i < length; ++i)
            bytes[place + size_t(i)] = char(value >> (8 * i));
    };
    REQUIRE(number(at + 30, 2) == 0); // no such field yet
    std::string field("\x01\x00\x08\x00", 4);
    for (int i = 0; i < 8; ++i)
        field += char(size >> (8 * i));
    put(at + 30, 2, unsigned(field.size()));
    put(end + 12, 4, number(end + 12, 4) + unsigned(field.size())); // the length of the directory
    bytes.insert(at + 46 + number(at + 28, 2), field);
    write_file(project, bytes);
}

TEST_CASE("An empty guid names no part", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf");
    // As an app writes it that does not know the guids of parts yet.
    edit(project, "Metadata/model_settings.config", [](std::string &text) {
        for (size_t at; (at = text.find(" uuid=\"")) != std::string::npos;)
            text.erase(at, text.find('"', at + 7) + 1 - at);
    });
    const Json seen = inspect(project, {});
    for (const Json &object : seen["objects"])
        REQUIRE(object["parts"][0]["guid"] == "");
    const std::string before = read_file(project), mesh = folder.stl("bracket.stl", bracket(48));
    for (const char *option : { "--part", "--old-part" }) {
        const Run result = run({ "update", project, option, "guid:=" + mesh }, folder);
        CHECK(result.code == 2);
        CHECK(result.json["code"] == "usage");
    }
    UpdateOptions options;
    options.replacements = { { mesh, "guid:" } };
    CHECK_THROWS_WITH(update(project, options), Catch::Contains("has no part for"));
    CHECK(read_file(project) == before);

    // The way for a part without a guid.
    const Json &object = seen["objects"][0];
    const Run   result = run({ "update", project, "--dry-run", "--part", "part:" + std::to_string(object["id"].get<int>()) + "/0=" + mesh }, folder);
    INFO(result.json.dump(1));
    CHECK(result.json["status"] == "planned");
    REQUIRE(result.json["parts"].size() == 1);
    CHECK(result.json["parts"][0]["used_by"].size() == 1);
}

TEST_CASE("A name or a path can have an equals sign", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf");
    const std::string guid    = "guid:" + inspect(project, {})["objects"][0]["parts"][0]["guid"].get<std::string>();
    const std::string mesh = folder.stl("bracket.stl", bracket(48), "size=20"), old = folder.stl("bracket.stl", bracket(), "old=1");
    for (const std::string &part : { guid, std::string("bracket.stl") }) {
        const Run result = run({ "update", project, "--dry-run", "--part", part + "=" + mesh, "--old-part", part + "=" + old }, folder);
        INFO(result.json.dump(1));
        CHECK(result.json["status"] == "planned");
        CHECK(result.json["parts"][0]["old_center_from"] == "old mesh file");
    }
    const std::string odd = make_project(folder, "odd.3mf", { { "o", { { "a=b.stl", bracket() } }, { place({ 40, 40, 5 }) } } });
    CHECK(run({ "update", odd, "--dry-run", "--part", "a=b.stl=" + mesh }, folder).json["status"] == "planned");
}

#ifndef _WIN32
TEST_CASE("A backup that does not fit on the disk is not kept", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = folder.file("p.3mf"), finished = folder.file("finished"), backups = folder.file(".onslicer/backups");
    write_file(project, std::string(100000, 'a'));
    write_file(finished, "new");
    const std::string hash = sha256(read_file(project));
    // A limit for the size of a file stops a write in the middle, as a full disk does.
    struct rlimit before;
    REQUIRE(::getrlimit(RLIMIT_FSIZE, &before) == 0);
    struct rlimit small = before;
    small.rlim_cur      = 50000;
    const auto handler  = std::signal(SIGXFSZ, SIG_IGN);
    REQUIRE(::setrlimit(RLIMIT_FSIZE, &small) == 0);
    std::string error;
    try {
        replace_project(finished, project, hash, {});
    } catch (const Error &e) {
        error = e.what();
    }
    ::setrlimit(RLIMIT_FSIZE, &before);
    std::signal(SIGXFSZ, handler);
    CHECK_THAT(error, Catch::Contains("cannot write"));
    CHECK(names_in(backups).empty());
    CHECK(sha256(read_file(project)) == hash);
    CHECK(read_file(replace_project(finished, project, hash, {})) == std::string(100000, 'a'));
}
#endif

TEST_CASE("Updates that fail do not push out the backups of others", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf"), backups = folder.file(".onslicer/backups");
    REQUIRE(update(project, longer(folder, 41))["status"] == "written");
    const std::vector<std::string> good = names_in(backups);
    REQUIRE(good.size() == 1);
    UpdateOptions options  = longer(folder, 42);
    options.before_replace = [] { throw Error("no"); };
    for (int i = 0; i < 6; ++i)
        CHECK_THROWS_AS(update(project, options), Error);
    CHECK(names_in(backups) == good);
}

TEST_CASE("Projects with the same name can share a folder for backups", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string made = make(folder, "p.3mf"), a = folder.folder("a") + "/p.3mf", b = folder.folder("b") + "/p.3mf";
    fs::copy_file(made, a);
    fs::copy_file(made, b);
    const auto change = [&](const std::string &project, float arm) {
        UpdateOptions options       = longer(folder, arm);
        options.backup_folder       = folder.file("shared");
        options.policy.keep_backups = 1;
        return update(project, options)["backup"].get<std::string>();
    };
    const std::string first = change(a, 41);
    CHECK(read_file(first) == read_file(made));
    std::string last;
    for (int i = 0; i < 3; ++i)
        CHECK(fs::exists(last = change(b, float(42 + i)))); // more than one in the same second, too
    CHECK(fs::exists(first));
    CHECK(fs::exists(last));
    CHECK(names_in(folder.file("shared")).size() == 2);
}

TEST_CASE("A new project never takes the place of another file", "[onslicer][safety]")
{
    const Folder folder;
    write_file(folder.file("finished"), "new");
    write_file(folder.file("there"), "old");
    CHECK_THROWS_WITH(place_new_project(folder.file("finished"), folder.file("there")), Catch::Contains("exists already"));
    CHECK(read_file(folder.file("there")) == "old");
    place_new_project(folder.file("finished"), folder.file("new"));
    CHECK(read_file(folder.file("new")) == "new");
    CHECK_FALSE(fs::exists(folder.file("finished")));
}

TEST_CASE("A process of another user has not opened the project", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf"), session = folder.folder("tmp/bamboo_model/Mon_Jan_01/00_00_00#1#1");
#ifdef _WIN32
    write_file(session + "/lock.txt", "4"); // the system. What we may not ask is only sorted out by the last start of the PC.
    fs::last_write_time(session + "/lock.txt", std::time(nullptr) - 365 * 24 * 3600);
#else
    write_file(session + "/lock.txt", "1");
#endif
    write_file(session + "/origin.txt", project);
    CHECK(open_in(project, { folder.file("tmp") }).empty());
}

TEST_CASE("Which process a lock file belongs to", "[onslicer][safety]")
{
    const std::time_t now = 1000000, uptime = 5000, hour = 3600;
    const auto        asked   = [](std::time_t started) { return LockProcess{ true, true, started, "" }; };
    const auto        refused = [](const std::string &name) { return LockProcess{ true, false, 0, name }; };
    CHECK_FALSE(wrote_lock({}, now, now, uptime));

    CHECK(wrote_lock(asked(now - 100), now - 90, now, uptime));
    CHECK_FALSE(wrote_lock(asked(now - 80), now - 90, now, uptime)); // it got the number later
    CHECK(wrote_lock(asked(0), now - 90, now, uptime));
    CHECK(wrote_lock(asked(now - 100), std::nullopt, now, uptime));
    // The clock was set forward by an hour after the project was opened, ten minutes after the start of the computer.
    CHECK(wrote_lock(asked(now - hour - 1000), now - hour - 990, now, 1600));

    // One that does not answer. What is older than the start of the computer is not from a process that still runs.
    CHECK_FALSE(wrote_lock(refused("bambu-studio.exe"), now - uptime - 100, now, uptime));
    CHECK(wrote_lock(refused("bambu-studio.exe"), now - 90, now, uptime));
    CHECK(wrote_lock(refused("Onslicer.exe"), now - 90, now, uptime));
    CHECK(wrote_lock(refused(""), now - 90, now, uptime)); // nobody knows
    CHECK_FALSE(wrote_lock(refused("csrss.exe"), now - 90, now, uptime));
#ifdef _WIN32
    CHECK_THAT(program_name(long(boost::this_process::get_id())), Catch::Contains("onslicer_project_tests"));
    CHECK(program_name(4) == "System");
    CHECK(program_name(3).empty()); // numbers are multiples of 4
#endif
}

TEST_CASE("Files that would use up the memory are refused", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf");
    SECTION("an object that is a component of itself")
    {
        edit(project, "3D/3dmodel.model", [](std::string &text) {
            const size_t at = text.find("<components>"), id = text.rfind("<object id=\"", at) + 12;
            REQUIRE(at != std::string::npos);
            std::string all;
            for (int i = 0; i < 10; ++i)
                all += "<component objectid=\"" + text.substr(id, text.find('"', id) - id) + "\"/>";
            text.insert(at + 12, all);
        });
        CHECK_THROWS_WITH(Project(project), Catch::Contains("too many components"));
    }
    SECTION("a component with a very long path")
    {
        edit(project, "3D/3dmodel.model", [](std::string &text) {
            const size_t at = text.find("<components>");
            REQUIRE(at != std::string::npos);
            text.insert(at + 12, "<component p:path=\"/3D/" + std::string(100000, 'x') + ".model\" objectid=\"1\"/>");
        });
        CHECK_THROWS_WITH(Project(project), Catch::Contains("path") && Catch::Contains("too long") && Catch::Contains("3D/3dmodel.model"));
    }
    SECTION("a component in an entry that is no model")
    {
        edit(project, "3D/3dmodel.model", [](std::string &text) {
            const size_t at = text.find("<components>");
            REQUIRE(at != std::string::npos);
            text.insert(at + 12, "<component p:path=\"/3D/Objects/a.part\" objectid=\"1\"/>");
        });
        CHECK_THROWS_WITH(Project(project), Catch::Contains("is not a model") && Catch::Contains("3D/Objects/a.part"));
    }
    SECTION("models that say that they are very long")
    {
        ZipChanges changes;
        for (const char *name : { "3D/Objects/x1.model", "3D/Objects/x2.model", "3D/Objects/x3.model" })
            changes.add[name] = std::string(10000, ' ');
        rewrite_zip(ZipReader(project), folder.file("more.3mf"), changes);
        const std::string more = folder.file("more.3mf");
        CHECK_NOTHROW(Project(more));
        say_size(more, "3D/Objects/x1.model", 0x80000001u);
        CHECK_THROWS_WITH(Project(more), Catch::Contains("too long (2147483649 bytes, the limit is 2147483648)") && Catch::Contains("3D/Objects/x1.model"));
        CHECK_THROWS_WITH(check_limits(ZipReader(more)), Catch::Contains("too long (2147483649 bytes"));
        for (const char *name : { "3D/Objects/x1.model", "3D/Objects/x2.model", "3D/Objects/x3.model" })
            say_size(more, name, 0x7ffffff0u);
        CHECK_THROWS_WITH(Project(more), Catch::Contains("all models together are too long"));
    }
    SECTION("mesh files that the project keeps")
    {
        const std::string Src = "Auxiliaries/Onshape/src/", cube = read_file(folder.stl("cube.stl", block({ 0, 0, 0 }, { 30, 20, 10 })));
        const std::string kept = make(folder, "kept.3mf", { { Src + "block.stl", cube }, { Src + "x2.stl", cube }, { "Auxiliaries/ONSHAPE/src/x3.stl", cube } });
        const auto        both = [&](const std::string &what, const std::string &entry) { // for a part, and for a question about it
            CHECK_THROWS_WITH(inspect(kept, {}), Catch::Contains(what) && Catch::Contains(entry));
            CHECK_THROWS_WITH(update(kept, longer(folder, 60, "block.stl")), Catch::Contains(what) && Catch::Contains(entry));
            CHECK_NOTHROW(strip(kept, {})); // does not read them
        };
        CHECK_NOTHROW(inspect(kept, {}));
        SECTION("one that is too long")
        {
            say_size(kept, Src + "block.stl", 0x80000001u);
            both("a mesh file that the project keeps is too long (2147483649, the limit is 2147483648)", Src + "block.stl");
        }
        SECTION("all together")
        {
            for (const char *name : { "block.stl", "x2.stl" })
                say_size(kept, Src + name, 0x7ffff000u);
            CHECK_THROWS_WITH(inspect(kept, {}), Catch::Contains("damaged")); // each one and both are within the limits
            say_size(kept, "Auxiliaries/ONSHAPE/src/x3.stl", 0x7ffffff0u);
            both("the mesh files that the project keeps are too long together", Src);
        }
        SECTION("one that nobody reads and that says a size with which the sum starts again at 0")
        {
            for (const char *name : { "Auxiliaries/ONSHAPE/src/x3.stl", "Auxiliaries/Onshape/src/block.stl" })
                say_size(kept, name, 0x7ffff000u);
            const unsigned long long large = 0ull - 2 * 0x7ffff000ull;
            say_large_size(kept, Src + "x2.stl", large);
            const ZipReader zip(kept);
            REQUIRE(zip.size(Src + "x2.stl") == large);
            REQUIRE(zip.find(Src + "x2.stl") > zip.find(Src + "block.stl")); // so the others are counted before it
            const std::string what = "the mesh files that the project keeps are too long together (" + std::to_string(large);
            CHECK_THROWS_WITH(inspect(kept, {}), Catch::Contains(what) && Catch::Contains(Src));
            CHECK_THROWS_WITH(update(kept, longer(folder, 60, "block.stl")), Catch::Contains(what) && Catch::Contains(Src));
            const Project again(kept);
            for (int i = 0; i < 2; ++i) // the second look says it, too
                CHECK_THROWS_WITH(again.read_kept(Src + "block.stl"), Catch::Contains(what));
        }
    }
    SECTION("text in a mesh that is no mesh of an object")
    {
        const auto with = [&](size_t length) {
            edit(project, "3D/3dmodel.model", [&](std::string &text) {
                const size_t at = text.find(" <resources>");
                REQUIRE(at != std::string::npos);
                const std::string half = " <metadata name=\"x\"><mesh>" + std::string(length / 2, ' ') + "</mesh></metadata>\n";
                text.insert(at, half + half);
            });
            return project;
        };
        SECTION("within the limit") { CHECK(inspect(with(MaxXmlBytes - 1000), {})["metadata"].contains("x")); }
        SECTION("too long") { CHECK_THROWS_WITH(inspect(with(MaxXmlBytes), {}), Catch::Contains("the metadata is too long") && Catch::Contains("the limit is 16777216") && Catch::Contains("3D/3dmodel.model")); }
    }
    SECTION("an entry that says that it is much larger than it can be")
    {
        say_size(project, "3D/3dmodel.model", 0x7ffffff0u); // within the limit for a model
        CHECK_THROWS_WITH(Project(project), Catch::Contains("damaged"));
    }
}

TEST_CASE("An old entry of another length is not unpacked to compare it with the new one", "[onslicer][safety]")
{
    // The link does not name the entry, so nobody else looks at it.
    const Folder      folder;
    const std::string entry = "Auxiliaries/Onshape/src/l_a.stl", links = Json{ { "schema", "onslicer.link/1" }, { "links", { { { "id", "l_a" }, { "mesh_file", "block.stl" }, { "applied", { { "src_entry", nullptr } } } } } } }.dump();
    const std::string project = make(folder, "p.3mf", { { "Auxiliaries/Onshape/link.json", links }, { entry, "old" } });
    say_size(project, entry, 2000000000u); // within the limit for a mesh file
    REQUIRE_THROWS_WITH(ZipReader(project).read(entry), Catch::Contains("damaged"));
    UpdateOptions options;
    options.replacements = { { folder.stl("block.stl", block({ 0, 0, 0 }, { 30, 20, 11 })), {} } };
    for (const char *status : { "planned", "written" }) {
        options.dry_run = status == std::string("planned");
        Json result;
        CHECK_NOTHROW(result = update(project, options));
        INFO(result.dump(1));
        CHECK(result.value("status", "") == status);
    }
    CHECK(ZipReader(project).read(entry) == read_file(options.replacements.front().mesh_file));
}

static std::string repeated(const std::string &text, int count)
{
    std::string out;
    for (int i = 0; i < count; ++i)
        out += text;
    return out;
}

TEST_CASE("What a project multiplies has limits", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf"), root = "3D/3dmodel.model", config = "Metadata/model_settings.config";
    const auto        with    = [&](const std::string &objects, const std::string &items, const std::string &settings = {}) {
        const std::string out = folder.file("changed.3mf");
        fs::copy_file(project, out, fs::copy_options::overwrite_existing);
        edit(out, root, [&](std::string &text) {
            const size_t build = text.find("</build>");
            REQUIRE(build != std::string::npos);
            text.insert(build, items);
            const size_t end = text.find("</resources>");
            REQUIRE(end != std::string::npos);
            text.insert(end, objects);
        });
        edit(out, config, [&](std::string &text) {
            const size_t end = text.rfind("</config>");
            REQUIRE(end != std::string::npos);
            text.insert(end, settings);
        });
        return out;
    };
    const auto object = [](int id, const std::string &component, int count) {
        return "<object id=\"" + std::to_string(id) + "\"><components>" + repeated("<component " + component + "/>", count) + "</components></object>";
    };
    const auto        item = [](int id, const std::string &more = {}) { return "<item objectid=\"" + std::to_string(id) + "\"" + more + "/>"; };
    const std::string part = "p:path=\"/3D/Objects/a.model\" objectid=\"1\"";
    SECTION("the components, also over several objects")
    {
        const std::string shared = object(9001, part, 300) + object(9002, "objectid=\"9001\"", 30) + object(9003, "objectid=\"9002\"", 1) + object(9004, "objectid=\"9002\"", 1);
        CHECK_NOTHROW(Project(with(shared, item(9003)))); // 9032 places
        CHECK_THROWS_WITH(Project(with(shared, item(9003) + item(9004))), Catch::Contains("too many components") && Catch::Contains(root));
    }
    SECTION("the copies")
    {
        const size_t others = 2; // in the project
        CHECK_NOTHROW(Project(with(object(9001, part, 1), repeated(item(9001), int(10000 - others)))));
        CHECK_THROWS_WITH(Project(with(object(9001, part, 1), repeated(item(9001), int(10001 - others)))), Catch::Contains("too many copies (10001, the limit is 10000)") && Catch::Contains(root));
    }
    SECTION("the parts of all copies")
    {
        CHECK_NOTHROW(Project(with(object(9001, part, 90), repeated(item(9001), 1000))));
        CHECK_THROWS_WITH(Project(with(object(9001, part, 101), repeated(item(9001), 1000))), Catch::Contains("the copies have too many parts") && Catch::Contains(root));
    }
    // How many of `what` the project has already.
    const auto others = [&project](const std::string &entry, const std::string &what) {
        const std::string text = ZipReader(project).read(entry);
        int               out  = 0;
        for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
            ++out;
        return out;
    };
    SECTION("the objects")
    {
        const int free = 10000 - others(root, "<object ");
        REQUIRE(free < 10000);
        CHECK_NOTHROW(Project(with(repeated("<object id=\"9001\"/>", free), {})));
        CHECK_THROWS_WITH(Project(with(repeated("<object id=\"9001\"/>", free + 1), {})), Catch::Contains("too many objects (10001, the limit is 10000)") && Catch::Contains(root));
    }
    SECTION("the levels of components")
    {
        const auto chain = [&](int levels) {
            std::string objects = object(9001, part, 1);
            for (int i = 1; i < levels; ++i)
                objects += object(9001 + i, "objectid=\"" + std::to_string(9000 + i) + "\"", 1);
            return with(objects, item(9000 + levels));
        };
        CHECK(Project(chain(16)).objects().back().parts.size() == 1);
        CHECK_THROWS_WITH(Project(chain(17)), Catch::Contains("the components are nested too deeply") && Catch::Contains(root));
    }
    SECTION("the rows of the settings")
    {
        const auto [tag, before, after, most, what] = GENERATE(table<std::string, std::string, std::string, int, std::string>({
            { "<object", "", "", 10000, "too many objects" },
            { "<part", "<object id=\"9001\">", "</object>", 10000, "too many parts" },
            { "<model_instance", "<plate>", "</plate>", 10000, "too many copies" },
            { "<metadata", "<assemble>", "</assemble>", 100000, "too many rows of settings" },
        }));
        INFO(what);
        const int free = most - others(config, tag);
        REQUIRE(free < most);
        const std::string row = tag + " id=\"9001\"/>";
        CHECK_NOTHROW(Project(with({}, {}, before + repeated(row, free) + after)));
        CHECK_THROWS_WITH(Project(with({}, {}, before + repeated(row, free + 1) + after)),
                          Catch::Contains(what + " (" + std::to_string(most + 1) + ", the limit is " + std::to_string(most) + ")") && Catch::Contains(config));
    }
    SECTION("the settings of a part that is used many times")
    {
        const std::string settings = "<object id=\"9001\"><part id=\"1\" subtype=\"normal_part\"><metadata key=\"note\" value=\"" + std::string(10000, 'x') + "\"/></part></object>";
        CHECK_NOTHROW(Project(with(object(9001, part, 1000), item(9001), settings)));
        CHECK_THROWS_WITH(Project(with(object(9001, part, 2000), item(9001), settings)), Catch::Contains("the settings of the parts are too long") && Catch::Contains(config));
    }
    SECTION("the name of an object")
    {
        const auto named = [&](const std::string &name) {
            return with(object(9001, part, 1), item(9001), "<object id=\"9001\"><metadata key=\"name\" value=\"" + name + "\"/></object>");
        };
        CHECK(Project(named(std::string(1024, 'x'))).objects().back().name.size() == 1024);
        const std::string message = "the name of an object is too long (1025, the limit is 1024): " + config;
        CHECK_THROWS_WITH(Project(named(std::string(1025, 'x'))), Catch::Contains(message));
        CHECK_THROWS_WITH(Project(named(std::string(1023, 'x') + "\xc3\xa4")), Catch::Contains(message)); // one letter with 2 bytes
        const std::string path = named(std::string(1025, 'x')), hash = sha256(read_file(path)), mesh = folder.stl("new.stl", block({ 0, 0, 0 }, { 10, 10, 10 }));
        for (const std::vector<std::string> &args : { std::vector<std::string>{ "inspect", path }, { "strip", path }, { "update", path, "--add", mesh }, { "create", folder.file("new.3mf"), "--template", path, "--mesh", mesh } }) {
            const Run result = run(args, folder);
            INFO(args.front());
            CHECK(result.code == 1);
            CHECK(result.json.value("error", "").find(message) != std::string::npos);
        }
        CHECK(sha256(read_file(path)) == hash);
    }
    SECTION("the name and the uuid of a part")
    {
        const bool uuid  = GENERATE(false, true);
        const auto named = [&](const std::string &name) {
            return with(object(9001, part, 1), item(9001), "<object id=\"9001\"><part id=\"1\" subtype=\"normal_part\"" + (uuid ? " uuid=\"" + name + "\"/>" : "><metadata key=\"name\" value=\"" + name + "\"/></part>") + "</object>");
        };
        const Part longest = Project(named(std::string(1024, 'x'))).objects().back().parts.front();
        CHECK((uuid ? longest.uuid : longest.name).size() == 1024);
        const std::string message = std::string("the ") + (uuid ? "uuid" : "name") + " of a part is too long (1025, the limit is 1024): " + config;
        const std::string path = named(std::string(1025, 'x')), hash = sha256(read_file(path)), mesh = folder.stl("new.stl", block({ 0, 0, 0 }, { 10, 10, 10 }));
        CHECK_THROWS_WITH(Project(path), Catch::Contains(message));
        for (const std::vector<std::string> &args : { std::vector<std::string>{ "inspect", path }, { "strip", path }, { "update", path, "--add", mesh }, { "create", folder.file("new.3mf"), "--template", path, "--mesh", mesh } }) {
            const Run result = run(args, folder);
            INFO(args.front());
            CHECK(result.code == 1);
            CHECK(result.json.value("error", "").find(message) != std::string::npos);
        }
        CHECK(sha256(read_file(path)) == hash);
    }
    SECTION("the attributes of a component and of a copy")
    {
        const auto turned = [](size_t length) {
            const std::string start = "1 0 0 0 1 0 0 0 1 0 0 ";
            return " transform=\"" + start + std::string(length - start.size(), '0') + "\"";
        };
        CHECK_NOTHROW(Project(with(object(9001, part + turned(1024), 1), item(9001, turned(1024)))));
        const std::string matrix = turned(1025);
        CHECK_THROWS_WITH(Project(with(object(9001, part + matrix, 1), item(9001))), Catch::Contains("transform") && Catch::Contains("too long") && Catch::Contains(root));
        CHECK_THROWS_WITH(Project(with(object(9001, part, 1), item(9001, matrix))), Catch::Contains("transform") && Catch::Contains("too long") && Catch::Contains(root));
        const auto of_length = [&](size_t length) { // the whole tag
            const std::string start = part + " a=\"";
            return start + std::string(length - std::string("<component " + start + "\"/>").size(), 'x') + "\"";
        };
        CHECK_NOTHROW(Project(with(object(9001, of_length(4096), 1), item(9001))));
        CHECK_THROWS_WITH(Project(with(object(9001, of_length(4097), 1), item(9001))), Catch::Contains("a component is too long (4097, the limit is 4096)") && Catch::Contains(root));
        const auto path = [](size_t length) { return "p:path=\"/" + std::string(length - 6, 'x') + ".model\" objectid=\"1\""; };
        CHECK_NOTHROW(Project(with(object(9001, path(1024), 1), item(9001))));
        CHECK_THROWS_WITH(Project(with(object(9001, path(1025), 1), item(9001))), Catch::Contains("the path of a component is too long") && Catch::Contains(root));
    }
    SECTION("elements that are no components")
    {
        const std::string empty = "<object id=\"9001\"><components><component " + part + "/>" + repeated("<a/>", 2000) + "</components></object>";
        CHECK_THROWS_WITH(Project(with(empty + object(9002, "objectid=\"9001\"", 1000), item(9002))), Catch::Contains("too many components") && Catch::Contains(root));
    }
}

TEST_CASE("The settings of an object are found by its id", "[onslicer][safety]")
{
    const Folder      folder;
    const auto        cube    = block({ 0, 0, 0 }, { 20, 30, 10 });
    const std::string project = make_project(folder, "p.3mf", { { "o", { { "a.stl", cube }, { "b.stl", cube } }, { place({ 50, 50, 5 }) } }, { "other", { { "c.stl", cube } }, { place({ 90, 90, 5 }) } } });
    const auto        named   = [](int id, const std::string &name, const std::string &parts) {
        return "<object id=\"" + std::to_string(id) + "\"><metadata key=\"name\" value=\"" + name + "\"/>" + parts + "</object>";
    };
    const auto part = [](int id, const std::string &name) { return "<part id=\"" + std::to_string(id) + "\"><metadata key=\"name\" value=\"" + name + "\"/></part>"; };
    // The object has the id 3 and the parts 1 and 2, the other one 5 and 4.
    edit(project, "Metadata/model_settings.config", [&](std::string &text) {
        text = "<config>" + named(3, "first", part(1, "x") + part(2, "x")) + named(7, "nobody", {}) +
               named(3, "last", part(9, "x") + part(9, "y") + part(2, "second") + part(1, "one") + part(1, "two") + part(2, "third")) + named(5, "other", {}) +
               "<plate><metadata key=\"plater_id\" value=\"4\"/><model_instance><metadata key=\"object_id\" value=\"5\"/><metadata key=\"instance_id\" value=\"0\"/><metadata key=\"identify_id\" value=\"77\"/></model_instance></plate></config>";
    });
    const Project is(project);
    REQUIRE(is.objects().size() == 2);
    CHECK(is.objects()[0].name == "last"); // of an id that is there twice, the last object
    REQUIRE(is.objects()[0].parts.size() == 2);
    CHECK(is.objects()[0].parts[0].name == "one"); // and the first part, when none has the same position
    CHECK(is.objects()[0].parts[1].name == "second");
    CHECK(is.objects()[0].instances[0].plate != 4);
    CHECK(is.objects()[1].name == "other");
    CHECK(is.objects()[1].parts[0].config == nullptr);
    CHECK(is.objects()[1].instances[0].plate == 4);
    CHECK(is.objects()[1].instances[0].identify == 77);
}

TEST_CASE("Objects are not compared with each object of the settings", "[onslicer][safety]")
{
    const Folder folder;
    const auto   seconds = [](const std::function<void()> &work) { // the best of three, as another program can come between
        double best = 1e9;
        for (int run = 0; run < 3; ++run) {
            const auto began = std::chrono::steady_clock::now();
            work();
            best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        }
        return best;
    };
    const auto many = [](int count, const std::function<std::string(const std::string &)> &row) {
        std::string out;
        for (int i = 0; i < count; ++i)
            out += row(std::to_string(9001 + i));
        return out;
    };
    // Many of one with few of the other, against many of both, in the same run.
    double many_objects = 0, many_rows = 0, both = 0;
    SECTION("when a project is read")
    {
        const auto time_of = [&](int objects, int rows) {
            const std::string project = make(folder, "p.3mf");
            edit(project, "3D/3dmodel.model", [&](std::string &text) {
                text.insert(text.find("</build>"), many(objects, [](const std::string &id) { return "<item objectid=\"" + id + "\"/>"; }));
                text.insert(text.find("</resources>"), many(objects, [](const std::string &id) {
                                return "<object id=\"" + id + "\"><components><component p:path=\"/3D/Objects/a.model\" objectid=\"1\"/></components></object>";
                            }));
            });
            edit(project, "Metadata/model_settings.config", [&](std::string &text) {
                text.insert(text.rfind("</config>"), many(rows, [](const std::string &id) { return "<object id=\"1" + id + "\"/>"; }));
            });
            return seconds([&] { CHECK(Project(project).objects().size() == size_t(objects + 2)); });
        };
        many_objects = time_of(4000, 1);
        many_rows    = time_of(1, 9000);
        both         = time_of(4000, 9000);
    }
    SECTION("when the assembly view is changed")
    {
        const auto time_of = [&](int objects, int rows) {
            std::string assemble;
            for (int i = 0; i < rows; ++i)
                assemble += "<assemble_item object_id=\"8001\"/>\n";
            const std::string project = make_project(folder, "p.3mf", { { "bracket", { { "bracket.stl", bracket() } }, { place({ 40, 40, 5 }) } } }, {}, assemble);
            // The other objects have the same mesh, so that nearly all of the time is for their places.
            const auto repeat = [&](std::string &text, const std::string &begin, const std::string &end) {
                const size_t      at    = text.find(begin);
                const std::string first = text.substr(at, text.find(end, at) + end.size() - at);
                REQUIRE(first.find('2') != std::string::npos);
                text.insert(at, many(objects - 1, [&](const std::string &id) { return boost::replace_first_copy(first, "\"2\"", "\"" + id + "\""); }));
            };
            edit(project, "3D/3dmodel.model", [&](std::string &text) {
                repeat(text, "<object id=\"2\"", "</object>");
                repeat(text, "<item objectid=\"2\"", "/>");
            });
            edit(project, "Metadata/model_settings.config", [&](std::string &text) { repeat(text, "<object id=\"2\"", "</object>"); });
            UpdateOptions options = longer(folder, 41);
            options.dry_run       = true;
            return seconds([&] {
                const Json result = update(project, options);
                CHECK(result["status"] == "planned");
                const Json *shared = finding(result, "shared-mesh");
                CHECK((shared ? (*shared)["count"].get<int>() : 1) == objects);
            });
        };
        many_objects = time_of(200, 1);
        many_rows    = time_of(1, 400000);
        both         = time_of(200, 400000);
    }
    SECTION("when their height changes")
    {
        const auto time_of = [&](int objects, int rows) {
            std::vector<FixtureObject> all;
            for (int i = 0; i < objects; ++i)
                all.push_back({ "block", { { "block.stl", block({ 0, 0, 0 }, { 20, 20, 10 }) } }, { place({ 40, 40, 5 }) } });
            std::string lines, ranges = "<objects>";
            for (int i = 0; i < objects + rows; ++i) {
                const std::string id = std::to_string(i + 1);
                lines += "object_id=" + id + "|1.000000 2.000000 3.000000 5.000000\n";
                ranges += "<object id=\"" + id + "\"/>";
            }
            const std::string project = make_project(folder, "p.3mf", all, { { "Metadata/brim_ear_points.txt", lines }, { "Metadata/layer_heights_profile.txt", lines }, { "Metadata/layer_config_ranges.xml", ranges + "</objects>" } });
            UpdateOptions     options;
            options.replacements = { { folder.stl("block.stl", block({ 0, 0, 0 }, { 20, 20, 11 })), {} } };
            options.dry_run      = true;
            return seconds([&] {
                std::map<std::string, int> found;
                const Json                 out = update(project, options);
                for (const Json &f : out["findings"])
                    ++found[f["code"].get<std::string>()];
                for (const char *code : { "brim-ears", "layer-heights", "layer-ranges" })
                    CHECK(found[code] == objects);
            });
        };
        many_objects = time_of(100, 1);
        many_rows    = time_of(1, 250000);
        both         = time_of(100, 250000);
    }
    INFO("many objects " << many_objects << " s, many rows " << many_rows << " s, both " << both << " s");
    CHECK(both < 3 * (many_objects + many_rows));
}

TEST_CASE("The project keeps one mesh file when its name changes in upper and lower case", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf");
    int               arm     = 41;
    for (const char *name : { "bracket.stl", "Bracket.STL", "bracket.stl" }) {
        const Json result = update(project, longer(folder, float(arm), name));
        INFO(result.dump(1));
        REQUIRE(result["status"] == "written");
        if (arm > 41)
            CHECK(result["parts"][0]["old_center_from"] == "mesh file in the project");
        ++arm;
        std::vector<std::string> kept;
        const Project            now(project);
        for (const std::string &entry : now.zip().names())
            if (entry.rfind("Auxiliaries/Onshape/src/", 0) == 0)
                kept.push_back(entry);
        REQUIRE(kept.size() == 1);
        CHECK(now.zip().read(kept.front()) == read_file(folder.file("arm" + std::to_string(float(arm - 1)) + "/" + name)));
    }
}

TEST_CASE("What a run left that was ended from outside is removed after a day", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf"), temp = folder.folder("temp"), backups = folder.folder(".onslicer/backups");
    const OtherTemp   other(temp);
    const std::time_t old  = std::time(nullptr) - 2 * 24 * 3600;
    const auto        file = [&](const std::string &path, bool is_old) {
        write_file(path, "x");
        if (is_old)
            fs::last_write_time(path, old);
        return path;
    };
    const std::vector<std::string> gone = { file(folder.file(".p.0123abcd.onslicer-tmp"), true), file(backups + "/p.20200101T000000Z-00.tmp", true) };
    const std::vector<std::string> kept = { file(folder.file(".p.0123abce.onslicer-tmp"), false), file(folder.file(".q.0123abcd.onslicer-tmp"), true), file(folder.file(".p.x.0123abcd.onslicer-tmp"), true),
                                            file(backups + "/p.20200101T000000Z-01.tmp", false), file(backups + "/p.20200101T000000Z-02.3mf", true) };
    const std::string old_folder = folder.folder("temp/onslicer-0123-4567-89ab-cdef"), new_folder = folder.folder("temp/onslicer-0123-4567-89ab-cdee"), other_folder = folder.folder("temp/onslicer-mine");
    write_file(old_folder + "/x", "x");
    fs::last_write_time(old_folder, old);
    fs::last_write_time(other_folder, old);
    REQUIRE(update(project, longer(folder, 41))["status"] == "written");
    for (const std::string &path : gone)
        CHECK_FALSE(fs::exists(path));
    for (const std::string &path : kept) {
        INFO(path);
        CHECK(fs::exists(path));
    }
    CHECK_FALSE(fs::exists(old_folder));
    CHECK(fs::exists(new_folder));
    CHECK(fs::exists(other_folder));
}

TEST_CASE("A run that is ended at any moment leaves the old project or the new one", "[onslicer][safety]")
{
    const Folder    folder;
    const OtherTemp temp(folder.folder("temp")); // such runs leave something there
    std::string     noise; // does not get smaller in the archive, so that writing takes a while
    for (unsigned i = 0, x = 1; i < 6000000; ++i, x = x * 1664525u + 1013904223u)
        noise += char(x >> 24);
    const std::string project = make(folder, "p.3mf", { { "Auxiliaries/Others/noise.bin", noise } }), backups = folder.file(".onslicer/backups");
    const std::string mesh = folder.stl("bracket.stl", bracket(48)), before = read_file(project), old = sha256(before);
    const auto        start = [&] {
#ifdef _WIN32
        const std::vector<std::wstring> args{ L"update", boost::nowide::widen(project), L"--mesh", boost::nowide::widen(mesh), L"--temp-dir", boost::nowide::widen(folder.folder("tmp")) };
        return boost::process::child(boost::nowide::widen(ONSLICER_CLI), boost::process::args(args), boost::process::std_out > boost::process::null);
#else
        const std::vector<std::string> args{ "update", project, "--mesh", mesh, "--temp-dir", folder.folder("tmp") };
        return boost::process::child(ONSLICER_CLI, boost::process::args(args), boost::process::std_out > boost::process::null);
#endif
    };
    using Clock = std::chrono::steady_clock;
    const auto began = Clock::now();
    {
        boost::process::child child = start();
        child.wait();
        REQUIRE(child.exit_code() == 0);
    }
    const auto        whole = Clock::now() - began;
    const std::string done  = read_file(project);
    REQUIRE(done != before);
    // The time stamps of the entries differ between two runs, but not the size or the content.
    int              ended_before = 0;
    constexpr int    Tries        = 30;
    for (int i = 0; i < Tries; ++i) {
        fs::remove_all(backups);
        write_file(project, before);
        boost::process::child child = start();
        std::this_thread::sleep_for(whole * (Tries / 2 + i) / Tries); // most is written in the second half
        std::error_code ec;
#ifdef _WIN32
        boost::winapi::TerminateProcess(child.native_handle(), 1); // terminate() closes the handle, and nothing could wait for the end then
        REQUIRE(boost::winapi::WaitForSingleObject(child.native_handle(), 60000) == boost::winapi::wait_object_0);
#else
        child.terminate(ec);
#endif
        child.wait(ec);
        if (sha256(read_file(project)) == old)
            ++ended_before;
        else {
            const Json seen = inspect(project, {});
            CHECK(seen["objects"].size() == 2);
            CHECK(Project(project).zip().read("Auxiliaries/Others/noise.bin") == noise);
            CHECK_NOTHROW(LoadedProject(project));
            REQUIRE(names_in(backups).size() == 1); // the way back
        }
        for (const std::string &name : names_in(backups))
            if (name.size() > 4 && name.substr(name.size() - 4) == ".3mf")
                CHECK(sha256(read_file(backups + "/" + name)) == old);
    }
    WARN("ended before the project was replaced: " << ended_before << " of " << Tries);
}

#ifndef _WIN32
TEST_CASE("A run ends with the program that started it", "[onslicer][safety]")
{
    const Folder      folder;
    const std::string project = make(folder, "p.3mf"), links = folder.file("pipe");
    const OtherTemp   temp(folder.folder("temp"));
    REQUIRE(::mkfifo(links.c_str(), 0600) == 0); // reading it takes until somebody writes to it
    const auto is_ended = [&](const std::string &options) {
        boost::process::ipstream out;
        boost::process::child    parent("/bin/sh", "-c", "\"$0\" update \"$1\" " + options + " --link-data \"$2\" > /dev/null 2>&1 & echo $!; sleep 1", ONSLICER_CLI, project, links, boost::process::std_out > out);
        long                     pid = 0;
        out >> pid;
        REQUIRE(pid > 1);
        CHECK(::kill(pid_t(pid), 0) == 0);
        parent.wait();
        for (int i = 0; i < 20 && ::kill(pid_t(pid), 0) == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const bool out_of_the_way = ::kill(pid_t(pid), 0) != 0;
        if (!out_of_the_way)
            ::kill(pid_t(pid), SIGKILL);
        return out_of_the_way;
    };
    CHECK(is_ended("--parent-pid $$"));
    CHECK_FALSE(is_ended(""));
    CHECK(run({ "inspect", project, "--parent-pid", "x" }, folder).code == 2);
    CHECK(run({ "inspect", project, "--parent-pid", std::to_string(::getpid()) }, folder).code == 0);
}
#endif
