#include <catch2/catch.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/filesystem.hpp>

#include "onslicer/shell/ChildProcess.hpp"
#include "onslicer/shell/EngineHost.hpp"
#include "onslicer/shell/LocalHttp.hpp"
#include "onslicer/shell/PlainLog.hpp"

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = boost::filesystem;
using namespace Onslicer;
using std::chrono::milliseconds;

namespace {

struct Fixture
{
    fs::path                  log = fs::temp_directory_path() / fs::unique_path("onslicer-engine-%%%%%%%%.log");
    std::mutex                mutex;
    std::condition_variable   changed;
    std::vector<EngineStatus> seen;
    std::vector<std::string>  stages; // what the host says for the log
    std::vector<fs::path>     moved_logs;

    ~Fixture()
    {
        boost::system::error_code ec;
        fs::remove(log, ec);
        for (const fs::path &moved : moved_logs)
            fs::remove(moved, ec);
    }

    EngineConfig config(const std::string &mode)
    {
        EngineConfig config;
        config.command       = { ONSLICER_STUB_ENGINE, mode };
        config.log_file      = log;
        config.poll          = milliseconds(20); // start_timeout stays the one of the app: the host goes on as soon as the engine says something
        config.log           = [this](const std::string &stage) {
            std::lock_guard<std::mutex> lock(mutex);
            stages.push_back(stage);
        };
        return config;
    }
    bool said(const std::string &stage)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return std::find(stages.begin(), stages.end(), stage) != stages.end();
    }
    EngineHost::Callback callback()
    {
        return [this](const EngineStatus &status) {
            std::lock_guard<std::mutex> lock(mutex);
            seen.push_back(status);
            changed.notify_all();
        };
    }
    // Waits for the n-th report of this state. The host reports a failure after two starts, and each may take the 15 seconds of the app.
    EngineStatus wait(EngineStatus::State state, int n = 1)
    {
        std::unique_lock<std::mutex> lock(mutex);
        EngineStatus                 found;
        const bool                   ok = changed.wait_for(lock, std::chrono::seconds(40), [&] {
            int count = 0;
            for (const EngineStatus &status : seen)
                if (status.state == state && ++count == n) {
                    found = status;
                    return true;
                }
            return false;
        });
        INFO("Report " << n << " of state " << int(state) << " did not come within 40 seconds. Reports of any state: " << seen.size());
        REQUIRE(ok);
        return found;
    }
};

int get(const EngineStatus &status, const std::string &target, const std::string &token)
{
    std::string reply;
    return local_http(status.port, "GET", target, token, {}, milliseconds(3000), reply);
}

// Some limits begin before what they are for, such as already at the start of the program. When they are over before it began, the
// answer is `too_early`. Then again with twice the time, as often as that is not more than 8 seconds. Only for a test of the limit
// itself: any other test can have a long one, because it goes on as soon as something happens.
template<class Answer, class Ask> Answer ask_in_time(milliseconds limit, const Answer &too_early, const Ask &ask)
{
    Answer answer = ask(limit, 1);
    for (int attempt = 2; answer == too_early && limit * 2 <= milliseconds(8000); ++attempt) {
        WARN("The limit of " << limit.count() << " ms was over too early. Once more with twice the time.");
        limit *= 2;
        answer = ask(limit, attempt);
    }
    return answer;
}

// On a quick computer no attempt is ever repeated. With ONSLICER_TEST_REPEATS=1 the first one of each test that can repeat goes
// wrong on purpose: the tests have to pass with exactly three warnings, one for each of them.
bool goes_wrong(int attempt)
{
    const char *repeats = std::getenv("ONSLICER_TEST_REPEATS");
    return attempt == 1 && repeats != nullptr && std::string(repeats) == "1";
}

// For what another program may hold for a moment, such as a file that was just written. True as soon as it is done.
template<class Do> bool done_in_time(const Do &try_it)
{
    for (int i = 0; i < 100; ++i) {
        if (try_it())
            return true;
        std::this_thread::sleep_for(milliseconds(100));
    }
    return false;
}

} // namespace

