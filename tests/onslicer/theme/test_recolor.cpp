#include <catch2/catch.hpp>

#include "onslicer/theme/Recolor.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <vector>

using namespace Onslicer::Theme;

// On Windows git may write CRLF into the files of upstream.
static std::string with_plain_lines(std::string text)
{
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}
static std::string read(const std::string &path)
{
    std::ifstream in(std::string(ONSLICER_SOURCE_DIR) + "/" + path, std::ios::binary);
    REQUIRE(in);
    return with_plain_lines({ std::istreambuf_iterator<char>(in), {} });
}
static Table theme() { return read_table(read("onslicer/theme/colors.txt")); }
static Table simple() { return read_table("main = #2F6FED\n#00AE42 = main\n#3DCB73 = main 50% in #FFFFFF\n#EDFAF2 = main 8% in #FFFFFF\n"); }

TEST_CASE("The table of the theme", "[theme]")
{
    const Table table = simple();
    CHECK(to_text(table.main) == "#2F6FED");
    CHECK(to_text(table.colors.at(0x00AE42)) == "#2F6FED");
    CHECK(to_text(table.colors.at(0x3DCB73)) == "#97B7F6");

    SECTION("one line changes all shades")
    {
        const Table other = read_table("main = #804020\ndark = main 50% in #FFFFFF\n#00AE42 = main\n#21A452 = dark\n");
        CHECK(to_text(other.colors.at(0x00AE42)) == "#804020");
        CHECK(to_text(other.colors.at(0x21A452)) == "#C0A090");
    }
    SECTION("a mistake names its line")
    {
        for (const char *wrong : { "main = #2F6FED\n#00AE42 = mian\n", "main = #2F6FED\n#00AE4 = main\n", "main = #2F6FED\n#00AE42 = main 120% in #FFFFFF\n",
                                   "main = #2F6FED\n#00AE42 = main 20% in\n", "main = #2F6FED\n#00AE42 main\n" })
            CHECK_THROWS_WITH(read_table(wrong), Catch::Contains("line 2"));
        CHECK_THROWS_WITH(read_table("main = #2F6FED\n#00AE42 = main\n#00ae42 = main\n"), Catch::Contains("line 3"));
        CHECK_THROWS_AS(read_table("#00AE42 = #2F6FED\n"), std::runtime_error); // no main color
    }
}

TEST_CASE("The colors of the fork can be read, and none is a green", "[theme]")
{
    const Table table = theme();
    CHECK(to_text(table.main) == "#2F6FED"); // the icon
    CHECK(read("onslicer/shell/branding/images/BambuStudio.svg").find(to_text(table.main)) != std::string::npos);
    for (const auto &[green, color] : table.colors) {
        INFO(to_text(green) << " -> " << to_text(color));
        CHECK((is_green(green) || green == 0x283232)); // a dark partner, see "The dark partner of a green has no green in it"
        if (green == color)
            continue; // "keep"
        CHECK_FALSE(is_green(color));
        CHECK(table.colors.count(color) == 0);
    }
    const Rgb white = 0xFFFFFF, dark_ground = 0x2D2D31, text = 0x262E30, light_text = 0xEFEFF0;
    auto      at    = [&table](Rgb green) { return table.colors.at(green); };
    // Nothing is harder to read than with the greens.
    CHECK(contrast(white, at(0x00AE42)) > 4.5);
    // White text on a filled button, with the mouse on it and pressed, in the light and in the dark theme.
    for (Rgb fill : { 0x3DCB73, 0x1B8844, 0x37B865, 0x1C8A46 })
        CHECK(contrast(white, at(fill)) > 4.5);
    CHECK(at(0x37B865) == at(0x3DCB73));
    CHECK(at(0x1C8A46) == at(0x1B8844));
    // The lighter blue is for lines and text on a dark ground. See src/slic3r/GUI/onslicer/ThemeFill.hpp.
    CHECK(contrast(dark_ground, at(0x21A452)) > 4.1);
    // Text in the main color on a dark ground: the warning box and the windows in the 3D view, and the page for filaments
    // with its two grounds. Not harder to read than the green was.
    for (Rgb ground : { 0x4A312A, 0x2D2D31 })
        CHECK(contrast(ground, at(0x3CD000)) >= contrast(ground, 0x00AE42));
    for (Rgb ground : { 0x1A1A1A, 0x222222 })
        CHECK(contrast(ground, at(0x3CD000)) >= contrast(ground, 0x2CAD00));
    for (Rgb ground : { 0x4A312A, 0x2D2D31, 0x1A1A1A, 0x222222 })
        CHECK(contrast(ground, at(0x5CE620)) > contrast(ground, at(0x3CD000)));
    // The same shade in the label of the slider and in the legend of the preview, which is dark in both themes.
    for (Rgb ground : { 0x414147, 0x434343, 0x262627 })
        CHECK(contrast(ground, at(0x3CD000)) >= contrast(ground, 0x00AE42));
    // And on the page of the Device tab: on its cards, and on a small tag with a tint of the main color.
    CHECK(contrast(dark_ground, at(0x3CD000)) > 4.5);
    CHECK(contrast(0x313A4F, at(0x3CD000)) > 4.);
    // The colors of the page for filaments. #34C400 is also the main color of the device page in the dark theme.
    CHECK(at(0x2CAD00) == table.main);
    CHECK(contrast(white, at(0x34C400)) > 3.5);
    CHECK(contrast(dark_ground, at(0x34C400)) > 3.);
    CHECK(contrast(dark_ground, at(0x50E81D)) > 4.1);
    CHECK(contrast(0x1F1F1F, at(0xB6F34F)) > 6.); // dark text on it
    for (Rgb tint : { 0xEDFAF2, 0xEBF9F0, 0xDBFDE7, 0xDBFCE8, 0xDBFDD5, 0xD8EAD2 })
        CHECK(contrast(text, at(tint)) > 9.);
    for (Rgb tint : { 0x2B4036, 0x1F3529, 0x283232 })
        CHECK(contrast(light_text, at(tint)) > 9.);
}

