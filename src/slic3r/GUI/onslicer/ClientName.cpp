#include "ClientName.hpp"

#include "libslic3r/Utils.hpp"
#include "onslicer/handoff/ForkSettings.hpp"
#include "onslicer/process/Guard.hpp"
#include "onslicer/shell/UserAgent.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"

#include <wx/sizer.h>
#include <wx/valtext.h>

#include <utility>

namespace Slic3r { namespace GUI { namespace Onslicer {

using Slic3r::Onslicer::ForkSettings;
using Slic3r::Onslicer::client_text;

static const char *const SECTION    = "client";
static const char *const NAME       = "name";
static const char *const USER_AGENT = "user_agent";

// What the user chose, or empty.
static std::string chosen(const char *key)
{
    std::string text;
    Slic3r::Onslicer::guarded("reading the name for web requests", [&] { text = client_text(ForkSettings(data_dir()).get(SECTION, key, ""), ""); });
    return text;
}

const ClientName &client_name()
{
    static const ClientName defaults{ ONSLICER_CLIENT_NAME, ONSLICER_USER_AGENT };
    if (data_dir().empty()) // too early to know the user's choice
        return defaults;
    static const ClientName names{ client_text(chosen(NAME), defaults.name), client_text(chosen(USER_AGENT), defaults.user_agent) };
    return names;
}

std::map<std::string, std::string> own_request_headers(std::map<std::string, std::string> headers)
{
    return Slic3r::Onslicer::with_client_name(std::move(headers), client_name().name);
}

static wxSizer *create_row(wxWindow *parent, const wxString &text, const char *key, const char *fallback)
{
    // The measures of the other rows, see the top of Preferences.cpp.
    auto *row = new wxBoxSizer(wxHORIZONTAL);
    row->AddSpacer(parent->FromDIP(64));
    row->SetMinSize(wxSize(-1, parent->FromDIP(24)));
    auto *title = new ::Label(parent, ::Label::Body_14, text);
    title->SetForegroundColour(ThemeColor::TextPrimary);
    title->Wrap(parent->FromDIP(228));
    row->Add(title, wxSizerFlags().CenterVertical().Proportion(1).Border(wxRIGHT, parent->FromDIP(20)));

    auto *input = new ::TextInput(parent, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, wxSize(parent->FromDIP(280), parent->FromDIP(24)), wxTE_PROCESS_ENTER);
    wxTextCtrl *field = input->GetTextCtrl();
    field->SetValidator(wxTextValidator(wxFILTER_ASCII));
    field->SetMaxLength(Slic3r::Onslicer::MaxClientText);
    field->SetHint(from_u8(fallback));
    field->SetValue(from_u8(chosen(key)));
    const auto save = [field, key] {
        const std::string before = chosen(key);
        // An empty field is a choice, too. A text that cannot be sent is not: then the one before stays.
        const std::string now = client_text(into_u8(field->GetValue()), wxString(field->GetValue()).Trim().empty() ? "" : before);
        if (now != before)
            Slic3r::Onslicer::guarded("saving the name for web requests", [&] { ForkSettings(data_dir()).set(SECTION, key, now); });
        // The field shows what counts: also when the text cannot be sent, or was not saved.
        const wxString kept = from_u8(chosen(key));
        if (field->GetValue() != kept)
            field->ChangeValue(kept);
    };
    field->Bind(wxEVT_TEXT_ENTER, [save](wxCommandEvent &event) { save(); event.Skip(); });
    field->Bind(wxEVT_KILL_FOCUS, [save](wxFocusEvent &event) { save(); event.Skip(); });
    row->Add(input, wxSizerFlags().CenterVertical().Border(wxRIGHT, parent->FromDIP(24)));
    return row;
}

// WARNING: other names than the defaults are not tested and not recommended, see ClientName.hpp. The page says so, too.
wxSizer *create_client_name_rows(wxWindow *parent)
{
    auto *rows = new wxBoxSizer(wxVERTICAL);
    rows->Add(create_row(parent, _L("App name in web requests"), NAME, ONSLICER_CLIENT_NAME), wxSizerFlags().Expand());
    rows->Add(create_row(parent, _L("User agent of web requests and web pages"), USER_AGENT, ONSLICER_USER_AGENT), wxSizerFlags().Expand().Border(wxTOP, parent->FromDIP(8)));
    const auto add_note = [&](const wxFont &font, const wxColour &color, const wxString &text) {
        auto *note = new ::Label(parent, font, text);
        note->SetForegroundColour(color);
        note->Wrap(parent->FromDIP(640 - 64 - 24));
        rows->Add(note, wxSizerFlags().Border(wxLEFT, parent->FromDIP(64)));
    };
    add_note(::Label::Head_12, ThemeColor::Warning,
             _L("Not recommended: this app is only tested with its default names. With other names, signing in, online features or web pages may stop working."));
    add_note(::Label::Body_12, ThemeColor::TextSecondary,
             _L("Leave a field empty to use the default. A change counts from the next start on. Plain letters, digits and signs only, up to 200."));
    return rows;
}

}}} // namespace Slic3r::GUI::Onslicer
