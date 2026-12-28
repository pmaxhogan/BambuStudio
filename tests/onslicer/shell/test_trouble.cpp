#include <catch2/catch.hpp>

#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>

#include "onslicer/shell/Trouble.hpp"

using namespace Onslicer;

static bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }

TEST_CASE("For every action of the page it is known what it can do to the project", "[trouble]")
{
    const std::string SAME = " Your project was not changed.", MAYBE = " Your project may be changed in part. Check it before you save it.";
    const std::string PLAIN = "Something went wrong in the Onshape tab, and the last action did not finish.", WHY = " did not finish because something went wrong in the Onshape tab.";
    struct Texts { HostMessage::Type type; std::string checks, change; }; // before the step that can change the project, and in it
    const std::map<std::string, Texts> actions = {
        { "host.ready", { HostMessage::Ready, PLAIN + SAME, PLAIN + SAME } },
        { "host.openProject", { HostMessage::OpenProject, "Opening the project" + WHY + MAYBE, "Opening the project" + WHY + MAYBE } },
        { "host.saveTemplate", { HostMessage::SaveTemplate, PLAIN + SAME, PLAIN + SAME } },
        { "host.reloadLinked", { HostMessage::ReloadLinked, "Updating parts" + WHY + MAYBE, "Updating parts" + WHY + MAYBE } },
        { "host.addParts", { HostMessage::AddParts, "Adding parts" + WHY + MAYBE, "Adding parts" + WHY + MAYBE } },
        { "host.notify", { HostMessage::Notify, PLAIN + SAME, PLAIN + SAME } },
        // These two show another tab, and the app may ask about unsaved changes in the one that the user leaves.
        { "host.focus", { HostMessage::Focus, PLAIN, PLAIN } },
        { "host.webCheck", { HostMessage::WebCheck, PLAIN, PLAIN } },
        { "host.updatesAvailable", { HostMessage::UpdatesAvailable, PLAIN + SAME, PLAIN + SAME } },
    };
    std::ifstream file(ONSLICER_PROTOCOL_FILE);
    const auto    protocol = nlohmann::json::parse(file, nullptr, false);
    REQUIRE(protocol.is_object());
    size_t in_contract = 0;
    for (const auto &message : protocol["page_to_host"].items()) {
        if (message.key().rfind("host.", 0) != 0)
            continue; // a remark
        ++in_contract;
        INFO(message.key());
        REQUIRE(actions.count(message.key()) == 1);
        const Texts &texts = actions.at(message.key());
        CHECK(trouble_text(texts.type, Step::Checks) == texts.checks);
        CHECK(trouble_text(texts.type, Step::Change) == texts.change);
    }
    CHECK(in_contract == actions.size());

    CHECK(std::string(status_after(HostMessage::AddParts, Step::Checks)) == "left-in-part");
    CHECK(std::string(status_after(HostMessage::AddParts, Step::Change)) == "left-in-part");
    CHECK(std::string(status_after(HostMessage::ReloadLinked, Step::Change)) == "failed");
    CHECK(has(protocol["host_to_page"]["host.applyResult"]["results"][0]["status"].get<std::string>(), "left-in-part"));

    const auto unknown = HostMessage::Type(99); // a later one that nobody put into the table
    CHECK(trouble_text(unknown, Step::Checks) == PLAIN + MAYBE);
    CHECK(trouble_text(unknown, Step::Change) == PLAIN + MAYBE);
    CHECK_FALSE(has(trouble_text(), "project"));
    CHECK_FALSE(has(look_trouble_text(), "project"));
}

TEST_CASE("A problem that comes back each second is told once", "[trouble]")
{
    ToldOnce told;
    CHECK(told.is_new("a"));
    CHECK_FALSE(told.is_new("a"));
    CHECK(told.is_new("b"));
    told.works();
    CHECK(told.is_new("b"));
}

TEST_CASE("A change of the project stays as a whole or is taken back", "[trouble]")
{
    int        taken_back = 0;
    bool       ended      = false;
    const auto take_back  = [&] {
        CHECK(ended);
        ++taken_back;
        return true;
    };
    struct End { bool &ended; ~End() { ended = true; } };

    SECTION("done")
    {
        const auto result = all_or_nothing([&](bool &begun) { return begun = true; }, take_back);
        CHECK((result.state == AllOrNothing::Done && result.problem.empty() && taken_back == 0));
    }
    SECTION("a step is refused")
    {
        const auto result = all_or_nothing([&](bool &begun) { End end{ ended }; begun = true; return false; }, take_back);
        CHECK((result.state == AllOrNothing::Unchanged && result.problem.empty() && taken_back == 1));
    }
    SECTION("a step fails")
    {
        const auto result = all_or_nothing([&](bool &begun) -> bool { End end{ ended }; begun = true; throw std::runtime_error("made up"); }, take_back);
        CHECK((result.state == AllOrNothing::Unchanged && result.problem == "made up" && taken_back == 1 && result.begun));
    }
    SECTION("it fails before there is a step: the user's own last step stays")
    {
        const auto result = all_or_nothing([&](bool &) -> bool { throw std::runtime_error("made up"); }, take_back);
        CHECK((result.state == AllOrNothing::Unchanged && result.problem == "made up" && taken_back == 0 && !result.begun));
    }
    SECTION("taking it back fails: nobody looked at the project after it")
    {
        const auto result = all_or_nothing([&](bool &begun) -> bool { begun = true; throw std::runtime_error("made up"); }, []() -> bool { throw std::runtime_error("undo"); });
        CHECK((result.state == AllOrNothing::NotKnown && result.problem == "made up"));
    }
    SECTION("the project cannot be looked at after it was taken back")
    {
        CHECK(all_or_nothing([&](bool &begun) { begun = true; return false; }, [] { return std::optional<bool>(); }).state == AllOrNothing::NotKnown);
    }
    SECTION("taking it back does nothing, and says no word about it")
    {
        CHECK(all_or_nothing([&](bool &begun) { begun = true; return false; }, [] { return false; }).state == AllOrNothing::LeftInPart);
        CHECK(all_or_nothing([&](bool &begun) -> bool { begun = true; throw std::runtime_error("made up"); }, [] { return false; }).state == AllOrNothing::LeftInPart);
    }
}