TEST_CASE("A request that nobody got is not one without an answer", "[engine]")
{
    boost::asio::io_context        context;
    boost::asio::ip::tcp::acceptor silent(context, { boost::asio::ip::address_v4::loopback(), 0 });
    const unsigned short           port = silent.local_endpoint().port(), nobody = 1;
    std::string                    reply;
    // The system takes the connection. The limit covers that, too.
    const auto ask = [&](milliseconds limit, int attempt) {
        return local_http(goes_wrong(attempt) ? nobody : port, "POST", "/", {}, "{}", limit, reply);
    };
    CHECK(ask_in_time(milliseconds(200), int(HTTP_NOT_SENT), ask) == HTTP_NO_ANSWER);
    silent.close();
    CHECK(local_http(port, "POST", "/", {}, "{}", milliseconds(200), reply) == HTTP_NOT_SENT);
}

TEST_CASE("Tokens are long and differ", "[engine]")
{
    const std::string token = random_token();
    CHECK(token.size() == 64);
    CHECK(token.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(token != random_token());
}

TEST_CASE("The app keeps its own times for an engine that ends", "[engine]")
{
    CHECK(EngineConfig().end_wait == milliseconds(200));
    CHECK(EngineConfig().kill_wait == milliseconds(2000));
}

TEST_CASE("The engine starts, answers and stops", "[engine]")
{
    Fixture      fixture;
    EngineConfig config = fixture.config("serve");
    config.stop_grace   = std::chrono::seconds(20); // stop() returns as soon as the engine is gone
    EngineHost   host(config, fixture.callback());
    host.start();
    const EngineStatus running = fixture.wait(EngineStatus::Running);
    CHECK(host.status().state == EngineStatus::Running);
    CHECK(running.port != 0);
    CHECK(running.page_url() == "http://127.0.0.1:" + std::to_string(running.port) + "/?embedded=1#token=" + running.token);
    CHECK(get(running, "/api/health", running.token) == 200);
    CHECK(get(running, "/api/health", "wrong") == 401);

    std::string reply;
    CHECK(local_http(running.port, "POST", "/api/host/web-check", running.token, "{\"cookie\":\"x\"}", milliseconds(3000), reply) == 200);
    CHECK(reply == "{\"cookie\":\"x\"}");

    const auto before = std::chrono::steady_clock::now();
    host.stop();
    CHECK(std::chrono::steady_clock::now() - before < config.stop_grace);
    CHECK(fixture.said("engine: exited")); // it left by itself, it was not killed
    CHECK(host.status().state == EngineStatus::Stopped);
    CHECK(get(running, "/api/health", running.token) == 0);

    std::ifstream     log(fixture.log.string());
    std::stringstream text;
    text << log.rdbuf();
    CHECK(text.str().find("stub engine started") != std::string::npos);
    CHECK(text.str().find(running.token) == std::string::npos);

    SECTION("and can be started again")
    {
        host.start();
        const EngineStatus again = fixture.wait(EngineStatus::Running, 2);
        CHECK(again.token != running.token);
    }
}

TEST_CASE("A dead engine is started again once", "[engine]")
{
    Fixture    fixture;
    EngineHost host(fixture.config("serve"), fixture.callback());
    host.start();
    const EngineStatus first = fixture.wait(EngineStatus::Running, 1);
    get(first, "/crash", first.token);
    const EngineStatus second = fixture.wait(EngineStatus::Running, 2);
    CHECK(second.token != first.token);
    get(second, "/crash", second.token);
    CHECK(fixture.wait(EngineStatus::Failed).message == "The engine stopped.");
    CHECK(host.status().state == EngineStatus::Failed);

    host.start(); // the user asks for it
    fixture.wait(EngineStatus::Running, 3);
}

TEST_CASE("An engine that ran for long may be started again more often", "[engine]")
{
    Fixture      fixture;
    EngineConfig config = fixture.config("serve");
    config.stable_after = milliseconds(0);
    EngineHost host(config, fixture.callback());
    host.start();
    for (int i = 1; i <= 3; ++i) {
        const EngineStatus status = fixture.wait(EngineStatus::Running, i);
        get(status, "/crash", status.token);
    }
    fixture.wait(EngineStatus::Running, 4);
}

TEST_CASE("The engine is told the open project and asked for newer parts", "[engine]")
{
    Fixture                  fixture;
    std::vector<UpdateCount> counts;
    EngineConfig             config = fixture.config("serve");
    config.count_every              = milliseconds(20);
    const auto on_count             = [&](const UpdateCount &count) {
        std::lock_guard<std::mutex> lock(fixture.mutex);
        counts.push_back(count);
        fixture.changed.notify_all();
    };
    const auto comes = [&](int total, std::chrono::seconds time) {
        std::unique_lock<std::mutex> lock(fixture.mutex);
        const bool                   came = fixture.changed.wait_for(lock, time, [&] { return !counts.empty() && counts.back().total == total; });
        return came ? std::optional<UpdateCount>(counts.back()) : std::nullopt;
    };
    const auto wait_total = [&](int total) {
        const std::optional<UpdateCount> count = comes(total, std::chrono::seconds(20));
        REQUIRE(count.has_value());
        return *count;
    };

    const auto counted = [&] {
        std::lock_guard<std::mutex> lock(fixture.mutex);
        return counts.size();
    };
    const auto forget = [&] {
        std::lock_guard<std::mutex> lock(fixture.mutex);
        counts.clear();
    };

    const std::string path = fs::temp_directory_path().root_path().generic_string() + "a/p.3mf";
    SECTION("also after it was started again")
    {
        EngineHost host(config, fixture.callback(), on_count);
        host.start();
        CHECK(wait_total(0).projects.empty());
        host.set_project(path, false, true, {});
        CHECK(wait_total(1).projects == std::map<std::string, int>{ { path, 1 } });
        std::this_thread::sleep_for(milliseconds(200));
        CHECK(counted() == 2); // the same answer comes once
        const EngineStatus first = host.status();
        forget();
        get(first, "/crash", first.token);
        fixture.wait(EngineStatus::Running, 2);
        CHECK(wait_total(1).projects.size() == 1);
        // The stand-in finds a newer part for each link that it was told and that has a part.
        const std::string three = R"({"links":[{"id":"l_1","name":"a \"b\""},{"id":"l_2"},{"id":"l_3"}],"withoutPart":)";
        host.set_project(path, true, true, three + "[]}");
        CHECK(wait_total(3).projects == std::map<std::string, int>{ { path, 3 } });
        host.set_project(path, true, true, three + R"(["l_2"]})"); // only the links are other ones
        wait_total(2);
        host.set_project(path, false, true, R"({"links":[],"withoutPart":[]})");
        wait_total(0);
        host.set_project("", true, true, {});
    }
    SECTION("at once")
    {
        config.poll = std::chrono::hours(1); // what is not told at once is not told in this test
        // When a request takes longer than a second, the host makes it again only at the next poll. So up to four attempts, each with a
        // new host and with one change of the project: a second change would also bring out what the host had left lying.
        bool told = false;
        for (int attempt = 1; attempt <= 4 && !told; ++attempt) {
            if (attempt > 1)
                WARN("The count did not come within 5 seconds. Once more with a new host.");
            forget();
            EngineHost host(config, fixture.callback(), on_count);
            host.start();
            fixture.wait(EngineStatus::Running, attempt);
            std::this_thread::sleep_for(milliseconds(100));
            if (!goes_wrong(attempt))
                host.set_project(path, false, true, {});
            told = comes(1, std::chrono::seconds(5)).has_value();
        }
        INFO("Counts from the last host: " << counted() << ". None: it did not ask, or got no answer. One: it asked before the engine knew the project.");
        CHECK(told);
    }
    SECTION("an engine that does not know these messages keeps running")
    {
        config.command[1] = "old";
        EngineHost host(config, fixture.callback(), on_count);
        host.start();
        const EngineStatus running = fixture.wait(EngineStatus::Running);
        host.set_project("", false, false, {});
        std::this_thread::sleep_for(milliseconds(300));
        CHECK(counted() == 0);
        CHECK(get(running, "/api/health", running.token) == 200);
    }
}

