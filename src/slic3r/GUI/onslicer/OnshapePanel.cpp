#include "OnshapePanel.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/nowide/fstream.hpp>

#include <wx/button.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/stdpaths.h>
#include <wx/webview.h>

#include "libslic3r/Model.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/onslicer/Json.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Notebook.hpp"
#include "slic3r/GUI/NotificationManager.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Widgets/WebView.hpp"

#include "LinkedParts.hpp"
#include "PartActions.hpp"
#include "Shell.hpp"
#include "TemplateFile.hpp"
#include "TestPicker.hpp"
#include "WebCheckDialog.hpp"
#include "onslicer/process/Guard.hpp"
#include "onslicer/shell/LinkFile.hpp"
#include "onslicer/shell/LocalHttp.hpp"
#include "onslicer/shell/PlainLog.hpp"
#include "onslicer/shell/SettingsFolder.hpp"
#include "onslicer/shell/TestScript.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

namespace fs = boost::filesystem;
using ::Onslicer::EngineStatus;
using ::Onslicer::HostMessage;
using ::Onslicer::Step;
using ::Onslicer::trouble_text;

const char *const OnshapePanel::TITLE = "Onshape";

// The engine is packaged in Contents/Helpers on macOS and next to the app's own program elsewhere.
// ONSLICER_ENGINE names another one, for development. Not with the normal settings folder, so an installed app ignores it.
static fs::path engine_program()
{
    if (const char *other = uses_normal_settings_folder() ? nullptr : boost::nowide::getenv("ONSLICER_ENGINE"))
        return other;
    const fs::path folder = into_path(wxStandardPaths::Get().GetExecutablePath()).parent_path();
#if defined(_WIN32)
    return folder / "onslicer-engine.exe";
#elif defined(__APPLE__)
    return folder.parent_path() / "Helpers" / "onslicer-engine";
#else
    return folder / "onslicer-engine";
#endif
}

static const char *const WINDOW_CLOSES = "The window closes.";
static const char *const NOT_SENT      = "The answer to the check could not be sent. Try again.";
static const char *const NO_ANSWER     = "It is not known whether the answer to the check arrived. If Onshape still asks for the check, start it again.";

OnshapePanel::OnshapePanel(wxWindow *parent) : wxPanel(parent), m_timer(this)
{
    SetBackgroundColour(*wxWHITE);
    m_message_panel = new wxPanel(this);
    m_message       = new wxStaticText(m_message_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxALIGN_CENTRE_HORIZONTAL);
    m_retry         = new wxButton(m_message_panel, wxID_ANY, _L("Try again"));
    m_retry->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
        now("starting the engine", [this] {
            if (m_engine && m_engine->status().state == EngineStatus::Running)
                on_engine(m_engine->status()); // only the page is missing
            else
                start_engine();
        });
    });
    auto *lines = new wxBoxSizer(wxVERTICAL);
    lines->AddStretchSpacer();
    lines->Add(m_message, 0, wxALIGN_CENTRE_HORIZONTAL | wxALL, FromDIP(12));
    lines->Add(m_retry, 0, wxALIGN_CENTRE_HORIZONTAL);
    lines->AddStretchSpacer();
    m_message_panel->SetSizer(lines);
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_message_panel, 1, wxEXPAND);
    SetSizer(sizer);
    show_text(_L("Starting..."), false);

    if (test_script() != nullptr)
        m_test_script = test_script();

    m_dark = wxGetApp().dark_mode();
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) {
        std::string why;
        if (Slic3r::Onslicer::guarded("the look at the project", [this] { on_timer(); }, [&why](const std::string &problem) { why = problem; }))
            m_tick_trouble.works();
        else if (m_tick_trouble.is_new(why)) {
            ::Onslicer::plain_log("the look at the project failed: " + why);
            tell_trouble(::Onslicer::look_trouble_text());
        }
    });
    // The first tick comes when the main window is up. The engine is started there, so it does not slow the start.
    m_timer.Start(1000);
}

OnshapePanel::~OnshapePanel()
{
    ::Onslicer::plain_log("the tab closes");
    m_timer.Stop();
    if (m_engine)
        m_engine->stop();
    m_alive.reset(); // after the engine's thread has ended, which uses it too
    if (m_cookie_sender.joinable()) // ends at once now that the engine is gone
        m_cookie_sender.join();
    ::Onslicer::plain_log("the tab is closed");
}

