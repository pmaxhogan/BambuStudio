#include <catch2/catch.hpp>

#include "cli.hpp"

#include "onslicer/CutRefresh.hpp"
#include "onslicer/Policy.hpp"
#include "onslicer/Project.hpp"
#include "onslicer/Verify.hpp"
#include "onslicer/Xml.hpp"

#include <chrono>
#include <limits>
#include <random>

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

TEST_CASE("The nearest point is found, and the first one of several that are equally near", "[onslicer][geometry]")
{
    // All numbers are multiples of a power of two, so nothing is rounded and many points are on the border of a cell.
    const double tolerance = GENERATE(1. / 1024., 1. / 64.);
    std::mt19937 random(7);
    const auto   place = [&random](int steps, double step) { // from -steps to steps
        Vec3d out;
        for (int axis = 0; axis < 3; ++axis)
            out[axis] = (double(random() % unsigned(2 * steps + 1)) - steps) * step;
        return out;
    };
    std::vector<stl_vertex> points;
    for (int i = 0; i < 1000; ++i)
        points.push_back(place(10, tolerance / 2.).cast<float>());
    const VertexGrid grid(points, tolerance);
    int              none = 0, at_the_limit = 0, several = 0, equal = 0;
    for (int i = 0; i < 2000; ++i) {
        const Vec3d         p        = place(24, tolerance / 4.);
        const auto          distance = [&](size_t k) { return (points[k].cast<double>() - p).cwiseAbs().maxCoeff(); };
        std::vector<size_t> nearest;
        for (size_t k = 0; k < points.size(); ++k)
            if (const double d = distance(k); d <= tolerance) {
                if (!nearest.empty() && d < distance(nearest.front()))
                    nearest.clear();
                if (nearest.empty() || d == distance(nearest.front()))
                    nearest.push_back(k);
            }
        REQUIRE(grid.find(p) == (nearest.empty() ? -1 : int(nearest.front())));
        none += nearest.empty();
        at_the_limit += !nearest.empty() && distance(nearest.front()) == tolerance;
        several += nearest.size() > 1;
        equal += nearest.size() > 1 && points[nearest[0]] == points[nearest[1]];
    }
    for (size_t i = 0; i < points.size(); ++i)
        REQUIRE(grid.first_at(i) == int(std::find(points.begin(), points.end(), points[i]) - points.begin()));
    // There was some of everything.
    CHECK(none > 0);
    CHECK(at_the_limit > 0);
    CHECK(several > equal);
    CHECK(equal > 0);
}

TEST_CASE("Points that are no numbers or very far away have a place in the list", "[onslicer][geometry]")
{
    const float Nan = std::numeric_limits<float>::quiet_NaN(), Infinite = std::numeric_limits<float>::infinity(), Far = std::numeric_limits<float>::max();
    std::vector<stl_vertex> points{ { Nan, 0.f, 0.f }, { 0.f, 0.f, 0.f }, { Far, Far, Far }, { 0.f, Infinite, 0.f }, { -Far, 1e30f, 0.f }, { -0.f, 0.f, -0.f }, { 1.f, Nan, Nan }, { Far, Far, Far }, { Nan, 0.f, 0.f } };
    const std::vector<int>  first{ 0, 1, 2, 3, 4, 1, 6, 2, 0 };
    if (GENERATE(false, true))
        for (int i = 0; i < 100; ++i) // others among them
            points.emplace_back(float(i % 7), i % 3 == 0 ? Nan : float(i), i % 5 == 0 ? -Infinite : 2.f);
    const VertexGrid grid(points, 0.001);
    for (size_t i = 0; i < first.size(); ++i) {
        INFO("point " << i);
        CHECK(grid.first_at(i) == first[i]);
        const bool is_number = i != 0 && i != 3 && i != 6 && i != 8;
        CHECK(grid.find(points[i].cast<double>()) == (is_number ? first[i] : -1));
    }
    CHECK(grid.find(Vec3d(0.0005, -0.0005, 0.)) == 1);
    CHECK(grid.find(Vec3d(1e300, 0., 0.)) == -1);

    // Such a mesh is not the same as any, also not as itself.
    indexed_triangle_set mesh = bracket();
    CHECK(same_mesh(mesh, mesh, Vec3d::Zero(), 0.001));
    mesh.vertices.front().x() = GENERATE_COPY(Nan, Infinite);
    CHECK_FALSE(same_mesh(mesh, mesh, Vec3d::Zero(), 0.001));
}

TEST_CASE("Of two points that are equally near the first one in the list stands for a corner", "[onslicer][geometry]")
{
    // The numbers are powers of two, so nothing is rounded. The corner of a is in the middle between the one of b and a point that no
    // triangle of b uses.
    const double               tolerance = 1. / 1024.;
    const float                half      = 1.f / 2048.f;
    const indexed_triangle_set a         = bracket();
    const stl_vertex           corner    = a.vertices.front(), by(half, 0.f, 0.f); // whole numbers
    indexed_triangle_set last = a;
    last.vertices.front() = corner + by;
    last.vertices.push_back(corner - by);
    CHECK(same_mesh(a, last, Vec3d::Zero(), tolerance));
    indexed_triangle_set first = a; // the same points in another order
    first.vertices.front() = corner + by;
    first.vertices.insert(first.vertices.begin(), corner - by);
    for (stl_triangle_vertex_indices &t : first.indices)
        t += stl_triangle_vertex_indices(1, 1, 1);
    CHECK_FALSE(same_mesh(a, first, Vec3d::Zero(), tolerance));
    // Several vertices of b at one place are one, in each order.
    indexed_triangle_set twice = a;
    twice.vertices.insert(twice.vertices.end(), a.vertices.begin(), a.vertices.end());
    const int count = int(twice.vertices.size());
    for (size_t i = 0; i < twice.indices.size(); i += 2)
        for (int k = 0; k < 3; ++k)
            twice.indices[i][k] += count / 2;
    for (int order = 0; order < 2; ++order) {
        if (order == 1) {
            std::reverse(twice.vertices.begin(), twice.vertices.end());
            for (stl_triangle_vertex_indices &t : twice.indices)
                t = stl_triangle_vertex_indices(count - 1, count - 1, count - 1) - t;
        }
        CHECK(same_mesh(a, twice, Vec3d::Zero(), tolerance));
        CHECK(same_mesh(twice, a, Vec3d::Zero(), tolerance));
    }
}

