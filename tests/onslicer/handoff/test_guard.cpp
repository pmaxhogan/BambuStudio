// The guard of the handlers and threads.
#include <catch2/catch.hpp>

#include "log_text.hpp"

#include "onslicer/process/Guard.hpp"
#include "onslicer/process/Process.hpp"

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>

#include <cstdlib>
#include <exception>
#include <iterator>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace Slic3r::Onslicer;

namespace {

struct NoStdException {};

} // namespace

TEST_CASE("Work that goes well is not reported", "[guard]")
{
    LogText log;
    int     done = 0, told = 0;
    CHECK(guarded("the work", [&] { ++done; }, [&](const std::string &) { ++told; }));
    CHECK(guarded("the work", [&] { ++done; }));
    CHECK(done == 2);
    CHECK(told == 0);
    CHECK(log.text().empty());
}

TEST_CASE("Every exception is logged and told once", "[guard]")
{
    LogText                  log;
    std::vector<std::string> told;
    const auto               tell = [&](const std::string &why) { told.push_back(why); };
    SECTION("a std::exception")
    {
        CHECK_FALSE(guarded("the work", [] { throw std::runtime_error("no such file"); }, tell));
        CHECK(told == std::vector<std::string>{ "no such file" });
        CHECK(log.has("the work failed: no such file"));
    }
    SECTION("a thread that cannot be started")
    {
        CHECK_FALSE(guarded("the work", [] { throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again)); }, tell));
        CHECK(told.size() == 1);
        CHECK(log.has("the work failed: "));
    }
    SECTION("no memory")
    {
        CHECK_FALSE(guarded("the work", [] { throw std::bad_alloc(); }, tell));
        CHECK(told.size() == 1);
    }
    SECTION("something else")
    {
        CHECK_FALSE(guarded("the work", [] { throw NoStdException(); }, tell));
        CHECK(told == std::vector<std::string>{ "unknown error" });
        CHECK(log.has("the work failed: unknown error"));
    }
    SECTION("with nobody to tell")
    {
        CHECK_FALSE(guarded("the work", [] { throw std::runtime_error("no such file"); }));
        CHECK_FALSE(guarded("the other work", [] { throw NoStdException(); }));
        CHECK(log.has("the work failed: no such file"));
        CHECK(log.has("the other work failed: unknown error"));
    }
}

TEST_CASE("The work has cleaned up before the failure is told", "[guard]")
{
    LogText log;
    bool    open = false, open_when_told = true;
    struct Opened
    {
        bool &open;
        explicit Opened(bool &open) : open(open) { open = true; }
        ~Opened() { open = false; }
    };
    CHECK_FALSE(guarded("the work", [&] { Opened file(open); CHECK(open); throw std::runtime_error("no such file"); }, [&](const std::string &) { open_when_told = open; }));
    CHECK_FALSE(open_when_told);
}

TEST_CASE("A message that goes wrong itself is logged", "[guard]")
{
    LogText log;
    CHECK_FALSE(guarded("the work", [] { throw std::runtime_error("no such file"); }, [](const std::string &) { throw std::runtime_error("no window"); }));
    CHECK(log.has("the work failed: no such file"));
    CHECK(log.has("a message about a failure failed: no window"));
    CHECK_FALSE(guarded("the work", [] { throw NoStdException(); }, [](const std::string &) { throw NoStdException(); }));
    CHECK(log.has("a message about a failure failed: unknown error"));
}

TEST_CASE("The guard is enough for a thread", "[guard]")
{
    LogText     log;
    std::string told;
    std::thread([&] { guarded("the first thread", [] { throw std::runtime_error("no such file"); }, [&](const std::string &why) { told = why; }); }).join();
    std::thread([&] { guarded("the second thread", [] { throw NoStdException(); }, [](const std::string &) { throw NoStdException(); }); }).join();
    CHECK(told == "no such file");
    CHECK(log.has("the first thread failed: no such file"));
    CHECK(log.has("the second thread failed: unknown error"));
}

TEST_CASE("A window that is closed gives its answer", "[guard][window_loop]")
{
    LogText log;
    int     calls = 0;
    CHECK(window_loop([&] { ++calls; return 5; }) == 5);
    window_loop([&] { ++calls; });
    CHECK(*window_loop([&] { ++calls; return std::make_unique<int>(7); }) == 7);
    int &same = window_loop([&]() -> int & { return calls; });
    CHECK(&same == &calls);
    CHECK(calls == 3);
    CHECK(log.text().empty());
}

// Not a test: the next one starts this program again with it. It reads in its working folder what to do.
TEST_CASE("The other program of the test for window_loop", "[.][window_loop_child]")
{
    const auto file = boost::make_shared<boost::filesystem::ofstream>("log.txt");
    const auto sink = boost::make_shared<boost::log::sinks::synchronous_sink<boost::log::sinks::text_ostream_backend>>();
    sink->locked_backend()->add_stream(file);
    boost::log::core::get()->add_sink(sink);
    // Ends at once, without a report about a crash. What was not written to the file by then is lost.
    std::set_terminate([] { std::_Exit(77); });
    last_words = [](const char *why) { boost::filesystem::ofstream("last.txt", std::ios::app) << why << "\n"; };
    std::string what;
    boost::filesystem::ifstream("what.txt") >> what;
    guarded("the handler around the window", [&] {
        window_loop([&]() -> int {
            if (what == "exception") throw std::runtime_error("no such object");
            if (what == "other") throw NoStdException();
            return 0;
        });
    });
    boost::log::core::get()->remove_sink(sink);
}

TEST_CASE("An exception while a window is open ends the app, and the reason is in the log", "[guard][window_loop]")
{
    namespace fs = boost::filesystem;
    std::string log, last;
    const auto  run = [&](const std::string &what) {
        const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-test-%%%%%%%%");
        fs::create_directories(folder);
        fs::ofstream(folder / "what.txt") << what;
        ChildProcess child;
        std::string  error;
        const bool   started = child.start({ this_program(), "[window_loop_child]" }, error, folder.string(), true);
        const int    code    = started ? child.wait(60.).value_or(-1) : -2;
        if (code == -1) child.kill();
        {
            fs::ifstream in(folder / "log.txt"), said(folder / "last.txt");
            log.assign(std::istreambuf_iterator<char>(in), {});
            last.assign(std::istreambuf_iterator<char>(said), {});
        }
        boost::system::error_code ec;
        fs::remove_all(folder, ec);
        return code;
    };
    CHECK(run("nothing") == 0);
    CHECK(log.empty());
    CHECK(last.empty());
    CHECK(run("exception") == 77);
    CHECK(log == "onslicer: something failed while a window was open: no such object\n");
    CHECK(last == "no such object\n");
    CHECK(run("other") == 77);
    CHECK(log == "onslicer: something failed while a window was open: unknown error\n");
    CHECK(last == "unknown error\n");
}
