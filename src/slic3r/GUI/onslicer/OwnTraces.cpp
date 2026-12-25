#include "OwnTraces.hpp"

#include <boost/filesystem/path.hpp>

#include <wx/filename.h>

#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/WebView.hpp"

#include "Shell.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

wxString web_data_folder(const wxString &usual)
{
    if (!uses_normal_settings_folder())
        return wxString((boost::filesystem::path(data_dir()) / "web-data").make_preferred().wstring());
    wxString own = usual;
    own.Replace(SLIC3R_APP_KEY, "Onslicer");
    return own;
}

wxWebView *new_web_view(wxWindow *parent, wxWindowID id, const wxString &url, const wxPoint &pos, const wxSize &size, const wxString &backend, long style)
{
    wxWebView *view = wxWebView::New(backend);
#ifdef _WIN32
    if (view != nullptr)
        view->SetUserDataPathOption(WebView::BuildEdgeUserDataPath() + "-plain"); // the number in it belongs to this running app
#endif
    if (view != nullptr)
        view->Create(parent, id, url, pos, size, style);
    return view;
}

std::wstring video_component(const wxString &registered, const wxString &scheme_id, const wchar_t *expected_id)
{
    return scheme_id == expected_id && wxFileName::FileExists(registered) ? registered.ToStdWstring() : std::wstring();
}

wxString no_video_text() { return _L("Onslicer cannot play this video on this computer. Please watch it in Bambu Studio."); }

}}} // namespace Slic3r::GUI::Onslicer
