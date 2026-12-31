#include "UpdateActions.hpp"

#include "Shell.hpp"
#include "onslicer/handoff/ForkSettings.hpp"
#include "onslicer/process/Guard.hpp"
#include "onslicer/process/Process.hpp"
#include "onslicer/update/AskAgain.hpp"
#include "onslicer/update/CleanUp.hpp"
#include "onslicer/update/Update.hpp"

#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/NotificationManager.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/ProgressDialog.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"

#include <boost/log/trivial.hpp>

#include <wx/sizer.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/utils.h>

#include <atomic>
#include <chrono>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace Slic3r { namespace GUI { namespace Onslicer {

using namespace Slic3r::Onslicer;

namespace {

const char SECTION[]      = "update";
const char RELEASE_PAGE[] = "https://github.com/pmaxhogan/BambuStudio/releases";
const char ISSUES_PAGE[]  = "https://github.com/pmaxhogan/BambuStudio/issues";

ForkSettings settings() { return ForkSettings(boost::filesystem::path(data_dir())); }

wxWindow *parent() { return wxGetApp().mainframe; }

void show_message(const wxString &text, long style)
{
    MessageDialog dialog(parent(), text, SLIC3R_APP_FULL_NAME, style | wxOK);
    window_loop([&] { return dialog.ShowModal(); });
}

// After the step that has a problem. A window that the same handler opens later can still show it first.
void tell_later(const wxString &text)
{
    if (wxGetApp().is_closing()) return;
    wxGetApp().CallAfter([text] { guarded("a message of the updater", [&] { if (!wxGetApp().is_closing()) show_message(text, wxICON_WARNING); }); });
}

wxString with_release_page(const wxString &text) { return text + "\n\n" + _L("You can also get the new version from the release page:") + "\n" + RELEASE_PAGE; }

// For the outermost place of each handler. What goes wrong in `work` is logged, and the user reads text(), which is made at
// once: it says what is known now.
template<class Work, class Text> void handled(const char *what, Work &&work, Text &&text)
{
    guarded(what, std::forward<Work>(work), [&](const std::string &) { tell_later(text()); });
}

// True until the app quits: only then the helper is started, and it alone changes the installed app.
wxString not_updated() { return with_release_page(_L("The update was not installed. The app is unchanged.")); }

// The build that runs is in its place.
wxString did_not_work() { return wxString::Format(_L("The update did not work. You still have build %d."), build_number()); }

wxString not_checked() { return with_release_page(_L("The check for a new version did not work.")); }

const char UNEXPECTED[] = "an unexpected error"; // the log has the reason

// Test builds only (a local feed): takes the place of the click, so that a script can try a whole update.
bool test_click() { return release_feed().allow_http && wxGetEnv("ONSLICER_TEST_CLICK_UPDATE", nullptr); }

class UpdateDialog : public DPIDialog
{
public:
    explicit UpdateDialog(const Release &release)
        : DPIDialog(parent(), wxID_ANY, wxString::Format(_L("Update %s"), SLIC3R_APP_FULL_NAME), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    {
        SetBackgroundColour(*wxWHITE);
        auto *sizer = new wxBoxSizer(wxVERTICAL);
        auto *title = new ::Label(this, ::Label::Head_16, wxString::Format(_L("Build %d is available. You have build %d."), release.build, build_number()));
        sizer->Add(title, wxSizerFlags().Border(wxLEFT | wxRIGHT | wxTOP, FromDIP(24)));
        sizer->AddSpacer(FromDIP(6));
        sizer->Add(new ::Label(this, ::Label::Body_13, wxString::Format(_L("Based on Bambu Studio %s, %.0f MB to download"), from_u8(release.version), double(release.size) / 1e6)),
                   wxSizerFlags().Border(wxLEFT | wxRIGHT, FromDIP(24)));
        auto *notes = new wxTextCtrl(this, wxID_ANY, from_u8(release.notes), wxDefaultPosition, wxSize(FromDIP(520), FromDIP(260)), wxTE_MULTILINE | wxTE_READONLY | wxTE_WORDWRAP | wxBORDER_SIMPLE);
        notes->SetFont(::Label::Body_13);
        sizer->Add(notes, wxSizerFlags(1).Expand().Border(wxALL, FromDIP(24)));

        auto *buttons = new wxBoxSizer(wxHORIZONTAL);
        auto  add     = [this, buttons](const wxString &label, int id, bool main) {
            auto *button = new Button(this, label);
            button->SetMinSize(wxSize(-1, FromDIP(28)));
            button->SetCornerRadius(FromDIP(14));
            if (main) {
                button->SetBackgroundColor(StateColor(std::pair(wxColour(27, 136, 68), int(StateColor::Pressed)), std::pair(wxColour(61, 203, 115), int(StateColor::Hovered)), std::pair(wxColour(0, 174, 66), int(StateColor::Normal))));
                button->SetBorderColor(wxColour(0, 174, 66));
                button->SetTextColor(wxColour(255, 255, 254));
            }
            button->Bind(wxEVT_BUTTON, [this, id](wxCommandEvent &) { handled("a button of the update window", [&] { EndModal(id); }, not_updated); });
            buttons->Add(button, wxSizerFlags().Border(wxLEFT, FromDIP(10)));
        };
        buttons->AddStretchSpacer();
        add(_L("Skip this build"), wxID_IGNORE, false);
        add(_L("Later"), wxID_CANCEL, false);
        add(_L("Update and restart"), wxID_OK, true);
        sizer->Add(buttons, wxSizerFlags().Expand().Border(wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(24)));
        SetSizerAndFit(sizer);
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }
    void on_dpi_changed(const wxRect &) override { Refresh(); }
};

// The offer or the progress is on the screen while it lives.
struct Busy
{
    bool &flag;
    explicit Busy(bool &flag) : flag(flag) { flag = true; }
    ~Busy() { flag = false; }
};

class Updater : public wxEvtHandler
{
public:
    static Updater &get()
    {
        static Updater *updater = new Updater; // Never deleted: threads and the exit use it.
        return *updater;
    }

