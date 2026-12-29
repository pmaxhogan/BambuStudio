#ifndef onslicer_shell_UserAgent_hpp_
#define onslicer_shell_UserAgent_hpp_

#include <string>

namespace Slic3r { namespace Onslicer {

// Upstream's user agent for its web views with the fork's own name (`own`) in the place of the official app's words
// ("BBL-Slicer/v...", "BBL-Language/..."). Everything else stays: the bundled pages read "(dark)" or "(light)". The
// result has the own name in every case, also when upstream's text has changed.
std::string own_user_agent(const std::string &upstream, const std::string &own);

struct ClientName
{
    std::string name;       // X-BBL-Client-Name
    std::string user_agent; // of requests, and a part of the one of web views
};

constexpr size_t MaxClientText = 200;

// What the user chose as a name for web requests, without spaces around it. `fallback` when that is empty, longer than
// MaxClientText, or has anything but the printable signs of ASCII: a line break would add a header to the request.
std::string client_text(const std::string &chosen, const std::string &fallback);

}} // namespace Slic3r::Onslicer

#endif
