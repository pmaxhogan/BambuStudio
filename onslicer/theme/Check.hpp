#ifndef ONSLICER_THEME_CHECK_HPP
#define ONSLICER_THEME_CHECK_HPP

// The files of the source tree that the theme looks at, and the check that each green in them has a decision.

#include "Recolor.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace Onslicer { namespace Theme {

std::string read_file(const std::filesystem::path &path);
bool        is_page(const std::filesystem::path &path); // a picture or a web page
bool        is_tool(const std::filesystem::path &path); // the tools for the web pages are in the source tree too

// One line for each thing to decide about: a green in these folders below root that would stay, and a line of keep.txt
// that is no longer needed. Also looks at the source of the pages that the build makes, which is recolored only when it
// is made. Not at tests, and not at pages for developers.
std::vector<std::string> check_folders(const std::filesystem::path &root, const std::vector<std::string> &folders, const Table &table, const std::string &keep_file);

}} // namespace Onslicer::Theme

#endif