    void check(bool by_user)
    {
        guarded("the update check", [&] { try_check(by_user); }, [&](const std::string &) { if (by_user) tell_later(not_checked()); });
    }

    void finish()
    {
        m_exiting = true;
        guarded("the end of the session", [this] {
            m_timer.Stop();
            // Quit before the first check, for example in the setup wizard: a version that quits in good order works.
            if (!m_said && !m_plan) tell_helper(m_started ? m_installed : installed_app(this_program()), build_number());
            if (m_started && !m_lasted) session_ended(m_installed, build_number());
        });
        guarded("the end of the update check", [this] { if (m_thread.joinable()) m_thread.join(); });
        guarded("the exchange when the app quits", [this] {
            if (m_plan && leave_to_helper(*m_plan, [this] { return start_exchange(); }))
                BOOST_LOG_TRIVIAL(info) << "onslicer: the update helper is running";
        });
    }

private:
    void try_check(bool by_user)
    {
        if (!m_started) {
            m_started = true;
            on_start();
            if (!by_user && build_number() == 0) return;
        }
        if (build_number() == 0) {
            if (by_user) show_message(with_release_page(_L("This is a build for development. It does not update itself.")), wxICON_INFORMATION);
            return;
        }
        if (m_busy) return; // the offer or the progress is on the screen
        if (m_plan) {
            if (by_user) show_message(ready(), wxICON_INFORMATION);
            return;
        }
        // Off in the settings file: no request, except when the user chooses Help > Check for Updates.
        if (!by_user && !settings().flag(SECTION, "check", true)) return;
        m_by_user = m_by_user || by_user;
        if (m_checking) return;
        m_checking   = true;
        m_last_check = std::time(nullptr);
        const bool started = guarded("starting the update check", [this] {
            if (m_thread.joinable()) m_thread.join(); // it has delivered its result
            m_thread = std::thread([this] {
                const CheckResult result = guarded_check([this] { return Slic3r::Onslicer::check(release_feed(), build_number(), [this](uint64_t, uint64_t) { return !m_exiting; }); });
                // Without this event the next timer event tells that the check did not work.
                guarded("the result of the update check", [&] { if (!m_exiting) wxGetApp().CallAfter([this, result] { on_result(result); }); }, [this](const std::string &) { m_lost_result = true; });
            });
        });
        if (!started) on_result({ {}, UNEXPECTED });
    }

