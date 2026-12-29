#include "ClientName.hpp"

#include "libslic3r/Utils.hpp"
#include "onslicer/process/Guard.hpp"
#include "onslicer/shell/ClientChoice.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"

#include <wx/sizer.h>
#include <wx/toplevel.h>
#include <wx/valtext.h>

namespace Slic3r { namespace GUI { namespace Onslicer {

using Slic3r::Onslicer::ClientAgentKey;
using Slic3r::Onslicer::ClientNameKey;
using Slic3r::Onslicer::client_choice;

const ClientName &client_name()
{
    static const ClientName defaults{ ONSLICER_CLIENT_NAME, ONSLICER_USER_AGENT };
    if (data_dir().empty()) // too early to know the user's choice
        return defaults;
    static const ClientName names = [] {
        ClientName chosen = defaults;
        Slic3r::Onslicer::guarded("reading the names for web requests", [&] { chosen = Slic3r::Onslicer::chosen_client_name(data_dir(), defaults); });
        return chosen;
    }();
    return names;
}

static wxSizer *create_row(wxWindow *parent, const wxString &text, const char *key, const char *fallback)
{
    // The left edge of the other rows, see the top of Preferences.cpp. The field stands under its label and is as wide as the
    // note below: a user agent is too long for the place beside a label.
    const int width = parent->FromDIP(640 - 64 - 24);
    auto     *row = new wxBoxSizer(wxVERTICAL);
    auto *title = new ::Label(parent, ::Label::Body_14, text);
    title->SetForegroundColour(ThemeColor::TextPrimary);
    title->Wrap(width);
    row->Add(title, wxSizerFlags().Border(wxLEFT, parent->FromDIP(64)));

    auto *input = new ::TextInput(parent, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, wxSize(width, parent->FromDIP(24)), wxTE_PROCESS_ENTER);
    wxTextCtrl *field = input->GetTextCtrl();
    field->SetValidator(wxTextValidator(wxFILTER_ASCII));
    field->SetHint(from_u8(fallback));
    // The field shows what counts: also when the text cannot be sent, or was not saved.
    const auto show = [field, key] {
        const wxString kept = from_u8(client_choice(data_dir(), key));
        if (field->GetValue() != kept)
            field->ChangeValue(kept);
    };
    Slic3r::Onslicer::guarded("showing a name for web requests", show);
    const auto save = [field, key, show] {
        Slic3r::Onslicer::guarded("saving a name for web requests", [&] {
            Slic3r::Onslicer::save_client_choice(data_dir(), key, into_u8(field->GetValue()));
            show();
        });
    };
    field->Bind(wxEVT_TEXT_ENTER, [save](wxCommandEvent &event) { save(); event.Skip(); });
    field->Bind(wxEVT_KILL_FOCUS, [save](wxFocusEvent &event) { save(); event.Skip(); });
    // The field may still have the focus when the preferences are closed.
    wxGetTopLevelParent(parent)->Bind(wxEVT_CLOSE_WINDOW, [save](wxCloseEvent &event) { save(); event.Skip(); });
    row->AddSpacer(parent->FromDIP(4));
    row->Add(input, wxSizerFlags().Border(wxLEFT, parent->FromDIP(64)));
    return row;
}

// With the warning of ClientName.hpp on the page.
wxSizer *create_client_name_rows(wxWindow *parent)
{
    auto *rows = new wxBoxSizer(wxVERTICAL);
    rows->Add(create_row(parent, _L("App name in web requests"), ClientNameKey, ONSLICER_CLIENT_NAME), wxSizerFlags().Expand());
    rows->Add(create_row(parent, _L("User agent of web requests and web pages"), ClientAgentKey, ONSLICER_USER_AGENT), wxSizerFlags().Expand().Border(wxTOP, parent->FromDIP(8)));
    const auto add_note = [&](const wxFont &font, const wxColour &color, const wxString &text) {
        auto *note = new ::Label(parent, font, text);
        note->SetForegroundColour(color);
        note->Wrap(parent->FromDIP(640 - 64 - 24)); // the fields have this width
        rows->Add(note, wxSizerFlags().Border(wxLEFT, parent->FromDIP(64)));
    };
    add_note(::Label::Head_12, ThemeColor::Warning,
             _L("Not recommended: a change here is not tested. The defaults name this app honestly. With other names, signing in, online features or web pages may stop working."));
    add_note(::Label::Body_12, ThemeColor::TextSecondary,
             _L("Leave a field empty to use the default. A change counts from the next start on. Plain letters, digits and signs only, up to 200. "
                "The update check and most requests to Onshape keep names of their own."));
    return rows;
}

}}} // namespace Slic3r::GUI::Onslicer