TEST_CASE("Engines that do not start are reported", "[engine]")
{
    Fixture      fixture;
    EngineConfig config = fixture.config("serve");
    config.kill_wait    = std::chrono::seconds(20); // the log of an engine is read when it is gone
    std::string  expected, too_early;
    int          at_least = 0; // starts that the logs have to show
    SECTION("dies") { config.command[1] = "die"; config.end_wait = milliseconds(4000); expected = "The engine stopped while starting."; }
    SECTION("says nothing") { config.command[1] = "silent"; config.start_timeout = milliseconds(300); expected = "The engine did not start in time."; }
    SECTION("says something else") { config.command[1] = "garbage"; expected = "The engine sent an unexpected answer."; }
    SECTION("closes its output") { config.command[1] = "closed"; expected = "The engine sent an unexpected answer."; }
    SECTION("writes without end") { config.command[1] = "endless"; expected = "The engine sent an unexpected answer."; }
    SECTION("cannot prove that it got the token")
    {
        config.command[1]    = "impostor";
        config.start_timeout = milliseconds(500);
        too_early            = "The engine did not start in time."; // its first line did not come within start_timeout
        expected             = "The engine does not answer.";
    }
    SECTION("speaks another protocol") { config.command[1] = "other-protocol"; at_least = 2; expected = "The engine does not fit this version of the app."; }
    SECTION("is not there") { config.command[0] += "-missing"; }
    // The host starts the engine twice, and each start makes the log anew. So it is read at each report: then the engine before is gone,
    // and the next one is not there yet. It gets another name first. So a log that is there is the one of the start before the report, and
    // a start that could not write one is not mistaken for one that said nothing. Not removed: on Windows a removed file can keep its
    // name for as long as another program, such as a virus scanner, has it open, and then the next start could not write its log.
    std::string logs, unread;
    bool        was_started = false; // a start follows each report "Starting"
    const auto  on_status   = [&, seen = fixture.callback()](const EngineStatus &status) {
        if (status.state != EngineStatus::Running) {
            std::lock_guard<std::mutex> lock(fixture.mutex);
            if (was_started) {
                const fs::path moved = fixture.log.string() + "." + std::to_string(fixture.moved_logs.size() + 1);
                fixture.moved_logs.push_back(moved);
                boost::system::error_code error;
                if (!done_in_time([&] { fs::rename(fixture.log, moved, error); return !error; }))
                    unread += "The log of a start is not there, or cannot be moved away: " + error.message() + ". ";
                else if (!done_in_time([&] {
                             std::ifstream     log(moved.string());
                             std::stringstream text;
                             text << log.rdbuf();
                             logs += text.str();
                             return log.is_open();
                         }))
                    unread += "The log of a start cannot be read. ";
            }
            was_started = status.state == EngineStatus::Starting;
        }
        seen(status);
    };
    int               reported = 0;
    const auto        ask      = [&](milliseconds limit, int attempt) {
        EngineConfig own  = config;
        own.start_timeout = limit;
        if (goes_wrong(attempt) && !too_early.empty())
            own.command[1] = "silent";
        EngineHost host(own, on_status);
        host.start();
        const EngineStatus failed = fixture.wait(EngineStatus::Failed, ++reported);
        CHECK_FALSE(failed.message.empty());
        return failed.message;
    };
    const std::string message = too_early.empty() ? ask(config.start_timeout, 1) : ask_in_time(config.start_timeout, too_early, ask);
    if (!expected.empty())
        CHECK(message == expected);
    std::lock_guard<std::mutex> lock(fixture.mutex);
    CHECK(unread == ""); // else the next check would not have seen everything
    CHECK(logs.find("got the token") == std::string::npos);
    int starts = 0;
    for (size_t at = logs.find("stub engine started"); at != std::string::npos; at = logs.find("stub engine started", at + 1))
        ++starts;
    CHECK(starts >= at_least);
}