    // Empty when the helper runs. Else the reason for the next start.
    std::string start_exchange()
    {
        // Opened after the click. It would lose the files it runs from.
        if (!other_processes_of(this_program()).empty()) {
            BOOST_LOG_TRIVIAL(warning) << "onslicer: no update, another window is open";
            return "another window of the app was open";
        }
        // The new app gets the same settings folder when this one was started with one.
        std::vector<std::string>       arguments;
        const std::vector<std::string> given = this_arguments();
        for (size_t i = 0; i < given.size(); ++i) {
            if (given[i] == "--datadir" && i + 1 < given.size())
                arguments = { given[i], given[i + 1] };
            else if (given[i].rfind("--datadir=", 0) == 0)
                arguments = { given[i] };
        }
        std::string error;
        // Not before: until now the version from before could still be put back.
        if (use_update(*m_plan, error) && start_helper(*m_plan, arguments, error)) return {};
        BOOST_LOG_TRIVIAL(error) << "onslicer: the update helper did not start: " << error;
        return UPDATE_NOT_STARTED;
    }

    Updater()
    {
        m_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent &) { on_timer(); }); // each of its steps is guarded
    }

    void on_start()
    {
        std::string failed;
        int         before = 0;
        m_start            = std::time(nullptr);
        guarded("the start of the updater", [&] {
            m_installed = installed_app(this_program());
            m_timer.Start(30 * 1000);
        });
        guarded("reading how the last update ended", [&] { failed = say_started(); }, [&](const std::string &) {
            if (was_updated(m_installed, build_number())) tell_later(wxString::Format(_L("The app could not check whether its last update worked. You have build %d."), build_number()));
        });
        guarded("counting the starts after an update", [&] { before = session_started(m_installed, build_number()); });
        tell_failure(failed);
        // It may close the main window.
        if (before > 0) wxGetApp().CallAfter([this, before] { handled("going back to the version before", [&] { offer_way_back(before); }, [this] { return m_plan ? ready() : not_put_back(); }); });
    }

    // Returns why the last update failed. The helper takes this version back when it does not hear of it: when that cannot be
    // written, the next timer event tries again.
    std::string say_started()
    {
        bool said = false;
        if (m_installed.empty()) m_installed = installed_app(this_program());
        const std::string failed = report_started(m_installed, build_number(), &said);
        m_said                   = said || build_number() == 0; // a build for development has no helper
        if (!m_said && !m_not_said) BOOST_LOG_TRIVIAL(warning) << "onslicer: the update helper could not be told that this version has started";
        m_not_said = !m_said;
        return failed;
    }

    static wxString not_put_back() { return wxString::Format(_L("The version from before was not put back. You still have build %d."), build_number()); }

    // The message names the build that runs: which one that is does not follow from the failure.
    void tell_failure(const std::string &failed)
    {
        if (failed.empty()) return;
        BOOST_LOG_TRIVIAL(error) << "onslicer: the last update failed: " << failed;
        show_message(with_release_page(wxString::Format(_L("Changing to the other version did not work as planned. This is build %d."), build_number()) + "\n" + from_u8(failed)), wxICON_WARNING);
    }

    // This build is not offered again. False when that was not saved.
    static bool skip_build(int build)
    {
        return guarded("saving which build to skip", [&] {
            if (!settings().set(SECTION, "skip_build", build)) throw std::runtime_error("the file cannot be written");
        });
    }

