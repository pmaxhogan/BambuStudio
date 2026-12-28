#ifndef onslicer_update_CleanUp_hpp_
#define onslicer_update_CleanUp_hpp_

#include <string>

namespace Slic3r { namespace Onslicer {

// One round of the clean-up of a session. `lasted` ends it. `not_counted`: the round before could not write the count, so only
// `finish` is tried again. `report` gives the reason why the last update failed, and `taken` says whether that is gone now.
// Then the programs of the update have just ended, and a later round goes on. A reason that stays would be told in each round,
// so this one goes on at once. False when `finish` was not called; it returns whether the count was written.
template<class Report, class Taken, class Finish>
bool clean_up_round(bool &lasted, bool &not_counted, std::string &failed, Report &&report, Taken &&taken, Finish &&finish)
{
    if (!not_counted) failed = report();
    if (!failed.empty() && taken()) return false;
    lasted      = finish();
    not_counted = !lasted;
    return true;
}

}} // namespace Slic3r::Onslicer

#endif // onslicer_update_CleanUp_hpp_