TEST_CASE("Points that are close together take no longer to put in order than others", "[onslicer][geometry]")
{
    // 30000 different points, all in one cell of 0.004 mm or 1 mm apart.
    const auto points = [](double step) {
        std::vector<stl_vertex> out;
        for (int i = 0; i < 30000; ++i)
            out.emplace_back(float(i % 32 * step), float(i / 32 % 32 * step), float(i / 1024 * step));
        return out;
    };
    const double tolerance = 0.001;
    const auto   seconds   = [tolerance](const std::vector<stl_vertex> &all) { // the best of three, as another program can come between
        double best = 1e9;
        for (int run = 0; run < 3; ++run) {
            const auto       began = std::chrono::steady_clock::now();
            const VertexGrid grid(all, tolerance);
            best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
            CHECK(grid.find(all.front().cast<double>()) == 0);
        }
        return best;
    };
    const double close = seconds(points(0.0001)), apart = seconds(points(1.));
    INFO(close << " s and " << apart << " s");
    CHECK(close < std::max(20. * apart, 0.2));
}

TEST_CASE("Large meshes count for more than their points and triangles", "[onslicer][geometry]")
{
    const auto sheet = [](int points) { // 1 mm apart and in the middle of its cell, so there is one cell to look at with one point
        indexed_triangle_set out;
        for (int i = 0; i < points * points; ++i)
            out.vertices.emplace_back(float(i / points) + 0.002f, float(i % points) + 0.002f, 0.002f);
        for (int i = 0; i + 1 < points; ++i)
            for (int k = 0; k + 1 < points; ++k) {
                const int a = i * points + k;
                out.indices.emplace_back(a, a + points, a + points + 1);
                out.indices.emplace_back(a, a + points + 1, a + 1);
            }
        return out;
    };
    const indexed_triangle_set small = sheet(30), large = sheet(300);
    REQUIRE(large.vertices.size() == 90000);  // 17 bits
    REQUIRE(large.indices.size() == 178802); // 18 bits
    CHECK(steps_to_sort(65535) == 65535);
    CHECK(steps_to_sort(65536) == 65536 / 16 * 17);
    const size_t rows = 1000 + 2 * large.vertices.size() + 2 * large.indices.size();
    Work                       some{ size_t(-1), "" }, more{ size_t(-1), "" };
    CHECK(same_mesh(small, small, Vec3d::Zero(), 0.001, &some));
    CHECK(some.done == 1000 + 4 * small.vertices.size() + 2 * small.indices.size()); // a search and a point for each vertex
    CHECK(same_mesh(large, large, Vec3d::Zero(), 0.001, &more));
    CHECK(more.done == 1000 + 90000 + 90000 * 17 / 16 + 2 * (178802 * 18 / 16) + 90000 * (2 + 1));
    // Nothing is put in order above the limit, also when the first point is not there.
    Work less{ rows, "too much" };
    CHECK_THROWS_WITH(same_mesh(large, large, Vec3d(0., 0., 50.), 0.001, &less), Catch::Equals("too much"));
    // Also a mesh without triangles has to be looked at.
    indexed_triangle_set points = small;
    points.indices.clear();
    Work none{ 1000, "too much" };
    CHECK_THROWS_WITH(same_mesh(points, small, Vec3d::Zero(), 0.001, &none), Catch::Equals("too much"));
}

TEST_CASE("Every reason of the cuts has a level", "[onslicer][policy]")
{
    // These are about a call and not about a project. A new reason has to go here or into cut_reasons().
    // PaintTooDeep is about a piece, but the tool never gets it: options_of() sets keeps_paint off, as refresh_cuts() looks at the paint itself.
    using R = Recut::Reason;
    const std::set<R> about_the_call{ R::SourceNotFound, R::PlaneNotRigid, R::NothingToRefresh, R::Unchanged, R::PlanOutdated, R::PlanRefused, R::Canceled, R::RecordNotStored, R::RecordFull, R::PaintTooDeep };
    const Json        levels = Policy().to_json()["levels"];
    int               known  = 0;
    for (int i = 0; std::string(Recut::to_string(R(i))) != "unknown"; ++i, ++known) {
        INFO(Recut::to_string(R(i)));
        CHECK(levels.contains(cut_code(R(i))) == (about_the_call.count(R(i)) == 0));
    }
    CHECK(known == int(cut_reasons().size() + about_the_call.size()));
    CHECK(Findings::default_levels().at("cut-too-large") == "refuse");
}

TEST_CASE("The plan of the tool does not look for paint that a move can cost", "[onslicer][cuts][paint]")
{
    // With this off nothing is compared for it, see "Only some older versions are compared ..." of the core.
    for (const char *paint : { "keep", "drop" }) {
        Policy policy;
        policy.apply("paint", paint);
        CHECK_FALSE(options_of(policy).keeps_paint);
    }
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
