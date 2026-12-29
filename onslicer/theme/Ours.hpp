#ifndef ONSLICER_THEME_OURS_HPP
#define ONSLICER_THEME_OURS_HPP

// ours() of Names.hpp for the texts of wxWidgets. Only the calls that names.txt lists go through here, in the copies that
// the build makes (see theme.cmake).

#include "Names.hpp"

#include <wx/string.h>

#include <string>

namespace Onslicer {

inline wxString ours(const wxString &text) { return wxString::FromUTF8(ours(std::string(text.utf8_str())).c_str()); }

} // namespace Onslicer

#endif
