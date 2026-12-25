#include "Process.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#else
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#endif
#endif

namespace Slic3r { namespace Onslicer {

void sleep_seconds(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }

void ChildProcess::swap(ChildProcess &other) noexcept
{
    std::swap(m_pid, other.m_pid);
    std::swap(m_handle, other.m_handle);
    std::swap(m_exit_code, other.m_exit_code);
}

std::optional<int> ChildProcess::wait(double seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (true) {
        if (const std::optional<int> code = poll())
            return code;
        if (std::chrono::steady_clock::now() >= end)
            return std::nullopt;
        sleep_seconds(0.05);
    }
}

#ifdef _WIN32

std::wstring widen_utf8(const std::string &text)
{
    const int    n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n);
    return out;
}

std::string narrow_utf8(const std::wstring &text)
{
    const int   n = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

namespace {

// The quoting that CommandLineToArgvW() and the C runtime undo.
std::wstring quoted(const std::wstring &argument)
{
    std::wstring out     = L"\"";
    size_t       slashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'"')
            out.append(slashes + 1, L'\\');
        slashes = c == L'\\' ? slashes + 1 : 0;
        out += c;
    }
    out.append(slashes, L'\\');
    return out + L"\"";
}

std::wstring program_of(DWORD pid)
{
    std::wstring path(32768, L'\0');
    DWORD        size    = DWORD(path.size());
    HANDLE       process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    const bool   ok      = process && QueryFullProcessImageNameW(process, 0, path.data(), &size);
    if (process) CloseHandle(process);
    path.resize(ok ? size : 0);
    return path;
}

} // namespace

ChildProcess::~ChildProcess()
{
    if (m_handle) CloseHandle(m_handle);
}

bool ChildProcess::start(const std::vector<std::string> &argv, std::string &error, const std::string &folder, bool hidden)
{
    std::wstring line;
    for (const std::string &argument : argv)
        line += (line.empty() ? L"" : L" ") + quoted(widen_utf8(argument));
    const std::wstring  program = widen_utf8(argv.front()), in = widen_utf8(folder);
    STARTUPINFOW        startup{};
    PROCESS_INFORMATION process{};
    startup.cb = sizeof(startup);
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, hidden ? CREATE_NO_WINDOW : 0, nullptr, folder.empty() ? nullptr : in.c_str(), &startup, &process)) {
        error = "CreateProcess failed with error " + std::to_string(GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    ChildProcess started;
    started.m_pid    = long(process.dwProcessId);
    started.m_handle = process.hProcess;
    swap(started);
    return true;
}

std::optional<int> ChildProcess::poll()
{
    DWORD code = 0;
    if (!m_exit_code && m_handle && WaitForSingleObject(m_handle, 0) == WAIT_OBJECT_0 && GetExitCodeProcess(m_handle, &code))
        m_exit_code = int(code);
    return m_exit_code;
}

void ChildProcess::kill()
{
    if (m_handle && !poll()) TerminateProcess(m_handle, 1);
}

bool process_is_running(long pid)
{
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;
    const bool running = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    CloseHandle(process);
    return running;
}

template<class Matches> static std::vector<long> other_processes(Matches &&matches)
{
    std::vector<long> out;
    HANDLE            snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W   entry{};
    entry.dwSize = sizeof(entry);
    if (snapshot == INVALID_HANDLE_VALUE)
        return out;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry))
        if (entry.th32ProcessID != GetCurrentProcessId() && matches(program_of(entry.th32ProcessID)))
            out.push_back(long(entry.th32ProcessID));
    CloseHandle(snapshot);
    return out;
}

std::vector<long> other_processes_of(const std::string &program)
{
    return other_processes([path = widen_utf8(program)](const std::wstring &other) { return _wcsicmp(other.c_str(), path.c_str()) == 0; });
}

std::vector<long> processes_in(const std::string &folder)
{
    return other_processes([path = widen_utf8(folder) + L"\\"](const std::wstring &other) { return _wcsnicmp(other.c_str(), path.c_str(), path.size()) == 0; });
}

std::string this_program() { return narrow_utf8(program_of(GetCurrentProcessId())); }
long        this_process() { return long(GetCurrentProcessId()); }

std::vector<std::string> this_arguments()
{
    std::vector<std::string> out;
    int                      argc = 0;
    wchar_t                **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) out.push_back(narrow_utf8(argv[i]));
    LocalFree(argv);
    return out;
}

