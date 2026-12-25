#include "NativeDialog.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Onslicer {

bool is_blocked_by_dialog(void *window)
{
#ifdef _WIN32
    return window != nullptr && ::IsWindowEnabled(static_cast<HWND>(window)) == FALSE; // a modal dialog disables its owner
#else
    (void) window;
    return false;
#endif
}

} // namespace Onslicer
