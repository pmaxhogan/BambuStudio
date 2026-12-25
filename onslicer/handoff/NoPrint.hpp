#ifndef onslicer_handoff_NoPrint_hpp_
#define onslicer_handoff_NoPrint_hpp_

// The fork starts no print and uploads no file to a printer. The buttons are rerouted in the GUI; these are the second
// lock, in the few functions that every such action ends in. Everything that reads from a printer stays as it is:
// the filament list, the printer list and the status do not pass through any function that asks here.

#include <string>

namespace Slic3r { namespace Onslicer {

// Always true. Writes `entry`, the name of the refused function, to the log.
bool refuse_print(const char *entry);

// True for everything except the check of a LAN access code, which upstream does by sending a small test file with a
// fixed name and no progress callback. Without it a printer on the local network cannot be added, and then there is no
// filament list from it either.
bool refuse_upload(const char *entry, const std::string &project_name, bool has_progress_callback);

}} // namespace Slic3r::Onslicer

#endif // onslicer_handoff_NoPrint_hpp_