static std::function<void()> logged(std::function<void()> dropped)
{
    return [dropped = std::move(dropped)] {
        ::Onslicer::plain_log("dropped, the window closes");
        if (dropped)
            dropped();
    };
}

static std::function<void(const std::string &)> logged(std::function<void(const std::string &)> failed)
{
    return [failed = std::move(failed)](const std::string &why) {
        ::Onslicer::plain_log("an action in the tab failed: " + why);
        failed(why);
    };
}

void OnshapePanel::later(std::function<void()> action, std::function<void()> dropped, std::function<void(const std::string &why)> failed)
{
    if (!failed)
        failed = [this](const std::string &) { tell_trouble(trouble_text()); };
    wxGetApp().CallAfter(m_while_open.wrap(std::move(action), logged(std::move(dropped)), logged(std::move(failed))));
}

void OnshapePanel::now(const char *what, const std::function<void()> &action, const std::function<void()> &failed, const std::string &text)
{
    Slic3r::Onslicer::guarded(what, action, [&](const std::string &why) {
        ::Onslicer::plain_log(std::string(what) + " failed: " + why);
        if (failed)
            failed();
        tell_trouble(text);
    });
}

void OnshapePanel::tell_trouble(const std::string &text) { notify("error", {}, text); }

// The app starts before there is a log or a window that could tell it.
void OnshapePanel::tell_sharing_problem()
{
    using Problem = ::Onslicer::SharingProblem;
    const Problem &problem = ::Onslicer::sharing_problem();
    if (problem.kind == Problem::None)
        return;
    ::Onslicer::plain_log("sharing with the stock app: " + problem.reason);
    notify("warning", {}, into_u8(
        problem.kind == Problem::OnlyPresets ? _L("Your presets are shared with Bambu Studio, but its settings could not be taken over this time.") :
        problem.kind == Problem::NotShared ? _L("Your presets and settings could not be shared with Bambu Studio this time. This app uses its own for now. Nothing in Bambu Studio was changed.") :
        problem.kind == Problem::ChoiceUnknown ? _L("This app could not read whether you share your presets and settings with Bambu Studio, so they are not shared this time.") :
        problem.kind == Problem::ChoiceUnknownLinked ? _L("This app could not read whether you share your presets and settings with Bambu Studio. It still uses Bambu Studio's presets.") :
        problem.kind == Problem::StillShared ? _L("The sharing of presets and settings with Bambu Studio could not be turned off this time. This app still uses Bambu Studio's presets.") :
        problem.kind == Problem::StillLinked ? _L("The sharing of your presets and settings with Bambu Studio could not be set up again this time. This app still uses Bambu Studio's presets.") :
        _L("Your presets and settings could not be shared with Bambu Studio this time. Nothing in Bambu Studio was changed.")));
}

void OnshapePanel::window_closes()
{
    ::Onslicer::plain_log("the window closes");
    m_timer.Stop();
    m_while_open.close();
}

// ---- engine ----

void OnshapePanel::start_engine()
{
    const fs::path            program = engine_program();
    boost::system::error_code ec;
    if (!fs::exists(program, ec)) {
        BOOST_LOG_TRIVIAL(warning) << "onslicer: no engine next to the app";
        m_status       = {};
        m_status.state = EngineStatus::Failed;
        show_text(_L("The Onshape part of the app is missing. Please install the app again."), true);
        return;
    }
    if (!m_engine) {
        ::Onslicer::EngineConfig config;
        config.command = { program.string(), "serve", "--port", "0" };
        // An app that runs with a settings folder of its own, such as a test, must not touch the normal library.
        if (!uses_normal_settings_folder()) {
            config.command.push_back("--data-dir");
            config.command.push_back((fs::path(data_dir()) / "onslicer" / "engine").string());
        }
        config.log_file = fs::path(data_dir()) / "log" / "onslicer-engine.log";
        fs::create_directories(config.log_file.parent_path(), ec);
        config.log = ::Onslicer::plain_log;
        m_engine = std::make_unique<::Onslicer::EngineHost>(config, [this](const EngineStatus &status) {
            later([this, status] { on_engine(status); }, {}, [this](const std::string &) { show_text(_L("The page could not be shown."), true); });
        }, [this](const ::Onslicer::UpdateCount &count) {
            later([this, count] {
                m_engine_counts = true;
                show_updates(count);
                if (count.to_front > m_to_front)
                    come_to_front();
                m_to_front = count.to_front;
            });
        });
    }
    m_engine->start();
}