TEST_CASE("What the page hears when parts were not added", "[trouble]")
{
    HostMessage message;
    message.type = HostMessage::AddParts;
    message.parts.resize(2);
    message.parts[0].link = { { "id", "l_1" } };
    message.parts[1].link = { { "id", "l_2" } };
    const auto heard = [&message](const std::vector<LinkOutcome> &links, size_t i) {
        REQUIRE(links.size() == 2);
        CHECK(links[i].link_id == "l_" + std::to_string(i + 1));
        return links[i].status + "|" + links[i].code + "|" + links[i].error;
    };

    AllOrNothing result;
    SECTION("the project is as before: the files go back, and the user reads the reason")
    {
        result.begun     = GENERATE(false, true); // nothing was tried yet, or it was taken back
        const auto links = not_added(message, result, 1, "bad file");
        CHECK(heard(links, 0) == "failed||Not added because of a problem with another part.");
        CHECK(heard(links, 1) == "failed||bad file");
        CHECK(heard(not_added(message, result, 2, ""), 1) == "failed||The part could not be added.");
    }
    const std::string KEEP = "left-in-part||Adding parts did not finish because something went wrong in the Onshape tab. Your project may be changed in part. Check it before you save it.";
    SECTION("the project could not be put back: the files stay")
    {
        result.begun     = true;
        result.state     = AllOrNothing::LeftInPart;
        const auto links = not_added(message, result, 1, "bad file");
        for (size_t i = 0; i < 2; ++i)
            CHECK(heard(links, i) == "left-in-part||The parts were not added completely, and the app could not put your project back. Check it before you save it.");
    }
    SECTION("it is not known whether the project was put back: the files stay")
    {
        result.begun     = true;
        result.state     = AllOrNothing::NotKnown;
        const auto links = not_added(message, result, 1, "bad file");
        for (size_t i = 0; i < 2; ++i)
            CHECK(heard(links, i) == "left-in-part||The parts were not added completely, and it is not known whether your project is as before. Check it before you save it.");
    }
    SECTION("a failure that nobody expected, in the step that changes the project: the files stay")
    {
        const auto links = outcome_for_all(message, status_after(message.type, Step::Change), trouble_text(message.type, Step::Change));
        for (size_t i = 0; i < 2; ++i)
            CHECK(heard(links, i) == KEEP);
    }
    SECTION("the link data cannot be read: nothing was tried")
    {
        for (size_t i = 0; i < 2; ++i)
            CHECK(heard(not_added_links_unreadable(message), i) == "failed|links-unreadable|The link data of this project cannot be read, so no part can be linked to it.");
    }
}

TEST_CASE("Each run on the parts knows how far it came, whatever happened before", "[trouble]")
{
    HostMessage message;
    message.type = GENERATE(HostMessage::AddParts, HostMessage::ReloadLinked);
    message.path = "/p.3mf";
    if (message.type == HostMessage::AddParts) {
        message.parts.resize(2);
        message.parts[0].link = { { "id", "l_1" } };
        message.parts[1].link = { { "id", "l_2" } };
    } else {
        message.updates.resize(2);
        message.updates[0].link_id = "l_1";
        message.updates[1].link_id = "l_2";
    }
    const auto fine       = [] { return std::string(); };
    const auto fails      = []() -> nlohmann::json { throw std::runtime_error("made up"); };
    const auto check_all  = [](const PartsRun &run, const std::string &status, const std::string &error) {
        const nlohmann::json &results = run.message["payload"]["results"];
        REQUIRE(results.size() == 2); // the page waits for each link
        for (size_t i = 0; i < 2; ++i) {
            CHECK(results[i]["linkId"] == "l_" + std::to_string(i + 1));
            CHECK(results[i]["status"] == status);
            CHECK(results[i]["error"] == error);
        }
    };
    const auto check_run  = [&](Step step, const PartsRun &run) {
        CHECK(run.step == step);
        CHECK(run.why == "made up");
        CHECK(run.trouble == trouble_text(message.type, step));
        check_all(run, status_after(message.type, step), run.trouble);
        CHECK(run.message["payload"]["projectPath"] == "/p.3mf");
    };
    bool       changed      = false;
    const auto in_checks    = [&] { return run_parts(message, []() -> std::string { throw std::runtime_error("made up"); }, [&] { changed = true; return nlohmann::json(); }); };
    const auto in_change    = [&] { return run_parts(message, fine, fails); };

    // Each of the two after each of the two.
    check_run(Step::Checks, in_checks());
    check_run(Step::Change, in_change());
    check_run(Step::Checks, in_checks());
    check_run(Step::Checks, in_checks());
    check_run(Step::Change, in_change());
    check_run(Step::Change, in_change());

    const PartsRun refused = run_parts(message, [] { return std::string("busy"); }, [&] { changed = true; return nlohmann::json(); });
    CHECK(refused.step == Step::Checks);
    CHECK(refused.trouble.empty());
    check_all(refused, "failed", "busy");
    CHECK_FALSE(changed);

    const PartsRun done = run_parts(message, fine, [] { return nlohmann::json("done"); });
    CHECK((done.step == Step::Change && done.trouble.empty() && done.why.empty() && done.message == "done"));
}
