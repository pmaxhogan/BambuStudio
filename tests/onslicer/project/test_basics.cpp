#include <catch2/catch.hpp>

#include "cli.hpp"

#include "onslicer/CutRefresh.hpp"
#include "onslicer/Policy.hpp"
#include "onslicer/Project.hpp"
#include "onslicer/Verify.hpp"
#include "onslicer/Xml.hpp"

#include <chrono>

using namespace Fixtures;

TEST_CASE("XML keeps byte positions", "[onslicer][xml]")
{
    const std::string text = "<?xml version=\"1.0\"?>\n<!-- <x> -->\n<a b='1 &lt; 2' c=\"\"><d/><d e=\"f\">t&amp;<g></g></d></a>\n";
    const auto        root = parse_xml(text);
    CHECK(root->value("b") == "1 < 2");
    REQUIRE(root->all("d").size() == 2);
    const XmlElement *d = root->all("d")[1];
    CHECK(text.substr(d->whole.begin, d->whole.size()) == "<d e=\"f\">t&amp;<g></g></d>");
    TextEdits edits;
    edits.replace(d->attribute("e")->value_span, "new");
    edits.insert(root->all("d")[0]->whole.end, "<n/>");
    CHECK(edits.apply(text) == "<?xml version=\"1.0\"?>\n<!-- <x> -->\n<a b='1 &lt; 2' c=\"\"><d/><n/><d e=\"new\">t&amp;<g></g></d></a>\n");
    CHECK(Onslicer::xml_unescape(Onslicer::xml_escape("<a & \"b\" 'c'>\n")) == "<a & \"b\" 'c'>\n");
    for (const char *broken : { "", "<a>", "<a></b>", "<a b=\"></a>", "<a b=1/>" })
        CHECK_THROWS_AS(parse_xml(broken), Error);
}

TEST_CASE("Names in XML count for its length", "[onslicer][xml]")
{
    // Each text ends inside the name, so whatever looks at the name first has another message.
    const std::string start = GENERATE("<", "<model><", "<model ", "<model a=\"\" ", "<model></");
    const auto        text  = [&start](size_t bytes) { return start + std::string(bytes - start.size(), 'x'); };
    INFO(start);
    CHECK_THROWS_WITH(parse_xml(text(MaxXmlBytes), { "mesh" }), Catch::Contains("invalid XML at byte") && !Catch::Contains("too long"));
    CHECK_THROWS_WITH(parse_xml(text(MaxXmlBytes + 1), { "mesh" }), Catch::Equals("the XML is too long"));
}

TEST_CASE("A mesh with broken rows is refused at the first one", "[onslicer][xml]")
{
    std::string rows;
    for (int i = 0; i < 10000; ++i)
        rows += "<vertex ";
    const std::string good = "<vertices><vertex x=\"1\" y='2' z = \"3\" /><vertex /><vertex\n></vertex></vertices><triangles><triangle v1=\"0\" v2=\"1\" v3=\"2\"/></triangles>";
    CHECK(parse_mesh(good).vertices.size() == 3);
    CHECK(parse_mesh(good).vertices[0] == Slic3r::Vec3f(1.f, 2.f, 3.f));
    CHECK(parse_mesh(good).triangles.size() == 1);
    for (const std::string &end : { "", "/>", ">", "=" })
        CHECK_THROWS_WITH(parse_mesh("<vertices>" + rows + end), Catch::Equals("a mesh row is broken"));
    CHECK_THROWS_WITH(parse_mesh(good + "<triangle v1=\"0\" <triangle/>"), Catch::Equals("a mesh row is broken"));
}

TEST_CASE("The time for text with many & grows with its length only", "[onslicer][xml]")
{
    const std::string end     = GENERATE(as<std::string>(), "", ";"), value = std::string(1000000, '&') + end;
    const auto        began   = std::chrono::steady_clock::now();
    const auto        root    = parse_xml("<a b=\"" + value + "\"/>");
    const double      seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    CHECK(root->value("b") == value);
    CHECK(seconds < 1.);
    CHECK(Onslicer::xml_unescape("&#65;&#x42;&#0000000067;&none;&" + std::string(100, ' ') + ";") == "ABC&none;&" + std::string(100, ' ') + ";");
}

