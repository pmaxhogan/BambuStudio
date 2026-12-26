// The guard of the handlers and threads.
#include <catch2/catch.hpp>

#include "onslicer/process/Guard.hpp"

#include <boost/log/core.hpp>
#include <boost/log/expressions.hpp>
#include <boost/log/sinks/sync_frontend.hpp>
#include <boost/log/sinks/text_ostream_backend.hpp>
#include <boost/make_shared.hpp>
#include <boost/shared_ptr.hpp>

#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace Slic3r::Onslicer;

namespace {

// What was logged while it lives.
class LogText
{
public:
    LogText() : m_text(boost::make_shared<std::ostringstream>()), m_sink(boost::make_shared<Sink>())
    {
        m_sink->locked_backend()->add_stream(m_text);
        boost::log::core::get()->add_sink(m_sink);
    }
    ~LogText() { boost::log::core::get()->remove_sink(m_sink); }
    std::string text() const { m_sink->flush(); return m_text->str(); }
    bool        has(const std::string &part) const { return text().find(part) != std::string::npos; }

private:
    using Sink = boost::log::sinks::synchronous_sink<boost::log::sinks::text_ostream_backend>;
    boost::shared_ptr<std::ostringstream> m_text;
    boost::shared_ptr<Sink>               m_sink;
};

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

TEST_CASE("Whatever goes wrong is logged and told once", "[guard]")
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