TEST_CASE("Every way to write a color is replaced, and keeps its form", "[theme]")
{
    const Table table = simple();
    const auto [before, after] = GENERATE(Catch::Generators::table<std::string, std::string>({
        { R"(fill="#00AE42")", R"(fill="#2F6FED")" },
        { "color:#00ae42;", "color:#2f6fed;" },
        { "#00AE42FF", "#2F6FEDFF" },
        { "url(\"data:image/svg+xml,%3csvg%20fill='%2300AE42'/%3e\")", "url(\"data:image/svg+xml,%3csvg%20fill='%232F6FED'/%3e\")" }, // a picture in a web page
        { "StateColor(0x00AE42)", "StateColor(0x2F6FED)" },
        { "0x00ae42", "0x2f6fed" },
        { "0xFF42AE00", "0xFFED6F2F" }, // alpha, blue, green, red
        { "wxColour(0, 174, 66)", "wxColour(47, 111, 237)" },
        { "rgba(0,174,66,0.5)", "rgba(47,111,237,0.5)" },
        { "IM_COL32(0, 174, 66, 255)", "IM_COL32(47, 111, 237, 255)" },
        { "ARGB(255, 0, 174, 66)", "ARGB(255, 47, 111, 237)" },
        { "ImVec4(0 / 255.0f, 174 / 255.0f, 66 / 255.0f, 1.0f)", "ImVec4(47 / 255.0f, 111 / 255.0f, 237 / 255.0f, 1.0f)" },
        { "{0.0f / 255.0f, 174.0f / 255.0f, 66.0f / 255.0f}", "{47.0f / 255.0f, 111.0f / 255.0f, 237.0f / 255.0f}" },
        { "ImVec4(0.00f, 0.68f, 0.26f, 1.00f)", "ImVec4(0.184f, 0.435f, 0.929f, 1.00f)" },
        { "ColorRGB{0, 174 / 255.f, 66 / 255.f}", "ColorRGB{47.0f / 255.0f, 111 / 255.f, 237 / 255.f}" },
        { "ImVec4(0, 174.0f/255.0f, 66.0f / 255.0f, 1)", "ImVec4(47.0f / 255.0f, 111.0f/255.0f, 237.0f / 255.0f, 1)" },
        { "{0.0f, 174.0 / 255.0f, 66.0f / 255, 1.0f}", "{47.0f / 255.0f, 111.0 / 255.0f, 237.0f / 255, 1.0f}" },
        { "{ 0.f, 0.682f, 0.259f, 1.f }", "{ 0.184f, 0.435f, 0.929f, 1.f }" },
        { "wxColour(0,\n         174, 66)", "wxColour(47,\n         111, 237)" },
        { "a #00AE42 b #3DCB73 c", "a #2F6FED b #97B7F6 c" },
        { "wxColour(0x00, 0xAE, 0x42)", "wxColour(0x2F, 0x6F, 0xED)" },
        { "{0x0, 0xae, 0x42, 0xff}", "{0x2f, 0x6f, 0xed, 0xff}" },
        { R"(.bg-\[rgba\(0\,174\,66\,0\.08\)\]{)", R"(.bg-\[rgba\(47\,111\,237\,0\.08\)\]{)" }, // the name of a class in a style sheet
        { R"(rgba\\(0\\,174\\,66)", R"(rgba\\(47\\,111\\,237)" }, // the same in a script
    }));
    CHECK(recolor(before, table) == after);
}

TEST_CASE("wxColour reads a number as blue, green, red, and StateColor as red, green, blue", "[theme]")
{
    const Table table = simple();
    for (const std::string start : { "std::make_pair(", "border_color.append(", "SetBackgroundColor(", "std::pair{", "StateColor(" })
        CHECK(recolor(start + "0x00AE42, 1)", table) == start + "0x2F6FED, 1)");
    // Here a green of the theme is read in either order.
    for (const std::string start : { "wxColour(", "wxColor( ", "x->SetForegroundColour(", "SetBackgroundColour(", "dc.SetTextForeground(", "wxPen(", "wxBrush(",
                                     "StateColor::darkModeColorFor(", "std::pair<wxColour, int>(", "wxColour c = ", "const wxColour green{" }) {
        CHECK(recolor(start + "0x00AE42, 1)", table) == start + "0xED6F2F, 1)");
        CHECK(recolor(start + "0x42AE00, 1)", table) == start + "0xED6F2F, 1)");
    }
}

TEST_CASE("A green of the theme in a form that the rule does not know is found", "[theme]")
{
    const Table table = simple();
    const auto  lines = [&table](const std::string &text) {
        std::vector<size_t> out;
        for (const Found &found : unknown_greens(text, table))
            out.push_back(found.line);
        return out;
    };
    CHECK(lines("a\nr = 0; g = 174; b = 66;") == std::vector<size_t>{ 2 });
    CHECK(lines("Color(0u, 174u, 66u)\n\nColor(0, 175, 266)\ncolor(\"00ae42\")") == std::vector<size_t>{ 1, 4 });
    CHECK(lines("wxColour(0, 174, 66)\n0x00AE42 #00AE42\n#2F6FED 100, 0, 174\nid_100AE425").empty());
}

TEST_CASE("Every green from yellow-green to teal needs a decision", "[theme]")
{
    for (Rgb green : { 0x00AE42, 0x2CAD00, 0x34C400, 0x50E81D, 0x50A90B, 0xB6F34F, 0x88E218, 0xDBFDD5, 0x009688, 0x00675B, 0xF5FFE6 }) {
        INFO(to_text(green));
        CHECK(is_green(green));
        CHECK(unknown_greens("a\ncolor: " + to_text(green), simple()).size() == (green == 0x00AE42 ? 0 : 1));
    }
    for (Rgb other : { 0x2F6FED, 0xFFD700, 0xCCFF00, 0x00BCD4, 0x808080, 0xF0F1F0, 0x101810 }) {
        INFO(to_text(other));
        CHECK_FALSE(is_green(other));
    }
}

TEST_CASE("What is not a color of the theme stays byte for byte", "[theme]")
{
    const Table table = simple();
    const std::string text = GENERATE(as<std::string>(), "", "#00AE4", "#00AE427", "#00AE42F", "x#FF6F00", "0x100AE42", "0x00AE421", "wxColour(0, 174, 67)", "(10, 174, 66)", "(0, 1174, 66)",
                                      "0.68f, 0.26f", "v1.0, 174, 66x", "a0, 174, 66", "0, 174, 660", "0.00f, 0.60f, 0.26f", "0, 174, 66.5", "1.0f, 0.68f, 0.26f", "url(#00AE42x)", "\xC3\xA4 \r\n\t#");
    INFO(text);
    CHECK(recolor(text, table) == text);
}

TEST_CASE("The copy of a source file names the original", "[theme]")
{
    CHECK(source_copy("a #00AE42\r\nb", "C:/x y/a.cpp", simple()) == "#line 1 \"C:/x y/a.cpp\"\na #2F6FED\r\nb");
    // A byte order mark has to stay the first thing in the file.
    CHECK(source_copy("\xEF\xBB\xBF// a", "/a.cpp", simple()) == "\xEF\xBB\xBF#line 1 \"/a.cpp\"\n// a");
}

TEST_CASE("Headers get the colors by name", "[theme]")
{
    const std::string header = names_header(read_table("main = #2F6FED\n#00AE42 = main\n#00FF00 = keep\n"));
    CHECK(header.find("#define ONSLICER_00AE42 47, 111, 237\n") != std::string::npos);
    CHECK(header.find("#define ONSLICER_ABGR_00AE42 0xFFED6F2F\n") != std::string::npos);
    CHECK(header.find("00FF00") == std::string::npos);
    CHECK(header.find("#pragma once") != std::string::npos);
}

TEST_CASE("Lines about filaments can be kept", "[theme]")
{
    const std::string text = "a #00AE42\nfilament_colors = { \"#00AE42\" }\r\nb #00AE42";
    const auto kept_texts = [](const std::string &keep, const std::string &path) {
        std::vector<std::string> out;
        for (const Place &place : places(keep, path, simple()))
            out.push_back(place.text);
        return out;
    };
    CHECK(recolor(text, simple(), { "filament_colors" }) == "a #2F6FED\nfilament_colors = { \"#00AE42\" }\r\nb #2F6FED");

    const std::string keep = "# comment\n\nsrc/a.cpp: filament_colors\nsrc/a.cpp: two: words\nsrc/b.cpp: other\n";
    CHECK(kept_texts(keep, "src/a.cpp") == std::vector<std::string>{ "filament_colors", "two: words" });
    CHECK(kept_texts(keep, "src/c.cpp").empty());
    CHECK(recolor(text, simple(), { "*" }) == text);
}

// The pages come as a few very long lines, in which one green is both the main color and the sign for "it worked".
TEST_CASE("A text with a color in it stands for itself only, not for its line", "[theme]")
{
    const std::string text = "--brand:#00ae42;--success:#00ae42;--tint:#3dcb73";
    CHECK(recolor(text, simple(), { "--success:#00ae42" }) == "--brand:#2f6fed;--success:#00ae42;--tint:#97b7f6");
    CHECK(recolor("f(1, 2); a(0, 174, 66); b(0, 174, 66)", simple(), { "b(0, 174, 66)" }) == "f(1, 2); a(47, 111, 237); b(0, 174, 66)");

    const Table table = simple();
    CHECK(unknown_greens("--a:#11aa33;--b:#22bb44", table, { "--a:#11aa33" }).size() == 1);
    CHECK(unknown_greens("--a:#11aa33;--b:#00ae42", table, { "--a:#11aa33", "--b:#00ae42" }).empty());
    CHECK(unknown_greens("--a:#11aa33;--b:#22bb44", table, { "--a" }).empty()); // no color in it: the whole line
}

TEST_CASE("One place can have another shade than the table says", "[theme]")
{
    const Table table = read_table("main = #2F6FED\ndark = main 50% in #FFFFFF\n#00AE42 = main\n");
    const auto  only  = places("a.cpp: text(0, 174, 66) => dark\n", "a.cpp", table);
    REQUIRE(only.size() == 1);
    CHECK(only[0].text == "text(0, 174, 66)");
    CHECK(recolor("fill(0, 174, 66); text(0, 174, 66);", table, only) == "fill(47, 111, 237); text(151, 183, 246);");
    CHECK(unknown_greens("text(0, 174, 66);", table, only).empty());
    CHECK_THROWS_WITH(places("a.cpp: text(0, 174, 66) => drak\n", "a.cpp", table), Catch::Contains("drak"));
    CHECK_THROWS_WITH(places("a.cpp: text => dark\n", "a.cpp", table), Catch::Contains("text"));
}

static std::vector<std::string> sources(const std::string &folder)
{
    std::vector<std::string> out;
    const auto               root = std::filesystem::path(ONSLICER_SOURCE_DIR);
    for (const auto &entry : std::filesystem::recursive_directory_iterator(root / folder))
        if (entry.path().extension() == ".cpp")
            out.push_back(entry.path().lexically_relative(root).generic_string());
    REQUIRE(out.size() > 100);
    return out;
}

// The shades for "under the mouse" and "pressed" are darker than the main color, because white text stands on them.
TEST_CASE("No text and no link has a shade that is made for a filled button", "[theme]")
{
    const Table table = theme();
    const std::string keep = read("onslicer/theme/keep.txt");
    const std::regex  text(R"(SetForegroundColour|SetTextForeground|ImGuiCol_Text\b|HyperColor|link_col|texture_import_brand)");
    int               looked_at = 0;
    for (const std::string &path : sources("src/slic3r/GUI")) {
        const std::string  shown = recolor(read(path), table, places(keep, path, table));
        std::istringstream in(shown);
        std::string        line, before;
        for (int number = 1; std::getline(in, line); ++number) {
            // The color can be on the line after next: "static wxColour name()", "{", "return ...".
            const std::string whole = before.substr(before.rfind('\n', before.rfind('\n') - 1) + 1) + line;
            before += "\n" + line;
            before = before.substr(before.size() > 400 ? before.size() - 400 : 0);
            if (!std::regex_search(line.find("return") != std::string::npos ? whole : line, text))
                continue;
            ++looked_at;
            for (Rgb shade : { table.names.at("hover"), table.names.at("press") }) {
                const std::string bytes = std::to_string(shade >> 16) + ", " + std::to_string(shade >> 8 & 0xFF) + ", " + std::to_string(shade & 0xFF);
                INFO(path << " line " << number);
                CHECK(line.find(bytes) == std::string::npos);
                CHECK(line.find(to_text(shade)) == std::string::npos);
            }
        }
    }
    CHECK(looked_at > 500);
}

// left.txt: how many texts of a file stay in the plain main color. After a sync it can get more lines, so each line proves its own
// numbers. "not measured" is for a sync without a build. Such a line can stand beside another one for the same file.
static std::map<std::string, int> left_places(const std::string &list, const Table &table)
{
    std::map<std::string, int> out;
    std::istringstream         in(list);
    const std::regex           form(R"(([^:\s]+): ([1-9]\d*) (?:on (#[0-9A-Fa-f]{6}) (\d+\.\d\d)|fine|(not measured)), \S.*)");
    std::set<std::string>      known; // the file, and whether the line is measured
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line.front() == '#')
            continue;
        std::smatch part;
        if (!std::regex_match(line, part, form))
            throw std::runtime_error("left.txt cannot be read: " + line);
        out[part[1].str()] += std::stoi(part[2].str());
        if (!known.insert(part[1].str() + part[5].str()).second)
            throw std::runtime_error("left.txt names a file two times: " + line);
        if (part[3].matched) {
            char is[16];
            std::snprintf(is, sizeof is, "%.2f", contrast(table.main, Rgb(std::stoul(part[3].str().substr(1), nullptr, 16))));
            if (part[4].str() != is)
                throw std::runtime_error("left.txt: the contrast is " + std::string(is) + ": " + line);
        }
    }
    return out;
}