void OnshapePanel::on_engine(const EngineStatus &status)
{
    m_status     = status;
    m_page_ready = false;
    switch (status.state) {
    case EngineStatus::Starting:
        m_to_front = 0; // each engine counts from 0
        show_text(_L("Starting..."), false);
        break;
    case EngineStatus::Failed:
        BOOST_LOG_TRIVIAL(error) << "onslicer: engine failed: " << status.message;
        show_text(_L("The Onshape part of the app does not run.") + "\n" + from_u8(status.message), true);
        break;
    case EngineStatus::Running: {
        BOOST_LOG_TRIVIAL(info) << "onslicer: engine runs";
        const wxString url = from_u8(status.page_url());
        if (m_browser == nullptr) {
            m_browser = WebView::CreateWebView(this, url, "Onshape");
            if (m_browser == nullptr) {
                show_text(_L("The page could not be shown."), true);
                return;
            }
            GetSizer()->Add(m_browser, 1, wxEXPAND);
            m_browser->Bind(wxEVT_WEBVIEW_NAVIGATING, &OnshapePanel::on_navigating, this);
            m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, [this](wxWebViewEvent &event) { now("reading a message of the page", [&event, this] { on_message(event); }); });
            m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, [this](wxWebViewEvent &event) {
                event.Veto();
                now("opening a page in the browser", [&event] {
                    if (const wxString target = event.GetURL(); target.StartsWith("https://"))
                        wxLaunchDefaultBrowser(target);
                });
            });
        } else
            WebView::LoadUrl(m_browser, url);
        m_message_panel->Hide();
        m_browser->Show();
        Layout();
        break;
    }
    case EngineStatus::Stopped: break;
    }
}

void OnshapePanel::show_text(const wxString &text, bool offer_retry)
{
    m_message->SetLabel(text);
    m_retry->Show(offer_retry);
    if (m_browser != nullptr)
        m_browser->Hide();
    m_message_panel->Show();
    m_message_panel->Layout();
    Layout();
}

void OnshapePanel::on_timer()
{
    if (!m_window_up) {
        m_window_up = true;
        ::Onslicer::open_plain_log(fs::path(data_dir()) / "log");
        ::Onslicer::plain_log("the main window is up");
        // Bound after upstream's handler, so it runs before that one, which may ask about unsaved changes.
        wxGetTopLevelParent(this)->Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent &event) {
            event.Skip();
            Slic3r::Onslicer::guarded("a line in the log", [] { ::Onslicer::plain_log("the main window is asked to close"); });
        });
        tell_sharing_problem();
    }
    if (!m_engine && m_status.state == EngineStatus::Stopped)
        start_engine();
    tell_engine(); // also while the page is not there
    if (!m_page_ready)
        return;
    report_project(false);
    if (wxGetApp().dark_mode() != m_dark) {
        m_dark = !m_dark;
        send(::Onslicer::theme_message(m_dark));
    }
}

// Asked again and again, so Undo, Redo, a reload or a deleted part needs no call of its own.
void OnshapePanel::tell_engine()
{
    Plater *plater = wxGetApp().plater();
    if (!m_engine || plater == nullptr)
        return;
    const LinkState state = link_state(*plater);
    const std::string links = state.readable ? ::Onslicer::current_links(state.links, state.without_part) : std::string();
    m_engine->set_project(into_u8(plater->get_project_filename(".3mf")), plater->is_project_dirty(), wxGetApp().IsActive(), links); // no links: the engine keeps what it knows
    using ::Onslicer::LinkTrouble;
    const LinkTrouble trouble = ::Onslicer::link_trouble(state.readable, state.links, links);
    if (trouble == LinkTrouble::None)
        m_link_trouble.works();
    else if (m_link_trouble.is_new(std::to_string(int(trouble)) + state.links))
        notify("warning", {}, into_u8(trouble == LinkTrouble::NewerVersion ?
            _L("This version of the app cannot read the links to Onshape in this project. You can use its parts as always, but they get no updates from Onshape.") :
            // Looking at the links changes nothing: "A look at the links leaves the project as it is", tests/onslicer/recut/test_links.cpp
            _L("The Onshape tab cannot read this project's links to Onshape, so what it shows may be out of date. Your project was not changed.")));
}

