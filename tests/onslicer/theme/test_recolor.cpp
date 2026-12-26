#include <catch2/catch.hpp>

#include "onslicer/theme/Recolor.hpp"

#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>

using namespace Onslicer::Theme;

static std::string read(const std::string &path)
{
    std::ifstream in(std::string(ONSLICER_SOURCE_DIR) + "/" + path, std::ios::binary);
    REQUIRE(in);
    return { std::istreambuf_iterator<char>(in), {} };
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
        const bool yellowish = green == 0xA5F960 || green == 0xEBFFD7; // the light end of a gradient
        CHECK((is_green(green) || yellowish));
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
    for (Rgb tint : { 0xEDFAF2, 0xEBF9F0, 0xDBFDE7, 0xDBFCE8 })
        CHECK(contrast(text, at(tint)) > 9.);
    for (Rgb tint : { 0x2B4036, 0x1F3529 })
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
    CHECK(recolor(text, simple(), { "filament_colors" }) == "a #2F6FED\nfilament_colors = { \"#00AE42\" }\r\nb #2F6FED");

    const std::string keep = "# comment\n\nsrc/a.cpp: filament_colors\nsrc/a.cpp: two: words\nsrc/b.cpp: other\n";
    CHECK(kept_texts(keep, "src/a.cpp") == std::vector<std::string>{ "filament_colors", "two: words" });
    CHECK(kept_texts(keep, "src/c.cpp").empty());
    CHECK(recolor(text, simple(), { "*" }) == text);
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
