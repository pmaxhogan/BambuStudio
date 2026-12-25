#include "EngineHost.hpp"

#include <algorithm>
#include <random>

#include <nlohmann/json.hpp>

#include "ChildProcess.hpp"
#include "LocalHttp.hpp"

namespace Onslicer {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using json = nlohmann::json;

static const int PROTOCOL = 1;

std::string random_token()
{
    std::random_device source; // the system's generator on macOS, Windows and Linux
    std::string        token;
    for (int i = 0; i < 8; ++i) {
        std::uint32_t value = source();
        for (int digit = 0; digit < 8; ++digit, value >>= 4)
            token += "0123456789abcdef"[value & 15];
    }
    return token;
}

EngineHost::EngineHost(EngineConfig config, Callback on_change, CountCallback on_count)
    : m_config(std::move(config)), m_on_change(std::move(on_change)), m_on_count(std::move(on_count))
{}

EngineHost::~EngineHost() { stop(); }

void EngineHost::start()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_status.state == EngineStatus::Starting || m_status.state == EngineStatus::Running)
        return;
    std::thread old = std::move(m_thread);
    m_status        = {};
    m_status.state  = EngineStatus::Starting;
    m_stop          = false;
    lock.unlock();
    if (old.joinable())
        old.join(); // it has reported Failed or Stopped as its last action
    m_thread = std::thread([this] { run(); });
}

void EngineHost::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_status = {};
}

EngineStatus EngineHost::status() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void EngineHost::set_project(const std::string &path, bool dirty, bool active)
{
    const json                  message{ { "path", path.empty() ? json() : json(path) }, { "dirty", dirty }, { "active", active } };
    const std::string           text = message.dump(-1, ' ', false, json::error_handler_t::replace);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (text == m_project)
        return;
    m_project      = text;
    m_project_sent = false;
}

void EngineHost::send_project(const EngineStatus &status)
{
    std::string project;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_project_sent)
            return;
        project        = m_project;
        m_project_sent = true;
    }
    std::string reply;
    if (local_http(status.port, "POST", "/api/host/open-project", status.token, project, milliseconds(1000), reply) == 0) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_project_sent = false; // no answer: again next time
    }
}

void EngineHost::read_count(const EngineStatus &status)
{
    std::string reply;
    UpdateCount count;
    if (m_on_count && local_http(status.port, "GET", "/api/host/status", status.token, {}, milliseconds(1000), reply) == 200 &&
        reply != m_last_count && parse_update_count(reply, count) && !wait_stop(milliseconds(0))) {
        m_last_count = reply;
        m_on_count(count);
    }
}

void EngineHost::set(EngineStatus status)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop)
            return;
        m_status = status;
    }
    if (m_on_change)
        m_on_change(status);
}

bool EngineHost::wait_stop(milliseconds time)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_wake.wait_for(lock, time, [this] { return m_stop; });
}

void EngineHost::run()
{
    bool        may_restart = true;
    std::string problem;
    while (true) {
        EngineStatus starting;
        starting.state = EngineStatus::Starting;
        set(starting);
        bool was_stable = false;
        if (run_once(problem, was_stable))
            return; // stopped on request
        if (!may_restart && !was_stable)
            break;
        may_restart = was_stable;
    }
    EngineStatus failed;
    failed.state   = EngineStatus::Failed;
    failed.message = problem;
    set(failed);
}

// Returns true when the engine was stopped on request, false when it failed.
bool EngineHost::run_once(std::string &problem, bool &was_stable)
{
    auto child = ChildProcess::start(m_config.command, m_config.log_file, problem);
    if (!child)
        return wait_stop(milliseconds(0));

    EngineStatus status;
    status.token        = random_token();
    const auto deadline = Clock::now() + m_config.start_timeout;
    std::string line;
    bool        have_line = child->write_line(status.token);
    // In short steps, so that stop() does not wait for the whole time.
    while (have_line && !child->read_line(line, milliseconds(100))) {
        if (wait_stop(milliseconds(0))) {
            child->stop(m_config.stop_grace);
            return true;
        }
        have_line = Clock::now() < deadline && child->running();
    }
    if (!have_line) {
        problem = child->running() ? "The engine did not start in time." : "The engine stopped while starting.";
        return wait_stop(milliseconds(0));
    }

    const json hello = json::parse(line, nullptr, false);
    if (!hello.is_object() || !hello.contains("port") || !hello["port"].is_number_unsigned() || !hello.contains("protocol") || !hello["protocol"].is_number_integer()) {
        problem = "The engine sent an unexpected answer.";
        return wait_stop(milliseconds(0));
    }
    const auto port = hello["port"].get<unsigned long long>();
    if (hello["protocol"].get<long long>() != PROTOCOL || port == 0 || port > 65535) {
        problem = "The engine does not fit this version of the app.";
        return wait_stop(milliseconds(0));
    }
    status.port = static_cast<unsigned short>(port);

    std::string reply;
    while (local_http(status.port, "GET", "/api/health", status.token, {}, milliseconds(1000), reply) != 200) {
        if (wait_stop(milliseconds(50))) {
            child->stop(m_config.stop_grace);
            return true;
        }
        if (Clock::now() >= deadline || !child->running()) {
            problem = "The engine does not answer.";
            return false;
        }
    }

    status.state       = EngineStatus::Running;
    const auto started = Clock::now();
    set(status);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_project_sent = m_project.empty(); // a new engine does not know it
    }
    auto next_count = started;
    m_last_count.clear();
    while (!wait_stop(m_config.poll)) {
        if (!child->running()) {
            problem    = "The engine stopped.";
            was_stable = Clock::now() - started >= m_config.stable_after;
            return false;
        }
        send_project(status);
        if (Clock::now() >= next_count) {
            read_count(status);
            next_count = Clock::now() + m_config.count_every;
        }
    }
    child->stop(m_config.stop_grace);
    return true;
}

} // namespace Onslicer