void OnshapePanel::report_project(bool always)
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
        return;
    const std::string path  = into_u8(plater->get_project_filename(".3mf"));
    const bool        dirty = plater->is_project_dirty();
    const std::string id    = ::Onslicer::read_project_id(::Onslicer::link_file(plater->model().get_auxiliary_file_temp_path()),
                                                          path == m_project_path ? m_project_id : std::string());
    if (!always && path == m_project_path && id == m_project_id && dirty == m_project_dirty)
        return;
    m_project_path  = path;
    m_project_id    = id;
    m_project_dirty = dirty;
    send(::Onslicer::project_changed_message(path, id, dirty));
    tell(m_updates.opened(path));
}

// ---- page ----

void OnshapePanel::on_navigating(wxWebViewEvent &event)
{
    now("opening a page", [&event, this] {
        const wxString url = event.GetURL();
        if (::Onslicer::is_engine_page(into_u8(url), m_status.port) || url.StartsWith("about:"))
            return;
        event.Veto();
        if (url.StartsWith("https://"))
            wxLaunchDefaultBrowser(url);
    }, [&event] { event.Veto(); });
}

void OnshapePanel::on_message(wxWebViewEvent &event)
{
    if (m_status.state != EngineStatus::Running || !::Onslicer::is_engine_page(into_u8(m_browser->GetCurrentURL()), m_status.port)) {
        BOOST_LOG_TRIVIAL(warning) << "onslicer: message from a page that may not send any";
        return;
    }
    const std::string raw = into_u8(event.GetString());
    std::string       note;
    if (!m_test_script.empty() && ::Onslicer::read_test_log(raw, note)) {
        test_log("test", note);
        return;
    }
    test_log("page", raw);
    std::string id;
    if (!m_test_script.empty() && ::Onslicer::read_test_action(raw, id, note)) {
        // As if the user did it: outside of what later() catches.
        wxGetApp().CallAfter(m_while_open.wrap_before([] { return true; }, [this, id, note] { test_action(id, note); }));
        return;
    }
    const HostMessage message = ::Onslicer::parse_host_message(raw);
    // The mesh files of these are beside the project already. The page takes them back when it hears a "no".
    std::function<void()> dropped;
    if (message.type == HostMessage::AddParts || message.type == HostMessage::ReloadLinked)
        dropped = [this, id = message.id] { answer(id, false, WINDOW_CLOSES); };
    const std::function<void(const std::string &)> failed = [this, id = message.id, text = trouble_text(message.type, Step::Checks)](const std::string &) {
        Slic3r::Onslicer::guarded("answering the page", [&] { answer(id, false, text); });
        tell_trouble(text);
    };
    // Not from inside the web view's own event: an action may show a dialog or replace the page.
    if (message.type != HostMessage::OpenProject) {
        later([this, message] { handle(message); }, dropped, failed);
        return;
    }
    // Now and not in a later step, which could come after the window began to close. The app asks about unsaved changes first.
    wxGetApp().CallAfter(m_while_open.wrap_before([this, message] {
        const std::string problem = why_not_open(message.path);
        answer(message.id, problem.empty(), problem);
        return problem.empty();
    }, [path = message.path] { wxGetApp().plater()->load_project(from_u8(path)); }, logged(std::move(dropped)), logged(failed)));
}

