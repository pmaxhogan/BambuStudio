#include "WebCheckDialog.hpp"

#include <boost/log/trivial.hpp>

#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/webview.h>

#include "libslic3r_version.h"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/WebView.hpp"

#include "WebCookies.hpp"
#include "onslicer/process/Guard.hpp"
#include "onslicer/shell/Bridge.hpp"
#include "onslicer/shell/PlainLog.hpp"
#include "onslicer/shell/UserAgent.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

static const char *const SITE = "onshape.com";
// The name of this app in the user agent of the window.
static const char *const OWN_NAME = "Onslicer/" SLIC3R_VERSION " (fork of Bambu Studio " SLIC3R_VERSION ")";

wxString keep_own_name(const wxWindow *view, const wxString &upstream)
{
    if (dynamic_cast<const WebCheckDialog *>(view->GetParent()) == nullptr)
        return upstream;
    return wxString::FromUTF8(Slic3r::Onslicer::own_user_agent(into_u8(upstream), OWN_NAME));
}

WebCheckDialog::WebCheckDialog(wxWindow *parent, const std::string &url, const std::string &cookie, Done done)
    : wxDialog(parent, wxID_ANY, "Onshape", wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    , m_url(wxString::FromUTF8(url))
    , m_cookie(cookie)
    , m_done(std::move(done))
    , m_timer(this)
{
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *text  = new wxStaticText(this, wxID_ANY, _L("Onshape wants to check that you are a person. Please answer the check on this page. The window closes by itself afterwards."));
    text->Wrap(FromDIP(760));
    sizer->Add(text, 0, wxALL, FromDIP(12));
    m_address = new wxStaticText(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
    sizer->Add(m_address, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    m_browser = WebView::CreateWebView(this, "about:blank", "OnshapeCheck");
    if (m_browser != nullptr) {
        sizer->Add(m_browser, 1, wxEXPAND);
        m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent &event) { event.Veto(); });
        // The window stays on pages of Onshape. This event is for the page itself. NAVIGATING comes on macOS also for the
        // frames in it, with nothing to tell them apart, and the check may use frames of another site.
        m_browser->Bind(wxEVT_WEBVIEW_NAVIGATED, [this](wxWebViewEvent &) { safely([this] { on_page(); }); });
        // Only now is the web view there on Windows, and with it the cookies.
        // Later, because begin() asks the web view, which is not done from inside its own event.
        m_browser->Bind(wxEVT_WEBVIEW_LOADED, [this](wxWebViewEvent &) { safely([this] { CallAfter([this] { safely([this] { begin(); }); }); }); });
    }
    SetSizer(sizer);
    SetSize(FromDIP(wxSize(800, 700)));
    CentreOnParent();

    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &) { safely([this] { finish({}); }); });
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) { safely([this] { look(); }); });

    m_timer.Start(1000);
}

void WebCheckDialog::safely(const std::function<void()> &action)
{
    Slic3r::Onslicer::guarded("the window with the check", action, [this](const std::string &why) {
        ::Onslicer::plain_log("the window with the check failed: " + why);
        finish({});
    });
}

// Loads the check, once the empty first page is there.
void WebCheckDialog::begin()
{
    if (m_begun || !m_done) // the window can be closed already
        return;
    m_begun = true;
    if (m_browser != nullptr && !name_view())
        return;
    // A cookie from an earlier check is no longer good enough, otherwise this window would not be here.
    std::weak_ptr<bool> alive = m_alive;
    delete_cookie(m_browser, m_cookie, SITE, [this, alive] {
        if (alive.expired() || m_browser == nullptr)
            return;
        safely([this] {
            WebView::LoadUrl(m_browser, m_url);
            m_loading = true;
        });
    });
}

// Onshape is told the name of this app: a new web view has the official app's words in its user agent. Comes before the
// first page of Onshape. False when the window was closed meanwhile.
bool WebCheckDialog::name_view()
{
    // Windows: a user agent that was set before the web view was there is set now, and not later in the place of ours.
    m_browser->GetClientSize();
    std::string user_agent;
    if (!ask_name(user_agent))
        return false;
    m_named = !user_agent.empty() && m_browser->SetUserAgent(wxString::FromUTF8(user_agent));
    return true;
}

// The user agent of the window with the name of this app, or nothing when the web view gives none. Other work of the app
// runs while the web view is asked: false when the window was closed meanwhile, and the window is gone then.
bool WebCheckDialog::ask_name(std::string &user_agent)
{
    const std::weak_ptr<bool> alive = m_alive;
    m_asking = true;
    const wxString text = Slic3r::Onslicer::window_loop([this] { return m_browser->GetUserAgent(); });
    if (alive.expired())
        return false;
    m_asking = false;
    if (!m_done) { // the user closed the window meanwhile, so the check has its answer
        Destroy();
        return false;
    }
    user_agent = text.empty() ? std::string() : Slic3r::Onslicer::own_user_agent(into_u8(text), OWN_NAME);
    return true;
}

void WebCheckDialog::on_page()
{
    const wxString url = m_browser->GetCurrentURL();
    if (url.empty() || url.StartsWith("about:"))
        return;
    if (!::Onslicer::is_onshape_page(into_u8(url))) {
        BOOST_LOG_TRIVIAL(warning) << "onslicer: the check left the pages of Onshape";
        std::weak_ptr<bool> alive = m_alive;
        // Not from inside the web view's own event. Back to the check, but not for ever.
        wxGetApp().CallAfter([this, alive] {
            if (alive.expired())
                return;
            safely([this] {
                if (++m_strayed > 3)
                    finish({});
                else
                    WebView::LoadUrl(m_browser, m_url);
            });
        });
        return;
    }
    // Without what follows the ?, which is long and says nothing.
    m_address->SetLabelText(url.BeforeFirst('?').BeforeFirst('#'));
}

WebCheckDialog::~WebCheckDialog() { m_timer.Stop(); }

void WebCheckDialog::look()
{
    if (!m_loading) {
        if (++m_waited >= 5) // the first page never reported that it is there
            begin();
        return;
    }
    std::weak_ptr<bool> alive = m_alive;
    // When it cannot be read, the check is over: else each second would fail again.
    read_cookie(m_browser, m_cookie, SITE, [this, alive](const std::string &value) {
        if (!alive.expired() && !value.empty())
            safely([this, &value] { finish(value); });
    }, [this, alive] {
        if (!alive.expired())
            safely([this] { finish({}); });
    });
}

void WebCheckDialog::finish(const std::string &value)
{
    if (!m_done || (m_asking && !value.empty()))
        return;
    m_timer.Stop();
    std::string user_agent;
    if (m_browser != nullptr && !value.empty() && !ask_name(user_agent))
        return;
    if (!m_named) // the page was not sent this text, so nobody is told it
        user_agent.clear();
    const Done done = std::move(m_done);
    m_done          = nullptr;
    Hide();
    if (!m_asking) // otherwise the web view is at work further up, and a waiting window can be deleted in there
        Destroy();
    done(value, user_agent);
}

}}} // namespace Slic3r::GUI::Onslicer
