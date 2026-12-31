#ifndef ONSLICER_THEME_NAMES_HPP
#define ONSLICER_THEME_NAMES_HPP

// Where a text of upstream means this app, the fork's name is shown. The upstream files stay as they are: the copies of
// the pages and of the C++ files that the build makes for the theme get the name too (see theme.cmake).

#include <string>
#include <vector>

namespace Onslicer {

namespace Theme {

inline constexpr const char *OUR_NAME = "Onslicer";
// Upstream's name, and how the translations that change it write it.
inline constexpr const char *THEIR_NAMES[] = {
    "Bambu Studio", "BambuStudio", "Studio Bambu",
    "Bambu St\xC3\xBA" "di\xC3\xB3",                                      // Hungarian, both letters with an accent
    "Bambu Studi\xC3\xB3",                                                // Hungarian, one
    "Bambu Studiu",                                                       // Czech, in "in ..."
    "Bambu St\xC3\xBC" "dyo",                                              // Turkish
    "Bambu Est\xC3\xBA" "dio",                                             // Portuguese of Brazil
    "\xEB\xB1\x80\xEB\xB6\x80 \xEC\x8A\xA4\xED\x8A\x9C\xEB\x94\x94\xEC\x98\xA4", // Korean
};

} // namespace Theme

// The fork's name in a text of the app, after it was translated: the translations keep upstream's texts and keys.
inline std::string ours(std::string text)
{
    for (const std::string name : Theme::THEIR_NAMES)
        for (size_t at = text.find(name); at != std::string::npos; at = text.find(name, at))
            text.replace(at, name.size(), Theme::OUR_NAME);
    return text;
}
inline std::string ours(const char *text) { return ours(std::string(text)); }

namespace Theme {

// The text keys that names.txt lists for one file, "<path>: <key>" on each line.
std::vector<std::string> keys_of(const std::string &names_file, const std::string &path);

// Puts the fork's name in place of upstream's in the lines of these keys, in all languages. A line is `"<key>": "<text>"`.
// Throws std::runtime_error for a key that has no line with upstream's name.
std::string rename_keys(const std::string &text, const std::vector<std::string> &keys);

// Wraps the C++ code that names.txt lists for a file in ::Onslicer::ours() (Ours.hpp), without moving a line. An entry is
// "<count> <what>". What in quotes is a text: the _L() and _u8L() calls that start with it are wrapped. = and a whole literal
// in quotes is a literal that is not translated, where it is assigned. Otherwise it is an expression. Comments do not count. Throws std::runtime_error if it is not there exactly <count> times: a change of
// upstream has to be looked at, also one that adds a place.
std::string wrap_texts(const std::string &code, const std::vector<std::string> &entries);

}} // namespace Onslicer::Theme

#endif