void OnshapePanel::send(const nlohmann::json &message)
{
    test_log("app ", message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    if (m_browser != nullptr)
        WebView::RunScript(m_browser, from_u8(::Onslicer::deliver_script(message)), true);
}

void OnshapePanel::answer(const std::string &id, bool ok, const std::string &error)
{
    if (!id.empty())
        send(::Onslicer::result_message(id, ok, error));
}

void OnshapePanel::handle(const HostMessage &message)
{
    std::string problem;
    switch (message.type) {
    case HostMessage::Invalid:
        BOOST_LOG_TRIVIAL(warning) << "onslicer: message refused: " << message.error;
        problem = message.error;
        break;
    case HostMessage::Ready:
        m_page_ready = true;
        send(::Onslicer::ready_message(message.id, can_change_parts()));
        send(::Onslicer::theme_message(m_dark));
        report_project(true);
        run_test_script();
        return;
    case HostMessage::OpenProject: return; // see on_message()
    case HostMessage::SaveTemplate: problem = save_template(message.path); break;
    case HostMessage::ReloadLinked:
    case HostMessage::AddParts:
        problem = why_not(*wxGetApp().plater(), message, m_status.data_folder);
        if (problem.empty()) {
            const auto refuse = [this, message](const std::string &why, const char *status = "failed") {
                std::vector<::Onslicer::LinkOutcome> outcomes;
                for (const auto &update : message.updates)
                    outcomes.push_back({ update.link_id, status, why });
                for (const auto &part : message.parts)
                    outcomes.push_back({ part.link["id"].get<std::string>(), status, why });
                send(::Onslicer::apply_result_message(message.path, outcomes));
            };
            answer(message.id, true); // first: when this fails, nothing is on its way that could change the project
            const auto step = std::make_shared<Step>(Step::Checks);
            later([this, message, refuse, step] {
                Plater           &plater = *wxGetApp().plater();
                const std::string late   = why_not(plater, message, m_status.data_folder); // it may have changed since
                if (!late.empty()) {
                    refuse(late);
                    return;
                }
                *step = Step::Change;
                const std::weak_ptr<bool> alive = m_alive;
                const nlohmann::json      result = message.type == HostMessage::AddParts ? add_parts(plater, message) : reload_linked(plater, message, m_status.data_folder);
                if (alive.expired()) // the user may have been asked something
                    return;
                // The parts are in the project now, or not. A failure from here on must not tell the page something else.
                const std::string text = ::Onslicer::look_trouble_text();
                now("telling the engine of the project", [this] { tell_engine(); }, {}, text); // before the page hears of it and asks the engine
                now("telling the page of the parts", [this, &result] { send(result); }, {}, text);
                now("telling the page of the project", [this] { report_project(false); }, {}, text);
            }, [refuse] { refuse(WINDOW_CLOSES); }, [this, refuse, step, type = message.type](const std::string &) {
                const std::string text = trouble_text(type, *step);
                Slic3r::Onslicer::guarded("answering the page", [&] { refuse(text, ::Onslicer::status_after(type, *step)); });
                tell_trouble(text);
            });
            return;
        }
        break;
    case HostMessage::Notify: notify(message.level, message.title, message.text); break;
    case HostMessage::Focus:
        come_to_front();
        break;
    case HostMessage::UpdatesAvailable:
        // The page stands still while the tab is hidden. So this counts only with an engine that cannot tell by itself.
        if (!m_engine_counts)
            show_updates({ message.count, message.projects });
        break;
    case HostMessage::WebCheck: web_check(message); return;
    }
    answer(message.id, problem.empty(), problem);
}

// ---- tests ----

static bool s_test_script_ran = false; // the page may load again

void OnshapePanel::run_test_script()
{
    if (m_test_script.empty() || s_test_script_ran)
        return;
    s_test_script_ran = true;
    boost::nowide::ifstream file(m_test_script, std::ios::binary);
    if (!file) {
        test_log("test", "failed: cannot read the script");
        return;
    }
    const std::string script((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    WebView::RunScript(m_browser, from_u8(::Onslicer::wrap_test_script(script)), true);
}

static nlohmann::json describe(Plater &plater)
{
    const Model   &model   = plater.model();
    const auto     numbers = [](const Vec3d &v) { return nlohmann::json{ v.x(), v.y(), v.z() }; };
    nlohmann::json objects = nlohmann::json::array();
    for (size_t index = 0; index < model.objects.size(); ++index) {
        const ModelObject *object = model.objects[index];
        nlohmann::json parts = nlohmann::json::array(), copies = nlohmann::json::array();
        for (const ModelVolume *volume : object->volumes)
            parts.push_back({ { "name", volume->name }, { "offset", numbers(volume->get_offset()) }, { "size", numbers(volume->mesh().bounding_box().size()) }, { "inFile", numbers(volume->source.mesh_offset) } });
        for (size_t i = 0; i < object->instances.size(); ++i) {
            const BoundingBoxf3 box = object->instance_bounding_box(i);
            copies.push_back({ { "min", numbers(box.min) }, { "max", numbers(box.max) }, { "plate", plater.get_partplate_list().find_instance(int(index), int(i)) } });
        }
        objects.push_back({ { "name", object->name }, { "parts", parts }, { "copies", copies } });
    }
    return objects;
}

void OnshapePanel::test_action(const std::string &id, const std::string &action)
{
    Plater        *plater = wxGetApp().plater();
    nlohmann::json message = ::Onslicer::result_message(id, true);
    if (action == "undo")
        plater->undo();
    else if (action == "redo")
        plater->redo();
    else if (action == "delete" && !plater->model().objects.empty()) // the last object
        wxGetApp().obj_list()->delete_from_model_and_list(itObject, int(plater->model().objects.size()) - 1, 0); // as the Delete key does
    else if (action == "save" && !plater->get_project_filename(".3mf").empty()) // else it asks for a name
        plater->save_project();
    else if (action == "close")
        wxGetTopLevelParent(this)->Close();
    else if (action == "rebuild") // as after the choice of another language
        wxGetApp().CallAfter([] {
            s_test_script_ran = false; // it runs once more in the new tab
            wxGetApp().recreate_GUI("Test");
        });
#ifdef __APPLE__
    else if (action == "reload" && !plater->model().objects.empty()) { // the last object. A file picker is canceled after 6 seconds
        plater->canvas3D()->get_selection().add_object((unsigned int) plater->model().objects.size() - 1);
        cancel_file_picker_after(6, [this, alive = std::weak_ptr<bool>(m_alive)](bool open) {
            if (!alive.expired())
                test_log("test", open ? "the file picker is canceled" : "no file picker is open");
        });
        plater->reload_from_disk();
        test_log("test", "the reload is over");
    }
#endif
    else if (action == "slice")
        wxPostEvent(plater, SimpleEvent(EVT_GLTOOLBAR_SLICE_ALL));
    else if ((action == "paint" || action == "ears") && !plater->model().objects.empty()) { // opens a tool on the last object
        plater->canvas3D()->get_selection().add_object((unsigned int) plater->model().objects.size() - 1);
        plater->canvas3D()->get_gizmos_manager().open_gizmo(action == "ears" ? GLGizmosManager::BrimEars : GLGizmosManager::FdmSupports);
    } else if (action != "objects" && action != "links" && action != "updates" && action != "state")
        message = ::Onslicer::result_message(id, false, "unknown action, or not possible now");
    message["value"] = describe(*plater);
    if (action == "links") {
        boost::nowide::ifstream file(::Onslicer::link_file(plater->model().get_auxiliary_file_temp_path()).string(), std::ios::binary);
        message["value"] = Slic3r::Recut::parse_json(std::string(std::istreambuf_iterator<char>(file), {}));
        if (message["value"].is_discarded())
            message["value"] = nullptr;
    }
    if (action == "state") {
        std::string undo;
        plater->undo_redo_topmost_string_getter(true, undo);
        nlohmann::json plates = nlohmann::json::array();
        for (const PartPlate *plate : plater->get_partplate_list().get_plate_list())
            plates.push_back(plate->is_slice_result_valid());
        message["value"] = { { "tool", int(plater->canvas3D()->get_gizmos_manager().get_current_type()) }, { "undo", undo }, { "slicing", plater->is_background_process_slicing() }, { "sliced", plates } };
    }
    if (action == "updates")
        message["value"] = { { "fromEngine", m_engine_counts }, { "total", m_updates.total() }, { "toFront", m_to_front }, { "tabShown", IsShown() }, { "active", wxGetApp().IsActive() } };
    send(message);
}

void OnshapePanel::test_log(const char *who, const std::string &text)
{
    if (m_test_script.empty())
        return;
    boost::nowide::ofstream file((fs::path(data_dir()) / "log" / "onslicer-bridge.log").string(), std::ios::binary | std::ios::app);
    file << who << ' ' << text << '\n';
}

// ---- actions ----

void OnshapePanel::select_tab()
{
    auto     *tabs  = static_cast<Notebook *>(GetParent());
    const int index = tabs->FindPage(this);
    if (index != wxNOT_FOUND)
        tabs->SetSelection(index);
}

void OnshapePanel::come_to_front()
{
    // Whatever the engine or the page asks for: not over a dialog, and not again and again while the user does something else.
    const auto now = std::chrono::steady_clock::now();
    if (a_dialog_is_open() || (m_was_in_front && now - *m_was_in_front < std::chrono::seconds(4)))
        return;
    m_was_in_front = now;
    select_tab();
    wxGetApp().plater()->bring_instance_forward();
}

std::string OnshapePanel::why_not_open(const std::string &path)
{
    boost::system::error_code ec;
    if (a_dialog_is_open())
        return "Close the open window first.";
    if (!fs::is_regular_file(path, ec))
        return "The file does not exist.";
    if (wxGetApp().plater()->is_background_process_slicing())
        return "The app is slicing.";
    return {};
}

void OnshapePanel::notify(const std::string &level, const std::string &title, const std::string &text)
{
    using Level = NotificationManager::NotificationLevel;
    const Level shown = level == "error" ? Level::ErrorNotificationLevel : level == "warning" ? Level::WarningNotificationLevel : Level::RegularNotificationLevel;
    wxGetApp().plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification, shown, title.empty() ? text : title + "\n" + text);
}

void OnshapePanel::show_updates(const ::Onslicer::UpdateCount &count)
{
    tell(m_updates.counted(count.total, count.projects));
    auto     *tabs  = static_cast<Notebook *>(GetParent());
    const int index = tabs->FindPage(this);
    const wxString title = m_updates.total() > 0 ? wxString::Format("%s (%d)", TITLE, m_updates.total()) : wxString(TITLE);
    if (index != wxNOT_FOUND && tabs->GetPageText(index) != title)
        tabs->SetPageText(index, title);
}

// Only tells. The parts change when the user clicks Update in the tab.
void OnshapePanel::tell(const ::Onslicer::UpdateNotice::Notice &notice)
{
    if (notice.count == 0)
        return;
    const wxString text = notice.open_project ?
        wxString::Format(_L_PLURAL("%d part in this project has a newer version in Onshape.", "%d parts in this project have a newer version in Onshape.", notice.count), notice.count) :
        wxString::Format(_L_PLURAL("%d linked part has a newer version in Onshape.", "%d linked parts have a newer version in Onshape.", notice.count), notice.count);
    std::weak_ptr<bool> alive = m_alive;
    wxGetApp().plater()->get_notification_manager()->push_notification(
        NotificationType::CustomNotification, NotificationManager::NotificationLevel::ImportantNotificationLevel, into_u8(text), into_u8(_L("Show")),
        [this, alive](wxEvtHandler *) {
            if (!alive.expired())
                now("showing the tab", [this] { later([this] { select_tab(); }); });
            return true;
        });
}

void OnshapePanel::web_check(const HostMessage &message)
{
    if (m_check != nullptr) {
        answer(message.id, false, "The check is already open.");
        return;
    }
    if (m_sending_cookie) {
        answer(message.id, false, "The answer to the last check is still on its way.");
        return;
    }
    select_tab();
    const std::string id = message.id;
    m_check              = new WebCheckDialog(this, message.url, message.cookie, [this, id](const std::string &cookie, const std::string &user_agent) {
        m_check = nullptr;
        if (cookie.empty()) {
            answer(id, false, "The check was closed.");
            return;
        }
        // From here to the engine directly, so that the page never handles the cookie.
        if (!Slic3r::Onslicer::guarded("sending the answer to the check", [&] { send_cookie(id, cookie, user_agent); })) {
            m_sending_cookie = false; // no thread was started
            answer(id, false, NOT_SENT);
        }
    });
    m_check->Show();
    m_check->Raise();
}

void OnshapePanel::send_cookie(const std::string &id, const std::string &cookie, const std::string &user_agent)
{
    const EngineStatus engine = m_status;
    if (m_cookie_sender.joinable())
        m_cookie_sender.join(); // it has ended, see above
    nlohmann::json body = { { "cookie", cookie } };
    if (!user_agent.empty())
        body["userAgent"] = user_agent;
    // Its end is waited for before this object goes, see the destructor.
    m_sending_cookie = true;
    m_cookie_sender  = std::thread([this, engine, id, text = body.dump()] {
        const auto send_it = [&] {
            std::string reply;
            const int   code = ::Onslicer::local_http(engine.port, "POST", "/api/host/web-check", engine.token, text, std::chrono::seconds(10), reply);
            m_sending_cookie = false; // before the page hears of it and tries again
            later([this, id, code] {
                answer(id, code >= 200 && code < 300, code == ::Onslicer::HTTP_NOT_SENT ? NOT_SENT : code == ::Onslicer::HTTP_NO_ANSWER ? NO_ANSWER : code == 409 ? "Onshape did not accept the check." : "The engine did not accept the answer.");
            });
        };
        if (!Slic3r::Onslicer::guarded("sending the answer to the check", send_it)) { // local_http() never throws, so it may be sent
            m_sending_cookie = false;
            Slic3r::Onslicer::guarded("telling that something went wrong", [&] { later([this, id] { answer(id, false, NO_ANSWER); }); });
        }
    });
}

}}} // namespace Slic3r::GUI::Onslicer
