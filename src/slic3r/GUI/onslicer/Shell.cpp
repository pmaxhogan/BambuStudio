#include "Shell.hpp"

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdlib.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/onslicer/SharedPresets.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Notebook.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Widgets/CheckBox.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/ProgressDialog.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"

#include <wx/dialog.h>
#include <wx/sizer.h>

#include "HandoffActions.hpp"
#include "OnshapePanel.hpp"
#include "PickerIsOpen.hpp"
#include "onslicer/handoff/ForkSettings.hpp"
#include "onslicer/process/Guard.hpp"
#include "onslicer/shell/FileTypes.hpp"
#include "onslicer/shell/NativeDialog.hpp"
#include "onslicer/shell/PlainLog.hpp"
#include "onslicer/shell/SettingsFolder.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

using Slic3r::Onslicer::guarded;

static bool s_normal_folder = false;

std::string settings_folder(const std::string &upstream_default)
{
    s_normal_folder = boost::nowide::getenv("ONSLICER_SETTINGS_ROOT") == nullptr;
    return ::Onslicer::prepare_settings_folder(upstream_default);
}

bool uses_normal_settings_folder() { return s_normal_folder; }

const char *test_script() { return s_normal_folder ? nullptr : boost::nowide::getenv("ONSLICER_BRIDGE_SCRIPT"); }

#ifdef __APPLE__
// After a crash macOS asks whether to open the windows again, before any code of the app runs. Not in a test.
static const bool s_no_question_after_crash = [] {
    if (boost::nowide::getenv("ONSLICER_BRIDGE_SCRIPT") != nullptr)
        CFPreferencesSetAppValue(CFSTR("ApplePersistenceIgnoreState"), kCFBooleanTrue, kCFPreferencesCurrentApplication);
    return true;
}();
#endif

// Nobody is there to answer in a test: do not offer to restore the last project, and do not ask to save this one.
static void answer_questions_of_a_test(GUI_App &app)
{
    if (test_script() == nullptr)
        return;
#ifdef __APPLE__
    // Only for this start: it would be stored for the installed app as well.
    CFPreferencesSetAppValue(CFSTR("ApplePersistenceIgnoreState"), nullptr, kCFPreferencesCurrentApplication);
#endif
    app.app_config->set("app", "last_backup_path", "");
    app.app_config->set("save_project_choise", "no");
    app.app_config->set("sync_system_preset", "false"); // it would ask whether to install newer printer profiles
}

bool select_shared_presets(GUI_App &app)
{
    answer_questions_of_a_test(app);
    const std::string &folder = ::Onslicer::shared_preset_folder();
    if (folder.empty())
        return false;
    BOOST_LOG_TRIVIAL(info) << "onslicer: using the presets shared with the stock app";
    app.app_config->set("preset_folder", folder);
    app.preset_bundle->update_user_presets_directory(folder);
    return true;
}

bool presets_are_shared() { return Slic3r::Onslicer::presets_shared(); }

static void fill_sharing_row(wxBoxSizer *rows, wxWindow *parent)
{
    // The measures of the other rows, see the top of Preferences.cpp.
    const wxString tooltip = _L("On: your own presets are the same files in both apps, and settings that you change in Bambu Studio are taken over when this app starts. "
                                "Off: this app has presets and settings of its own.");
    auto *row = new wxBoxSizer(wxHORIZONTAL);
    rows->Add(row, wxSizerFlags().Expand());
    row->AddSpacer(parent->FromDIP(64));
    row->SetMinSize(wxSize(-1, parent->FromDIP(24)));
    auto *title = new ::Label(parent, ::Label::Body_14, _L("Share presets and settings with Bambu Studio (from the next start on)"));
    title->SetForegroundColour(ThemeColor::TextPrimary);
    title->SetToolTip(tooltip);
    title->Wrap(parent->FromDIP(388)); // TITLE_WIDTH there
    row->Add(title, wxSizerFlags().CenterVertical().Proportion(1).Border(wxRIGHT, parent->FromDIP(20)));

    auto *box = new ::CheckBox(parent);
    box->SetToolTip(tooltip);
    const boost::filesystem::path own = data_dir();
    box->SetValue(::Onslicer::chosen_settings_mode(own, presets_are_shared() ? ::Onslicer::SettingsMode::Shared : ::Onslicer::SettingsMode::Own) == ::Onslicer::SettingsMode::Shared);
    box->Bind(wxEVT_TOGGLEBUTTON, [box, parent, own](wxCommandEvent &event) {
        event.Skip();
        bool saved = false;
        guarded("saving the choice about sharing", [&] {
            saved = Slic3r::Onslicer::ForkSettings(own).set(::Onslicer::share_setting_section(), ::Onslicer::share_setting_key(), box->GetValue());
        });
        guarded("the message about sharing", [&] {
            if (saved)
                return;
            box->SetValue(!box->GetValue());
            tell_later(parent, _L("The setting was not saved."));
        });
    });
    row->Add(box, wxSizerFlags().CenterVertical().Border(wxRIGHT, parent->FromDIP(24)));

    // Not in the tooltip: the user should see this before turning it on.
    auto *note = new ::Label(parent, ::Label::Body_12,
                             _L("If you save the same preset in both apps, the last one saved is kept. A preset saved in one app shows up in the other after a restart. "
                                "A preset that you delete here can come back when Bambu Studio syncs with your Bambu account."));
    note->SetForegroundColour(ThemeColor::TextSecondary);
    note->Wrap(parent->FromDIP(640 - 64 - 24));
    rows->Add(note, wxSizerFlags().Border(wxLEFT, parent->FromDIP(64)));
}