TEST_CASE("The first line may come in pieces", "[engine]")
{
    Fixture    fixture;
    EngineHost host(fixture.config("two-pieces"), fixture.callback());
    host.start();
    CHECK(fixture.wait(EngineStatus::Running).data_folder == "/stub/data");
    std::lock_guard<std::mutex> lock(fixture.mutex);
    CHECK(fixture.seen.size() == 2); // started once
}

TEST_CASE("An engine that cannot prove itself yet still works", "[engine]")
{
    Fixture    fixture;
    EngineHost host(fixture.config("old"), fixture.callback());
    host.start();
    CHECK(fixture.wait(EngineStatus::Running).data_folder.empty());
}

TEST_CASE("A closed output does not keep the processor busy", "[engine]")
{
    std::string error;
    Fixture     fixture;
    auto        child = ChildProcess::start({ ONSLICER_STUB_ENGINE, "closed" }, fixture.log, error);
    REQUIRE(child);
    CHECK(child->kill_wait == milliseconds(2000)); // its own value, for what ends before the engine host has set one
    REQUIRE(child->write_line(random_token()));
    std::string line;
    const auto  end = std::chrono::steady_clock::now() + milliseconds(5000);
    while (child->can_read_line() && std::chrono::steady_clock::now() < end)
        CHECK_FALSE(child->read_line(line, milliseconds(100)));
    CHECK_FALSE(child->can_read_line());
    CHECK(child->running());
}