static std::vector<std::string> not_measured(const std::string &list)
{
    std::vector<std::string> out;
    std::istringstream       in(list);
    for (std::string line; std::getline(in, line);)
        if (std::regex_search(line, std::regex(R"(^[^#:][^:]*: \d+ not measured,)")))
            out.push_back(line);
    return out;
}

static std::map<std::string, int> left_places() { return left_places(read("onslicer/theme/left.txt"), theme()); }

// False when a file has more texts in the plain main color than left.txt says. Fewer is only worth a word in `note`: upstream
// repaired or removed one, and that must not hold up a sync. Such an old line can hide one new text in the same file.
static bool fits_the_list(int found, int listed, std::string &note)
{
    note = found < listed ? "onslicer/theme/left.txt says " + std::to_string(listed) + ", but there are only " + std::to_string(found) + ". Correct the number." : "";
    return found <= listed;
}
static void check_the_list(const std::string &path, int found, std::map<std::string, int> &left)
{
    std::string note;
    INFO(path << ": add what is new to onslicer/theme/left.txt as not measured, or correct the number");
    CAPTURE(found, left[path]);
    CHECK(fits_the_list(found, left[path], note));
    if (!note.empty())
        WARN(path << ": " << note);
}

TEST_CASE("One text more than the list says is a fault, one fewer is not", "[theme]")
{
    std::string note;
    CHECK(fits_the_list(2, 2, note));
    CHECK(note.empty());
    CHECK(fits_the_list(1, 2, note));
    CHECK(note.find("only 1") != std::string::npos);
    CHECK(fits_the_list(0, 1, note));
    CHECK_FALSE(note.empty());
    CHECK_FALSE(fits_the_list(3, 2, note));
    CHECK_FALSE(fits_the_list(1, 0, note));
}

