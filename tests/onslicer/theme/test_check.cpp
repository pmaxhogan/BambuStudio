#include <catch2/catch.hpp>

#include "onslicer/theme/Check.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>

using namespace Onslicer::Theme;
namespace fs = std::filesystem;

namespace {

struct Tree
{
    Tree() { fs::create_directories(root / "gui"); }
    ~Tree() { std::error_code error; fs::remove_all(root, error); }
    void write(const std::string &path, const std::string &text) const
    {
        fs::create_directories((root / path).parent_path());
        std::ofstream(root / path, std::ios::binary) << text;
    }
    std::vector<std::string> check(const std::string &keep = {}) const { return check_folders(root, { "gui" }, read_table("main = #2F6FED\n#00AE42 = main\n"), keep); }

    const fs::path root = fs::temp_directory_path() / ("onslicer-theme-" + std::to_string(std::random_device()()));
};

using Lines = std::vector<std::string>;

} // namespace

TEST_CASE("A green in the source of a page that the build makes needs a decision", "[theme]")
{
    const Tree tree;
    tree.write("gui/page/src/New.tsx", "a\n<b className=\"bg-[#11CC22]\" />\n");
    tree.write("gui/page/src/new.ts", "const c = '#22BB33';\n");
    tree.write("gui/page/src/Known.tsx", "const c = '#00AE42';\n"); // turned when the page is made
    tree.write("gui/page/src/dev/mock.ts", "const c = '#22BB33';\n");
    tree.write("gui/page/tests/e2e/a.spec.ts", "const c = '#22BB33';\n");
    tree.write("gui/page/node_modules/x/a.ts", "const c = '#22BB33';\n");
    Lines found = tree.check();
    std::sort(found.begin(), found.end());
    CHECK(found == Lines{ "gui/page/src/New.tsx:2: #11CC22 is a green that is not in colors.txt", "gui/page/src/new.ts:1: #22BB33 is a green that is not in colors.txt" });
    CHECK(tree.check("gui/page/src/New.tsx: *\ngui/page/src/new.ts: '#22BB33'\n").empty());
}

TEST_CASE("A line of keep.txt cannot give another shade to the source of a page", "[theme]")
{
    const Tree tree;
    tree.write("gui/page/src/a.tsx", "const c = '#00AE42';\n");
    tree.write("gui/a.css", "a { color: #00AE42; }\n");
    CHECK(tree.check("gui/a.css: #00AE42 => main\ngui/page/src/a.tsx: '#00AE42'\n").empty());
    CHECK(tree.check("gui/page/src/a.tsx: #00AE42 => main\n") ==
          Lines{ "gui/page/src/a.tsx: keep.txt gives a shade to the source of a page. Only a line for the page that the build makes can do that" });
}

TEST_CASE("A line of keep.txt that is no longer needed is found", "[theme]")
{
    const Tree tree;
    tree.write("gui/a.cpp", "wxColour(\"#22BB33\");\n");
    const std::string needed = "# gui/comment.cpp: *\n\ngui/a.cpp: \"#22BB33\"\n";
    CHECK(tree.check(needed).empty());
    CHECK(tree.check(needed + "gui/a.cpp: m_gone\n") == Lines{ "gui/a.cpp: keep.txt names a text that is no longer there: m_gone" });
    // The whole file went away upstream. Told once, in whatever folder it was.
    CHECK(tree.check(needed + "other/gone.svg: *\ngui/b.cpp: one\ngui/b.cpp: two\n") ==
          Lines{ "other/gone.svg: this file is no longer there. Remove its lines from keep.txt", "gui/b.cpp: this file is no longer there. Remove its lines from keep.txt" });
    CHECK(tree.check(needed + "gui/page/dist/index.js: *\n").empty()); // the build makes it

    // The build copies this one. So its source counts, with and without the copy.
    const std::string copied = needed + "resources/web/device_page_html/css/a.css: --good\n", copy_gone = "resources/web/device_page_html/css/a.css: this file is no longer there. Remove its lines from keep.txt";
    tree.write("src/slic3r/GUI/DeviceWeb/DeviceWebHtml/web/css/a.css", "--good: #00AE42");
    CHECK(tree.check(copied).empty());
    fs::remove_all(tree.root / "src");
    CHECK(tree.check(copied) == Lines{ copy_gone });
    tree.write("resources/web/device_page_html/css/a.css", "--good: #00AE42"); // of an older build
    CHECK(tree.check(copied) == Lines{ copy_gone });
}
