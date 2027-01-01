#ifndef onslicer_handoff_NoPrint_hpp_
#define onslicer_handoff_NoPrint_hpp_

// The fork starts no print and uploads no file to a printer, unless the user chose "Print from this app". The buttons are
// rerouted in the GUI; these are the second lock, in the few functions that every such action ends in. Everything that
// reads from a printer stays as it is: the filament list, the printer list and the status do not pass through any
// function that asks here.

#include <string>

namespace Slic3r { namespace Onslicer {

// The one place that decides whether upstream's own print path runs: only when the settings file has exactly the third
// choice. No file, no value, another value, or a file that cannot be read: false. Every lock asks here, each time anew.
bool prints_here() noexcept;

// False with the third choice. Otherwise true, and `entry`, the name of the refused function, is in the log.
bool refuse_print(const char *entry);

// The same, except for the check of a LAN access code, which is never refused. Upstream does it by sending a small test
// file with a fixed name and no progress callback. Without it a printer on the local network cannot be added, and then
// there is no filament list from it either.
bool refuse_upload(const char *entry, const std::string &project_name, bool has_progress_callback);

}} // namespace Slic3r::Onslicer

#endif // onslicer_handoff_NoPrint_hpp_
