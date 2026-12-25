#include "UpdateActions.hpp"

#include "onslicer/handoff/ForkSettings.hpp"
#include "onslicer/process/Process.hpp"
#include "onslicer/update/Update.hpp"

#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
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
#include <thread>

namespace Slic3r { namespace GUI { namespace Onslicer {

using namespace Slic3r::Onslicer;

namespace {

const char SECTION[]      = "update";
const char RELEASE_PAGE[] = "https://github.com/pmaxhogan/BambuStudio/releases";

ForkSettings settings() { return ForkSettings(boost::filesystem::path(data_dir())); }

wxWindow *parent() { return wxGetApp().mainframe; }

void show_message(const wxString &text, long style) { MessageDialog(parent(), text, SLIC3R_APP_FULL_NAME, style | wxOK).ShowModal(); }

wxString with_release_page(const wxString &text) { return text + "\n\n" + _L("You can also get the new version from the release page:") + "\n" + RELEASE_PAGE; }

bool a_dialog_is_open()
{
    for (wxWindow *window : wxTopLevelWindows)
        if (const wxDialog *dialog = dynamic_cast<wxDialog *>(window); dialog && dialog->IsModal())
            return true;
    return false;
}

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
        sizer->Add(new ::Label(this, ::Label::Body_13, wxString::Format(_L("Based on Bambu Studio %s, %.0f MB to download"), from_u8(release.version), double(release.size) / 1e6)),
                   wxSizerFlags().Border(wxLEFT | wxRIGHT | wxTOP, FromDIP(24)).Border(wxTOP, FromDIP(6)));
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
            button->Bind(wxEVT_BUTTON, [this, id](wxCommandEvent &) { EndModal(id); });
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
            if (by_user) show_message(_L("The update is ready. It is installed when you quit."), wxICON_INFORMATION);
            return;
        }
        // Off in the settings file: no request, except when the user chooses Help > Check for Update.
        if (!by_user && !settings().flag(SECTION, "check", true)) return;
        m_by_user = m_by_user || by_user;
        if (m_checking) return;
        m_checking   = true;
        m_last_check = std::time(nullptr);
        if (m_thread.joinable()) m_thread.join(); // it has delivered its result
        m_thread = std::thread([this] {
            const CheckResult result = Slic3r::Onslicer::check(release_feed(), build_number(), [this](uint64_t, uint64_t) { return !m_exiting; });
            if (!m_exiting)
                wxGetApp().CallAfter([this, result] { on_result(result); });
        });
    }

    void finish()
    {
        m_exiting = true;
        m_timer.Stop();
        // Quit before the first check, for example in the setup wizard: a version that quits in good order works.
        if (!m_started) report_started(installed_app(this_program()), build_number());
        if (m_started && !m_lasted) session_ended(m_installed, build_number());
        if (m_thread.joinable()) m_thread.join();
        if (!m_plan) return;
        // Opened after the click. It would lose the files it runs from.
        if (!other_processes_of(this_program()).empty()) {
            BOOST_LOG_TRIVIAL(warning) << "onslicer: no update, another window is open";
            give_up(*m_plan, "another window of the app was open");
            return;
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
        if (start_helper(*m_plan, arguments, error))
            BOOST_LOG_TRIVIAL(info) << "onslicer: the update helper is running";
        else
            BOOST_LOG_TRIVIAL(error) << "onslicer: the update helper did not start: " << error;
    }

private:
    Updater()
    {
        m_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent &) { on_timer(); });
    }

    void on_start()
    {
        m_installed              = installed_app(this_program());
        const std::string failed = report_started(m_installed, build_number());
        const int         before = session_started(m_installed, build_number());
        m_start                  = std::time(nullptr);
        m_timer.Start(30 * 1000);
        tell_failure(failed);
        if (before > 0) wxGetApp().CallAfter([this, before] { offer_way_back(before); }); // it may close the main window
    }

    void tell_failure(const std::string &failed)
    {
        if (failed.empty()) return;
        BOOST_LOG_TRIVIAL(error) << "onslicer: the last update failed: " << failed;
        show_message(with_release_page(_L("The other version could not be installed, so you still have the one that you had.") + "\n" + from_u8(failed)), wxICON_WARNING);
    }

    void offer_way_back(int before)
    {
        if (m_busy || m_plan) return;
        m_busy = true;
        const int answer = test_click() ? int(wxID_YES) : MessageDialog(parent(), wxString::Format(_L("This version (build %d) ended soon after its start two times. Do you want to go back to build %d, which you had before?"), build_number(), before),
                                         SLIC3R_APP_FULL_NAME, wxICON_QUESTION | wxYES_NO).ShowModal();
        m_busy = false;
        if (answer != wxID_YES) {
            // Ask again only after two more such starts.
            session_ended(m_installed, build_number());
            session_ended(m_installed, build_number());
            return;
        }
        if (!only_window()) return;
        std::string error;
        m_plan = prepare_way_back(m_installed, build_number(), error);
        if (!m_plan) {
            show_message(with_release_page(_L("The version from before could not be put back. Nothing was changed.") + "\n" + from_u8(error)), wxICON_WARNING);
            return;
        }
        settings().set(SECTION, "skip_build", build_number());
        quit_for_update();
    }