TEST_CASE("The list of the texts that stay in the plain main color", "[theme]")
{
    const Table table = simple();
    CHECK(left_places("# a line of text\n\na/b.cpp: 2 on #2D2D31 3.02, the name\nc.css: 1 fine, never seen\n", table) == std::map<std::string, int>{ { "a/b.cpp", 2 }, { "c.css", 1 } });
    CHECK_THROWS_WITH(left_places("a/b.cpp: 2 on #2D2D31 0.00, the name\n", table), Catch::Contains("the contrast is 3.02"));
    CHECK_THROWS_WITH(left_places("a.cpp: 1 fine, x\na.cpp: 1 fine, x\n", table), Catch::Contains("two times"));
    const std::string later = "# a.cpp: 2 not measured, how to write it\na.cpp: 2 on #2D2D31 3.02, the name\na.cpp: 1 not measured, the link\nb.cpp: 1 not measured, x\n";
    CHECK(left_places(later, table) == std::map<std::string, int>{ { "a.cpp", 3 }, { "b.cpp", 1 } });
    CHECK(not_measured(later) == std::vector<std::string>{ "a.cpp: 1 not measured, the link", "b.cpp: 1 not measured, x" });
    CHECK_THROWS_WITH(left_places("a.cpp: 1 not measured, x\na.cpp: 1 not measured, x\n", table), Catch::Contains("two times"));
    for (const char *bad : { "a.cpp: 1 not measured", "a.cpp: not measured, x", "a.cpp: 1 on #2D2D31, the name", "a.cpp: 1 fine", "a.cpp: fine, x", "a.cpp: 0 fine, x", "a.cpp 1 fine, x" })
        CHECK_THROWS_WITH(left_places(bad, table), Catch::Contains("cannot be read"));
    // Said and never red: a shade does not hold up a sync. ctest shows it only with -V.
    if (const std::vector<std::string> lines = not_measured(read("onslicer/theme/left.txt")); !lines.empty()) {
        std::string text = std::to_string(lines.size()) + " lines of onslicer/theme/left.txt are not measured. Look at these texts on the screen:";
        for (const std::string &line : lines)
            text += "\n" + line;
        WARN(text);
    }
    for (const auto &[path, count] : left_places()) {
        INFO(path);
        if (!std::filesystem::exists(std::filesystem::path(ONSLICER_SOURCE_DIR) / path))
            WARN("onslicer/theme/left.txt names a file that is gone: " << path);
        // The two tests below look here only.
        CHECK(std::regex_match(path, std::regex(R"(src/slic3r/GUI/.*\.cpp|src/slic3r/GUI/DeviceWeb/(device_page/src|DeviceWebHtml/web)/.*\.css)")));
    }
}

