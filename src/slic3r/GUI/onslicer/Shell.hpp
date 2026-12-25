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
// A script for the page of the Onshape tab, see onslicer/bridge/TESTING.md. Null with the normal settings folder.
const char *test_script();

// Without a sign-in upstream shows the presets in user/default. When presets are shared with the stock app this
// selects the folder that the stock app uses instead, and returns true.
bool select_shared_presets(GUI_App &app);

// True when the preset folder is the one of the stock app. Then only the stock app may sync it with the cloud: a sync
// deletes the files of presets that it does not find there, and two apps must not do that in one folder.
bool presets_are_shared();

// Adds the Onshape tab behind the tabs that are there. In the G-code viewer it does nothing.
void add_onshape_tab(Notebook *tabs);

} // namespace Onslicer
}} // namespace Slic3r::GUI

#endif
