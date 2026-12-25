#ifndef ONSLICER_NATIVE_DIALOG_HPP
#define ONSLICER_NATIVE_DIALOG_HPP

namespace Onslicer {

// Windows: does a dialog of the system, such as the file picker, keep this window (HWND) from being used? wxWidgets does not
// know about these dialogs, and goes on with its CallAfter() actions while one is open. False on other systems: there
// wxWidgets holds these actions back.
bool is_blocked_by_dialog(void *window);

} // namespace Onslicer

#endif
