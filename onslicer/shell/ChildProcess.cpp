#include "ChildProcess.hpp"

#include <algorithm>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <boost/nowide/convert.hpp>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace Onslicer {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// Takes the first line out of buffer.
static bool take_line(std::string &buffer, std::string &line)
{
    const size_t end = buffer.find('\n');
    if (end == std::string::npos)
        return false;
    line = buffer.substr(0, end);
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    buffer.erase(0, end + 1);
    return true;
}

static const size_t MAX_LINE = 64 * 1024;

#ifdef _WIN32

static void close_handle(HANDLE &handle)
{
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
        ::CloseHandle(handle);
    handle = nullptr;
}

// Quoting rules of CommandLineToArgvW.
static std::wstring quoted(const std::string &argument)
{
    const std::wstring text = boost::nowide::widen(argument);
    std::wstring       out  = L"\"";
    size_t             backslashes = 0;
    for (const wchar_t c : text) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        out.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        out += c;
    }
    out.append(backslashes * 2, L'\\');
    return out + L"\"";
}

class WindowsProcess : public ChildProcess
{
public:
    HANDLE      process = nullptr, job = nullptr, to_child = nullptr, from_child = nullptr;
    DWORD       pid = 0;
    bool        open = true, had_line = false;
    std::string buffer;

    ~WindowsProcess() override
    {
        stop(milliseconds(0));
        close_handle(process);
        close_handle(job);
        close_handle(from_child);
    }

    bool write_line(const std::string &line) override
    {
        const std::string text    = line + "\n";
        DWORD             written = 0;
        return to_child != nullptr && ::WriteFile(to_child, text.data(), DWORD(text.size()), &written, nullptr) && written == text.size();
    }

    // Reads what is there. False when the pipe is closed.
    bool read_available()
    {
        DWORD available = 0;
        while (::PeekNamedPipe(from_child, nullptr, 0, nullptr, &available, nullptr)) {
            if (available == 0)
                return true;
            char  chunk[4096];
            DWORD got = 0;
            if (!::ReadFile(from_child, chunk, std::min<DWORD>(available, sizeof(chunk)), &got, nullptr) || got == 0)
                return false;
            buffer.append(chunk, got);
            if (buffer.size() > MAX_LINE) // the program may write faster than this reads
                return true;
        }
        return false;
    }

    bool read_line(std::string &line, milliseconds timeout) override
    {
        const auto deadline = Clock::now() + timeout;
        while (true) {
            open = read_available() && open;
            if (take_line(buffer, line))
                return had_line = true;
            if (!open || buffer.size() > MAX_LINE || Clock::now() >= deadline)
                return false;
            ::Sleep(10);
        }
    }

    bool can_read_line() const override { return open && buffer.size() <= MAX_LINE; }

    bool running() override
    {
        if (had_line) {
            read_available();
            buffer.clear();
        }
        return ::WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    }

    void stop(milliseconds grace) override
    {
        if (to_child == nullptr)
            return; // it was stopped before
        close_handle(to_child);
        if (process == nullptr)
            return;
        stage("engine: input closed");
        if (::WaitForSingleObject(process, DWORD(grace.count())) != WAIT_TIMEOUT) {
            stage("engine: exited");
            return;
        }
        stage("engine: did not exit in time, killing it");
        ::TerminateJobObject(job, 1);
        stage(::WaitForSingleObject(process, DWORD(kill_wait.count())) == WAIT_TIMEOUT ? "engine: still there" : "engine: killed");
    }

    long id() const override { return long(pid); }
};

