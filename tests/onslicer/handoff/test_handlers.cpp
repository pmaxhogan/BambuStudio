// Reads the handlers of the hand-off and the updater, which need the GUI: does each of them, and each thread, run under
// the guard, and are the sentences about the state of the app true where they are said?
#include <catch2/catch.hpp>

#include "onslicer/update/CleanUp.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string>
#include <vector>

namespace fs = boost::filesystem;

namespace {

const char UPDATE[]  = "src/slic3r/GUI/onslicer/UpdateActions.cpp";
const char HANDOFF[] = "src/slic3r/GUI/onslicer/HandoffActions.cpp";
const char INSTALL[] = "onslicer/update/Install.cpp";

// Without comments, so that only code counts.
std::string read(const std::string &file)
{
    fs::ifstream in(fs::path(ONSLICER_SOURCE_DIR) / file, std::ios::binary);
    std::string  line, text;
    while (std::getline(in, line)) {
        line.erase(std::remove(line.begin(), line.end(), '\r'), line.end());
        const size_t comment = line.find("// ");
        text += line.substr(0, comment) + "\n";
    }
    INFO(file);
    REQUIRE_FALSE(text.empty());
    return text;
}

// From the bracket at `at` to the one that closes it.
std::string in_brackets(const std::string &text, size_t at)
{
    int  depth  = 0;
    bool quoted = false;
    for (size_t i = at; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == '"') quoted = false;
        } else if (c == '"')
            quoted = true;
        else if (c == '(' || c == '{' || c == '[')
            ++depth;
        else if ((c == ')' || c == '}' || c == ']') && --depth == 0)
            return text.substr(at, i + 1 - at);
    }
    return {};
}

std::vector<size_t> places(const std::string &text, const std::string &what)
{
    std::vector<size_t> out;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) out.push_back(at);
    return out;
}

// The body of the one function whose definition has `head`.
std::string body(const std::string &text, const std::string &head)
{
    INFO(head);
    const auto found = places(text, head);
    REQUIRE(found.size() == 1);
    const size_t open = text.find("\n", found.front());
    return in_brackets(text, text.find('{', open));
}

// The first call in a lambda or a function body. on_result() is guarded by itself, see below.
bool starts_guarded(const std::string &code)
{
    const size_t open = code.find('{');
    size_t       from = open == std::string::npos ? open : code.find_first_not_of(" \n", open + 1);
    if (from == std::string::npos) return false;
    const std::string kept = "const bool chosen = ";
    if (code.compare(from, kept.size(), kept) == 0) from += kept.size();
    for (const std::string guard : { "guarded(", "handled(", "on_result(" })
        if (code.compare(from, guard.size(), guard) == 0) return true;
    return false;
}

// What is left of a function without its guarded steps, and without spaces.
std::string outside_of_guards(std::string code)
{
    for (const std::string guard : { "guarded(", "handled(", "guarded_handoff(" })
        for (size_t at = code.find(guard); at != std::string::npos; at = code.find(guard)) {
            const std::string call = in_brackets(code, at + guard.size() - 1);
            REQUIRE_FALSE(call.empty());
            code.erase(at, guard.size() - 1 + call.size());
        }
    code.erase(std::remove_if(code.begin(), code.end(), [](char c) { return c == ' ' || c == '\n'; }), code.end());
    return code;
}

// What runs its argument under the guard, in any file of the fork. A test below looks at the ones that are not guarded() itself.
const std::vector<std::string> GUARDS = { "guarded(", "guarded_check(", "handled(", "safely(", "now(", "on_result(", "m_while_open.wrap(" };

bool in_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// The place of the next one of `words` from `from` on, not as the end of a longer word. `found` is the word.
size_t next_of(const std::string &text, const std::vector<std::string> &words, size_t from, std::string &found)
{
    size_t out = std::string::npos;
    for (const std::string &word : words) {
        size_t at = text.find(word, from);
        while (at != std::string::npos && at > 0 && in_word(text[at - 1]) && in_word(word.front())) at = text.find(word, at + 1);
        if (at < out) {
            out   = at;
            found = word;
        }
    }
    return out;
}

// What a handler does outside of all guards, without spaces and without the lines that are empty then.
std::string not_guarded(std::string code)
{
    std::string guard;
    for (size_t at = next_of(code, GUARDS, 0, guard); at != std::string::npos; at = next_of(code, GUARDS, 0, guard)) {
        const std::string call = in_brackets(code, at + guard.size() - 1);
        REQUIRE_FALSE(call.empty());
        code.erase(at, guard.size() - 1 + call.size());
    }
    code.erase(std::remove_if(code.begin(), code.end(), [](char c) { return c == ' ' || c == '\n'; }), code.end());
    for (const std::string empty : { "Slic3r::Onslicer::;", "{;", ";;" })
        for (size_t at = code.find(empty); at != std::string::npos; at = code.find(empty)) code.erase(at + (empty == "{;" ? 1 : 0), empty.size() - 1);
    return code;
}

struct Entry { std::string file, code; }; // a place where the system or wxWidgets calls the fork

