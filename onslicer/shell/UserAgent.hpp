#ifndef onslicer_shell_UserAgent_hpp_
#define onslicer_shell_UserAgent_hpp_

#include <string>

namespace Slic3r { namespace Onslicer {

// A web view's user agent with the fork's own name (`own`) in the place of the official app's words
// ("BBL-Slicer/v...", "BBL-Language/..."). Everything else stays, also "(dark)" or "(light)". The result has the own name
// in every case, also when upstream's text has changed. A second time changes nothing.
std::string own_user_agent(const std::string &upstream, const std::string &own);

}} // namespace Slic3r::Onslicer

#endif
