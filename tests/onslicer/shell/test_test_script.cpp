#include <catch2/catch.hpp>

#include "deep_text.hpp"
#include "onslicer/shell/Bridge.hpp"
#include "onslicer/shell/TestScript.hpp"

using namespace Onslicer;

TEST_CASE("Messages of a test script", "[testscript]")
{
    std::string text;
    CHECK(read_test_log(R"({"v":1,"type":"test.log","payload":{"text":"hello"}})", text));
    CHECK(text == "hello");
    CHECK_FALSE(read_test_log(R"({"v":1,"type":"host.focus"})", text));
    CHECK_FALSE(read_test_log("no json", text));
    CHECK_FALSE(read_test_log("[]", text));

    CHECK_FALSE(read_test_log(R"({"v":1,"type":"test.log","payload":{"text":"hello","x":)" + deep_list() + "}}", text));

    std::string id;
    CHECK(read_test_action(R"({"v":1,"id":"test1","type":"test.app","payload":{"action":"undo"}})", id, text));
    CHECK((id == "test1" && text == "undo"));
    CHECK_FALSE(read_test_action(R"({"v":1,"type":"test.log","payload":{"text":"hello"}})", id, text));
    CHECK(parse_host_message(R"({"v":1,"id":"test1","type":"test.app","payload":{"action":"undo"}})").type == HostMessage::Invalid);

    // Without the test option, such a message is refused like any other unknown one.
    CHECK(parse_host_message(R"({"v":1,"type":"test.log","payload":{"text":"hello"}})").type == HostMessage::Invalid);
    CHECK(wrap_test_script("await send('host.focus');").find("await send('host.focus');") != std::string::npos);
}