// Each of them in one file, as far as it is written in one of these ways. Another way to be called back has to go in here, too.
std::vector<Entry> entries_of(const std::string &file)
{
    const std::string  text = read(file);
    std::vector<Entry> out;
    std::string        word;
    const std::vector<std::string> calls = { "Bind(", "CallAfter(", "Connect(", "std::async(", "std::atexit(", "std::signal(", "std::set_terminate(",
                                             "dispatch_async(", "dispatch_after(", "SetTimer(", "CreateThread(", "Callback<" };
    for (size_t at = next_of(text, calls, 0, word); at != std::string::npos; at = next_of(text, calls, at + 1, word))
        out.push_back({ file, in_brackets(text, text.find('(', at)) });
    // std::thread([] {}), std::thread{ [] {} } and std::thread name([] {}). One in a list of types is found as ">".
    for (const std::string &type : { "std::thread", "std::jthread", "boost::thread" })
        for (size_t at = text.find(type); at != std::string::npos; at = text.find(type, at + 1)) {
            size_t open = at + type.size();
            if (in_word(text[open])) continue;
            open = text.find_first_not_of(' ', open);
            while (open != std::string::npos && in_word(text[open])) ++open;
            if (open == std::string::npos || text.find_first_of("({>", open) != open) continue;
            const std::string call = text[open] == '>' ? ">" : in_brackets(text, open);
            out.push_back({ file, call.front() == '{' ? "(" + call.substr(1, call.size() - 2) + ")" : call });
        }
    // The functions of a wxTimer and a wxThread, and what a window of the fork overrides.
    std::vector<std::string> functions = { "Notify(", "Entry(" };
    if (file.find("/GUI/") != std::string::npos) functions.push_back("override");
    for (size_t at = next_of(text, functions, 0, word); at != std::string::npos; at = next_of(text, functions, at + 1, word)) {
        const size_t open = text.find_first_of(";{", at);
        if (open != std::string::npos && text[open] == '{') out.push_back({ file, in_brackets(text, open) });
    }
    for (const size_t at : places(text, "(wxEvtHandler *")) // a click on a notification
        out.push_back({ file, in_brackets(text, text.find('{', at)) });
    for (const size_t at : places(text, "^")) { // a block of Objective-C
        size_t open = at + 1;
        if (open < text.size() && text[open] == '(') open += in_brackets(text, open).size();
        open = text.find_first_not_of(' ', open);
        if (open != std::string::npos && text[open] == '{') out.push_back({ file, in_brackets(text, open) });
    }
    return out;
}