wxSizer *create_sharing_row(wxWindow *parent)
{
    auto *rows = new wxBoxSizer(wxVERTICAL);
    guarded("the row about sharing", [&] { fill_sharing_row(rows, parent); });
    return rows;
}

void file_type_clicked(::CheckBox &box, const std::string &setting)
{
    if (!box.GetValue() || !uses_normal_settings_folder())
        return;
    bool taken = true;
#ifdef _WIN32
    taken = ::Onslicer::claim_file_type(setting);
#endif
    if (taken)
        return;
    guarded("taking back the tick of a file type", [&] {
        box.SetValue(false);
        wxGetApp().app_config->set_bool(setting, false);
        wxGetApp().app_config->save();
    });
    guarded("the message about a file type", [&] { tell_later(box.GetParent(), _L("The setting was not saved.")); });
}

bool a_dialog_is_open()
{
    if (const Plater *plater = wxGetApp().plater(); plater != nullptr && plater->is_loading_project())
        return true;
    if (PickerIsOpen::any()) {
        BOOST_LOG_TRIVIAL(info) << "onslicer: a file picker is open";
        return true;
    }
    if (const MainFrame *frame = wxGetApp().mainframe; frame != nullptr && ::Onslicer::is_blocked_by_dialog(frame->GetHandle())) {
        BOOST_LOG_TRIVIAL(info) << "onslicer: a dialog of the system is open";
        return true;
    }
    for (wxWindow *window : wxTopLevelWindows) {
        const wxDialog *dialog = dynamic_cast<wxDialog *>(window);
        // A progress window stops the others without being modal.
        if (dialog != nullptr && (dialog->IsModal() || (dialog->IsShown() && dynamic_cast<const ProgressDialog *>(dialog) != nullptr))) {
            BOOST_LOG_TRIVIAL(info) << "onslicer: a dialog is open: " << dialog->GetTitle().ToUTF8().data();
            return true;
        }
    }
    return false;
}

void add_onshape_tab(Notebook *tabs)
{
    if (!wxGetApp().is_editor())
        return;
    OnshapePanel *panel = nullptr;
    guarded("making the Onshape tab", [&] {
        panel = new OnshapePanel(tabs);
        tabs->AddPage(panel, OnshapePanel::TITLE, std::string("tab_onshape_active"), std::string("tab_onshape_active"), false);
    }, [&](const std::string &why) {
        // Its timer runs already, and would start the engine.
        guarded("taking away the Onshape tab", [&] {
            if (panel != nullptr && tabs->FindPage(panel) == wxNOT_FOUND)
                panel->Destroy();
            else if (panel != nullptr)
                panel->window_closes(); // the tabs know it, so it stays, and does nothing
        });
        tell_later(nullptr, _L("The Onshape tab could not be opened. Restart Onslicer to try again."));
        ::Onslicer::open_plain_log(boost::filesystem::path(data_dir()) / "log"); // the tab opens it otherwise
        ::Onslicer::plain_log("the Onshape tab could not be made: " + why);
    });
}

void window_closes(Notebook *tabs)
{
    guarded("the end of the Onshape tab", [&] {
        for (size_t page = 0; tabs != nullptr && page < tabs->GetPageCount(); ++page)
            if (auto *panel = dynamic_cast<OnshapePanel *>(tabs->GetPage(page)))
                panel->window_closes();
    });
}

}}} // namespace Slic3r::GUI::Onslicer
