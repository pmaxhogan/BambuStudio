#include "HandoffActions.hpp"

#include "onslicer/handoff/ForkSettings.hpp"
#include "onslicer/handoff/Handoff.hpp"
#include "onslicer/process/Guard.hpp"

#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Widgets/ComboBox.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/SideButton.hpp"
#include "slic3r/GUI/Widgets/SideMenuPopup.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>

#include <wx/sizer.h>
#include <wx/utils.h>
#include <wx/weakref.h>

#include <algorithm>
#include <ctime>
#include <functional>
#include <iterator>

namespace Slic3r { namespace GUI { namespace Onslicer {

namespace fs = boost::filesystem;
using namespace Slic3r::Onslicer;

namespace {

const char SECTION[] = "handoff";

ForkSettings settings() { return ForkSettings(fs::path(data_dir())); }

Target target_setting() { return target_from_string(settings().get(SECTION, "target", "ask")); }

// For an app that is not where it is normally installed. There is no row for it in the preferences.
std::string configured_path(Target target) { return settings().get(SECTION, target == Target::Studio ? "studio_path" : "connect_path", ""); }

std::optional<std::string> installed(Target target) { return find_target(this_computer(), target, configured_path(target)); }

wxString name_of(Target target) { return target == Target::Here ? _L("Print from this app") : from_u8(display_name(target)); }

bool bambu_printer()
{
    PresetBundle *bundle = wxGetApp().preset_bundle;
    return !bundle || bundle->printers.get_edited_preset().is_bbl_vendor_preset(bundle);
}

void show_message(wxWindow *parent, const wxString &text, long style)
{
    MessageDialog dialog(parent, text, SLIC3R_APP_FULL_NAME, style | wxOK);
    window_loop([&] { return dialog.ShowModal(); });
}

} // namespace

// After the step that has a problem: a menu or a list is closed by then. A window that the same handler opens later can
// still show it first. `parent` may be gone too.
void tell_later(wxWindow *parent, const wxString &text)
{
    if (wxGetApp().is_closing()) return;
    wxGetApp().CallAfter([window = wxWeakRef<wxWindow>(parent), text] {
        guarded("a message of the hand-off", [&] { if (!wxGetApp().is_closing()) show_message(window ? window.get() : wxGetApp().mainframe, text, wxICON_WARNING); });
    });
}

namespace {

// Writes the choice, and runs changed() after that. False when it was not saved. The user hears what did not work.
bool save_target(wxWindow *parent, Target target, const std::function<void()> &changed)
{
    bool       saved = false;
    const bool shown = guarded("choosing the app for sending", [&] {
        saved = settings().set(SECTION, "target", to_string(target));
        if (saved && changed) changed();
    });
    guarded("the message about the app for sending", [&] {
        if (!saved)
            tell_later(parent, _L("The setting was not saved."));
        else if (!shown)
            tell_later(parent, _L("The setting was saved, but the window does not show it everywhere yet."));
    });
    return saved;
}

wxString not_installed(Target target)
{
    return target == Target::Connect ?
               _L("Bambu Connect is not installed on this computer. Install it from the Bambu Lab website, or choose Bambu Studio under Preferences > Send sliced plates to.") :
               _L("The official Bambu Studio is not installed on this computer. Install it from the Bambu Lab website, or choose Bambu Connect under Preferences > Send sliced plates to.");
}

// Upstream's window has the text of the checkbox right at the first button.
struct Question : MsgNoteDialog
{
    using MsgNoteDialog::MsgNoteDialog;
    void add_space_after_checkbox() { m_space = m_dsa_sizer->AddSpacer(FromDIP(BTN_SPACING)); }
    // The window moved to a screen with another scale.
    void on_dpi_changed(const wxRect &suggested_rect) override
    {
        guarded("the scale of the question about the app for sending", [&] {
            MsgNoteDialog::on_dpi_changed(suggested_rect);
            if (m_space) {
                m_space->AssignSpacer(FromDIP(BTN_SPACING), 0);
                Layout();
            }
        });
    }
    wxSizerItem *m_space{ nullptr };
};

// Ask when the user closed the question, or when the choice to print from this app was not saved.
Target ask_target(wxWindow *parent)
{
    const bool studio = installed(Target::Studio).has_value(), connect = installed(Target::Connect).has_value();
    const bool other = studio || connect; // is there another app to hand the file to?
    Question dialog(parent, _L("Send to ..."), other ? wxICON_QUESTION : wxICON_WARNING);
    dialog.AddMessage(other ? _L("Which app should open the sliced file? You choose the AMS slots and start the print there.") :
                              _L("Neither the official Bambu Studio nor Bambu Connect is installed on this computer. Install one of them from the Bambu Lab website, or choose \"Print from this app\"."));
    if (studio != connect)
        dialog.AddNote(wxString::Format(_L("%s is not installed on this computer."), name_of(studio ? Target::Connect : Target::Studio)));
    // Set by hand, and not checked for the vendor's signature: say what will be started.
    for (const Target target : { Target::Studio, Target::Connect })
        if (const std::string path = configured_path(target); !path.empty() && (target == Target::Studio ? studio : connect))
            dialog.AddNote(wxString::Format(_L("For %s your settings name this program: %s"), name_of(target), from_u8(path)));
    dialog.AddNote(_L("\"Print from this app\" is remembered. You can change it in the preferences."));
    if (studio) dialog.AddButton(wxID_YES, name_of(Target::Studio), true);
    if (connect) dialog.AddButton(wxID_NO, name_of(Target::Connect), !studio);
    dialog.AddButton(wxID_APPLY, name_of(Target::Here));
    dialog.AddButton(wxID_CANCEL, _L("Cancel"));
    if (other) {
        dialog.show_dsa_button(_L("Always use this app"));
        dialog.add_space_after_checkbox();
    }
    dialog.Finalize();
    const int    answer = window_loop([&] { return dialog.ShowModal(); });
    // The locks look at what is saved, so there is no "only this time".
    if (answer == wxID_APPLY)
        return save_target(parent, Target::Here, update_send_label) ? Target::Here : Target::Ask;
    const Target target = answer == wxID_YES ? Target::Studio : answer == wxID_NO ? Target::Connect : Target::Ask;
    if (target != Target::Ask && dialog.get_checkbox_state())
        save_target(parent, target, update_send_label);
    return target;
}

void tell_not_started(wxWindow *parent, Target target, const std::string &error)
{
    BOOST_LOG_TRIVIAL(error) << "onslicer: could not hand a file to " << to_string(target) << ": " << error;
    show_message(parent, wxString::Format(_L("%s could not be started."), name_of(target)) + "\n" + from_u8(error), wxICON_ERROR);
}

// `started` becomes true as soon as the other app was asked to open the file.
void open_file(wxWindow *parent, Target target, const std::string &app, const std::string &file, const std::string &name, bool &started)
{
    std::string error;
    // Comes from another thread, and maybe when the app is about to end.
    const auto late = [target](const std::string &why) {
        if (wxTheApp == nullptr || wxGetApp().is_closing()) return;
        wxGetApp().CallAfter([target, why] {
            guarded("the message that the other app did not start", [&] {
                if (!wxGetApp().is_closing() && wxGetApp().mainframe) tell_not_started(wxGetApp().mainframe, target, why);
            });
        });
    };
    if (open_in_target(this_computer(), target, app, file, name, error, late, &started))
        BOOST_LOG_TRIVIAL(info) << "onslicer: handed a file to " << to_string(target);
    else
        tell_not_started(parent, target, error);
}

// The file to hand over, or an empty string after a message.
std::string sliced_file(Plater *plater, bool all_plates, const std::string &name)
{
    // Opened from a file and not changed since: that file is the one to print.
    const std::string opened = plater->only_gcode_mode() ? into_u8(plater->get_last_loaded_gcode()) : plater->using_exported_file() ? plater->get_3mf_filename() : std::string();
    boost::system::error_code ec;
    if (!opened.empty() && fs::exists(fs::path(opened), ec))
        return opened;

    try {
        const fs::path temp = fs::temp_directory_path();
        prune_handoff_folders(temp, std::time(nullptr));
        const fs::path file = make_handoff_folder(temp, std::time(nullptr)) / file_name_for(name, ".gcode.3mf");
        // What upstream writes for "Export plate sliced file", without the attachments of the project.
        const auto strategy = SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::WithGcode | SaveStrategy::SkipModel | SaveStrategy::SkipAuxiliary;
        const int  plate    = all_plates ? PLATE_ALL_IDX : plater->get_partplate_list().get_curr_plate_index();
        if (plater->export_3mf(file, strategy, plate) >= 0 && fs::exists(file, ec) && fs::file_size(file, ec) > 0)
            return file.string();
        BOOST_LOG_TRIVIAL(error) << "onslicer: the export for the hand-off failed";
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: the export for the hand-off failed: " << e.what();
    }
    show_message(plater, _L("The sliced file could not be written. Check that there is enough space on the disk."), wxICON_ERROR);
    return {};
}

const Target targets[] = { Target::Ask, Target::Studio, Target::Connect, Target::Here };

int row_of(Target target) { return int(std::find(std::begin(targets), std::end(targets), target) - std::begin(targets)); }

void fill_target_row(wxBoxSizer *rows, wxWindow *parent, const std::function<void()> &changed)
{
    // The measures of the other rows, see the top of Preferences.cpp.
    const wxString tooltip = wxString::Format(_L("Bambu Studio and Bambu Connect open the sliced file, and you start the print there. \"Print from this app\" opens the print window of %s."), SLIC3R_APP_FULL_NAME);
    auto *row = new wxBoxSizer(wxHORIZONTAL);
    rows->Add(row, wxSizerFlags().Expand());
    row->AddSpacer(parent->FromDIP(64));
    row->SetMinSize(wxSize(-1, parent->FromDIP(24)));
    auto *title = new ::Label(parent, ::Label::Body_14, _L("Send sliced plates to"));
    title->SetForegroundColour(ThemeColor::TextPrimary);
    title->SetToolTip(tooltip);
    row->Add(title, wxSizerFlags().CenterVertical().Proportion(1).Border(wxRIGHT, parent->FromDIP(20)));

    auto *box = new ::ComboBox(parent, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(parent->FromDIP(168), -1), 0, nullptr, wxCB_READONLY);
    box->SetFont(::Label::Body_13);
    box->GetDropDown().SetFont(::Label::Body_13);
    box->SetToolTip(tooltip);
    for (const Target target : targets) box->Append(target == Target::Ask ? _L("Ask each time") : name_of(target));
    box->SetSelection(row_of(target_setting()));
    // The list sends its event through the box, and the arrow keys send it from the box. It shows the new choice by then.
    box->Bind(wxEVT_COMBOBOX, [box, parent, changed](wxCommandEvent &) {
        guarded("the choice of the app that gets sliced plates", [&] {
            const int i = box->GetSelection();
            if (i >= 0 && i < int(std::size(targets)) && !save_target(parent, targets[i], changed)) box->SetSelection(row_of(target_setting()));
        });
    });
    row->Add(box, wxSizerFlags().CenterVertical().Border(wxRIGHT, parent->FromDIP(24)));

    auto *note = new ::Label(parent, ::Label::Body_12, _L("Printing from this app may not work. Then choose Bambu Studio or Bambu Connect here."));
    note->SetForegroundColour(ThemeColor::TextSecondary);
    note->Wrap(parent->FromDIP(640 - 64 - 24));
    rows->Add(note, wxSizerFlags().Border(wxLEFT, parent->FromDIP(64)));
}

wxString sent_but(Target target)
{
    return wxString::Format(_L("%s was asked to open the sliced file, but something after that did not work here. Look in %s whether the file is there. No print was started from here."), name_of(target), name_of(target));
}

// After the choice to print from this app, with a printer of another vendor. Upstream prints there through a print host, and
// only the plate that is open. Presses its button when that is enabled, and otherwise says what is missing.
void print_on_host(Plater *plater, bool all_plates)
{
    guarded("the first print from this app", [&] {
        const auto *host = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionString>("print_host");
        if (!host || host->value.empty())
            tell_later(plater, _L("Your choice is saved. To print on this printer from this app, set up its print host first."));
        else if (all_plates || !wxGetApp().mainframe->m_print_enable)
            tell_later(plater, _L("Your choice is saved. On this printer, this app prints only the plate that is open. Choose the plate and press \"Print\"."));
        else
            wxPostEvent(plater, SimpleEvent(EVT_GLTOOLBAR_SEND_GCODE));
    }, [&](const std::string &) { tell_later(plater, _L("Your choice is saved, but no print was started. Press \"Print\" to try again.")); });
}

} // namespace

bool send_to(Plater *plater, bool all_plates)
{
    if (prints_here()) return false;
    // Upstream's own check of the version, before anything is sent. The hooks stand above upstream's call. It can open a
    // window of the app, so it stands before the guard.
    if (!wxGetApp().check_send_print_version_policy())
        return true;
    Target target = Target::Ask;
    bool   opened = false; // a sliced file or G-code opened for viewing: there is no project
    guarded_handoff([&](bool &started) {
        opened = plater->only_gcode_mode() || plater->using_exported_file();
        target = target_setting();
        if (target == Target::Ask && (target = ask_target(plater)) == Target::Ask)
            return;
        if (target == Target::Here) return; // chosen just now, see below
        const std::optional<std::string> app = installed(target);
        if (!app) {
            show_message(plater, not_installed(target), wxICON_WARNING);
            return;
        }
        std::string name = into_u8(plater->get_export_gcode_filename("", true, all_plates));
        if (name.empty())
            name = "project";
        const std::string file = sliced_file(plater, all_plates, name);
        if (!file.empty())
            open_file(plater, target, *app, file, name, started);
    }, [&](bool started) { tell_later(plater, started ? sent_but(target) : opened ? _L("The file was not sent. No print was started. It is still open here.") :
                                                                                         _L("The sliced file was not sent. No print was started. Your project is still open.")); });
    if (target != Target::Here || !prints_here()) return true;
    if (bambu_printer()) return false;
    print_on_host(plater, all_plates);
    return true;
}

void open_project_in_studio(Plater *plater)
{
    std::optional<std::string> app;
    bool                       sliced = false; // a sliced file or G-code opened for viewing: it has no project to save
    guarded_handoff_around([&](bool &started) {
        sliced = plater->only_gcode_mode() || plater->using_exported_file();
        app    = installed(Target::Studio);
        if (!app) {
            show_message(plater, not_installed(Target::Studio), wxICON_WARNING);
            return false;
        }
        if (!sliced)
            return true;
        const std::string file = sliced_file(plater, true, "project");
        if (!file.empty())
            open_file(plater, Target::Studio, *app, file, {}, started);
        return false;
    }, [&] { return plater->save_project() == wxID_YES; },
    [&](bool &started) { open_file(plater, Target::Studio, *app, into_u8(plater->get_project_filename(".3mf")), {}, started); },
    [&](bool started) {
        if (sliced)
            tell_later(plater, started ? sent_but(Target::Studio) : _L("The file was not opened in Bambu Studio. It is still open here."));
        else
            tell_later(plater, started ? _L("Bambu Studio was asked to open the project, but something after that did not work here. The project is still open here too.") :
                                         _L("The project was not opened in Bambu Studio. It is still open here. Save it again to be sure that your last changes are in the file."));
    });
}

bool explain_no_print(wxWindow *parent)
{
    if (prints_here()) return false;
    guarded("the message that nothing is printed", [&] {
        show_message(parent, wxString::Format(_L("%s starts prints only when \"Send sliced plates to\" in the preferences is set to \"Print from this app\". Otherwise, use the official Bambu Studio or Bambu Handy for this one."), SLIC3R_APP_FULL_NAME), wxICON_INFORMATION);
    });
    return true;
}

void explain_viewed_file(Plater *plater)
{
    guarded("the message about a file that was opened for viewing", [&] {
        if (plater->only_gcode_mode() || plater->using_exported_file())
            tell_later(plater, _L("Nothing was sent. A file that was opened only for viewing cannot be sent to this printer from this app. Open the project and slice it first."));
    });
}

bool no_print(wxString &error_message)
{
    if (prints_here()) return false;
    error_message = wxString::Format(_L("%s starts prints only when \"Send sliced plates to\" in the preferences is set to \"Print from this app\", and a calibration is a print. Otherwise, run it in the official Bambu Studio."), SLIC3R_APP_FULL_NAME);
    return true;
}

wxString send_label(bool all_plates)
{
    if (prints_here()) return all_plates ? _L("Print all") : _L("Print plate");
    Target target = Target::Ask;
    guarded("reading which app gets sliced plates", [&] { target = target_setting(); });
    if (target == Target::Ask)
        return all_plates ? _L("Send all to ...") : _L("Send to ...");
    return wxString::Format(all_plates ? _L("Send all to %s") : _L("Send to %s"), name_of(target));
}

void update_send_label()
{
    MainFrame *window = wxGetApp().mainframe;
    const int  selected = window->m_print_select;
    const bool here = prints_here(), sends = selected == MainFrame::ePrintPlate || selected == MainFrame::ePrintAll;
    const bool exports = selected == MainFrame::eExportGcode || selected == MainFrame::eExportSlicedFile || selected == MainFrame::eExportAllSlicedFile;
    // The other menu does not have this action, or not for this printer. So it begins as with a new printer.
    if (here ? sends && !bambu_printer() : !sends && !exports) {
        window->m_print_enable = true; // else it is not looked at again
        return window->set_print_button_to_default(here ? MainFrame::eSendGcode : MainFrame::ePrintPlate);
    }
    if (!sends) return;
    window->m_print_btn->SetLabel(send_label(window->m_print_select == MainFrame::ePrintAll));
    window->Layout();
}

bool show_send_menu(wxWindow *parent, wxWindow *button, bool bambu_printer, std::function<void(int, const wxString &)> select)
{
    if (prints_here()) return false;
    guarded("opening the menu for sending", [&] {
        SidePopup *menu = new SidePopup(parent);
        auto add = [&](int type, const wxString &label) {
            SideButton *entry = new SideButton(menu, label, "");
            entry->SetCornerRadius(0);
            entry->Bind(wxEVT_BUTTON, [parent, menu, select, type, label](wxCommandEvent &) {
                const bool chosen = guarded("a choice in the menu for sending", [&] { select(type, label); });
                guarded("closing the menu for sending", [&] {
                    menu->Dismiss();
                    if (!chosen) wxGetApp().set_side_menu_popup_status(false);
                });
                if (!chosen) guarded("the message about a choice", [&] { tell_later(parent, _L("Your choice did not work. Choose again before you press the button.")); });
            });
            menu->append_button(entry);
        };
        add(MainFrame::ePrintPlate, send_label(false));
        add(MainFrame::ePrintAll, send_label(true));
        if (bambu_printer) {
            add(MainFrame::eExportSlicedFile, _L("Export plate sliced file"));
            add(MainFrame::eExportAllSlicedFile, _L("Export all sliced file"));
        } else {
            add(MainFrame::eExportGcode, _L("Export G-code file"));
        }
        menu->Popup(button);
    }, [&](const std::string &) { tell_later(parent, _L("The menu could not be opened.")); });
    return true;
}

wxSizer *create_target_row(wxWindow *parent, std::function<void()> changed)
{
    auto *rows = new wxBoxSizer(wxVERTICAL);
    guarded("the row for the app that gets sliced plates", [&] { fill_target_row(rows, parent, changed); });
    return rows;
}

}}} // namespace Slic3r::GUI::Onslicer
