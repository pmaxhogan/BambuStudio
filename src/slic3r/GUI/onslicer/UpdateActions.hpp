#ifndef slic3r_GUI_onslicer_UpdateActions_hpp_
#define slic3r_GUI_onslicer_UpdateActions_hpp_

// Updates of the fork from its own releases, in place of upstream's version check. See onslicer/update/Update.hpp.

namespace Slic3r { namespace GUI { namespace Onslicer {

// The first call comes at start, and also begins the check once a day. `by_user`: from the Help menu, so the user hears
// about "nothing new" and about errors too.
void check_for_update(bool by_user);

// Last step of the app's exit. Starts the exchange when the user asked for an update.
void finish_update();

}}} // namespace Slic3r::GUI::Onslicer

#endif // slic3r_GUI_onslicer_UpdateActions_hpp_
