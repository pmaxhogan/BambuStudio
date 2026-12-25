#ifndef slic3r_GUI_onslicer_OwnTraces_hpp_
#define slic3r_GUI_onslicer_OwnTraces_hpp_

// The official app behaves the same whether or not the fork has ever run, unless the user turned sharing on. This is for the
// places where upstream writes outside of the settings folder, mostly on Windows. macOS separates web data by bundle id.

#include <string>

#include <wx/webview.h>

namespace Slic3r { namespace GUI { namespace Onslicer {

// Windows: the folder for the data of web views, instead of upstream's `usual` one. Below the settings folder when the app runs
// on another one than usual, so that a test leaves nothing in the user's profile.
wxString web_data_folder(const wxString &usual);

// wxWebView::New() with a data folder of the fork. Without one, wxWidgets takes the official app's on Windows. It is not the one
// of WebView::CreateWebView(): a folder can only be used with one set of browser options at a time, and those views have others.
wxWebView *new_web_view(wxWindow *parent, wxWindowID id, const wxString &url, const wxPoint &pos, const wxSize &size, const wxString &backend, long style);

// Windows has one component for camera video, registered once for all installs. The fork uses the registered one and never
// registers its own. The path of that component, or an empty one when there is none that can be used.
std::wstring video_component(const wxString &registered, const wxString &scheme_id, const wchar_t *expected_id);
wxString     no_video_text();

}}} // namespace Slic3r::GUI::Onslicer

#endif // slic3r_GUI_onslicer_OwnTraces_hpp_
