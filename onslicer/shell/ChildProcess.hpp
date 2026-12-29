#ifndef ONSLICER_CHILD_PROCESS_HPP
#define ONSLICER_CHILD_PROCESS_HPP

// A hidden helper program with a pipe to its stdin and from its stdout, and its stderr in a file.
//
// It cannot outlive this program: the helper ends when its stdin ends, and the system closes that pipe even when
// this program crashes. No other child process inherits the pipe. On Windows the helper is also in a job that
// ends with this program.

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace Onslicer {

class ChildProcess
{
public:
    // command[0] is a path. Returns null and sets error when the program cannot be started.
    static std::unique_ptr<ChildProcess> start(const std::vector<std::string> &command, const boost::filesystem::path &log_file, std::string &error);
    virtual ~ChildProcess() = default; // stops the program at once

    virtual bool write_line(const std::string &line) = 0;
    // False when the time is up or the program closed its stdout.
    virtual bool read_line(std::string &line, std::chrono::milliseconds timeout) = 0;
    // False once read_line() cannot succeed any more: the program closed its stdout, or wrote too much without a line end.
    virtual bool can_read_line() const = 0;
    // After the first line it also throws away further output, so that the program never blocks on a full pipe.
    virtual bool running() = 0;
    // Ends stdin, waits for the program to exit, and kills it when the time is up.
    virtual void stop(std::chrono::milliseconds grace) = 0;
    virtual long id() const = 0;

    // Gets one line for each stage of stop(), so that a log shows what took long.
    std::function<void(const std::string &)> on_stage;
    // So long stop() waits for the end of a program that it has killed.
    std::chrono::milliseconds kill_wait{ 2000 };

protected:
    void stage(const std::string &text) const
    {
        if (on_stage)
            on_stage(text);
    }
};

} // namespace Onslicer

#endif
