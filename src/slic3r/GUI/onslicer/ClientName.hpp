#ifndef slic3r_GUI_Onslicer_ClientName_hpp_
#define slic3r_GUI_Onslicer_ClientName_hpp_

// How this app names itself in web requests and in its web views. It is a fork and says so, unless the user has chosen
// another name in the preferences. The app never changes the name by itself. The name of the client is one value: it is in
// the headers of GUI_App::get_extra_header(), which the app's own requests and the network plugin get.
//
// WARNING: a change is NOT TESTED and NOT RECOMMENDED. The defaults name this app honestly. With another name, signing in,
// online features or web pages may stop working. The settings are there so that forks of this fork can decide how they
// want to be identified. Such a fork can also change the two defaults below; the same warning holds for that.

#include "libslic3r_version.h"

#include <string>

#define ONSLICER_CLIENT_NAME "Onslicer"
#define ONSLICER_USER_AGENT ONSLICER_CLIENT_NAME "/" SLIC3R_VERSION " (fork of Bambu Studio " SLIC3R_VERSION ")"

class wxSizer;
class wxWindow;

namespace Slic3r { namespace GUI { namespace Onslicer {

struct ClientName
{
    std::string name;       // X-BBL-Client-Name
    std::string user_agent; // of requests, and a part of the one of web views
};

// The names of this run. Read once from the fork's own settings, so a change counts from the next start on and all requests
// of a run have the same name. From any thread.
const ClientName &client_name();

// The two rows for the preferences.
wxSizer *create_client_name_rows(wxWindow *parent);

}}} // namespace Slic3r::GUI::Onslicer

#endif
