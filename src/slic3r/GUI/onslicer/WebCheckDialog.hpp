#ifndef slic3r_GUI_Onslicer_WebCheckDialog_hpp_
#define slic3r_GUI_Onslicer_WebCheckDialog_hpp_

#include <functional>
#include <memory>
#include <string>

#include <wx/dialog.h>
#include <wx/string.h>
#include <wx/timer.h>

class wxStaticText;
class wxWebView;

namespace Slic3r { namespace GUI { namespace Onslicer {

// Onshape sometimes wants to know that a person is there. This window shows Onshape's own page, the user answers
// it, and the window closes by itself once the page has set the cookie that says so. Nothing is answered for the
// user. done gets the cookie and the user agent of the window, which is empty when it is not known, or an empty cookie
// when the user closed the window.
class WebCheckDialog : public wxDialog
{
public:
    using Done = std::function<void(const std::string &cookie, const std::string &user_agent)>;
    WebCheckDialog(wxWindow *parent, const std::string &url, const std::string &cookie, Done done);
    ~WebCheckDialog() override;

private:
    void safely(const std::function<void()> &action); // for what wxWidgets calls: when it fails, the check is over
    void begin();
    bool name_view();
    bool ask_name(std::string &user_agent);
    void on_page();
    void look();
    void finish(const std::string &value);

    const wxString        m_url;
    const std::string     m_cookie;
    Done                  m_done;
    wxWebView            *m_browser = nullptr;
    wxStaticText         *m_address = nullptr; // of the page that is shown
    wxTimer               m_timer;
    bool                  m_begun   = false;
    bool                  m_loading = false; // the old cookie is gone, so one that is found now is new
    bool                  m_named   = false; // the web view took the user agent with the name of this app
    bool                  m_asking  = false; // the web view is asked for its name, and other work runs meanwhile
    int                   m_waited  = 0;
    int                   m_strayed = 0;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};

// The user agent to set again when the app gives `view` upstream's one, as it does after a change of the theme: the check's
// window keeps the name of this app, every other view gets `upstream`.
wxString keep_own_name(const wxWindow *view, const wxString &upstream);

}}} // namespace Slic3r::GUI::Onslicer

#endif