// One color for all windows in the 3D view, in ImGuiWrapper.cpp. It follows the theme here.
static bool link_follows_the_theme(const std::string &source)
{
    const size_t start = source.find("void ImGuiWrapper::on_change_color_mode(bool is_dark)\n{");
    return start != std::string::npos &&
           source.substr(start, source.find("\n}", start) - start).find("COL_BAMBU = ::Onslicer::link_color(false, is_dark);") != std::string::npos;
}

TEST_CASE("The searches find the same in a file with the line ends of Windows", "[theme]")
{
    const std::string source  = read("src/slic3r/GUI/ImGuiWrapper.cpp");
    const std::string windows = std::regex_replace(source, std::regex("\n"), "\r\n");
    REQUIRE(windows.size() > source.size());
    CHECK(link_follows_the_theme(with_plain_lines(windows)) == link_follows_the_theme(source));
    CHECK((with_plain_lines(windows) == source)); // in brackets: a failure does not print the file
}

// The plain main color reads well on a white ground only. Text that is drawn by hand has to ask for the dark theme itself.
TEST_CASE("Text in the main color asks for the dark theme", "[theme]")
{
    const std::regex text(R"(SetTextForeground|TextColored|text_colored|ImGuiCol_Text\b|HyperColor|link_col)"
                          // Known colors of a text that are set in a line of their own. A new one is not found.
                          R"(|m_HyperTextColor =|LINE_NUMBER_COLOR =|\bbrand_color\(|ImVec4 green\(|\btag_txt +=|\blbl_col =|button_text_color =)"
                          R"(|(m_ams_backup_tip|m_unmatched_add_link|m_status_label|m_wiki_ctrl)->SetForegroundColour)");
    const std::regex asks(R"(darkModeColorFor|Onslicer::link_color|dark_mode|is_dark)");
    const std::regex main(R"(\b0, *174, *66\b|(0x|#)00AE42|\b0(\.0*f?)?, *0\.68\d*f?, *0\.2[56]\d*f?)"
                          R"(|\b0(\.0*f?)?, *174(\.0*f?)? */ *255(\.0*f?)?, *66(\.0*f?)? */ *255)"
                          R"(|\b(AUFILE_BRAND|BrandGreen|ONSLICER_00AE42|m_NormalColor|col_brand|brand)\b)", std::regex::icase);
    const std::regex comment(R"(^\s*//)");
    std::map<std::string, int> left = left_places();
    int looked_at = 0;
    for (const std::string &path : sources("src/slic3r/GUI")) {
        const std::string  source = read(path);
        std::istringstream in(source);
        std::string        line, found;
        int                here = 0;
        if (path == "src/slic3r/GUI/ImGuiWrapper.cpp" && !link_follows_the_theme(source)) {
            ++here;
            found += " COL_BAMBU";
        }
        for (int number = 1; std::getline(in, line); ++number)
            if (!std::regex_search(line, comment) && std::regex_search(line, text)) {
                ++looked_at;
                if (std::regex_search(line, main) && !std::regex_search(line, asks)) {
                    ++here;
                    found += " " + std::to_string(number);
                }
            }
        INFO("lines" << found);
        check_the_list(path, here, left);
    }
    CHECK(looked_at > 400);
}

