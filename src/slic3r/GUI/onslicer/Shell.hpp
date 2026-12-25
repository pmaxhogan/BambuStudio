#ifndef slic3r_GUI_Onslicer_Shell_hpp_
#define slic3r_GUI_Onslicer_Shell_hpp_

// Calls from upstream GUI code into the fork shell. See onslicer/HOOKS.md.

#include <string>

class Notebook;

namespace Slic3r { namespace GUI {

class GUI_App;

namespace Onslicer {

// The settings folder of the fork, given the one that upstream would use. Not called with --datadir.
std::string settings_folder(const std::string &upstream_default);

// False when the app runs on other folders than usual: --datadir or ONSLICER_SETTINGS_ROOT.
bool uses_normal_settings_folder();

// Without a sign-in upstream shows the presets in user/default. When presets are shared with the stock app this
// selects the folder that the stock app uses instead, and returns true.
bool select_shared_presets(GUI_App &app);

// Adds the Onshape tab behind the tabs that are there. In the G-code viewer it does nothing.
void add_onshape_tab(Notebook *tabs);

} // namespace Onslicer
}} // namespace Slic3r::GUI

#endif
