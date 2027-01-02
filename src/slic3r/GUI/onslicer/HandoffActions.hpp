#ifndef slic3r_GUI_onslicer_HandoffActions_hpp_
#define slic3r_GUI_onslicer_HandoffActions_hpp_

// "Send to ...": what the fork does where upstream would start a print. onslicer/HOOKS.md lists every place that calls
// into this file.

#include "onslicer/handoff/NoPrint.hpp"

#include <wx/string.h>

#include <functional>

class wxSizer;
class wxWindow;

namespace Slic3r { namespace GUI {

class Plater;

namespace Onslicer {

// With "Print from this app" all of these leave the way free for upstream's own code: they return false, and the caller
// goes on. Otherwise the fork has done its part, and the caller returns.
using Slic3r::Onslicer::prints_here;

// A message in a window, after the step that has a problem. Without `parent`, or when it is gone, over the main window.
void tell_later(wxWindow *parent, const wxString &text);

// Writes the current plate, or all plates, as a sliced file and opens it in the app from the settings.
bool send_to(Plater *plater, bool all_plates);

// Saves the project and opens the same file in the official app.
void open_project_in_studio(Plater *plater);

// For actions that have no file here to hand over, like a print from the printer's own storage.
bool explain_no_print(wxWindow *parent);

// For upstream's upload to a print host when there is no model: a file opened only for viewing gets a message, because
// upstream then returns without one.
void explain_viewed_file(Plater *plater);

// For functions that report an error as text. The text is set when it returns true.
bool no_print(wxString &error_message);

// "Send to Bambu Studio", "Send all to ...", as the settings have it now. Upstream's "Print plate" when this app prints.
wxString send_label(bool all_plates);

// Another app for sending: the button of the main window names it, and still does the same. When it starts or stops
// printing from this app, the button gets an action that the menu has then.
void update_send_label();

// The menu next to the print button. `select` gets a MainFrame::PrintSelectType and the text for the button.
bool show_send_menu(wxWindow *parent, wxWindow *button, bool bambu_printer, std::function<void(int, const wxString &)> select);

// The row "Send sliced plates to" for the preferences, with a note below. `changed` runs after the setting was written.
wxSizer *create_target_row(wxWindow *parent, std::function<void()> changed);

} // namespace Onslicer
}} // namespace Slic3r::GUI

#endif // slic3r_GUI_onslicer_HandoffActions_hpp_