    void offer_way_back(int before)
    {
        if (m_busy || m_plan || !other_processes_of(this_program()).empty()) return; // the other windows have started, and still run
        int answer = wxID_NONE;
        {
            const Busy busy(m_busy);
            if (test_click())
                answer = wxID_YES;
            else {
                MessageDialog dialog(parent(), wxString::Format(_L("The app ended soon after its start two times since its last update. This is build %d. Do you want to go back to build %d, which is still kept?"), build_number(), before),
                                     SLIC3R_APP_FULL_NAME, wxICON_QUESTION | wxYES_NO);
                answer = window_loop([&] { return dialog.ShowModal(); });
            }
        }
        if (answer != wxID_YES) {
            // Ask again only after two more such starts.
            session_ended(m_installed, build_number());
            session_ended(m_installed, build_number());
            return;
        }
        // When the user closes the other windows and then quits this one, the next start does not offer the way back. So the
        // question stays until the app is alone. All that time the updater is busy: no other question, and no clean-up, which
        // would count the session as one that lasted.
        const auto ask_again = [] {
            MessageDialog dialog(parent(), wxString::Format(_L("%s is running more than once. Close its other windows, then choose OK to go on. If you see no other window, restart the computer."), SLIC3R_APP_FULL_NAME),
                                 SLIC3R_APP_FULL_NAME, wxICON_WARNING | wxOK | wxCANCEL);
            return window_loop([&] { return dialog.ShowModal(); }) == wxID_OK;
        };
        if (!alone_or_asked(m_busy, [] { return other_processes_of(this_program()).empty(); }, ask_again)) return;
        std::string error, reason;
        // Before anything is changed: it may be another build when somebody exchanged the versions by hand.
        const std::optional<SwapPlan> kept = plan_to_go_back(m_installed, build_number());
        if (kept && is_another_build(*kept, reason)) {
            BOOST_LOG_TRIVIAL(error) << "onslicer: the kept version is not build " << kept->build << ": " << reason;
            error = "the version that is kept is another build";
        } else {
            if (!reason.empty()) BOOST_LOG_TRIVIAL(warning) << "onslicer: the build of the kept version is not known: " << reason;
            m_plan = prepare_way_back(m_installed, build_number(), error);
        }
        if (!m_plan) {
            show_message(with_release_page(wxString::Format(_L("The version from before could not be put back. You still have build %d."), build_number()) + "\n" + from_u8(error)), wxICON_WARNING);
            return;
        }
        skip_build(build_number());
        quit_for_update();
    }

    wxString ready() const
    {
        return m_plan && m_plan->way_back ? _L("The version from before is ready. The app tries to put it back when you quit.") :
                                            _L("The update is ready. The app tries to install it when you quit.");
    }

    // Not a window: nothing waits for it. The 3D view and the preview show it for 20 seconds. The time also runs while neither
    // is on the screen, so it waits for one of them. Later, Help > Check for Updates says the same.
    void show_notice()
    {
        if (!m_notice || wxGetApp().is_closing()) return;
        Plater *plater = wxGetApp().plater();
        if (!plater || !plater->IsShownOnScreen() || !(plater->is_view3D_shown() || plater->is_preview_shown())) return;
        m_notice = false;
        plater->get_notification_manager()->push_notification(NotificationType::CustomNotification, NotificationManager::NotificationLevel::ImportantNotificationLevel, into_u8(ready()));
    }

    // The usual way out, with the question about unsaved changes. That is the app's own window: it opens after the handler
    // that asks for it, and not in a guard. When Close() returns false, the project page may still close the app a little
    // later, and with it the main window. So no window is opened here.
    void quit_for_update()
    {
        wxGetApp().CallAfter([this] {
            bool closing = false, can_close = false;
            guarded("quitting for the update", [&] {
                closing   = wxGetApp().is_closing() || !wxGetApp().mainframe;
                can_close = !closing && !a_dialog_is_open();
            });
            if (closing || (can_close && wxGetApp().mainframe->Close())) return;
            guarded("the message that the update is ready", [this] { m_notice = true; show_notice(); });
        });
    }

    void on_timer()
    {
        const std::time_t now = std::time(nullptr);
        guarded("saying that the app has started", [&] { if (!m_said && !m_plan && !m_busy) tell_failure(say_started()); });
        if (m_lost_result.exchange(false)) on_result({ {}, UNEXPECTED });
        guarded("the clean-up after an update", [&] { clean_up(now); });
        handled("the offer of an update", [&] {
            if (m_offer && !a_dialog_is_open())
                offer();
            else if (build_number() > 0 && !m_offer && now - m_last_check > 24 * 60 * 60)
                check(false);
        }, [this] {
            m_offer.reset(); // not again with every timer event
            return m_plan ? ready() : not_updated();
        });
        guarded("the message that the update is ready", [this] { show_notice(); });
    }

