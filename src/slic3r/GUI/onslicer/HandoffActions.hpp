#ifndef slic3r_GUI_onslicer_HandoffActions_hpp_
#define slic3r_GUI_onslicer_HandoffActions_hpp_

// "Send to ...": what the fork does where upstream would start a print. onslicer/HOOKS.md lists every place that calls
// into this file.

#include <wx/string.h>

#include <functional>

class wxSizer;
class wxWindow;

namespace Slic3r { namespace GUI {

class Plater;

namespace Onslicer {

// Writes the current plate, or all plates, as a sliced file and opens it in the app from the settings.
void send_to(Plater *plater, bool all_plates);

// Saves the project and opens the same file in the official app.
void open_project_in_studio(Plater *plater);

// For actions that have no file here to hand over, like a print from the printer's own storage.
void explain_no_print(wxWindow *parent);

// For functions that report an error as text. Always true.
bool no_print(wxString &error_message);

// "Send to Bambu Studio", "Send all to ...", as the settings have it now.
wxString send_label(bool all_plates);

// Another app for sending: the button of the main window names it, and still does the same.
void update_send_label();

// The menu next to the print button. `select` gets a MainFrame::PrintSelectType and the text for the button.
void show_send_menu(wxWindow *parent, wxWindow *button, bool bambu_printer, std::function<void(int, const wxString &)> select);

// The row "Send sliced plates to" for the preferences. `changed` runs after the setting was written.
wxSizer *create_target_row(wxWindow *parent, std::function<void()> changed);

} // namespace Onslicer
}} // namespace Slic3r::GUI

#endif // slic3r_GUI_onslicer_HandoffActions_hpp_
