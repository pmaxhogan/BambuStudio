#ifndef ONSLICER_THEME_NAMES_HPP
#define ONSLICER_THEME_NAMES_HPP

// Where a text of upstream means this app, the fork's name is shown. The upstream files stay as they are: the copies of
// the pages and of the C++ files that the build makes for the theme get the name too (see theme.cmake).

#include <string>
#include <vector>

namespace Onslicer { namespace Theme {

inline constexpr const char *OUR_NAME = "Onslicer";
// Upstream's name, and how the translations that change it write it.
inline constexpr const char *THEIR_NAMES[] = { "Bambu Studio", "BambuStudio", "Studio Bambu", "Bambu St\xC3\xBA" "di\xC3\xB3", "Bambu St\xC3\xBC" "dyo" };

// The text keys that names.txt lists for one file, "<path>: <key>" on each line.
std::vector<std::string> keys_of(const std::string &names_file, const std::string &path);

// Puts the fork's name in place of upstream's in the lines of these keys, in all languages. A line is `"<key>": "<text>"`.
// Throws std::runtime_error for a key that has no line with upstream's name.
std::string rename_keys(const std::string &text, const std::vector<std::string> &keys);

// Wraps the C++ code that names.txt lists for a file in ::Onslicer::ours() (Ours.hpp), without moving a line. An entry
// with quotes is a text: every _L() and _u8L() call that starts with it is wrapped. Any other entry is an expression,
// wrapped wherever it stands. Throws std::runtime_error for an entry that is not there.
std::string wrap_texts(const std::string &code, const std::vector<std::string> &entries);

}} // namespace Onslicer::Theme

#endif