// White signs stand on the circles, so they keep the main color in the dark theme.
TEST_CASE("The circles of the numbered steps keep the main color in both themes", "[theme]")
{
    const std::string source = read("src/slic3r/GUI/Widgets/StepCtrl.cpp");
    const std::regex  fill(R"(dc\.Set(Pen|Brush)\(wx(Pen|Brush)\((::Onslicer::fill_color\()?clr_step\.)");
    // Not StepCtrl::doRender: its circles are gray.
    for (const char *of : { "StepIndicator", "FilamentStepIndicator" }) {
        INFO(of);
        const size_t start = source.find("\nvoid " + std::string(of) + "::doRender(");
        REQUIRE(start != std::string::npos);
        const std::string body  = source.substr(start, source.find("\n}", start) - start);
        int               count = 0;
        for (std::sregex_iterator it(body.begin(), body.end(), fill), none; it != none; ++it, ++count)
            CHECK((*it)[3].matched);
        CHECK(count == 2);
    }
}

// Three pages set the main color and then draw with DrawTextWithEllipsis(), which sets a color of its own.
static bool never_shows_the_main_color(const std::string &source)
{
    const size_t start = source.find("::DrawTextWithEllipsis(wxDC");
    if (start == std::string::npos || source.find("dc.SetTextForeground(StateColor::darkModeColorFor(", start) >= source.find("dc.DrawText(", start))
        return false;
    const std::regex green(R"(SetTextForeground\(wxColour\(0, *174, *66\)\))");
    for (std::sregex_iterator it(source.begin(), source.end(), green), none; it != none; ++it)
        if (source.find("DrawTextWithEllipsis(", it->position()) >= source.find("dc.DrawText(", it->position()))
            return false;
    return true;
}