std::unique_ptr<ChildProcess> ChildProcess::start(const std::vector<std::string> &command, const boost::filesystem::path &log_file, std::string &error)
{
    auto                child   = std::make_unique<WindowsProcess>();
    SECURITY_ATTRIBUTES inherit = { sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
    HANDLE              child_in = nullptr, child_out = nullptr;
    HANDLE              child_err = ::CreateFileW(log_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (child_err == INVALID_HANDLE_VALUE)
        child_err = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);

    bool ok = ::CreatePipe(&child_in, &child->to_child, &inherit, 0) && ::CreatePipe(&child->from_child, &child_out, &inherit, 0) &&
              ::SetHandleInformation(child->to_child, HANDLE_FLAG_INHERIT, 0) && ::SetHandleInformation(child->from_child, HANDLE_FLAG_INHERIT, 0);

    // The job ends the helper when the last handle to it is closed, so also when this program crashes.
    child->job = ::CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags     = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    ok = ok && child->job != nullptr && ::SetInformationJobObject(child->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    // Only these three handles are inherited, whatever else is open in this program.
    HANDLE            handles[3] = { child_in, child_out, child_err };
    SIZE_T            list_size  = 0;
    std::vector<char> list_memory;
    STARTUPINFOEXW    startup = {};
    startup.StartupInfo.cb         = sizeof(startup);
    startup.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput  = child_in;
    startup.StartupInfo.hStdOutput = child_out;
    startup.StartupInfo.hStdError  = child_err;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &list_size);
    list_memory.resize(list_size);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list_memory.data());
    const bool list_ready   = ok && ::InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &list_size);
    ok = list_ready && ::UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr);

    std::wstring line;
    for (const std::string &argument : command)
        line += (line.empty() ? L"" : L" ") + quoted(argument);
    PROCESS_INFORMATION info = {};
    ok = ok && ::CreateProcessW(boost::nowide::widen(command.front()).c_str(), &line[0], nullptr, nullptr, TRUE,
                                CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info);
    const DWORD code = ::GetLastError();
    if (ok) {
        child->process = info.hProcess;
        child->pid     = info.dwProcessId;
        if (!::AssignProcessToJobObject(child->job, info.hProcess)) {
            ::TerminateProcess(info.hProcess, 1);
            ok = false;
        } else
            ::ResumeThread(info.hThread);
        ::CloseHandle(info.hThread);
    }
    if (list_ready)
        ::DeleteProcThreadAttributeList(startup.lpAttributeList);
    close_handle(child_in);
    close_handle(child_out);
    close_handle(child_err);
    if (!ok) {
        error = "cannot start the program (Windows error " + std::to_string(code) + ")";
        return nullptr;
    }
    return child;
}

#else

static void close_fd(int &fd)
{
    if (fd >= 0)
        ::close(fd);
    fd = -1;
}

class PosixProcess : public ChildProcess
{
public:
    pid_t       pid = -1;
    int         to_child = -1, from_child = -1;
    bool        exited = false, open = true, had_line = false;
    std::string buffer;

    ~PosixProcess() override
    {
        stop(milliseconds(0));
        close_fd(from_child);
    }

