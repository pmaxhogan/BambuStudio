#include <catch2/catch.hpp>

#include <optional>
#include <stdexcept>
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

TEST_CASE("Queued work that fails is told and goes no further", "[whileopen]")
{
    std::string done;
    WhileOpen   window;
    const auto  fail   = [] { throw std::runtime_error("made up"); };
    const auto  failed = [&done](const std::string &why) { done += why; };
    window.wrap(fail, {}, failed)();
    CHECK(done == "made up");
    window.wrap(fail, {}, [](const std::string &) { throw std::runtime_error("again"); })();
    window.wrap(fail)();
    window.wrap([] { throw 5; }, {}, [&done](const std::string &) { done += "+"; })();
    CHECK(done == "made up+");
    std::optional<WhileOpen> other(std::in_place);
    other->wrap([&] { other.reset(); throw std::runtime_error("gone"); }, {}, failed)();
    CHECK(done == "made up+");
    window.wrap([&] { window.close(); throw std::runtime_error("closed"); }, {}, failed)();
    window.wrap({}, fail, failed)(); // the window closes: nobody to tell
    CHECK(done == "made up+");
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
