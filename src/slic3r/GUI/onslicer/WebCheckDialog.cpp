#include "WebCheckDialog.hpp"

#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/webview.h>

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/WebView.hpp"

#include "WebCookies.hpp"
#include "onslicer/shell/Bridge.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

static const char *const SITE = "onshape.com";

WebCheckDialog::WebCheckDialog(wxWindow *parent, const std::string &url, const std::string &cookie, Done done)
    : wxDialog(parent, wxID_ANY, "Onshape", wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    , m_cookie(cookie)
    , m_done(std::move(done))
    , m_timer(this)
{
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *text  = new wxStaticText(this, wxID_ANY, _L("Onshape wants to check that you are a person. Please answer the check on this page. The window closes by itself afterwards."));
    text->Wrap(FromDIP(760));
    sizer->Add(text, 0, wxALL, FromDIP(12));
    m_browser = WebView::CreateWebView(this, "about:blank", "OnshapeCheck");
    if (m_browser != nullptr) {
        sizer->Add(m_browser, 1, wxEXPAND);
        // The check may only lead to other pages of Onshape. Frames inside a page are not affected.
        m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent &event) { event.Veto(); });
    }
    SetSizer(sizer);
    SetSize(FromDIP(wxSize(800, 700)));
    CentreOnParent();

    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &) { finish({}); });
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) { look(); });

    // A cookie from an earlier check is no longer good enough, otherwise this window would not be here.
    std::weak_ptr<bool> alive  = m_alive;
    const wxString      target = wxString::FromUTF8(url);
    delete_cookie(m_browser, m_cookie, SITE, [this, alive, target] {
        if (alive.expired() || m_browser == nullptr)
            return;
        WebView::LoadUrl(m_browser, target);
        m_timer.Start(1000);
    });
}

WebCheckDialog::~WebCheckDialog() { m_timer.Stop(); }

void WebCheckDialog::look()
{
    std::weak_ptr<bool> alive = m_alive;
    read_cookie(m_browser, m_cookie, SITE, [this, alive](const std::string &value) {
        if (!alive.expired() && !value.empty())
            finish(value);
    });
}

void WebCheckDialog::finish(const std::string &value)
{
    if (!m_done)
        return;
    m_timer.Stop();
    const Done        done       = std::move(m_done);
    const std::string user_agent = m_browser == nullptr ? std::string() : into_u8(m_browser->GetUserAgent());
    m_done          = nullptr;
    Hide();
    Destroy();
    done(value, user_agent);
}

}}} // namespace Slic3r::GUI::Onslicer
