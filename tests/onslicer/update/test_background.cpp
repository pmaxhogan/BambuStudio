// The threads of the updater: they end before their object, and what goes wrong in them is a result.
#include <catch2/catch.hpp>

#include "test_utils.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>

using namespace Slic3r::Onslicer;
namespace fs = std::filesystem;

namespace {

struct NoStdException {};

// A folder as prepare_update() leaves it.
SwapPlan plan_in(const fs::path &folder)
{
    SwapPlan    plan;
    std::string error;
    plan.build = 7;
    plan.state = state_folder(folder / "App.app");
    REQUIRE(prepare_state_folder(plan.state, error));
    write_file(plan.state / "new" / "file", "x");
    return plan;
}

void wait_for(const BackgroundUpdate &update)
{
    for (int i = 0; i < 1000 && !update.done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(update.done());
}

} // namespace

TEST_CASE("The result of a prepared update is taken once it is there", "[update][background]")
{
    TempFolder     folder;
    const SwapPlan plan = plan_in(folder.path);
    std::string    error;
    {
        BackgroundUpdate update([&](const Progress &progress, std::string &) { CHECK(progress(5, 10)); return std::optional<SwapPlan>(plan); });
        wait_for(update);
        CHECK(update.bytes() == 5);
        const auto taken = update.take(error);
        REQUIRE(taken);
        CHECK(taken->build == 7);
        CHECK(error.empty());
    }
    CHECK(fs::exists(plan.state)); // it is used now
    BackgroundUpdate refused([](const Progress &, std::string &why) { why = "no space"; return std::optional<SwapPlan>(); });
    CHECK_FALSE(refused.take(error));
    CHECK(error == "no space");
}

TEST_CASE("A failure of the window stops the update and waits for its thread", "[update][background]")
{
    TempFolder        folder;
    const SwapPlan    plan = plan_in(folder.path);
    std::promise<void> running;
    std::atomic<bool> stopped{ false }, ended{ false };
    const auto window = [&] {
        BackgroundUpdate update([&](const Progress &progress, std::string &) -> std::optional<SwapPlan> {
            running.set_value();
            for (int i = 0; i < 1000 && !stopped; ++i) {
                stopped = !progress(1, 10);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            ended = true;
            return plan; // was ready at that moment
        });
        running.get_future().wait();
        throw std::runtime_error("no window");
    };
    CHECK_THROWS_WITH(window(), "no window");
    CHECK(stopped);
    CHECK(ended);
    CHECK_FALSE(fs::exists(plan.state)); // nobody can use it
}

TEST_CASE("An update that was stopped leaves nothing", "[update][background]")
{
    TempFolder     folder;
    const SwapPlan plan = plan_in(folder.path);
    std::string    error;
    {
        BackgroundUpdate update([&](const Progress &progress, std::string &why) { while (progress(1, 10)) {} why = "cancelled"; return std::optional<SwapPlan>(plan); });
        update.stop();
        CHECK(update.stopped());
        CHECK_FALSE(update.take(error));
        CHECK(error.empty());
    }
    CHECK_FALSE(fs::exists(plan.state));
}

TEST_CASE("What goes wrong in the thread of an update is its error", "[update][background]")
{
    std::string error;
    SECTION("a std::exception")
    {
        BackgroundUpdate update([](const Progress &, std::string &) -> std::optional<SwapPlan> { throw std::runtime_error("bad path"); });
        wait_for(update);
        CHECK_FALSE(update.take(error));
    }
    SECTION("something else")
    {
        BackgroundUpdate update([](const Progress &, std::string &why) -> std::optional<SwapPlan> { why = "half"; throw NoStdException(); });
        wait_for(update);
        CHECK_FALSE(update.take(error));
    }
    CHECK(error == "an unexpected error");
}

TEST_CASE("What goes wrong in the check for an update is its error", "[update][background]")
{
    CHECK(guarded_check([] { return CheckResult{ {}, "no network" }; }).error == "no network");
    const CheckResult standard = guarded_check([]() -> CheckResult { throw std::runtime_error("bad path"); });
    CHECK_FALSE(standard.release);
    CHECK(standard.error == "an unexpected error");
    const CheckResult other = guarded_check([]() -> CheckResult { throw NoStdException(); });
    CHECK_FALSE(other.release);
    CHECK(other.error == "an unexpected error");
}

TEST_CASE("An update that is not started when the app quits is told at the next start", "[update][background]")
{
    TempFolder     folder;
    const SwapPlan plan = plan_in(folder.path);
    const fs::path app  = folder.path / "App.app";
    fs::create_directories(app);
    std::string error;
    SECTION("the real helper is not there")
    {
        CHECK_FALSE(leave_to_helper(plan, [&]() -> std::string { return start_helper(plan, {}, error) ? "" : UPDATE_NOT_STARTED; }));
        CHECK_FALSE(error.empty());
        CHECK(report_started(app, 5) == UPDATE_NOT_STARTED);
    }
    SECTION("a std::exception")
    {
        CHECK_FALSE(leave_to_helper(plan, []() -> std::string { throw std::runtime_error("bad path"); }));
        CHECK(report_started(app, 5) == UPDATE_NOT_STARTED);
    }
    SECTION("something else")
    {
        CHECK_FALSE(leave_to_helper(plan, []() -> std::string { throw NoStdException(); }));
        CHECK(report_started(app, 5) == UPDATE_NOT_STARTED);
    }
    SECTION("another reason is kept")
    {
        CHECK_FALSE(leave_to_helper(plan, [] { return std::string("another window of the app was open"); }));
        CHECK(report_started(app, 5) == "another window of the app was open");
    }
    SECTION("it was started")
    {
        CHECK(leave_to_helper(plan, [] { return std::string(); }));
        CHECK(report_started(app, 5).empty());
    }
    CHECK(report_started(app, 5).empty()); // once
    CHECK(fs::is_empty(app));              // nothing of the app was touched
}

// Nothing is noted about them: while the folder is there, each session that lasts long enough tries again.
TEST_CASE("Files that could not be removed are due again in the next session", "[update][background]")
{
    TempFolder     folder;
    const SwapPlan plan = plan_in(folder.path);
    const fs::path app  = folder.path / "App.app";
    remember_previous(app, 4);
    CHECK_FALSE(session_lasted(app, 5));
    CHECK(session_lasted(app, 5));
    CHECK(session_lasted(app, 5)); // the folder is still there
    remove_state_folder(plan.state);
    CHECK_FALSE(fs::exists(plan.state));
}
