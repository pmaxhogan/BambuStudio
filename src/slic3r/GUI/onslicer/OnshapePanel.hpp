#ifndef slic3r_GUI_Onslicer_OnshapePanel_hpp_
#define slic3r_GUI_Onslicer_OnshapePanel_hpp_

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include <wx/panel.h>
#include <wx/timer.h>

#include <nlohmann/json.hpp>

#include "onslicer/shell/Bridge.hpp"
#include "onslicer/shell/EngineHost.hpp"
#include "onslicer/shell/Trouble.hpp"
#include "onslicer/shell/UpdateNotice.hpp"
#include "onslicer/shell/WhileOpen.hpp"

class wxButton;
class wxStaticText;
class wxWebView;
class wxWebViewEvent;

namespace Slic3r { namespace GUI { namespace Onslicer {

class WebCheckDialog;

// The Onshape tab. Runs the engine for as long as the main window exists and shows its page.
// The contract with the engine and its page is onslicer/bridge/protocol.json.
class OnshapePanel : public wxPanel
{
public:
    static const char *const TITLE;

    explicit OnshapePanel(wxWindow *parent);
    ~OnshapePanel() override; // returns when the engine has exited

    void window_closes(); // from here on no message from the page is handled

private:
    void start_engine();
    void on_engine(const ::Onslicer::EngineStatus &status);
    void show_text(const wxString &text, bool offer_retry);
    void on_timer();
    void report_project(bool always);
    void tell_engine();

    void on_navigating(wxWebViewEvent &event);
    void on_message(wxWebViewEvent &event);
    void handle(const ::Onslicer::HostMessage &message);
    void send(const nlohmann::json &message);
    void answer(const std::string &id, bool ok, const std::string &error = {});

    std::string why_not_open(const std::string &path);
    void        notify(const std::string &level, const std::string &title, const std::string &text);
    void        show_updates(const ::Onslicer::UpdateCount &count);
    void        tell(const ::Onslicer::UpdateNotice::Notice &notice);
    void        web_check(const ::Onslicer::HostMessage &message);
    void        send_cookie(const std::string &id, const std::string &cookie, const std::string &user_agent);
    void        select_tab();
    void        come_to_front();

    // Tests only, see onslicer/bridge/TESTING.md.
    void run_test_script();
    void test_action(const std::string &id, const std::string &action);
    void test_log(const char *who, const std::string &text);

    // Runs action on the main thread, or dropped when the window began to close before that. failed: action threw. It is
    // logged already; without failed, the user is told that something in the tab went wrong.
    void later(std::function<void()> action, std::function<void()> dropped = {}, std::function<void(const std::string &why)> failed = {});
    // For what wxWidgets calls directly.
    void now(const char *what, const std::function<void()> &action, const std::function<void()> &failed = {}, const std::string &text = ::Onslicer::trouble_text());
    void tell_trouble(const std::string &text);
    void tell_sharing_problem();

    std::string                              m_test_script; // file name, empty in normal use
    std::shared_ptr<bool>                    m_alive = std::make_shared<bool>(true);
    ::Onslicer::WhileOpen                    m_while_open;
    std::unique_ptr<::Onslicer::EngineHost> m_engine;
    ::Onslicer::EngineStatus                m_status;
    wxPanel                                 *m_message_panel = nullptr;
    wxStaticText                            *m_message       = nullptr;
    wxButton                                *m_retry         = nullptr;
    wxWebView                               *m_browser       = nullptr;
    wxTimer                                  m_timer;
    WebCheckDialog                          *m_check = nullptr;
    std::thread                              m_cookie_sender;
    std::atomic<bool>                        m_sending_cookie{ false };
    std::optional<std::chrono::steady_clock::time_point> m_was_in_front; // when the engine or the page last asked for it
    ::Onslicer::UpdateNotice                 m_updates;
    bool                                     m_engine_counts = false; // the engine tells how many parts have a newer version
    int                                      m_to_front = 0; // what the engine said last
    bool                                     m_page_ready    = false;
    std::string                              m_unread_links; // the link data that cannot be read, of which the user was told
    ::Onslicer::ToldOnce                     m_tick_trouble;
    bool                                     m_window_up     = false; // the first tick of the timer has come
    // What the page was told last.
    std::string m_project_path;
    std::string m_project_id;
    bool        m_project_dirty = false;
    bool        m_dark          = false;
};

}}} // namespace Slic3r::GUI::Onslicer

#endif