    // What the last update left. Not while the helper or another window works with it, also one of the version before.
    void clean_up(std::time_t now)
    {
        if (m_lasted || m_plan || m_busy) return;
        // Another copy uses the folder, and only that one writes in it. After 90 seconds this session is done with it, also when
        // that copy is renamed or removed later: what it kept is then for the next session to judge.
        if (!other_owner(m_installed).empty()) {
            if (now - m_start >= 90) m_lasted = true;
            return;
        }
        const std::filesystem::path state = state_folder(m_installed);
        // The minute after a trial whose end nobody saw begins when this first asks for it, so it asks from the first timer event on.
        if (!other_processes_of(this_program()).empty() || was_just_tried(state) || now - m_start < 90) return;
        std::string failed;
        guarded("the end of the wait after an update", [&] {
            bool done = false;
            // From an update that another window gave up on after this one was opened. Told now, because it is removed.
            const auto report = [&] { return report_started(m_installed, build_number()); };
            const auto taken  = [&] { std::error_code ec; return !std::filesystem::exists(state / RESULT_FILE, ec) && !ec; };
            const auto finish = [&] {
                bool       counted = false;
                const bool settled = settle_update(m_installed, build_number());
                done               = settled && session_lasted(m_installed, build_number(), &counted);
                if (!counted && !m_not_counted)
                    BOOST_LOG_TRIVIAL(warning) << (settled ? "onslicer: the count of the sessions after an update cannot be written" :
                                                             "onslicer: the version from before could not be put back in its place after an update that was not installed. This is tried again.");
                return counted;
            };
            // finish() of the app has to know when the count was not written, and the next timer event tries again.
            if (!clean_up_round(m_lasted, m_not_counted, failed, report, taken, finish)) return;
            if (done || (m_lasted && plan_to_go_back(m_installed, build_number()))) remove_left_files(state, done);
        });
        tell_failure(failed);
    }

    // On a thread of its own: it can take long. What stays is removed in the next session. The next update waits for it.
    // While a version from before is kept, only the rest goes.
    void remove_left_files(const std::filesystem::path &state, bool all)
    {
        if (m_removal.joinable()) m_removal.join();
        m_removal = std::thread([state, all] { guarded("removing what an update left", [&] { if (all) remove_state_folder(state); else clear_next(state); }); });
    }

    // Guarded by itself.
    void on_result(const CheckResult &result) noexcept
    {
        const bool by_user = m_by_user;
        m_by_user          = false;
        m_checking         = false;
        bool now           = false;
        guarded("the result of the update check", [&] { now = take_result(result, by_user); }, [&](const std::string &) { if (by_user) tell_later(not_checked()); });
        if (now) handled("the offer of an update", [this] { offer(); }, [this] { return m_plan ? ready() : not_updated(); });
    }

    // True when there is something to offer now.
    bool take_result(const CheckResult &result, bool by_user)
    {
        if (!result.release) {
            BOOST_LOG_TRIVIAL(info) << "onslicer: update check: " << (result.error.empty() ? "nothing newer" : result.error);
            if (by_user && result.error.empty())
                show_message(_L("There is no newer version for this computer."), wxICON_INFORMATION);
            else if (by_user)
                show_message(with_release_page(_L("The check for a new version did not work.") + "\n" + from_u8(result.error)), wxICON_WARNING);
            return false;
        }
        const nlohmann::json saved = settings().get(SECTION);
        if (!by_user && saved.contains("skip_build") && saved["skip_build"].is_number_integer() && saved["skip_build"].get<int>() == result.release->build)
            return false;
        m_offer = result.release;
        return by_user || !a_dialog_is_open(); // else at a later timer event
    }

    void offer()
    {
        if (m_busy || m_plan) return;
        const Release release = *m_offer;
        m_offer.reset();
        {
            const Busy busy(m_busy);
            int        answer = wxID_OK;
            if (!test_click()) {
                UpdateDialog dialog(release);
                answer = window_loop([&] { return dialog.ShowModal(); });
            }
            if (answer == wxID_IGNORE && !skip_build(release.build)) tell_later(_L("The setting was not saved."));
            if (answer == wxID_OK) update(release);
        }
        if (m_plan) quit_for_update();
    }

    // For an update, which the entry of the menu begins again. All that is known is that another process runs the same program.
    // One that hangs may have no window.
    bool only_window()
    {
        if (other_processes_of(this_program()).empty()) return true;
        show_message(wxString::Format(_L("%s is running more than once. Close its other windows first, then choose %s > %s. If you see no other window, restart the computer."), SLIC3R_APP_FULL_NAME, _L("Help"), _L("Check for Update")), wxICON_WARNING);
        return false;
    }

