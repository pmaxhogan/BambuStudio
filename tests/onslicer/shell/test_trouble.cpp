#include <catch2/catch.hpp>

#include <fstream>
#include <map>
#include <stdexcept>
#include <string>

#include "onslicer/shell/Trouble.hpp"

using namespace Onslicer;

static bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }

TEST_CASE("For every action of the page it is known whether it can change the project", "[trouble]")
{
    struct Action { HostMessage::Type type; const char *name; }; // the name in the text; none: it cannot change the project
    const std::map<std::string, Action> actions = {
        { "host.ready", { HostMessage::Ready, nullptr } },
        { "host.openProject", { HostMessage::OpenProject, "Opening the project" } },
        { "host.saveTemplate", { HostMessage::SaveTemplate, nullptr } },
        { "host.reloadLinked", { HostMessage::ReloadLinked, "Updating parts" } },
        { "host.addParts", { HostMessage::AddParts, "Adding parts" } },
        { "host.notify", { HostMessage::Notify, nullptr } },
        { "host.focus", { HostMessage::Focus, nullptr } },
        { "host.updatesAvailable", { HostMessage::UpdatesAvailable, nullptr } },
        { "host.webCheck", { HostMessage::WebCheck, nullptr } },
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
        const Action     &action = actions.at(message.key());
        const std::string text   = trouble_text(action.type);
        CHECK(can_change_project(action.type) == (action.name != nullptr));
        CHECK(has(text, "Your project was not changed.") == (action.name == nullptr));
        CHECK(has(text, "Your project may be changed in part. Check it before you save it.") == (action.name != nullptr));
        CHECK((action.name == nullptr || text.rfind(action.name, 0) == 0));
    }
    CHECK(in_contract == actions.size());

    const auto unknown = HostMessage::Type(99); // a later one that nobody put into the table
    CHECK(can_change_project(unknown));
    CHECK(trouble_text(unknown) == "Something went wrong in the Onshape tab, and the last action did not finish. Your project may be changed in part. Check it before you save it.");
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
        CHECK((result.state == AllOrNothing::Unchanged && result.problem == "made up" && taken_back == 1));
    }
    SECTION("it fails before there is a step: the user's own last step stays")
    {
        const auto result = all_or_nothing([&](bool &) -> bool { throw std::runtime_error("made up"); }, take_back);
        CHECK((result.state == AllOrNothing::Unchanged && result.problem == "made up" && taken_back == 0));
    }
    SECTION("it cannot be taken back")
    {
        const auto result = all_or_nothing([&](bool &begun) -> bool { begun = true; throw std::runtime_error("made up"); }, []() -> bool { throw std::runtime_error("undo"); });
        CHECK((result.state == AllOrNothing::LeftInPart && result.problem == "made up"));
    }
    SECTION("taking it back does nothing, and says no word about it")
    {
        CHECK(all_or_nothing([&](bool &begun) { begun = true; return false; }, [] { return false; }).state == AllOrNothing::LeftInPart);
        CHECK(all_or_nothing([&](bool &begun) -> bool { begun = true; throw std::runtime_error("made up"); }, [] { return false; }).state == AllOrNothing::LeftInPart);
    }
}
