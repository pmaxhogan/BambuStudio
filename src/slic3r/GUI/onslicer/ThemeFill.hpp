#ifndef ONSLICER_THEME_FILL_HPP
#define ONSLICER_THEME_FILL_HPP

#include "onslicer/ThemeColors.hpp"

#include <wx/colour.h>

namespace Onslicer {

// In the dark theme the main color is lighter, so that lines and text can be read on the dark ground. White text on that
// lighter color is hard to read, so a filled button keeps the main color in both themes.
inline wxColour fill_color(const wxColour &color)
{
    return color == wxColour(ONSLICER_21A452) ? wxColour(ONSLICER_00AE42) : color;
}

} // namespace Onslicer

#endif