TEST_CASE("Copying an archive keeps every entry", "[onslicer][zip]")
{
    const Folder folder;
    std::map<std::string, std::string> entries{ { "a.txt", "one" }, { "b/c.bin", std::string(5000, '\1') }, { "empty", "" } };
    write_zip(folder.file("a.zip"), entries);
    ZipChanges changes;
    changes.replace["a.txt"] = "two";
    changes.add["new"]       = "x";
    changes.remove           = { "empty" };
    rewrite_zip(ZipReader(folder.file("a.zip")), folder.file("b.zip"), changes);
    CHECK(ZipReader(folder.file("b.zip")).names() == std::vector<std::string>{ "a.txt", "b/c.bin", "new" });
    CHECK(changed_entries(folder.file("a.zip"), folder.file("b.zip")) == std::vector<std::string>{ "+new", "-empty", "a.txt" });
    changes.replace["missing"] = "x";
    CHECK_THROWS_AS(rewrite_zip(ZipReader(folder.file("a.zip")), folder.file("c.zip"), changes), Error);
    CHECK_FALSE(boost::filesystem::exists(folder.file("c.zip")));
}

TEST_CASE("Comparing meshes", "[onslicer][geometry]")
{
    const auto a = bracket();
    auto       b = bracket(40, 10, { 13, 5, 7 });
    std::reverse(b.indices.begin(), b.indices.end());
    for (auto &t : b.indices)
        t = stl_triangle_vertex_indices(t[1], t[2], t[0]);
    CHECK(same_mesh(a, b, { 10, 0, 0 }, 1e-3));
    CHECK_FALSE(same_mesh(a, b, { 10, 0.01, 0 }, 1e-3));
    CHECK_FALSE(same_mesh(a, bracket(41), Vec3d::Zero(), 1e-3));
    its_flip_triangles(b);
    CHECK_FALSE(same_mesh(a, b, { 10, 0, 0 }, 1e-3));
    // Not welded, as in some projects.
    indexed_triangle_set soup;
    for (const auto &t : a.indices) {
        const int n = int(soup.vertices.size());
        for (int k = 0; k < 3; ++k)
            soup.vertices.push_back(a.vertices[size_t(t[k])]);
        soup.indices.emplace_back(n, n + 1, n + 2);
    }
    CHECK(same_mesh(soup, a, Vec3d::Zero(), 1e-3));
    CHECK(same_mesh(a, soup, Vec3d::Zero(), 1e-3));

    const auto found = displacements(a, bracket(60, 10, { 4.123f, 5, 7 }), {}, 1e-3);
    REQUIRE_FALSE(found.empty());
    CHECK(found.front().by.x() == Approx(1.123).margin(1e-4));
}

TEST_CASE("Every reason of the cuts has a level", "[onslicer][policy]")
{
    // These are about a call and not about a project. A new reason has to go here or into cut_reasons().
    using R = Recut::Reason;
    const std::set<R> about_the_call{ R::SourceNotFound, R::PlaneNotRigid, R::NothingToRefresh, R::Unchanged, R::PlanOutdated, R::PlanRefused, R::Canceled, R::RecordNotStored, R::RecordFull };
    const Json        levels = Policy().to_json()["levels"];
    int               known  = 0;
    for (int i = 0; std::string(Recut::to_string(R(i))) != "unknown"; ++i, ++known) {
        INFO(Recut::to_string(R(i)));
        CHECK(levels.contains(cut_code(R(i))) == (about_the_call.count(R(i)) == 0));
    }
    CHECK(known == int(cut_reasons().size() + about_the_call.size()));
}

// "apply" moves the part. Only a caller that says so gets that.
TEST_CASE("A part of an older arrangement is a question unless somebody answers it", "[onslicer][policy]")
{
    const auto level = [](const Policy &policy) { return options_of(policy).levels.at(Recut::Reason::OlderPlace); };
    Policy     policy;
    CHECK(policy.unsure == "ask");
    CHECK(level(policy) == Recut::Level::Ask);
    policy.apply("unsure", "skip");
    CHECK(level(policy) == Recut::Level::Ask);
    policy.apply("unsure", "apply");
    CHECK(level(policy) == Recut::Level::Warn);
}

