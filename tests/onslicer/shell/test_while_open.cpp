#include <catch2/catch.hpp>

#include <optional>
#include <string>

#include "onslicer/shell/WhileOpen.hpp"

using namespace Onslicer;

TEST_CASE("Queued work runs only while the window is open", "[whileopen]")
{
    std::string              done;
    std::optional<WhileOpen> window(std::in_place);
    const auto               note = [&done](const char *text) { return [&done, text] { done += text; }; };
    const auto               early = window->wrap(note("a"), note("x")), quiet = window->wrap(note("b"));

    early();
    quiet();
    CHECK(done == "ab");

    window->close(); // also what was queued before
    early();
    quiet();
    window->wrap(note("c"), note("y"))();
    CHECK(done == "abxy");

    window.reset();
    early();
    quiet();
    CHECK(done == "abxy");
}

TEST_CASE("Work that closes the window stops the work behind it", "[whileopen]")
{
    std::string done;
    WhileOpen   window, other;
    const auto  first  = window.wrap([&] { window.close(); done += "1"; });
    const auto  second = window.wrap([&] { done += "2"; });
    const auto  third  = other.wrap([&] { done += "3"; }); // a new window at the same time
    first();
    second();
    third();
    CHECK(done == "13");
}
