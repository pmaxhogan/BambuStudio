#include <catch2/catch.hpp>

#include "onslicer/theme/Check.hpp"
#include "slic3r/GUI/onslicer/ThemeLink.hpp"

#include <filesystem>

using namespace Onslicer::Theme;

static std::string shown(const ImColor &color)
{
    const auto byte = [](float value) { return Rgb(value * 255.f + 0.5f); };
    CHECK(color.Value.w == 1.f);
    return to_text(byte(color.Value.x) << 16 | byte(color.Value.y) << 8 | byte(color.Value.z));
}

TEST_CASE("A link in the 3D view has a color for each theme, and another one under the mouse", "[theme]")
{
    const Table table = read_table(read_file(std::filesystem::path(ONSLICER_SOURCE_DIR) / "onslicer/theme/colors.txt"));
    const auto  at    = [&table](Rgb green) { return to_text(table.colors.at(green)); };
    CHECK(shown(Onslicer::link_color(false, false)) == at(0x00AE42));
    CHECK(shown(Onslicer::link_color(true, false)) == at(0x00F05B));
    CHECK(shown(Onslicer::link_color(false, true)) == at(0x3CD000));
    CHECK(shown(Onslicer::link_color(true, true)) == at(0x5CE620));
}
