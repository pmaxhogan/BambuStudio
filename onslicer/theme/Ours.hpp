#ifndef ONSLICER_THEME_OURS_HPP
#define ONSLICER_THEME_OURS_HPP

// The fork's name in a text of the app, after it was translated: the translations keep upstream's texts and keys. Only
// the calls that names.txt lists go through here, in the copies that the build makes (see theme.cmake).

#include "Names.hpp"

#include <wx/string.h>

#include <string>

namespace Onslicer {

inline wxString ours(wxString text)
{
    for (const char *name : Theme::THEIR_NAMES)
        text.Replace(wxString::FromUTF8(name), wxString::FromUTF8(Theme::OUR_NAME));
    return text;
}
inline std::string ours(std::string text)
{
    for (const std::string name : Theme::THEIR_NAMES)
        for (size_t at = text.find(name); at != std::string::npos; at = text.find(name, at))
            text.replace(at, name.size(), Theme::OUR_NAME);
    return text;
}
inline std::string ours(const char *text) { return ours(std::string(text)); }

} // namespace Onslicer

#endif
