#ifndef ONSLICER_ENGINE_HOST_HPP
#define ONSLICER_ENGINE_HOST_HPP

// Runs the Onshape engine as a hidden helper program: starts it, waits until it answers, starts it again once when
// it dies, and stops it. The contract with the engine is onslicer/bridge/protocol.json.

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace Onslicer {

struct EngineConfig
{
    std::vector<std::string>  command; // program and its arguments
    boost::filesystem::path   log_file;
    std::chrono::milliseconds start_timeout{ 15000 };
    std::chrono::milliseconds stop_grace{ 3000 };
    std::chrono::milliseconds poll{ 500 };
    // After running this long the engine may be started again once more.
    std::chrono::milliseconds stable_after{ 5 * 60 * 1000 };
};

struct EngineStatus
{
    enum State { Stopped, Starting, Running, Failed } state = Stopped;
    unsigned short port = 0;
    std::string    token;
    std::string    message; // why it failed

    std::string page_url() const { return "http://127.0.0.1:" + std::to_string(port) + "/?embedded=1#token=" + token; }
};

class EngineHost
{
public:
    using Callback = std::function<void(const EngineStatus &)>;

    // on_change is called from another thread, and not any more once stop() has returned.
    EngineHost(EngineConfig config, Callback on_change);
    ~EngineHost();

    void         start(); // does nothing while the engine runs or starts
    void         stop();  // returns when the engine has exited
    EngineStatus status() const;

private:
    void run();
    bool run_once(std::string &problem, bool &was_stable);
    void set(EngineStatus status);
    bool wait_stop(std::chrono::milliseconds time);

    const EngineConfig      m_config;
    const Callback          m_on_change;
    mutable std::mutex      m_mutex;
    std::condition_variable m_wake;
    EngineStatus            m_status;
    bool                    m_stop = false;
    std::thread             m_thread;
};

// 32 random bytes as hex.
std::string random_token();

} // namespace Onslicer

#endif