    bool write_line(const std::string &line) override
    {
        // Writing to a program that has died must fail, not end this program.
        sigset_t pipe_signal, before;
        sigemptyset(&pipe_signal);
        sigaddset(&pipe_signal, SIGPIPE);
        ::pthread_sigmask(SIG_BLOCK, &pipe_signal, &before);
        const std::string text = line + "\n";
        size_t            done = 0;
        bool              broken = false;
        while (to_child >= 0 && done < text.size()) {
            const ssize_t count = ::write(to_child, text.data() + done, text.size() - done);
            if (count > 0)
                done += size_t(count);
            else if (errno != EINTR) {
                broken = errno == EPIPE;
                break;
            }
        }
        if (broken) {
            sigset_t pending;
            int      signal = 0;
            if (::sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE))
                ::sigwait(&pipe_signal, &signal);
        }
        ::pthread_sigmask(SIG_SETMASK, &before, nullptr);
        return done == text.size();
    }

    // Waits up to timeout and reads what is there. False when the pipe is closed.
    bool read_available(int timeout_ms)
    {
        pollfd wait = { from_child, POLLIN, 0 };
        if (from_child < 0)
            return false;
        while (::poll(&wait, 1, timeout_ms) > 0) {
            char          chunk[4096];
            const ssize_t got = ::read(from_child, chunk, sizeof(chunk));
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0)
                return false;
            buffer.append(chunk, size_t(got));
            if (buffer.size() > MAX_LINE)
                return true;
            timeout_ms = 0;
        }
        return true;
    }

    bool read_line(std::string &line, milliseconds timeout) override
    {
        const auto deadline = Clock::now() + timeout;
        while (true) {
            const auto left = std::chrono::duration_cast<milliseconds>(deadline - Clock::now()).count();
            open = read_available(int(std::max<long long>(0, left))) && open;
            if (take_line(buffer, line))
                return had_line = true;
            if (!open || buffer.size() > MAX_LINE || Clock::now() >= deadline)
                return false;
        }
    }

    bool can_read_line() const override { return open && buffer.size() <= MAX_LINE; }

    bool running() override
    {
        if (had_line) {
            if (!read_available(0))
                close_fd(from_child);
            buffer.clear();
        }
        return !has_exited();
    }

    bool has_exited()
    {
        if (!exited) {
            const pid_t result = ::waitpid(pid, nullptr, WNOHANG);
            exited             = result == pid || (result < 0 && errno == ECHILD);
        }
        return exited;
    }

    bool wait_exit(milliseconds timeout)
    {
        const auto deadline = Clock::now() + timeout;
        while (!has_exited()) {
            if (Clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(milliseconds(10));
        }
        return true;
    }

    void stop(milliseconds grace) override
    {
        if (to_child < 0)
            return; // it was stopped before
        close_fd(to_child);
        if (pid < 0)
            return;
        stage("engine: input closed");
        if (wait_exit(grace)) {
            stage("engine: exited");
            return;
        }
        stage("engine: did not exit in time, killing it");
        // The process has not been waited for, so its id cannot belong to another program.
        ::kill(pid, SIGKILL);
        stage(wait_exit(kill_wait) ? "engine: killed" : "engine: still there");
    }

    long id() const override { return long(pid); }
};

// Both ends are closed in every other program that is started from here.
static bool private_pipe(int ends[2])
{
    if (::pipe(ends) != 0)
        return false;
    ::fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(ends[1], F_SETFD, FD_CLOEXEC);
    return true;
}

std::unique_ptr<ChildProcess> ChildProcess::start(const std::vector<std::string> &command, const boost::filesystem::path &log_file, std::string &error)
{
    int in[2] = { -1, -1 }, out[2] = { -1, -1 };
    if (!private_pipe(in) || !private_pipe(out)) {
        error = std::strerror(errno);
        for (int *fd : { &in[0], &in[1], &out[0], &out[1] })
            close_fd(*fd);
        return nullptr;
    }
    int log = ::open(log_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (log < 0)
        log = ::open("/dev/null", O_WRONLY | O_CLOEXEC);

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t          attributes;
    ::posix_spawn_file_actions_init(&actions);
    ::posix_spawnattr_init(&attributes);
    ::posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
    ::posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
    ::posix_spawn_file_actions_adddup2(&actions, log, STDERR_FILENO);
    sigset_t none, defaults;
    sigemptyset(&none);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    ::posix_spawnattr_setsigmask(&attributes, &none);
    ::posix_spawnattr_setsigdefault(&attributes, &defaults);
    short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    ::posix_spawnattr_setflags(&attributes, flags);

    std::vector<char *> arguments;
    for (const std::string &argument : command)
        arguments.push_back(const_cast<char *>(argument.c_str()));
    arguments.push_back(nullptr);
    pid_t     pid    = -1;
    const int result = ::posix_spawn(&pid, command.front().c_str(), &actions, &attributes, arguments.data(), environ);
    ::posix_spawn_file_actions_destroy(&actions);
    ::posix_spawnattr_destroy(&attributes);
    close_fd(in[0]);
    close_fd(out[1]);
    close_fd(log);
    if (result != 0) {
        error = std::strerror(result);
        close_fd(in[1]);
        close_fd(out[0]);
        return nullptr;
    }
    auto child        = std::make_unique<PosixProcess>();
    child->pid        = pid;
    child->to_child   = in[1];
    child->from_child = out[0];
    return child;
}

#endif

} // namespace Onslicer