TEST_CASE("Policies are checked", "[onslicer][policy]")
{
    Policy policy;
    policy.apply("paint", "keep");
    policy.apply("min_fit", "0.4");
    policy.apply("embed_sources", "false");
    policy.apply("levels.overlap", "refuse");
    CHECK(policy.to_json()["min_fit"] == 0.4);
    CHECK(policy.to_json()["levels"]["overlap"] == "refuse");
    CHECK_FALSE(policy.embed_sources);
    Policy copy;
    copy.apply(policy.to_json());
    CHECK(copy.to_json() == policy.to_json());
    for (const auto &[name, value] : std::map<std::string, std::string>{ { "paint", "maybe" }, { "nothing", "1" }, { "min_fit", "x" }, { "levels.nothing", "warn" }, { "levels.overlap", "bad" }, { "vote_share", "-1" } })
        CHECK_THROWS_AS(policy.apply(name, value), Error);
}

TEST_CASE("A loaded project leaves nothing in the folder for temporary files", "[onslicer]")
{
    const Folder folder;
    // Files to unpack, so that it takes a while to delete them.
    std::map<std::string, std::string> extra;
    for (int i = 0; i < 40; ++i)
        extra["Auxiliaries/Others/" + std::to_string(i) + ".txt"] = "text";
    const std::string project = make_project(folder, "p.3mf", { { "part", { { "part.stl", block({ 0, 0, 0 }, { 10, 20, 30 }) } }, { place({ 50, 50, 15 }) } } }, extra);
    const std::string temp    = folder.folder("temp");
    {
        const OtherTemp other(temp);
        REQUIRE(boost::filesystem::equivalent(boost::filesystem::temp_directory_path(), temp));
        for (int i = 0; i < 30; ++i)
            LoadedProject loaded(project);
        CHECK_THROWS(LoadedProject(folder.stl("no.3mf", block({ 0, 0, 0 }, { 1, 1, 1 }))));
    }
    CHECK(boost::filesystem::is_empty(temp));
}

TEST_CASE("Paths that are too long for Windows are named before anything is written", "[onslicer]")
{
    // The limit counts UTF-16 units: one for a letter with an accent, two for an emoji.
    const Folder      folder;
    const auto        path = [&folder](size_t length, const std::string &begin = {}, size_t units = 0) {
        const std::string start = boost::filesystem::absolute(folder.file(begin)).string();
        return start + std::string(length - (start.size() - begin.size() + units) - 4, 'x') + ".3mf";
    };
    const auto what = [](auto call) -> std::string {
        try {
            call();
        } catch (const Error &e) {
            return e.what();
        }
        return "";
    };
    const std::string backups = folder.file("b");
    CHECK(what([&] { check_path(path(259), 259); }) == "");
    CHECK(what([&] { check_path(path(260), 259); }).find("260 characters, and Windows allows 259") != std::string::npos);
    CHECK(what([&] { check_path(path(259, "\xc3\xa9\xf0\x9f\x98\x80", 3), 259); }) == "");
    CHECK(what([&] { check_path(path(260, "\xc3\xa9\xf0\x9f\x98\x80", 3), 259); }) != "");
    CHECK(what([&] { check_path("\\\\?\\" + path(300), 259); }) == "");
    // The names that are written, too.
    for (const size_t length : { 200, 221, 222, 240, 241, 259 }) {
        const std::string project = path(length);
        INFO(length << " " << temporary_name(project).size() << " " << (boost::filesystem::path(project).parent_path() / ".onslicer/backups" / (boost::filesystem::path(project).stem().string() + ".20260102T030405Z-00.3mf")).size());
        const bool temporary = temporary_name(project).size() <= 259;
        const bool backup    = (boost::filesystem::path(project).parent_path() / ".onslicer/backups" / (boost::filesystem::path(project).stem().string() + ".20260102T030405Z-00.3mf")).size() <= 259;
        CHECK(temporary == (length <= 240)); // as onslicer/CLI.md says
        CHECK(backup == (length <= 221));
        CHECK((what([&] { check_paths_to_write(project, true, {}, 259); }) == "") == (temporary && backup));
        CHECK((what([&] { check_paths_to_write(project, false, {}, 259); }) == "") == temporary);
        if (temporary && !backup)
            CHECK(what([&] { check_paths_to_write(project, true, {}, 259); }).find("--backup-dir") != std::string::npos);
    }
    CHECK(what([&] { check_paths_to_write(path(400), true, backups, 0); }) == "");
}
