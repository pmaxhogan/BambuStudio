// Reads the handlers of the hand-off and the updater, which need the GUI: does each of them, and each thread, run under
// the guard, and are the sentences about the state of the app true where they are said?
#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

namespace fs = boost::filesystem;

namespace {

const char UPDATE[]  = "src/slic3r/GUI/onslicer/UpdateActions.cpp";
const char HANDOFF[] = "src/slic3r/GUI/onslicer/HandoffActions.cpp";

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

// The first call in a lambda or a function body.
bool starts_guarded(const std::string &code)
{
    const size_t open = code.find('{');
    const size_t from = open == std::string::npos ? open : code.find_first_not_of(" \n", open + 1);
    return from != std::string::npos && (code.compare(from, 8, "guarded(") == 0 || code.compare(from, 8, "handled(") == 0);
}

} // namespace

TEST_CASE("Every handler and every thread runs under the guard", "[handoff][handlers]")
{
    struct Expected { const char *file, *call; size_t count; };
    for (const Expected &e : { Expected{ UPDATE, "CallAfter(", 3 }, Expected{ UPDATE, "std::thread(", 2 }, Expected{ UPDATE, "->Bind(", 1 },
                               Expected{ HANDOFF, "CallAfter(", 1 }, Expected{ HANDOFF, "std::thread(", 0 }, Expected{ HANDOFF, "->Bind(", 1 },
                               Expected{ "onslicer/handoff/System_mac.mm", "std::thread(", 1 }, Expected{ "onslicer/update/Background.cpp", "std::thread(", 1 } }) {
        INFO(e.file << ": " << e.call);
        const std::string text  = read(e.file);
        const auto        found = places(text, e.call);
        CHECK(found.size() == e.count); // a new one: look whether it is guarded, then count it
        for (const size_t at : found) {
            const std::string call = in_brackets(text, text.find('(', at));
            INFO(call);
            CHECK((starts_guarded(call) || call.find("guarded_check(") != std::string::npos));
        }
    }
    // These need a few plain lines before the guard.
    const std::string handoff = read(HANDOFF), update = read(UPDATE);
    CHECK(in_brackets(handoff, handoff.find('(', handoff.find("Bind(wxEVT_COMBOBOX"))).find("handled(") != std::string::npos);
    CHECK(update.find("Bind(wxEVT_TIMER, [this](wxTimerEvent &) { on_timer(); });") != std::string::npos);
    CHECK(update.find("std::thread(") != std::string::npos);
    // Nothing in on_timer() stands outside of its two guards.
    std::string timer = body(update, "void on_timer()");
    for (const char *guard : { "guarded(", "handled(" }) {
        const size_t at = timer.find(guard);
        REQUIRE(at != std::string::npos);
        timer.erase(at, std::string(guard).size() - 1 + in_brackets(timer, timer.find('(', at)).size());
    }
    timer.erase(std::remove_if(timer.begin(), timer.end(), [](char c) { return c == ' ' || c == '\n'; }), timer.end());
    CHECK(timer == "{conststd::time_tnow=std::time(nullptr);;;}");
}

TEST_CASE("What the rest of the app calls runs under the guard", "[handoff][handlers]")
{
    const std::string update = read(UPDATE), handoff = read(HANDOFF);
    CHECK(starts_guarded(body(update, "    void check(bool by_user)")));
    CHECK(starts_guarded(body(handoff, "void explain_no_print(wxWindow *parent)")));
    CHECK(starts_guarded(body(handoff, "void show_send_menu(")));
    CHECK(body(handoff, "void send_to(Plater *plater, bool all_plates)").find("{\n    Target target = Target::Ask;\n    guarded_handoff(") == 0);
    CHECK(body(handoff, "void open_project_in_studio(Plater *plater)").find("{\n    guarded_handoff(") == 0);
}

// "The app is unchanged", "Nothing was changed", "You still have build ..."
TEST_CASE("Only the last step before the end of the app starts the exchange", "[handoff][handlers]")
{
    const std::string update = read(UPDATE);
    CHECK(places(update, "start_helper(").size() == 1);
    CHECK(body(update, "std::string start_exchange()").find("start_helper(") != std::string::npos);
    CHECK(places(update, "start_exchange()").size() == 2); // itself and the one call
    CHECK(body(update, "    void finish()").find("start_exchange()") != std::string::npos);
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
