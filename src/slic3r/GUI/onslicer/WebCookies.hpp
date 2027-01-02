#ifndef slic3r_GUI_Onslicer_WebCookies_hpp_
#define slic3r_GUI_Onslicer_WebCookies_hpp_

// One named cookie of one site in the app's web view store. Used only for the cookie of Onshape's bot check,
// see onslicer/bridge/protocol.json.

#include <functional>
#include <string>

class wxWebView;

namespace Slic3r { namespace GUI { namespace Onslicer {

// done gets the value, or an empty text when there is no such cookie or the web view gives none. Called on the main thread. An
// exception while the cookies are read is logged, and failed() is called then.
void read_cookie(wxWebView *view, const std::string &name, const std::string &domain, std::function<void(const std::string &)> done, std::function<void()> failed);
// Removes the cookie if there is one, then calls done on the main thread.
void delete_cookie(wxWebView *view, const std::string &name, const std::string &domain, std::function<void()> done);

}}} // namespace Slic3r::GUI::Onslicer

#endif
