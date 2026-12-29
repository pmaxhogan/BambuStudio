#ifndef slic3r_GUI_Onslicer_WebUserAgent_hpp_
#define slic3r_GUI_Onslicer_WebUserAgent_hpp_

// Only for Widgets/WebView.cpp, after the classes that define SetUserAgent(). From there on, every web view gets the
// fork's own name or the one that the user chose, whatever text upstream puts together. A macro, because upstream edits
// these calls often: this way the fork does not change any of them, and a new call of upstream has the name too.

#include "ClientName.hpp"
#include "onslicer/shell/UserAgent.hpp"

#include <wx/string.h>

namespace Slic3r { namespace GUI { namespace Onslicer {

inline wxString own_user_agent(const wxString &upstream)
{
    return wxString::FromUTF8(Slic3r::Onslicer::own_user_agent(upstream.utf8_string(), client_name().user_agent));
}

}}} // namespace Slic3r::GUI::Onslicer

#define SetUserAgent(...) SetUserAgent(Slic3r::GUI::Onslicer::own_user_agent(__VA_ARGS__))

#endif
