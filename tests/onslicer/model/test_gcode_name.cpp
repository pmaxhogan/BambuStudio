#include <catch2/catch.hpp>

#include <random>
#include <string>
#include <vector>

#include "libslic3r/onslicer/GCodeName.hpp"

using Onslicer::gcode_name;
using Onslicer::on_one_line;

TEST_CASE("A usual object name is written to G-code as it is", "[gcode_name]")
{
    for (const std::string &name : { std::string(), std::string("part.stl"), std::string("Plain part-1 (2).stl"), std::string("a_b~2,c=d%*:&"),
                                     std::string("Gr\xC3\xB6\xC3\x9F" "e"), std::string("\xE6\x97\xA5\xE6\x9C\xAC"), std::string("\xF0\x9F\x98\x80") })
        CHECK(gcode_name(name) == name);
}

TEST_CASE("Control characters and Unicode line ends in an object name become underscores", "[gcode_name]")
{
    CHECK(gcode_name("a\nb") == "a_b");
    CHECK(gcode_name("a\r\nb") == "a__b");
    CHECK(gcode_name("a\tb") == "a_b");
    CHECK(gcode_name("a\x7F" "b") == "a_b");
    CHECK(gcode_name("\n\n") == "__");
    CHECK(gcode_name(std::string("a\0b", 3)) == "a_b");
    CHECK(gcode_name("a\xE2\x80\xA8" "b\xE2\x80\xA9") == "a_b_");
    CHECK(gcode_name("a\xC2\x85" "b") == "a_b");
    for (int c = 0; c < 0x20; ++c)
        CHECK(gcode_name(std::string(1, char(c))) == "_");
}

TEST_CASE("The neighbours of the Unicode line ends, and cut off characters, stay", "[gcode_name]")
{
    for (const std::string &name : { std::string("\xE2\x80\xA7"), std::string("\xE2\x80\xAA"), std::string("a\xE2\x80"), std::string("a\xE2"), std::string("\x80\xA8"),
                                     std::string("\xC2\x84"), std::string("\xC2\x86"), std::string("a\xC2"), std::string("\x85") })
        CHECK(gcode_name(name) == name);
}

TEST_CASE("Characters that start a comment, quote or escape in an object name become underscores", "[gcode_name]")
{
    CHECK(gcode_name("a;b#c\"d'e\\f") == "a_b_c_d_e_f");
}

TEST_CASE("A long object name is cut at the start of a character", "[gcode_name]")
{
    const std::string most(200, 'a');
    CHECK(gcode_name(most) == most);
    CHECK(gcode_name(most + "b") == most);
    CHECK(gcode_name(std::string(1000000, 'a')) == most);
    // 199 bytes and then a character of two, three and four bytes: no part of it stays.
    const std::string less(199, 'a');
    for (const std::string &character : { std::string("\xC3\xB6"), std::string("\xE6\x97\xA5"), std::string("\xF0\x9F\x98\x80") }) {
        CHECK(gcode_name(less + character) == less);
        CHECK(gcode_name(less.substr(0, 200 - character.size()) + character + "b") == less.substr(0, 200 - character.size()) + character);
    }
    // Bytes that are no text are cut too, and the rest is not empty.
    CHECK(gcode_name(std::string(300, '\x80')).size() == 197);
    // The names for custom G-code are not cut.
    CHECK(on_one_line(std::string(1000, 'a')).size() == 1000);
}

TEST_CASE("A long object name gives the same whether all of it is read or only its beginning", "[gcode_name]")
{
    // The whole name is made clean, then it is cut.
    const auto all_of_it = [](const std::string &name) {
        std::string out = on_one_line(name);
        if (out.size() > 200) {
            size_t end = 200;
            for (int i = 0; i < 3 && (static_cast<unsigned char>(out[end]) & 0xC0) == 0x80; ++i) --end;
            out.resize(end);
        }
        for (char &c : out)
            if (c == ';' || c == '#' || c == '"' || c == '\'' || c == '\\') c = '_';
        return out;
    };
    size_t     different = 0;
    const auto compare   = [&](const std::string &name) { different += gcode_name(name) != all_of_it(name); };
    // Line ends, whole characters of one to four bytes, and parts of them.
    const std::vector<std::string> pieces = { "\xE2\x80\xA8", "\xE2\x80\xA9", "\xC2\x85", "\n", "\r\n", "a", ";", "\xC3\xB6", "\xE6\x97\xA5", "\xF0\x9F\x98\x80",
                                              "\xE2", "\xE2\x80", "\x80", "\xA8", "\xC2", "\x85", "\xFF", std::string(1, '\0') };
    // Each piece as often as it takes to reach the places where something is cut, with every pair of pieces behind it.
    for (const std::string &many : pieces)
        for (size_t count = 194; count <= 206; ++count) {
            std::string start;
            for (size_t i = 0; i < count; ++i) start += many;
            for (const std::string &one : pieces)
                for (const std::string &two : pieces) {
                    compare(start + one + two);
                    compare(one + start + two + "bcd");
                }
        }
    CHECK(different == 0);

    std::mt19937 random(1);
    for (int i = 0; i < 40000; ++i) {
        // Any bytes, or pieces, or mostly the longest line end. Some are short, most are longer than what is read.
        const size_t size = random() % 900, kind = random() % 3;
        std::string  name;
        while (name.size() < size) {
            if (kind == 0) name += char(random());
            else if (kind == 1 || random() % 40 == 0) name += pieces[random() % pieces.size()];
            else name += pieces[0];
        }
        compare(name);
    }
    CHECK(different == 0);
}

TEST_CASE("A name on one line keeps everything but the line ends and control characters", "[gcode_name]")
{
    CHECK(on_one_line("a;b#c\"d'e\\f g") == "a;b#c\"d'e\\f g");
    CHECK(on_one_line("a\r\nb\tc\xC2\x85" "d\xE2\x80\xA8" "e") == "a__b_c_d_e");
}