#else // _WIN32

ChildProcess::~ChildProcess() { poll(); }

// Between fork() and execv() only functions that are safe there.
bool ChildProcess::start(const std::vector<std::string> &argv, std::string &error, const std::string &folder, bool /*hidden*/)
{
    std::vector<char *> args;
    for (const std::string &argument : argv)
        args.push_back(const_cast<char *>(argument.c_str()));
    args.push_back(nullptr);
    int report[2];
    if (pipe(report) != 0) {
        error = std::strerror(errno);
        return false;
    }
    const int   open_max = int(std::min(sysconf(_SC_OPEN_MAX), 4096L));
    const pid_t pid      = fork();
    if (pid == 0) {
        for (int fd = 3; fd < open_max; ++fd)
            if (fd != report[1]) close(fd);
        // Closed by a successful execv(), which is what the parent waits for.
        if (fcntl(report[1], F_SETFD, FD_CLOEXEC) == 0 && (folder.empty() || chdir(folder.c_str()) == 0))
            execv(args[0], args.data());
        const int     failed = errno;
        const ssize_t n      = write(report[1], &failed, sizeof(failed));
        _exit(n > 0 ? 127 : 126);
    }
    close(report[1]);
    int       failed = pid < 0 ? errno : 0;
    ssize_t   n      = 0;
    while (pid > 0 && (n = read(report[0], &failed, sizeof(failed))) < 0 && errno == EINTR) {}
    close(report[0]);
    if (pid > 0 && failed != 0) waitpid(pid, nullptr, 0);
    if (pid < 0 || failed != 0) {
        error = std::strerror(failed);
        return false;
    }
    ChildProcess started;
    started.m_pid = pid;
    swap(started);
    return true;
}

std::optional<int> ChildProcess::poll()
{
    int status = 0;
    if (!m_exit_code && m_pid > 0 && waitpid(pid_t(m_pid), &status, WNOHANG) == pid_t(m_pid))
        m_exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    return m_exit_code;
}

void ChildProcess::kill()
{
    if (m_pid > 0 && !poll()) ::kill(pid_t(m_pid), SIGKILL);
}

bool process_is_running(long pid) { return ::kill(pid_t(pid), 0) == 0 || errno == EPERM; }
long this_process() { return getpid(); }

#ifdef __APPLE__

std::string this_program()
{
    char     path[PATH_MAX], real[PATH_MAX];
    uint32_t size = sizeof(path);
    return _NSGetExecutablePath(path, &size) == 0 ? std::string(realpath(path, real) ? real : path) : std::string();
}

std::vector<std::string> this_arguments() { return { *_NSGetArgv() + 1, *_NSGetArgv() + *_NSGetArgc() }; }

template<class Matches> static std::vector<long> other_processes(Matches &&matches)
{
    std::vector<long>  out;
    std::vector<pid_t> pids(size_t(std::max(proc_listallpids(nullptr, 0), 0)) + 256);
    pids.resize(size_t(std::max(proc_listallpids(pids.data(), int(pids.size() * sizeof(pid_t))), 0)));
    char path[PROC_PIDPATHINFO_MAXSIZE];
    for (const pid_t pid : pids)
        if (pid != getpid() && proc_pidpath(pid, path, sizeof(path)) > 0 && matches(std::string(path)))
            out.push_back(pid);
    return out;
}

std::vector<long> other_processes_of(const std::string &program)
{
    return other_processes([&](const std::string &other) { return other == program; });
}

std::vector<long> processes_in(const std::string &folder)
{
    return other_processes([path = folder + "/"](const std::string &other) { return other.rfind(path, 0) == 0; });
}

#else

std::string this_program()
{
    char real[PATH_MAX];
    return realpath("/proc/self/exe", real) ? std::string(real) : std::string();
}

std::vector<long> other_processes_of(const std::string &) { return {}; }
std::vector<long> processes_in(const std::string &) { return {}; }

std::vector<std::string> this_arguments()
{
    std::ifstream            in("/proc/self/cmdline", std::ios::binary);
    std::vector<std::string> out;
    for (std::string argument; std::getline(in, argument, '\0');) out.push_back(argument);
    if (!out.empty()) out.erase(out.begin());
    return out;
}

#endif // __APPLE__
#endif // _WIN32

}} // namespace Slic3r::Onslicer