TEST_CASE("The lists of machines and tasks draw their texts in a color of their own", "[theme]")
{
    const std::string draws = "void A::DrawTextWithEllipsis(wxDC &dc) {\n    dc.SetTextForeground(StateColor::darkModeColorFor(x));\n    dc.DrawText(t);\n}\n";
    const std::string green = "dc.SetTextForeground(wxColour(0, 174, 66));\n";
    CHECK(never_shows_the_main_color(green + "DrawTextWithEllipsis(dc);\n" + draws));
    CHECK_FALSE(never_shows_the_main_color(green + "dc.DrawText(t);\n" + draws));
    CHECK_FALSE(never_shows_the_main_color("void A::DrawTextWithEllipsis(wxDC &dc) {\n    dc.DrawText(t);\n}\n"));
    CHECK_FALSE(never_shows_the_main_color(green));
    // The fork changes nothing in these files, so a new way to draw there is said and does not hold up a sync.
    for (const char *path : { "src/slic3r/GUI/MultiMachineManagerPage.cpp", "src/slic3r/GUI/MultiTaskManagerPage.cpp", "src/slic3r/GUI/SendMultiMachinePage.cpp" })
        if (!std::filesystem::exists(std::filesystem::path(ONSLICER_SOURCE_DIR) / path) || !never_shows_the_main_color(read(path)))
            WARN(path << " draws in another way now. Is its line in onslicer/theme/left.txt still true? Look at its texts in the dark theme.");
}

// The shades for text that a style sheet of the Device tab has to define for both themes, and does not.
static int missing_shades(const std::string &path, const std::string &css)
{
    const auto has = [&css](const std::string &text, size_t from, size_t to = std::string::npos) { return css.find(text, from) < to; };
    int        out = 0;
    const bool page = path == "src/slic3r/GUI/DeviceWeb/device_page/src/styles.css";
    if (page || path == "src/slic3r/GUI/DeviceWeb/DeviceWebHtml/web/css/tokens.css") {
        // The light theme comes first in both, and --ams-brand stands next to it.
        const size_t      first = css.find("--ams-brand:"), second = first == std::string::npos ? first : css.find("--ams-brand:", first + 1);
        const std::string name  = page ? "--ams-brand-text: " : "--ams-brand-text:";
        out += !has(name + "#00ae42;", first, second) || !has(name + "#3cd000;", second);
    }
    if (page) {
        // The page for filaments has the dark theme first.
        const size_t light = css.find("[data-theme=\"light\"] {");
        out += !has("--text-color-fm-brand: #3cd000;", 0, light) || !has("--text-color-fm-brand: #2cad00;", light);
        out += !has("--text-color-fm-brand-hover: #5ce620;", 0, light) || !has("--text-color-fm-brand-hover: #34c400;", light);
    }
    return out;
}

TEST_CASE("Text in the main color on the pages of the Device tab has a shade of its own", "[theme]")
{
    const std::string styles = "src/slic3r/GUI/DeviceWeb/device_page/src/styles.css";
    CHECK(missing_shades(styles, "") == 3); // the search does find them
    CHECK(missing_shades("src/slic3r/GUI/DeviceWeb/DeviceWebHtml/web/css/tokens.css", "--ams-brand:#00ae42;--ams-brand-text:#00ae42;--ams-brand:#00ae42;") == 1);
    const std::regex           color(R"((^|[;{\s])color:\s*(var\(--ams-brand[,)]|#00ae42|#34c400))", std::regex::icase);
    std::map<std::string, int> left = left_places();
    int                        looked_at = 0;
    for (const char *folder : { "src/slic3r/GUI/DeviceWeb/device_page/src", "src/slic3r/GUI/DeviceWeb/DeviceWebHtml/web" })
        for (const auto &entry : std::filesystem::recursive_directory_iterator(std::filesystem::path(ONSLICER_SOURCE_DIR) / folder))
            if (entry.path().extension() == ".css") {
                const std::string path = entry.path().lexically_relative(ONSLICER_SOURCE_DIR).generic_string(), css = read(path);
                check_the_list(path, missing_shades(path, css) + int(std::distance(std::sregex_iterator(css.begin(), css.end(), color), std::sregex_iterator())), left);
                ++looked_at;
            }
    CHECK(looked_at > 8);
}

