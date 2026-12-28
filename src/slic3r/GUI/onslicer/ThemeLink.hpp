#ifndef ONSLICER_THEME_LINK_HPP
#define ONSLICER_THEME_LINK_HPP

#include "onslicer/ThemeColors.hpp"

#include <imgui/imgui.h>

namespace Onslicer {

// A link in the 3D view, or another text in the main color. Upstream has one color for both themes, and the main color of the fork is too dark for text on
// a dark ground.
inline ImColor link_color(bool is_under_mouse, bool is_dark_theme)
{
    if (is_dark_theme)
        return is_under_mouse ? ImColor(ONSLICER_5CE620) : ImColor(ONSLICER_3CD000);
    return is_under_mouse ? ImColor(ONSLICER_00F05B) : ImColor(ONSLICER_00AE42);
}

} // namespace Onslicer

#endif
