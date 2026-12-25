#include <catch2/catch.hpp>

#include <string>

#include "libslic3r/onslicer/GCodeName.hpp"

using Onslicer::gcode_name;

TEST_CASE("A usual object name is written to G-code as it is", "[gcode_name]")
{
    for (const std::string &name : { std::string(), std::string("part.stl"), std::string("Plain part-1 (2).stl"), std::string("a_b~2;c=\"d\"'e'%"),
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
    for (int c = 0; c < 0x20; ++c)
        CHECK(gcode_name(std::string(1, char(c))) == "_");
}

TEST_CASE("The neighbours of the Unicode line ends, and cut off characters, stay", "[gcode_name]")
{
    for (const std::string &name : { std::string("\xE2\x80\xA7"), std::string("\xE2\x80\xAA"), std::string("a\xE2\x80"), std::string("a\xE2"), std::string("\x80\xA8") })
        CHECK(gcode_name(name) == name);
}