    void quit_for_update()
    {
        // The usual way out, with the question about unsaved changes.
        if (!wxGetApp().mainframe->Close())
            show_message(_L("The update is ready. It is installed when you quit, and the app then opens again."), wxICON_INFORMATION);
    }

    void on_timer()
    {
        const std::time_t now = std::time(nullptr);
        // What the last update left. Not while the helper or another window works with it, also one of the version before.
        const std::filesystem::path state = state_folder(m_installed);
        if (!m_lasted && !m_plan && !m_busy && now - m_start >= 90 && other_processes_of(this_program()).empty() && processes_in(path_to_utf8(state)).empty()) {
            m_lasted = true;
            // From an update that another window gave up on after this one was opened. Told now, because it is removed.
            const std::string failed = report_started(m_installed, build_number());
            if (session_lasted(m_installed, build_number()))
                std::thread([state] { remove_state_folder(state); }).detach();
            tell_failure(failed);
        }
        if (m_offer && !a_dialog_is_open())
            offer();
        else if (build_number() > 0 && !m_offer && now - m_last_check > 24 * 60 * 60)
            check(false);
    }

    void on_result(const CheckResult &result)
    {
        m_checking         = false;
        const bool by_user = m_by_user;
        m_by_user          = false;
        if (!result.release) {
            BOOST_LOG_TRIVIAL(info) << "onslicer: update check: " << (result.error.empty() ? "nothing newer" : result.error);
            if (by_user && result.error.empty())
                show_message(_L("There is no newer version for this computer."), wxICON_INFORMATION);
            else if (by_user)
                show_message(with_release_page(_L("The check for a new version did not work.") + "\n" + from_u8(result.error)), wxICON_WARNING);
            return;
        }
        const nlohmann::json saved = settings().get(SECTION);
        if (!by_user && saved.contains("skip_build") && saved["skip_build"].is_number_integer() && saved["skip_build"].get<int>() == result.release->build)
            return;
        m_offer = result.release;
        if (by_user || !a_dialog_is_open()) offer(); // else at a later timer event
    }

    void offer()
    {
        if (m_busy || m_plan) return;
        const Release release = *m_offer;
        m_offer.reset();
        m_busy = true;
        const int answer = test_click() ? int(wxID_OK) : UpdateDialog(release).ShowModal();
        if (answer == wxID_IGNORE) settings().set(SECTION, "skip_build", release.build);
        if (answer == wxID_OK) update(release);
        m_busy = false;
        if (m_plan) quit_for_update();
    }

    bool only_window()
    {
        if (other_processes_of(this_program()).empty()) return true;
        show_message(wxString::Format(_L("%s is open in more than one window. Close the others first, then choose Help > Check for Update."), SLIC3R_APP_FULL_NAME), wxICON_WARNING);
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

        struct Work
        {
            std::atomic<uint64_t>   bytes{ 0 };
            std::atomic<bool>       cancelled{ false }, done{ false };
            std::optional<SwapPlan> plan;
            std::string             error;
        } work;
        std::thread worker([&] {
            work.plan = prepare_update(release_feed(), release, m_installed, [&](uint64_t bytes, uint64_t) { work.bytes = bytes; return !work.cancelled; }, work.error);
            work.done = true;
        });
        {
            ProgressDialog progress(wxString::Format(_L("Update %s"), SLIC3R_APP_FULL_NAME), _L("Downloading ..."), 100, parent(), wxPD_APP_MODAL | wxPD_CAN_ABORT);
            while (!work.done) {
                const int  percent  = int(work.bytes * 95 / release.size);
                const bool loaded   = work.bytes >= release.size;
                const bool continues = progress.Update(percent, work.cancelled ? _L("Stopping ...") : loaded ? _L("Checking the new version ...") : _L("Downloading ..."));
                if (!continues) work.cancelled = true;
                wxMilliSleep(50);
            }
        }
        worker.join();
        if (work.cancelled) {
            if (work.plan) remove_state_folder(work.plan->state);
            return;
        }
        if (!work.plan) {
            BOOST_LOG_TRIVIAL(error) << "onslicer: the update failed: " << work.error;
            show_message(with_release_page(_L("The update did not work. Nothing was changed.") + "\n" + from_u8(work.error)), wxICON_WARNING);
            return;
        }
        if (!only_window()) {
            remove_state_folder(work.plan->state);
            return;
        }
        m_plan = work.plan;
    }

    wxTimer                 m_timer;
    std::thread             m_thread;
    std::atomic<bool>       m_exiting{ false };
    bool                    m_started{ false }, m_checking{ false }, m_by_user{ false }, m_busy{ false }, m_lasted{ false };
    std::time_t             m_start{ 0 }, m_last_check{ 0 };
    std::filesystem::path   m_installed;
    std::optional<Release>  m_offer;
    std::optional<SwapPlan> m_plan;
};

} // namespace

void check_for_update(bool by_user) { Updater::get().check(by_user); }
void finish_update() { Updater::get().finish(); }
const char *release_page() { return RELEASE_PAGE; }

wxString policy_note()
{
    return "<hr><p>" + wxString::Format(_L("This message comes from Bambu Lab and is about Bambu Studio %s. This app is %s, a fork of it. Its updates come from its own releases:"), SLIC3R_VERSION, "Onslicer") +
           " <a href=\"" + RELEASE_PAGE + "\">" + RELEASE_PAGE + "</a></p>";
}

}}} // namespace Slic3r::GUI::Onslicer
