#ifndef ONSLICER_THEME_NAMES_HPP
#define ONSLICER_THEME_NAMES_HPP

// Where a text of upstream means this app, the package shows the fork's name. The upstream files stay as they are: the
// copies of the pages that the build makes for the theme get the name too (see theme.cmake).

#include <string>
#include <vector>

namespace Onslicer { namespace Theme {

// The text keys that names.txt lists for one file, "<path>: <key>" on each line.
std::vector<std::string> keys_of(const std::string &names_file, const std::string &path);

// Puts the fork's name in place of upstream's in the lines of these keys, in all languages. A line is `"<key>": "<text>"`.
// Throws std::runtime_error for a key that has no line with upstream's name.
std::string rename_keys(const std::string &text, const std::vector<std::string> &keys);

}} // namespace Onslicer::Theme

#endif
