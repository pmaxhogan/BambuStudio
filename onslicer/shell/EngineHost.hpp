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

#include "Bridge.hpp"

#include <boost/filesystem/path.hpp>

namespace Onslicer {

struct EngineConfig
{
    std::vector<std::string>  command; // program and its arguments
    boost::filesystem::path   log_file;
    std::chrono::milliseconds start_timeout{ 15000 };
    std::chrono::milliseconds stop_grace{ 1500 };
    std::chrono::milliseconds kill_wait{ 2000 }; // see ChildProcess
    // A program that ends closes its output a moment before. When it is gone within this time, it counts as one that stopped.
    // Counted in waits of 10 ms, not by the clock: when the computer stalls, the program gets as many looks as always.
    std::chrono::milliseconds end_wait{ 200 };
    std::chrono::milliseconds poll{ 500 };
    // After running this long the engine may be started again once more.
    std::chrono::milliseconds stable_after{ 5 * 60 * 1000 };
    std::chrono::milliseconds count_every{ 1000 };
    std::function<void(const std::string &)> log; // one line for each stage of stopping; called from both threads
    std::function<std::thread(const std::function<void()> &work)> make_thread; // for tests; empty: a normal one
};

struct EngineStatus
{
    enum State { Stopped, Starting, Running, Failed } state = Stopped;
    unsigned short port = 0;
    std::string    token;
    std::string    data_folder; // where it writes files for the app; empty when it did not say
    std::string    message; // why it failed

    std::string page_url() const { return "http://127.0.0.1:" + std::to_string(port) + "/?embedded=1#token=" + token; }
};

class EngineHost
{
public:
    using Callback      = std::function<void(const EngineStatus &)>;
    using CountCallback = std::function<void(const UpdateCount &)>;

    // The callbacks come from another thread, and not any more once stop() has returned. Only Failed can come from within
    // start(), when there can be no other thread. on_count: the engine told how many
    // linked parts have a newer version; it is asked every count_every, and this comes when the answer is another one than
    // before. Never called with an engine that cannot tell.
    EngineHost(EngineConfig config, Callback on_change, CountCallback on_count = {});
    ~EngineHost();

    void         start(); // does nothing while the engine runs or starts
    void         stop();  // returns when the engine has exited
    EngineStatus status() const;
    // The project that is open in the app; an empty path is one without a file. active: the app is in front. Does not wait
    // for the engine, and does nothing when it is the same as last time.
    // links: from current_links(). Empty: the engine keeps what it knows.
    void set_project(const std::string &path, bool dirty, bool active, const std::string &links);

private:
    void run();
    bool run_once(std::string &problem, bool &was_stable);
    void set(EngineStatus status);
    bool wait_stop(std::chrono::milliseconds time);
    bool wait_stop_or_project(std::chrono::milliseconds time); // ends also when there is news for the engine
    void send_project(const EngineStatus &status);
    void read_count(const EngineStatus &status);

    const EngineConfig      m_config;
    const Callback          m_on_change;
    const CountCallback     m_on_count;
    mutable std::mutex      m_mutex;
    std::condition_variable m_wake;
    EngineStatus            m_status;
    bool                    m_stop = false;
    std::string             m_project; // the message for the engine
    bool                    m_project_sent = true;
    bool                    m_hurry        = false; // m_project is another one than before
    std::string             m_last_count; // the last answer about newer parts, for m_thread only
    std::thread             m_thread;
};

// What an engine that got the token answers to a challenge: see "health" in onslicer/bridge/protocol.json.
std::string engine_proof(const std::string &token, const std::string &challenge);

// 32 random bytes as hex.
std::string random_token();

} // namespace Onslicer

#endif
