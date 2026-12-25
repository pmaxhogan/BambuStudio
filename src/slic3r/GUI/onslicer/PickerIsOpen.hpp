#ifndef slic3r_GUI_onslicer_PickerIsOpen_hpp_
#define slic3r_GUI_onslicer_PickerIsOpen_hpp_

namespace Slic3r { namespace GUI { namespace Onslicer {

// Lives as long as one of the fork's own file pickers is open. a_dialog_is_open() looks at it, because wxWidgets does not
// count a picker of the system as a modal dialog. Only for the main thread.
class PickerIsOpen
{
public:
    PickerIsOpen() { ++s_open; }
    ~PickerIsOpen() { --s_open; }
    PickerIsOpen(const PickerIsOpen &) = delete;
    PickerIsOpen &operator=(const PickerIsOpen &) = delete;

    static bool any() { return s_open > 0; }

private:
    static inline int s_open = 0;
};

}}} // namespace Slic3r::GUI::Onslicer

#endif // slic3r_GUI_onslicer_PickerIsOpen_hpp_
