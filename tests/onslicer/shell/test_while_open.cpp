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

TEST_CASE("Work of the app itself runs after the guarded part and outside of it", "[whileopen]")
{
    std::string done;
    WhileOpen   window;
    const auto  note   = [&done](const char *text) { return [&done, text] { done += text; }; };
    const auto  check  = [&done](bool go_on) { return [&done, go_on] { done += "?"; return go_on; }; };
    const auto  failed = [&done](const std::string &why) { done += why; };

    window.wrap_before(check(true), note("a"), note("x"), failed)();
    CHECK(done == "?a");
    window.wrap_before(check(false), note("b"), note("x"), failed)();
    CHECK(done == "?a?");
    window.wrap_before([]() -> bool { throw std::runtime_error("made up"); }, note("c"), note("x"), failed)();
    CHECK(done == "?a?made up");

    // What the app does there is not ours to catch.
    done.clear();
    CHECK_THROWS_AS(window.wrap_before(check(true), [] { throw std::runtime_error("its own"); }, note("x"), failed)(), std::runtime_error);
    CHECK(done == "?");

    // The window closes, or is gone, before it is the app's turn.
    done.clear();
    std::optional<WhileOpen> other(std::in_place);
    other->wrap_before([&] { other.reset(); return true; }, note("d"), note("x"), failed)();
    CHECK(done.empty());
    window.wrap_before([&] { window.close(); return true; }, note("e"), note("x"), failed)();
    CHECK(done.empty());
    window.wrap_before(check(true), note("f"), note("x"), failed)();
    CHECK(done == "x");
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
