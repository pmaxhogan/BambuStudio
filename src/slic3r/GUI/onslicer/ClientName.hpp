#ifndef slic3r_GUI_Onslicer_ClientName_hpp_
#define slic3r_GUI_Onslicer_ClientName_hpp_

// How this app names itself in the web requests that its own code builds. It is a fork and says so: it must not
// pass for the official client. What the closed network plugin sends by itself is not changed here.

#include "libslic3r_version.h"

#define ONSLICER_CLIENT_NAME "Onslicer"
#define ONSLICER_USER_AGENT ONSLICER_CLIENT_NAME "/" SLIC3R_VERSION " (fork of Bambu Studio " SLIC3R_VERSION ")"

#endif
