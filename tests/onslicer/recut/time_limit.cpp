// Ends the program when a test shows no sign of life for a minute. The console of Catch can print one failed check without
// end, and then it does not react to a signal either. ONSLICER_TEST_SECONDS sets another limit, 0 is none.
#define CATCH_CONFIG_EXTERNAL_INTERFACES
#include <catch2/catch.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;

struct TimeLimit : Catch::TestEventListenerBase
{
    using TestEventListenerBase::TestEventListenerBase;

    void testRunStarting(const Catch::TestRunInfo &info) override
    {
        TestEventListenerBase::testRunStarting(info);
        const char *given = std::getenv("ONSLICER_TEST_SECONDS");
        const int   limit = given ? std::atoi(given) : 60;
        alive();
        if (limit > 0)
            std::thread([limit] {
                for (;;) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    if (Clock::now().time_since_epoch().count() - last.load() < Clock::duration(std::chrono::seconds(limit)).count())
                        continue;
                    // Not the output of Catch: the thread that hangs can hold it.
                    const std::lock_guard<std::mutex> lock(guard);
                    std::fprintf(stderr, "\nNo sign of life for %d seconds, the program ends here: %s\n", limit, name.c_str());
                    std::_Exit(124);
                }
            }).detach();
    }
    void testCaseStarting(const Catch::TestCaseInfo &info) override
    {
        const std::lock_guard<std::mutex> lock(guard);
        name = info.name;
        alive();
        TestEventListenerBase::testCaseStarting(info);
    }
    void sectionStarting(const Catch::SectionInfo &info) override
    {
        alive();
        TestEventListenerBase::sectionStarting(info);
    }
    void assertionStarting(const Catch::AssertionInfo &) override { alive(); }

private:
    static void alive() { last = Clock::now().time_since_epoch().count(); }

    static std::atomic<Clock::rep> last;
    static std::mutex              guard;
    static std::string             name;
};
std::atomic<Clock::rep> TimeLimit::last { 0 };
std::mutex              TimeLimit::guard;
std::string             TimeLimit::name;

} // namespace

CATCH_REGISTER_LISTENER(TimeLimit)
