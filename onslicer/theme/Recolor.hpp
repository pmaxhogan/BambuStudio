#ifndef onslicer_theme_Recolor_hpp_
#define onslicer_theme_Recolor_hpp_

// The fork has a main color of its own. The upstream files stay as they are: the build makes copies of them in which
// every green of the theme is replaced by the color that colors.txt gives for it (see theme.cmake).
//
// This works on the text of the files on purpose, and never on a color that is about to be drawn: the same green is also
// the color of a real filament, and that one has to stay.

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Onslicer { namespace Theme {

using Rgb = uint32_t; // 0xRRGGBB

struct Table
{
    Rgb                main { 0 };
    std::map<Rgb, Rgb> colors;       // green -> the color of the fork
};

// colors.txt. Throws std::runtime_error with the number of the line that is wrong.
Table read_table(const std::string &text);

// Finds #RRGGBB, #RRGGBBAA, 0xRRGGBB, 0xAABBGGRR, "0, 174, 66", "0 / 255.0f, 174 / 255.0f, 66 / 255.0f" and "0.00f, 0.68f, 0.26f".
// A line that contains one of `keep` stays as it is.
std::string recolor(const std::string &text, const Table &table, const std::vector<std::string> &keep = {});

// The copy of a C++ file that the build compiles. Errors, debug information and crash reports name the original, `path`.
std::string source_copy(const std::string &text, const std::string &path, const Table &table, const std::vector<std::string> &keep = {});

// Headers are not copied, because files outside of the GUI folder include them too. They take the colors from this file:
// ONSLICER_00AE42 is what the fork shows for #00AE42, as "red, green, blue".
std::string names_header(const Table &table);

struct Found
{
    Rgb    color { 0 };
    size_t line { 0 };               // from 1
};
// Greens that would stay without a decision: those that the table does not know, by their hue, in lines about colors, and
// those of the table in a form that recolor() does not know, in all lines. Lines that contain one of `keep` do not count.
std::vector<Found> unknown_greens(const std::string &text, const Table &table, const std::vector<std::string> &keep = {});

// keep.txt: "path: text" on each line. The texts for one file. "*" stands for all of its lines.
std::vector<std::string> kept_texts(const std::string &keep_file, const std::string &path);

double      contrast(Rgb a, Rgb b);  // WCAG, 1 to 21
bool        is_green(Rgb color);
std::string to_text(Rgb color);      // #RRGGBB

}} // namespace Onslicer::Theme

#endif // onslicer_theme_Recolor_hpp_