TEST_CASE("The dark theme still has an answer of its own for each tint", "[theme]")
{
    // StateColor.cpp: light color -> dark color. Two greens that became one blue would lose a line of it.
    const std::string text = recolor(read("src/slic3r/GUI/Widgets/StateColor.cpp"), theme());
    const std::regex  line(R"~(\n    \{"(#[0-9A-F]{6})", *"#[0-9A-F]{6}"\})~", std::regex::icase);
    std::set<std::string> seen;
    for (std::sregex_iterator it(text.begin(), text.end(), line), none; it != none; ++it)
        CHECK(seen.insert(to_text(Rgb(std::stoul((*it)[1].str().substr(1), nullptr, 16)))).second);
    CHECK(seen.size() > 20);
    // The ground of the version in the About window stands on a picture in the main color. The dark theme must not change it.
    const Rgb main = theme().main, ground = theme().colors.at(0x00AF42);
    CHECK(ground != main);
    for (int shift : { 0, 8, 16 })
        CHECK(std::abs(int(main >> shift & 0xFF) - int(ground >> shift & 0xFF)) <= 2);
}

TEST_CASE("The dark partner of a green has no green in it", "[theme]")
{
    // StateColor.cpp writes the light color as "#RRGGBB" or by a name from StateColor.hpp. Weak greens count here too.
    const Table       table = theme();
    const std::string names = read("src/slic3r/GUI/Widgets/StateColor.hpp"), text = read("src/slic3r/GUI/Widgets/StateColor.cpp");
    const std::regex  line(R"~(\n    \{(?:ThemeColor::(\w+)|"#([0-9A-F]{6})"), *"#([0-9A-F]{6})"\})~", std::regex::icase);
    const auto        number = [](const std::string &hex) { return Rgb(std::stoul(hex, nullptr, 16)); };
    int               partners = 0;
    for (std::sregex_iterator it(text.begin(), text.end(), line), none; it != none; ++it) {
        std::string light = (*it)[2];
        if (std::smatch found; (*it)[1].matched) {
            if (!std::regex_search(names, found, std::regex("wxColour " + (*it)[1].str() + R"(\{ONSLICER_([0-9A-F]{6})\})", std::regex::icase)))
                continue; // not a color of the theme
            light = found[1];
        }
        const auto theme_color = table.colors.find(number(light));
        if (theme_color == table.colors.end() || theme_color->second == theme_color->first)
            continue;
        ++partners;
        const Rgb  before = number((*it)[3]);
        const auto known  = table.colors.find(before);
        const Rgb  dark   = known == table.colors.end() ? before : known->second;
        INFO("#" << light << " -> " << to_text(before) << " -> " << to_text(dark));
        const int red = dark >> 16 & 0xFF, green = dark >> 8 & 0xFF, blue = dark & 0xFF;
        CHECK_FALSE((green > red && green >= blue));
    }
    CHECK(partners >= 8);
}

TEST_CASE("Numbers that are no colors do not count", "[theme]")
{
    const Table table = read_table("main = #2F6FED\n#00AE42 = main\n#00FF00 = keep\n");
    CHECK(unknown_greens("glRotated(90.0, 0.0, 1.0, 0.0);\nSetScrollbars(0, 100, 1, 2);\n(code & 0x0000F000)\n"
                         "  // wxColour(0, 180, 60)\nImVec4(0.0f, 0.68f, 0.26f, 0.78f)\ncolor = #00FF00; color = { 0.f, 1.f, 0.f };\n"
                         "std::string s; // number 200, 20\n", table).empty());
    CHECK(unknown_greens("x(0, 180, 60); // color\ncolor(\"//\", 0, 180, 60)", table).size() == 2);
    for (const std::string kept : { "#00FF00 wxColour(0, 255, 0)", "{0.0f, 1.0f, 0.0f, 1.0f}" })
        CHECK(recolor(kept, table) == kept);
    CHECK(unknown_greens("f(0, 174u, 66)", table).size() == 1); // the theme's own green counts everywhere
}

TEST_CASE("A green that nobody has decided about is found", "[theme]")
{
    const std::string text = "#00AE42 #FF6F00 #808080 #001200 #F0F8F0\nwxColour(0, 180, 60)\nkeep me #11AA33\n#F1F1F1 ImVec4(0.1f, 0.9f, 0.3f)";
    const auto        found = unknown_greens(text, simple(), { "keep me" });
    REQUIRE(found.size() == 2);
    CHECK(to_text(found[0].color) == "#00B43C");
    CHECK(found[0].line == 2);
    CHECK(found[1].line == 4);
}