// The C++ files of the app, the updater and the command line tool. Without onslicer/app, which has none, and onslicer/shell/stub,
// a program for the tests.
std::vector<std::string> files_of_the_fork()
{
    std::vector<std::string> out;
    const fs::path           root = ONSLICER_SOURCE_DIR;
    for (const char *folder : { "src/slic3r/GUI/onslicer", "src/libslic3r/onslicer", "src/onslicer", "onslicer" })
        for (fs::recursive_directory_iterator entry(root / folder), end; entry != end; ++entry) {
            const std::string name = fs::relative(entry->path(), root).generic_string(), kind = entry->path().extension().string();
            if (name == "onslicer/app" || name == "onslicer/shell/stub")
                entry.disable_recursion_pending();
            else if (kind == ".cpp" || kind == ".hpp" || kind == ".mm" || kind == ".h")
                out.push_back(name);
        }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

// A new handler or thread in one of these files turns this red until all that it does is under the guard, when it is written in a
// way that entries_of() knows. When something has to stand outside, it gets a row, which says why.
TEST_CASE("No handler, timer or thread of the fork does anything outside of the guard", "[handoff][handlers][scan]")
{
    struct Row { const char *file, *code; int found = 0; };
    std::vector<Row> rows = {
        // Plain values and calls that cannot fail.
        { "HandoffActions.cpp", "{constboolchosen=;if(!chosen);}" },
        { "OnshapePanel.cpp", "{constboolworks=;if(works)m_tick_trouble.works();}" },
        { "OnshapePanel.cpp", "{event.Veto();}" },
        { "OnshapePanel.cpp", "{event.Skip();}" },
        { "OnshapePanel.cpp", "{if(!alive.expired());returntrue;}" },
        { "OnshapePanel.cpp", "{constbooldone=;if(done)return;m_sending_cookie=false;}" },
        { "Shell.cpp", "{event.Skip();boolsaved=false;}" },
        { "TestPicker.mm", "{NSWindow*window=NSApp.modalWindow;constboolpicker=[windowisKindOfClass:NSSavePanel.class];if(picker)[static_cast<NSSavePanel*>(window)cancel:nil];}" },
        { "UpdateActions.cpp", "{constCheckResultresult=;}" },
        { "WebCheckDialog.cpp", "{event.Veto();}" },
        { "WebCheckDialog.cpp", "{if(alive.expired())return;}" },
        { "WebCookies.cpp", "{returnS_OK;}" },
        { "WebCookies.mm", "{NSMutableArray<NSHTTPCookie*>*found=[NSMutableArrayarray];dispatch_group_tgroup=dispatch_group_create();for(NSHTTPCookie*cookieinfound){dispatch_group_enter(group);"
                           "[storedeleteCookie:cookiecompletionHandler:^{dispatch_group_leave(group);}];}dispatch_group_notify(group,dispatch_get_main_queue(),^{});dispatch_release(group);}" },
        { "WebCookies.mm", "{dispatch_group_leave(group);}" },
        { "Background.cpp", "{m_done=true;}" },
        { "PlainLog.cpp", "{plain_log(\"theprogramends\");}" }, // never throws
        { "helper.cpp", "(SIGHUP,SIG_IGN)" },
        { "main.cpp", "{while(::getppid()==pid)std::this_thread::sleep_for(std::chrono::milliseconds(200));std::_Exit(1);}" }, // onslicer-cli
        { "UpdateActions.cpp", "{Refresh();}" },
        // Each step of these is under the guard, see the tests here and in tests/onslicer/shell.
        { "OnshapePanel.cpp", "(wxEVT_WEBVIEW_NAVIGATING,&OnshapePanel::on_navigating,this)" },
        { "UpdateActions.cpp", "{on_timer();}" },
        { "EngineHost.cpp", "(work)" },
        { "EngineHost.hpp", "(conststd::function<void()>&work)" }, // the type of the function that makes the thread
        // They end in a function of the app that opens windows, see onslicer/process/Guard.hpp. What comes before is under the guard.
        { "OnshapePanel.cpp", "(m_while_open.wrap_before([this,message]{conststd::stringproblem=why_not_open(message.path);answer(message.id,problem.empty(),problem);returnproblem.empty();},"
                              "[path=message.path]{wxGetApp().plater()->load_project(from_u8(path));},logged(std::move(dropped)),logged(failed)))" },
        { "UpdateActions.cpp", "{boolclosing=false,can_close=false;if(closing||(can_close&&wxGetApp().mainframe->Close()))return;}" },
        // Actions of a test script.
        { "OnshapePanel.cpp", "(m_while_open.wrap_before([]{returntrue;},[this,id,note]{test_action(id,note);}))" },
        { "OnshapePanel.cpp", "{s_test_script_ran=false;wxGetApp().recreate_GUI(\"Test\");}" },
    };
    size_t entries = 0;
    for (const std::string &file : files_of_the_fork())
        for (const Entry &entry : entries_of(file)) {
            ++entries;
            std::string code = not_guarded(entry.code);
            // Of a lambda only the body counts. wrap_before() has two of them.
            if (const size_t body = code.find('{'); body != std::string::npos && code.find("wrap_before(") == std::string::npos) code = code.substr(body, code.rfind('}') + 1 - body);
            if (code == "{}" || code == "()") continue;
            INFO(file << " does this outside of the guard: " << code);
            const auto row = std::find_if(rows.begin(), rows.end(), [&](const Row &r) { return fs::path(file).filename() == r.file && code == r.code; });
            CHECK(row != rows.end());
            if (row != rows.end()) ++row->found;
        }
    CHECK(entries >= 40); // the files were found
    for (const char *one : { "src/onslicer/main.cpp", "src/slic3r/GUI/onslicer/WebCookies.mm", "onslicer/shell/EngineHost.cpp", "onslicer/update/helper.cpp" }) {
        const std::vector<std::string> files = files_of_the_fork();
        INFO(one);
        CHECK(std::count(files.begin(), files.end(), one) == 1);
    }
    for (const Row &row : rows) {
        INFO(row.file << ": " << row.code);
        CHECK(row.found == 1); // 0: nothing needs the row any more
    }
}

TEST_CASE("The scan sees a handler that is not guarded", "[handoff][handlers][scan]")
{
    CHECK(not_guarded("{ work(); }") == "{work();}");
    CHECK(not_guarded("{\n    guarded(\"a\", [&] { work(\")\"); });\n    Slic3r::Onslicer::guarded(\"b\", [&] { work(); });\n}") == "{}");
    CHECK(not_guarded("{ unguarded(\"a\", [&] { work(); }); }") == "{unguarded(\"a\",[&]{work();});}");
    CHECK(not_guarded("{ guarded(\"a\", [&] { work(); }); more(); }") == "{more();}");
}

TEST_CASE("What stands for the guard in the Onshape tab is the guard", "[handoff][handlers][scan]")
{
    const std::string panel = read("src/slic3r/GUI/onslicer/OnshapePanel.cpp"), check = read("src/slic3r/GUI/onslicer/WebCheckDialog.cpp"), queue = read("onslicer/shell/WhileOpen.cpp");
    CHECK(not_guarded(body(panel, "void OnshapePanel::now(")) == "{}");
    CHECK(not_guarded(body(panel, "void OnshapePanel::on_navigating(")) == "{}");
    CHECK(not_guarded(body(check, "void WebCheckDialog::safely(")) == "{}");
    CHECK(body(queue, "std::function<void()> WhileOpen::wrap(").find("Slic3r::Onslicer::guarded(\"work for a window\", next, ") != std::string::npos);
    // When the window closes, nothing that can fail stands before the end of the work that waits.
    CHECK(body(panel, "void OnshapePanel::window_closes()").find("{\n    m_timer.Stop();\n    m_while_open.close();") == 0);
}

// Handlers of the app call these, see onslicer/HOOKS.md. The ones of the hand-off and the updater are below.
TEST_CASE("What the app calls in the tab, the preferences and the cut runs under the guard", "[handoff][handlers][scan]")
{
    const std::string gui = "src/slic3r/GUI/onslicer/", shell = read(gui + "Shell.cpp"), cut = read(gui + "RecutGui.cpp"), types = read("onslicer/shell/FileTypes.cpp");
    CHECK(not_guarded(body(shell, "void add_onshape_tab(Notebook *tabs)")) == "{if(!wxGetApp().is_editor())return;OnshapePanel*panel=nullptr;}");
    CHECK(not_guarded(body(shell, "void window_closes(Notebook *tabs)")) == "{}");
    CHECK(not_guarded(body(shell, "wxSizer *create_sharing_row(wxWindow *parent)")) == "{auto*rows=newwxBoxSizer(wxVERTICAL);returnrows;}");
    CHECK(places(shell, "fill_sharing_row(").size() == 2); // itself and the one call
    CHECK(not_guarded(body(cut, "void explain_cut(ImGuiWrapper &imgui)")) == "{}");
    for (const char *function : { "void refresh_file_type(", "void untick_file_type(" }) CHECK(not_guarded(body(types, function)) == "{}");
    CHECK(not_guarded(body(types, "bool claim_file_type(")) == "{booltaken=false;returntaken;}");
    CHECK(not_guarded(body(shell, "void file_type_clicked(")).find("if(taken)return;}") != std::string::npos);
    CHECK(not_guarded(body(read(HANDOFF), "wxString send_label(bool all_plates)")).find("{if(prints_here())returnall_plates?_L(\"Printall\"):_L(\"Printplate\");Targettarget=Target::Ask;if(target==Target::Ask)") == 0);
    CHECK(not_guarded(body(read("onslicer/handoff/NoPrint.cpp"), "bool refuse_print(const char *entry)")) == "{if(prints_here())returnfalse;returntrue;}");
    // A tab that was not finished does not go on in the background.
    CHECK(body(shell, "void add_onshape_tab(Notebook *tabs)").find("panel->Destroy();") != std::string::npos);
    // A cookie that cannot be read ends the check, and is not tried again each second.
    CHECK(body(read(gui + "WebCheckDialog.cpp"), "void WebCheckDialog::look()").find("}, [this, alive] {\n        if (!alive.expired())\n            safely([this] { finish({}); });\n    });") != std::string::npos);
    // The user hears of it.
    CHECK(body(shell, "static void fill_sharing_row(").find("tell_later(parent, _L(\"The setting was not saved.\"));") != std::string::npos);
    CHECK(body(shell, "void add_onshape_tab(Notebook *tabs)").find("tell_later(nullptr, _L(\"The Onshape tab could not be opened. Restart Onslicer to try again.\"));") != std::string::npos);
}

TEST_CASE("Every handler and every thread runs under the guard", "[handoff][handlers]")
{
    struct Expected { const char *file, *call; size_t count; };
    for (const Expected &e : { Expected{ UPDATE, "CallAfter(", 4 }, Expected{ UPDATE, "std::thread(", 2 }, Expected{ UPDATE, "->Bind(", 1 },
                               Expected{ HANDOFF, "CallAfter(", 2 }, Expected{ HANDOFF, "std::thread(", 0 }, Expected{ HANDOFF, "->Bind(", 2 },
                               Expected{ "onslicer/handoff/System_mac.mm", "std::thread(", 1 }, Expected{ "onslicer/update/Background.cpp", "std::thread(", 1 } }) {
        INFO(e.file << ": " << e.call);
        const std::string text  = read(e.file);
        const auto        found = places(text, e.call);
        CHECK(found.size() == e.count); // a new one: look whether it is guarded, then count it
        for (const size_t at : found) {
            const std::string call = in_brackets(text, text.find('(', at));
            INFO(call);
            CHECK((starts_guarded(call) || call.find("guarded_check(") != std::string::npos || call.find("mainframe->Close()") != std::string::npos));
        }
    }
    // These need a few plain lines, too.
    const std::string handoff = read(HANDOFF), update = read(UPDATE);
    CHECK(outside_of_guards(body(handoff, "bool save_target(")) == "{boolsaved=false;constboolshown=;;returnsaved;}");
    CHECK(update.find("Bind(wxEVT_TIMER, [this](wxTimerEvent &) { on_timer(); });") != std::string::npos);
    CHECK(outside_of_guards(body(update, "void on_timer()")) == "{conststd::time_tnow=std::time(nullptr);;if(m_lost_result.exchange(false))on_result({{},UNEXPECTED});;;;}");
    CHECK(outside_of_guards(body(update, "void on_result(const CheckResult &result) noexcept")) ==
          "{constboolby_user=m_by_user;m_by_user=false;m_checking=false;boolnow=false;;if(now);}");
}

TEST_CASE("What the rest of the app calls runs under the guard", "[handoff][handlers]")
{
    const std::string update = read(UPDATE), handoff = read(HANDOFF);
    CHECK(update.find("void check_for_update(bool by_user) { guarded(") != std::string::npos);
    CHECK(update.find("void finish_update() { guarded(") != std::string::npos);
    CHECK(starts_guarded(body(update, "    void check(bool by_user)")));
    CHECK(outside_of_guards(body(update, "    void finish()")) == "{m_exiting=true;;;;}");
    CHECK(outside_of_guards(body(handoff, "bool explain_no_print(wxWindow *parent)")) == "{if(prints_here())returnfalse;;returntrue;}");
    CHECK(outside_of_guards(body(handoff, "bool show_send_menu(")) == "{if(prints_here())returnfalse;;returntrue;}");
    CHECK(outside_of_guards(body(handoff, "wxSizer *create_target_row(")) == "{auto*rows=newwxBoxSizer(wxVERTICAL);;returnrows;}");
    CHECK(places(handoff, "fill_target_row(").size() == 2); // itself and the one call
    CHECK(starts_guarded(body(handoff, "void print_on_host(")));
    CHECK(places(handoff, "EVT_GLTOOLBAR_SEND_GCODE").size() == 1); // only when upstream's own button could be pressed
    CHECK(body(handoff, "void print_on_host(").find("else if (all_plates || !wxGetApp().mainframe->m_print_enable)") < body(handoff, "void print_on_host(").find("wxPostEvent("));
}

// They wait for the user, and the app does other work meanwhile. What goes wrong there is for the app. The fork's own
// windows stand in a guard: that each of them is in window_loop() is checked by onslicer/ci/check-windows.py, not here.
TEST_CASE("Functions of the app that open windows stand outside of the guards", "[handoff][handlers]")
{
    const std::string update = read(UPDATE), handoff = read(HANDOFF);
    CHECK(outside_of_guards(body(handoff, "bool send_to(Plater *plater, bool all_plates)")) ==
          "{if(prints_here())returnfalse;if(!wxGetApp().check_send_print_version_policy())returntrue;Targettarget=Target::Ask;boolopened=false;;"
          "if(target!=Target::Here||!prints_here())returntrue;if(bambu_printer())returnfalse;"
          "print_on_host(plater,all_plates);returntrue;}");
    CHECK(places(handoff, "check_send_print_version_policy()").size() == 1);
    CHECK(body(handoff, "void open_project_in_studio(Plater *plater)").find("    }, [&] { return plater->save_project() == wxID_YES; },\n") != std::string::npos);
    CHECK(places(handoff, "save_project()").size() == 1);
    CHECK(body(update, "void quit_for_update()").find("{\n        wxGetApp().CallAfter([this] {") == 0); // after the handler
    CHECK(outside_of_guards(body(update, "void quit_for_update()")) ==
          "{wxGetApp().CallAfter([this]{boolclosing=false,can_close=false;;if(closing||(can_close&&wxGetApp().mainframe->Close()))return;;});}");
    // Close() may still be answered later, and the main window then goes away. So nothing here waits for the user.
    CHECK(places(body(update, "void quit_for_update()"), "m_notice = true; show_notice();").size() == 1);
    for (const std::string window : { "show_message(", "tell_later(", "window_loop(", "Dialog", "ShowModal(" }) CHECK(places(body(update, "void quit_for_update()"), window).empty());
    const std::string notice = body(update, "void show_notice()");
    CHECK(notice.find("push_notification(NotificationType::CustomNotification, NotificationManager::NotificationLevel::ImportantNotificationLevel, into_u8(ready()));") != std::string::npos);
    // Its time also runs while another tab or the assembly view is open, where nobody sees it. So it waits for a view that shows it.
    CHECK(notice.find("if (!plater || !plater->IsShownOnScreen() || !(plater->is_view3D_shown() || plater->is_preview_shown())) return;") < notice.find("m_notice = false;"));
    CHECK(notice.find("m_notice = false;") < notice.find("push_notification("));
    CHECK(body(update, "void on_timer()").find("[this] { show_notice(); }") != std::string::npos);
    for (const std::string window : { "show_message(", "window_loop(", "Dialog", "ShowModal(" }) CHECK(places(notice, window).empty());
    CHECK(places(update, "mainframe->Close()").size() == 1);
    // This one shows its error message only without this flag. So it may stay in the guard.
    CHECK(body(handoff, "std::string sliced_file(").find("const auto strategy = SaveStrategy::Silence |") != std::string::npos);
    CHECK(places(handoff, "export_3mf(file, strategy, plate)").size() == 1);
    CHECK(places(handoff, "export_3mf(").size() == 1);
}

// "The app tries to install it when you quit". Also after the user keeps the app open, or when another dialog was in the way.
TEST_CASE("A prepared update stays prepared until the app quits", "[handoff][handlers]")
{
    const std::string update = read(UPDATE);
    CHECK(places(update, "m_plan = ").size() == 2);
    CHECK(places(body(update, "void offer_way_back(int before)"), "m_plan = ").size() == 1);
    CHECK(body(update, "void offer_way_back(int before)").find("if (m_busy || m_plan || ") != std::string::npos);
    CHECK(body(update, "    void offer()").find("if (m_busy || m_plan) return;") != std::string::npos); // before the only call of update()
    CHECK(places(update, "update(release);").size() == 1);
    for (const std::string gone : { "m_plan.reset(", "swap(m_plan", "exchange(m_plan", "move(m_plan", "move(*m_plan" }) CHECK(places(update, gone).empty());
    CHECK(body(update, "void quit_for_update()").find("m_plan") == std::string::npos);
    // The clean-up after the last update would take the prepared one along.
    CHECK(body(update, "void clean_up(std::time_t now)").find("{\n        if (m_lasted || m_plan || m_busy) return;\n") == 0);
    CHECK(body(update, "    void finish()").find("if (m_plan && leave_to_helper(*m_plan, [this] { return start_exchange(); }))") != std::string::npos);
    const std::string ready = body(update, "wxString ready() const");
    CHECK(ready.find("m_plan && m_plan->way_back ? _L(\"The version from before is ready. The app tries to put it back when you quit.\") :") != std::string::npos);
    CHECK(ready.find("_L(\"The update is ready. The app tries to install it when you quit.\")") != std::string::npos);
    CHECK(places(update, "is ready.").size() == 2);
}

TEST_CASE("The files of the last update are gone before the next one is loaded", "[handoff][handlers]")
{
    const std::string update = read(UPDATE), loading = body(update, "    void update(const Release &release)");
    CHECK(places(update, ".detach()").empty());
    CHECK(body(update, "void remove_left_files(const std::filesystem::path &state, bool all)").find("m_removal = std::thread(") != std::string::npos);
    CHECK(loading.find("if (m_removal.joinable()) m_removal.join();") < loading.find("return prepare_update("));
}

TEST_CASE("The download of an update stops when the app closes", "[handoff][handlers]")
{
    const std::string loading = body(read(UPDATE), "    void update(const Release &release)");
    CHECK(loading.find("while (!work.done()) {\n                    if (wxGetApp().is_closing() || m_exiting) work.stop();\n") != std::string::npos);
    // So do the unpacking and the check: each program that they start is waited for in short steps, and its end, too.
    const std::string install = read(INSTALL), prepare = body(install, "std::optional<SwapPlan> prepare_update(");
    CHECK(places(install, ".wait(seconds").empty());
    CHECK(places(install, "wait_while(").size() == 4); // itself, the tool that unpacks, the signature, and both programs of the new version
    for (const char *end : { "        tool.kill();\n        tool.wait(2.);", "        verify.kill();\n        verify.wait(2.);", "        trial.kill();\n        if (!trial.wait(2.))" }) {
        INFO(end);
        CHECK(places(install, end).size() == 1);
    }
    CHECK(places(install, ".kill();").size() == 3);
    for (const char *step : { "unpack(package, next, error, goes_on)", "starts(*fresh, error, goes_on)", "helper_starts(*fresh, release.build, error, goes_on)" }) {
        INFO(step);
        CHECK(prepare.find(step) != std::string::npos);
    }
}

TEST_CASE("A message about a failure says only what is known", "[handoff][handlers]")
{
    const std::string update = read(UPDATE), handoff = read(HANDOFF);
    CHECK(places(update, "Nothing was changed.").empty());
    CHECK(body(update, "void offer_way_back(int before)").find("wxString::Format(_L(\"The version from before could not be put back. You still have build %d.\"), build_number()) + ") != std::string::npos);
    CHECK(places(update, "wxString::Format(_L(\"The update did not work. You still have build %d.\"), build_number())").size() == 1);
    CHECK(places(update, "did_not_work()").size() == 3); // itself, and the two places
    // The kept version can be the one of a copy that was renamed since.
    CHECK(places(update, "which you had before").empty());
    const std::string question = body(update, "void offer_way_back(int before)");
    // The starts that are counted can be the ones of another build, which the user has replaced by hand since.
    CHECK(places(update, "This version (build %d) ended").empty());
    CHECK(question.find("_L(\"The app ended soon after its start two times since its last update. This is build %d. Do you want to go back to build %d, which is still kept?\"), build_number(), before)") != std::string::npos);
    // The start of a window that is still open counts, too, until it has lasted.
    CHECK(question.find("{\n        if (m_busy || m_plan || !other_processes_of(this_program()).empty()) return; ") == 0);
    // A sliced file or G-code that is only viewed is no project.
    const std::string send = body(handoff, "bool send_to(Plater *plater, bool all_plates)");
    CHECK(send.find("opened = plater->only_gcode_mode() || plater->using_exported_file();") < send.find("target = target_setting();"));
    CHECK(send.find("started ? sent_but(target) : opened ? _L(\"The file was not sent. No print was started. It is still open here.\") :") != std::string::npos);
    CHECK(send.find("_L(\"The sliced file was not sent. No print was started. Your project is still open.\")") != std::string::npos);
}

// The list sends its event through the box, and the arrow keys send it from the box.
TEST_CASE("The row for the app shows what is saved", "[handoff][handlers]")
{
    // The row and "Always use this app" both save by save_target(), which tells the user when that did not work.
    const std::string handoff = read(HANDOFF);
    CHECK(places(handoff, "settings().set(").size() == 1);
    CHECK(body(handoff, "bool save_target(").find("if (!saved)\n            tell_later(parent, _L(\"The setting was not saved.\"));") != std::string::npos);
    CHECK(body(handoff, "Target ask_target(").find("if (target != Target::Ask && dialog.get_checkbox_state())\n        save_target(parent, target, ") != std::string::npos);
    const std::string row = body(read(HANDOFF), "void fill_target_row(");
    CHECK(places(row, "GetDropDown().Bind(").empty());
    CHECK(places(row, "box->Bind(wxEVT_COMBOBOX, ").size() == 1);
    CHECK(row.find("if (i >= 0 && i < int(std::size(targets)) && !save_target(parent, targets[i], changed)) box->SetSelection(row_of(target_setting()));") != std::string::npos);
}

// What report_started() returns is tested in tests/onslicer/update. Here: the user gets to read it.
TEST_CASE("Why an update was not installed is told at the next start, or in the window that is still open", "[handoff][handlers]")
{
    const std::string update = read(UPDATE), on_start = body(update, "    void on_start()"), clean_up = body(update, "void clean_up(std::time_t now)");
    CHECK(body(update, "std::string say_started()").find("const std::string failed = report_started(m_installed, build_number(), &said);") != std::string::npos);
    CHECK(on_start.find("failed = say_started();") < on_start.find("tell_failure(failed);"));
    CHECK(on_start.find("tell_failure(failed);") != std::string::npos);
    CHECK(clean_up.find("report = [&] { return report_started(m_installed, build_number()); };") < clean_up.find("tell_failure(failed);"));
    CHECK(clean_up.find("tell_failure(failed);") != std::string::npos);
    CHECK(body(update, "void tell_failure(const std::string &failed)").find("show_message(with_release_page(wxString::Format(_L(\"Changing to the other version did not work as planned. This is build %d.\"), build_number()) + \"\\n\" + from_u8(failed)), wxICON_WARNING);") != std::string::npos);
    const std::string exchange = body(update, "std::string start_exchange()");
    const size_t      window   = exchange.find("if (!other_processes_of(this_program()).empty()) {");
    REQUIRE(window != std::string::npos);
    CHECK(window < exchange.find("return \"another window of the app was open\";"));
    CHECK(exchange.find("return \"another window of the app was open\";") < exchange.find("start_helper("));
}

TEST_CASE("A build to skip that was not saved is logged, and told to the user who chose it", "[handoff][handlers]")
{
    const std::string update = read(UPDATE);
    REQUIRE(places(update, "bool skip_build(int build)").size() == 1);
    CHECK(body(update, "bool skip_build(int build)").find("return guarded(\"saving which build to skip\", [&] {") != std::string::npos);
    CHECK(body(update, "bool skip_build(int build)").find("if (!settings().set(SECTION, \"skip_build\", build)) throw ") != std::string::npos);
    CHECK(places(update, ".set(SECTION, ").size() == 1); // nowhere else, and never without a look at the result
    CHECK(body(update, "    void offer()").find("if (answer == wxID_IGNORE && !skip_build(release.build)) tell_later(_L(\"The setting was not saved.\"));") != std::string::npos);
    CHECK(body(update, "void offer_way_back(int before)").find("        skip_build(build_number());\n        quit_for_update();\n") != std::string::npos);
}

TEST_CASE("The build of the kept version is looked at before the app goes back to it", "[handoff][handlers]")
{
    const std::string offer = body(read(UPDATE), "void offer_way_back(int before)");
    const size_t      asked = offer.find("        if (kept && is_another_build(*kept, reason)) {");
    REQUIRE(asked != std::string::npos);
    CHECK(offer.find("if (answer != wxID_YES) {") < asked);
    CHECK(offer.find("if (!alone_or_asked(m_busy, ") < asked);
    // Only a clear No ends it, with the message. When its file does not say it, it goes on, and the log says so.
    const size_t      refused = offer.find("            error = \"the version that is kept is another build\";\n        } else {", asked);
    REQUIRE(refused != std::string::npos);
    CHECK(refused < offer.find("            m_plan = prepare_way_back(m_installed, build_number(), error);\n        }\n        if (!m_plan) {"));
    CHECK(offer.find("            m_plan = prepare_way_back(m_installed, build_number(), error);\n        }\n        if (!m_plan) {") != std::string::npos);
    CHECK(places(offer, "m_plan = ").size() == 1);
}

TEST_CASE("A start counts as ended early only when the end of the wait was not written", "[handoff][handlers]")
{
    const std::string update = read(UPDATE), clean_up = body(update, "void clean_up(std::time_t now)");
    const size_t      round  = clean_up.find("if (!clean_up_round(m_lasted, m_not_counted, failed, report, taken, finish)) return;");
    REQUIRE(round != std::string::npos);
    CHECK(places(update, "m_lasted").size() == 6); // nothing else sets it: here four times, finish(), and where it is made
    CHECK(clean_up.find("session_lasted(m_installed, build_number(), &counted);") < clean_up.find("return counted;"));
    CHECK(clean_up.find("return counted;") < round);
    CHECK(clean_up.find("remove_left_files(") > round);
    CHECK(body(update, "void remove_left_files(const std::filesystem::path &state, bool all)").find("if (all) remove_state_folder(state); else clear_next(state);") != std::string::npos);
    // First the version from before gets its place back when the update was not installed. Nothing is counted or removed without that.
    CHECK(clean_up.find("                const bool settled = settle_update(m_installed, build_number());\n                done               = settled && session_lasted(") != std::string::npos);
    // The log says which of the two did not work. "This is tried again" is true because only the timer calls the clean-up.
    CHECK(clean_up.find("<< (settled ? \"onslicer: the count of the sessions ") != std::string::npos);
    CHECK(clean_up.find(" This is tried again.\");") != std::string::npos);
    CHECK(places(update, "settle_update(").size() == 1);
    CHECK(places(update, " clean_up(").size() == 2); // where it is made, and the call
    CHECK(body(update, "void on_timer()").find(" clean_up(now); });") != std::string::npos);
    CHECK(clean_up.find("return !std::filesystem::exists(state / RESULT_FILE, ec) && !ec;") < round);
    CHECK(body(update, "    void finish()").find("if (m_started && !m_lasted) session_ended(") != std::string::npos);
    // The sign of life for the helper, until it is written.
    CHECK(body(update, "void on_timer()").find("if (!m_said && !m_plan && !m_busy) tell_failure(say_started());") != std::string::npos);
    CHECK(body(update, "    void finish()").find("if (!m_said && !m_plan) tell_helper(") != std::string::npos);
    CHECK(places(body(update, "    void finish()"), "report_started(").empty()); // it takes the reason away, and nobody would read it
}

TEST_CASE("The reason of a failed update is not told in each round of the clean-up", "[handoff][handlers]")
{
    bool        lasted = false, not_counted = false;
    int         told = 0, finished = 0;
    std::string reason = "a reason"; // in the file
    const auto  rounds = [&](int count, bool can_be_taken, bool can_be_counted) {
        for (int i = 0; i < count && !lasted; ++i) {
            std::string failed;
            const auto  report = [&] { const std::string now = reason; if (can_be_taken) reason.clear(); return now; };
            Slic3r::Onslicer::clean_up_round(lasted, not_counted, failed, report, [&] { return reason.empty(); }, [&] { ++finished; return can_be_counted; });
            told += failed.empty() ? 0 : 1;
        }
    };
    SECTION("the file can be removed: the next round goes on")
    {
        rounds(1, true, true);
        CHECK(told == 1);
        CHECK(finished == 0);
        rounds(9, true, true);
        CHECK(told == 1);
        CHECK(finished == 1);
        CHECK(lasted);
    }
    SECTION("it cannot be removed")
    {
        rounds(10, false, true);
        CHECK(told == 1);
        CHECK(finished == 1);
        CHECK(lasted);
    }
    SECTION("nothing can be written on this disk")
    {
        rounds(10, false, false);
        CHECK(told == 1);
        CHECK(finished == 10);
        CHECK_FALSE(lasted);
    }
}

TEST_CASE("The progress says that it downloads only when something has arrived", "[handoff][handlers]")
{
    const std::string update = body(read(UPDATE), "    void update(const Release &release)");
    CHECK(places(update, "_L(\"Downloading ...\")").size() == 1);
    CHECK(update.find(": work.bytes() > 0 ? _L(\"Downloading ...\") : _L(\"Preparing ...\");") != std::string::npos);
}

TEST_CASE("Another build is told from a build that cannot be read", "[handoff][handlers]")
{
    const std::string has_build = body(read(INSTALL), "bool has_build(");
    CHECK(has_build.find("error = found ? \"the package does not contain build \" + std::to_string(build) : std::string(\"the build of the new version cannot be read from its file\");") != std::string::npos);
}

TEST_CASE("The user can tell why a program of a new version was refused", "[handoff][handlers]")
{
    const std::string install = read(INSTALL), app = body(install, "bool starts("), helper = body(install, "bool helper_starts("), why = body(install, "static std::string why_not(");
    CHECK(why.find("if (code) return program + \" does not work on this computer (code \" + std::to_string(*code) + \")\";") != std::string::npos);
    CHECK(why.find("if (!reason.empty()) return program + \" does not start on this computer (\" + reason + \")\";") != std::string::npos);
    CHECK(why.find("return program + \" did not answer within \" + time;") != std::string::npos);
    CHECK(app.find("path_to_utf8(app) }, error)) {\n        error = \"the new version could not be checked (\" + error + \")\";\n        return false;") != std::string::npos);
    CHECK(app.find("error = !checked ? \"the new version could not be checked within five minutes\" : *checked == 1 ? \"the new version did not pass the signature check of macOS\" : \"the new version could not be checked (code \" + std::to_string(*checked) + \")\";") != std::string::npos);
    CHECK(app.find("app.parent_path(), 180., error, goes_on);\n    if (code.value_or(-1) == 0) return true;\n    if (!code && error.empty() && is_stopped(goes_on)) return false;\n    error = why_not(\"the new version\", code, error, \"three minutes\");") != std::string::npos);
    CHECK(helper.find("\"--is-build\", std::to_string(build) }, app.parent_path(), 60., error, goes_on);\n    if (code.value_or(-1) == 0) return true;\n") != std::string::npos);
    CHECK(helper.find("error = why_not(\"the update helper of the new version\", code, error, \"a minute\");") != std::string::npos);
}

// The system may still look at the file of a program that has just ended.
TEST_CASE("The files of an update that was tried are not removed right after it", "[handoff][handlers]")
{
    const std::string clean_up = body(read(UPDATE), "void clean_up(std::time_t now)");
    // It is asked with each timer event, also in the first 90 seconds: when nobody saw the end, the minute begins with that. Not
    // while another window runs, which may be trying an update.
    const size_t      waits    = clean_up.find("if (!other_processes_of(this_program()).empty() || was_just_tried(state) || now - m_start < 90) return;");
    REQUIRE(waits != std::string::npos);
    // The question can write into the folder, so another copy of the app does not ask. Its clean-up ends after 90 seconds all the
    // same: else it would remove what the first copy keeps, in the moment when that one is renamed.
    CHECK(clean_up.find("        if (!other_owner(m_installed).empty()) {\n            if (now - m_start >= 90) m_lasted = true;\n            return;\n        }\n") < waits);
    for (const char *later : { "report_started(", "settle_update(", "session_lasted(", "remove_left_files(" }) CHECK(waits < clean_up.find(later));

    const std::string prepare = body(read(INSTALL), "std::optional<SwapPlan> prepare_update(");
    size_t            at      = 0;
    for (const char *step : { "if (is_in_use(state, error)) return std::nullopt;", "for (; was_just_tried(state); ", "settle_update(", "clear_next(state)", "prepare_state_folder(state, error)",
                              // The build is known before anything is started, and the mark is there before.
                              "progress(release.size, release.size); };", "!has_build(*fresh, release.build, error))", "if (!try_version(state, goes_on, [&] { return starts(*fresh, error, goes_on); }, [&] { return helper_starts(*fresh, release.build, error, goes_on); }, error))" }) {
        INFO(step);
        const size_t found = prepare.find(step, at);
        REQUIRE(found != std::string::npos);
        CHECK(places(prepare, step).size() == 1);
        at = found;
    }
    // The clean-up runs in the thread of the window, so the version from before gets its place back with one try for each rename.
    const std::string settle = body(read(INSTALL), "bool settle_update(");
    CHECK(settle.find("move = rename ? rename : Rename([](const fs::path &from, const fs::path &to, std::error_code &failed) { fs::rename(from, to, failed); });") != std::string::npos);
    CHECK(places(settle, "rename(").size() == 1);
    CHECK(places(settle, " move(").size() == 3);
    for (const char *again : { "for (", "while (", "do {", "goto ", "sleep" }) {
        INFO(again);
        CHECK(settle.find(again) == std::string::npos);
    }
    CHECK(prepare.find("    if (!settle_update(installed, build_number())) {") != std::string::npos); // the app hands in no rename
    // Whoever sees a program there, or does not know its end, does not count the minute from the time before.
    const std::string install = read(INSTALL), runs = body(install, "static bool runs_in("), tried = body(install, "bool was_just_tried(");
    CHECK(body(install, "static std::optional<int> try_program(").find("        trial.kill();\n        if (!trial.wait(2.)) not_ended().push_back(std::move(trial));") != std::string::npos);
    CHECK(runs.find("    tried.erase(std::remove_if(tried.begin(), tried.end(), [](ChildProcess &program) { return program.poll().has_value(); }), tried.end());") != std::string::npos);
    CHECK(tried.find("return now - time <= 60;") != std::string::npos);
    CHECK(runs.find("    if (tried.empty() && processes_in(path_to_utf8(state)).empty()) return false;") != std::string::npos);
    CHECK(runs.find(".rfind(\"ended \", 0) == 0) write_mark(state, \"begun\");\n    return true;") != std::string::npos);
    CHECK(body(install, "static bool is_in_use(").find("    if (!runs_in(state)) return false;") != std::string::npos);
    CHECK(tried.find("{\n    if (runs_in(state)) return true;\n") == 0);
    // The version that the helper took back ran as the installed app, after the trial.
    CHECK(body(install, "std::string report_started(").find("    if (result != \"updated\") write_mark(state, runs_in(state) ? \"begun\" : \"ended\");\n    \n    fs::remove(state / RESULT_FILE, ec);") != std::string::npos);
    // It ends also on a disk that takes no mark.
    CHECK(tried.find("    if (time_now - *own_minute <= std::chrono::seconds(60)) return true;\n    own_minute.reset();\n    return false;") != std::string::npos);
    // Each trial, and each program that is seen there, begins that minute anew.
    CHECK(tried.find("    if (write_mark(state, \"ended\")) {\n        own_minute.reset();") != std::string::npos);
    CHECK(body(install, "bool try_version(").find("    own_minute.reset();\n    const bool good = ") != std::string::npos);
    CHECK(runs.find("    own_minute.reset();\n    \n    if (first_line(") != std::string::npos);
    CHECK(body(install, "bool try_version(").find("{\n    if (!goes_on()) return false;") == 0);
    CHECK(body(install, "bool try_version(").find("app() && goes_on() && helper();") != std::string::npos);
    CHECK(body(install, "bool try_version(").find("    if (!runs_in(state)) write_mark(state, \"ended\");\n    return good;") != std::string::npos);
}

// "The app is unchanged", "Nothing was changed", "You still have build ..."
TEST_CASE("Only the last step before the end of the app starts the exchange", "[handoff][handlers]")
{
    const std::string update = read(UPDATE);
    CHECK(places(update, "start_helper(").size() == 1);
    CHECK(body(update, "std::string start_exchange()").find("start_helper(") != std::string::npos);
    CHECK(places(update, "start_exchange()").size() == 2); // itself and the one call
    CHECK(body(update, "    void finish()").find("start_exchange()") != std::string::npos);
    // An update moves to its place first, and a way back is marked first.
    CHECK(body(update, "std::string start_exchange()").find("if (use_update(*m_plan, error) && start_helper(*m_plan, arguments, error)) return {};") != std::string::npos);
    CHECK(places(update, "finish()").size() == 2); // itself and finish_update()
    const std::string app = read("src/slic3r/GUI/GUI_App.cpp");
    REQUIRE(places(app, "Onslicer::finish_update();").size() == 1);
    CHECK(body(app, "int GUI_App::OnExit()").find("Onslicer::finish_update();") != std::string::npos);
    // With a prepared update the sentence is another one.
    CHECK(places(update, "m_plan ? ready() : not_updated()").size() == 2);
    CHECK(places(update, "not_updated").size() == 4); // also its definition, and the buttons of the offer: before the download
    CHECK(places(update, "m_plan ? ready() : not_put_back()").size() == 1);
    CHECK(places(update, "not_put_back").size() == 2);
}
