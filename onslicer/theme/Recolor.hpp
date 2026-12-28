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
#include <optional>
#include <string>
#include <vector>

namespace Onslicer { namespace Theme {

using Rgb = uint32_t; // 0xRRGGBB

struct Table
{
    Rgb                main { 0 };
    std::map<Rgb, Rgb> colors;       // green -> the color of the fork
    std::map<std::string, Rgb> names; // main, dark, hover, press
};

// A line of keep.txt. If `text` has a color in it, only this text is meant, wherever it stands. If not, all lines with it.
struct Place
{
    Place(const char *text) : Place(std::string(text)) {}
    Place(std::string text, std::optional<Rgb> color = {});
    std::string        text;             // "*": the whole file
    bool               whole_line;
    std::optional<Rgb> color;            // the shade at this place. None: it keeps its green
};

// colors.txt. Throws std::runtime_error with the number of the line that is wrong.
Table read_table(const std::string &text);

// Finds #RRGGBB, #RRGGBBAA, 0xRRGGBB, 0xAABBGGRR, "0, 174, 66", "0 / 255.0f, 174 / 255.0f, 66 / 255.0f" and "0.00f, 0.68f, 0.26f".
// What `keep` names stays as it is, or gets the shade that it asks for.
std::string recolor(const std::string &text, const Table &table, const std::vector<Place> &keep = {});

// The copy of a C++ file that the build compiles. Errors, debug information and crash reports name the original, `path`.
std::string source_copy(const std::string &text, const std::string &path, const Table &table, const std::vector<Place> &keep = {});

// Headers are not copied, because files outside of the GUI folder include them too. They take the colors from this file:
// ONSLICER_00AE42 is what the fork shows for #00AE42, as "red, green, blue".
std::string names_header(const Table &table);

struct Found
{
    Rgb    color { 0 };
    size_t line { 0 };               // from 1
};
// Greens that would stay without a decision: those that the table does not know, by their hue, in lines about colors, and
// those of the table in a form that recolor() does not know, in all lines. What `keep` names does not count.
std::vector<Found> unknown_greens(const std::string &text, const Table &table, const std::vector<Place> &keep = {});

// keep.txt: "path: text" or "path: text => name of a shade" on each line. The places in one file.
// Throws std::runtime_error for a shade that the table does not name, or a text without a color before "=>".
std::vector<Place> places(const std::string &keep_file, const std::string &path, const Table &table);

double      contrast(Rgb a, Rgb b);  // WCAG, 1 to 21
bool        is_green(Rgb color);     // from yellow-green to teal, if somebody can see it
std::string to_text(Rgb color);      // #RRGGBB

}} // namespace Onslicer::Theme

#endif // onslicer_theme_Recolor_hpp_