    void update(const Release &release)
    {
        switch (install_problem(m_installed)) {
        case InstallProblem::None: break;
        case InstallProblem::Translocated:
            show_message(with_release_page(_L("macOS runs this app from a temporary place. Quit it, move it to the Applications folder in Finder, open it there and update again.")), wxICON_WARNING);
            return;
        case InstallProblem::ReadOnly:
            show_message(with_release_page(_L("The folder of the app cannot be changed by your account.")), wxICON_WARNING);
            return;
        default: show_message(with_release_page(_L("This copy of the app was not installed from a release, so it cannot replace itself.")), wxICON_WARNING); return;
        }
        if (!only_window()) return;

        std::optional<SwapPlan> plan;
        std::string             error;
        bool                    stopped = false;
        guarded("the update", [&] {
            // Ends before this block is left, also when the window fails.
            BackgroundUpdate work([&](const Progress &progress, std::string &why) {
                if (m_removal.joinable()) m_removal.join(); // else it would remove the new files, too
                return prepare_update(release_feed(), release, m_installed, progress, why);
            });
            {
                const wxString title    = wxString::Format(_L("Update %s"), SLIC3R_APP_FULL_NAME);
                // Making it runs waiting events, so it stands in there, too.
                const auto     progress = window_loop([&] { return std::make_unique<ProgressDialog>(title, _L("Preparing ..."), 100, parent(), wxPD_APP_MODAL | wxPD_CAN_ABORT); });
                while (!work.done()) {
                    if (wxGetApp().is_closing() || m_exiting) work.stop();
                    const int      percent   = int(work.bytes() * 95 / release.size);
                    const bool     loaded    = work.bytes() >= release.size;
                    // Before the first byte it may wait a minute, see was_just_tried().
                    const wxString step      = work.stopped() ? _L("Stopping ...") : loaded ? _L("Checking the new version ...") : work.bytes() > 0 ? _L("Downloading ...") : _L("Preparing ...");
                    const bool     continues = window_loop([&] { return progress->Update(percent, step); });
                    if (!continues) work.stop();
                    wxMilliSleep(50);
                }
            }
            stopped = work.stopped();
            plan    = work.take(error);
        }, [&](const std::string &) { error = UNEXPECTED; });
        if (stopped) return;
        if (!plan) {
            BOOST_LOG_TRIVIAL(error) << "onslicer: the update failed: " << error;
            show_message(with_release_page(did_not_work() + "\n" + from_u8(error)), wxICON_WARNING);
            return;
        }
        bool alone = false;
        guarded("looking for other windows of the app", [&] { alone = only_window(); }, [](const std::string &) { tell_later(with_release_page(did_not_work())); });
        if (alone)
            m_plan = std::move(plan);
        else
            guarded("removing an update that is not used", [&] { drop_update(m_installed, plan->state); });
    }

    wxTimer                 m_timer;
    std::thread             m_thread, m_removal;
    std::atomic<bool>       m_exiting{ false };
    std::atomic<bool>       m_lost_result{ false };
    bool                    m_started{ false }, m_said{ false }, m_not_said{ false }, m_checking{ false }, m_by_user{ false }, m_busy{ false }, m_lasted{ false }, m_not_counted{ false }, m_notice{ false };
    std::time_t             m_start{ 0 }, m_last_check{ 0 };
    std::filesystem::path   m_installed;
    std::optional<Release>  m_offer;
    std::optional<SwapPlan> m_plan;
};

} // namespace

void check_for_update(bool by_user) { guarded("the updater", [&] { Updater::get().check(by_user); }); }
void finish_update() { guarded("the updater", [] { Updater::get().finish(); }); }
const char *release_page() { return RELEASE_PAGE; }
const char *issues_page() { return ISSUES_PAGE; }

wxString policy_note()
{
    return "<hr><p>" + wxString::Format(_L("This message comes from Bambu Lab and is about Bambu Studio %s. This app is %s, a fork of it. Its updates come from its own releases:"), SLIC3R_VERSION, "Onslicer") +
           " <a href=\"" + RELEASE_PAGE + "\">" + RELEASE_PAGE + "</a></p>";
}

}}} // namespace Slic3r::GUI::Onslicer
