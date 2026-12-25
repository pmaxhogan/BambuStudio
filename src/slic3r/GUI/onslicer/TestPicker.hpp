#ifndef slic3r_GUI_Onslicer_TestPicker_hpp_
#define slic3r_GUI_Onslicer_TestPicker_hpp_

#include <functional>

namespace Slic3r { namespace GUI { namespace Onslicer {

// Tests only, macOS only: cancels the file picker that is open `seconds` from now. done() gets whether there was one.
void cancel_file_picker_after(int seconds, std::function<void(bool)> done);

}}} // namespace Slic3r::GUI::Onslicer

#endif