TEST_CASE("The proof is the one of the contract", "[engine]")
{
    CHECK(engine_proof(std::string(64, 'a'), std::string(64, '0')) == "2539ae8a14bf0e20b297afe87d8270433dde47ab279dd9c3349d476b632d1f3d");
}

TEST_CASE("An engine that will not leave is killed", "[engine]")
{
    Fixture      fixture;
    EngineConfig config = fixture.config("ignore-eof");
    config.stop_grace   = milliseconds(200);
    config.kill_wait    = std::chrono::seconds(20); // stop() returns as soon as the engine is gone
    EngineHost host(config, fixture.callback());
    host.start();
    const EngineStatus running = fixture.wait(EngineStatus::Running);
    host.stop();
    CHECK(get(running, "/api/health", running.token) == 0);
}

TEST_CASE("Unexpected output does not block the engine", "[engine]")
{
    Fixture    fixture;
    EngineHost host(fixture.config("chatty"), fixture.callback());
    host.start();
    const EngineStatus running = fixture.wait(EngineStatus::Running);
    int                answer  = 0;
    for (int i = 0; i < 200 && answer != 200; ++i) {
        answer = get(running, "/chat-done", running.token);
        std::this_thread::sleep_for(milliseconds(25));
    }
    CHECK(answer == 200);
}

TEST_CASE("The log names each stage of stopping", "[engine]")
{
    const bool               stubborn = GENERATE(false, true);
    Fixture                  fixture;
    std::mutex               mutex;
    std::vector<std::string> lines;
    EngineConfig             config = fixture.config(stubborn ? "ignore-eof" : "serve");
    config.stop_grace = stubborn ? milliseconds(200) : milliseconds(20000); // the other one leaves by itself, as soon as it can
    config.kill_wait  = std::chrono::seconds(20);
    config.log = [&](const std::string &text) {
        std::lock_guard<std::mutex> lock(mutex);
        lines.push_back(text);
    };
    EngineHost host(config, fixture.callback());
    host.start();
    fixture.wait(EngineStatus::Running);
    host.stop();
    host.stop(); // nothing more to do, nothing more to say
    if (stubborn)
        CHECK(lines == std::vector<std::string>{ "engine: asked to stop", "engine: input closed", "engine: did not exit in time, killing it", "engine: killed", "engine: its thread has ended" });
    else
        CHECK(lines == std::vector<std::string>{ "engine: asked to stop", "engine: input closed", "engine: exited", "engine: its thread has ended" });
}

TEST_CASE("Stopping while the engine starts", "[engine]")
{
    Fixture      fixture;
    EngineConfig config  = fixture.config("silent");
    config.start_timeout = std::chrono::seconds(60);
    EngineHost   host(config, fixture.callback());
    host.start();
    const auto before = std::chrono::steady_clock::now();
    host.stop();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(10)); // it did not wait for the whole time to start
    std::lock_guard<std::mutex> lock(fixture.mutex);
    for (const EngineStatus &status : fixture.seen)
        CHECK(status.state == EngineStatus::Starting);
}

#ifndef _WIN32
TEST_CASE("The engine ends when the app is killed, even with another child of the app alive", "[engine]")
{
    Fixture fixture;
    int     report[2];
    REQUIRE(::pipe(report) == 0);
    const pid_t app = ::fork();
    REQUIRE(app >= 0);
    if (app == 0) {
        std::string error, line;
        auto        engine = ChildProcess::start({ ONSLICER_STUB_ENGINE, "serve" }, fixture.log, error);
        long        id     = -1;
        if (engine && engine->write_line(random_token()) && engine->read_line(line, milliseconds(5000)))
            id = engine->id();
        // Started after the engine: must not hold on to the engine's stdin.
        const pid_t other = ::fork();
        if (other == 0) {
            ::execl("/bin/sleep", "sleep", "10", static_cast<char *>(nullptr));
            ::_exit(1);
        }
        ::usleep(300 * 1000);
        const ssize_t count = ::write(report[1], &id, sizeof(id));
        (void) count;
        ::raise(SIGKILL);
    }
    long engine = -1;
    REQUIRE(::read(report[0], &engine, sizeof(engine)) == ssize_t(sizeof(engine)));
    ::waitpid(app, nullptr, 0);
    REQUIRE(engine > 0);
    bool gone = false;
    for (int i = 0; i < 100 && !gone; ++i) {
        gone = ::kill(pid_t(engine), 0) != 0;
        ::usleep(50 * 1000);
    }
    CHECK(gone);
    ::close(report[0]);
    ::close(report[1]);
}
#endif

#ifndef _WIN32
TEST_CASE("The engine goes on when the app has no free file number", "[engine]")
{
    Fixture    fixture;
    EngineHost host(fixture.config("ok"), fixture.callback());
    host.start();
    const EngineStatus status = fixture.wait(EngineStatus::Running);
    REQUIRE(get(status, "/api/health", status.token) == 200);

    rlimit before;
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &before) == 0);
    rlimit none = before;
    none.rlim_cur = 0; // what is open stays open
    REQUIRE(::setrlimit(RLIMIT_NOFILE, &none) == 0);
    int  code = -1;
    bool threw = false;
    try {
        code = get(status, "/api/health", status.token);
    } catch (const std::exception &) {
        threw = true;
    }
    host.set_project("/tmp/p.3mf", false, true, {}); // its thread sends this now
    std::this_thread::sleep_for(milliseconds(300));
    const bool restored = ::setrlimit(RLIMIT_NOFILE, &before) == 0;
    REQUIRE(restored);
    CHECK_FALSE(threw);
    CHECK(code == 0);
    CHECK(host.status().state == EngineStatus::Running);
    CHECK(get(status, "/api/health", status.token) == 200);
}

TEST_CASE("Requests that cannot be made fill no log", "[engine]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-log-%%%%%%%%");
    open_plain_log(folder);
    EngineStatus nobody;
    nobody.port     = 1;
    const auto lines = [&folder] {
        std::ifstream file((folder / "onslicer-app.log").string());
        int           count = 0;
        for (std::string line; std::getline(file, line);)
            count += line.find("no request to the engine") != std::string::npos;
        return count;
    };
    const auto without_numbers = [&nobody](int requests) {
        rlimit before;
        REQUIRE(::getrlimit(RLIMIT_NOFILE, &before) == 0);
        rlimit none   = before;
        none.rlim_cur = 0;
        REQUIRE(::setrlimit(RLIMIT_NOFILE, &none) == 0);
        for (int i = 0; i < requests; ++i)
            get(nobody, "/", {});
        const bool restored = ::setrlimit(RLIMIT_NOFILE, &before) == 0;
        REQUIRE(restored);
    };
    get(nobody, "/", {}); // whatever an earlier test was told
    without_numbers(3);
    CHECK(lines() == 1);
    get(nobody, "/", {}); // could be made, although nobody answers
    without_numbers(2);
    CHECK(lines() == 2);
    open_plain_log(fs::temp_directory_path() / "onslicer-log-end"); // see test_plain_log.cpp
    boost::system::error_code ec;
    fs::remove_all(folder, ec);
}
#endif

TEST_CASE("A thread that cannot be started is reported, and the next try works", "[engine]")
{
    Fixture      fixture;
    EngineConfig config = fixture.config("ok");
    int          tries  = 0;
    config.make_thread  = [&tries](const std::function<void()> &work) {
        if (++tries == 1)
            throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
        return std::thread(work);
    };
    EngineHost host(config, fixture.callback());
    host.start();
    CHECK(host.status().state == EngineStatus::Failed);
    CHECK(fixture.wait(EngineStatus::Failed).message == "It could not be started because of a problem in the app.");
    host.start(); // "Try again"
    CHECK(tries == 2);
    fixture.wait(EngineStatus::Running);
    host.stop();
}

TEST_CASE("A problem in the thread of the engine is reported and does not end the program", "[engine]")
{
    Fixture           fixture;
    EngineConfig      config = fixture.config("ok");
    std::atomic<bool> broken{ true };
    EngineHost        host(config, [&, seen = fixture.callback()](const EngineStatus &status) {
        seen(status);
        if (broken && status.state != EngineStatus::Starting)
            throw std::runtime_error("made up"); // also when it is told that the engine failed
    });
    host.start();
    const EngineStatus running = fixture.wait(EngineStatus::Running);
    CHECK(fixture.wait(EngineStatus::Failed).message == "It stopped because of a problem in the app.");
    CHECK(host.status().state == EngineStatus::Failed);
    CHECK(get(running, "/api/health", running.token) == 0); // the engine is gone too

    broken = false;
    host.start(); // "Try again"
    fixture.wait(EngineStatus::Running, 2);
    host.stop();
}
