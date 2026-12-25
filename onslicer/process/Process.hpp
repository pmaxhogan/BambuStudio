#ifndef onslicer_process_Process_hpp_
#define onslicer_process_Process_hpp_

// Starting other programs without a shell. Used by the app and by the small update helper, so this needs nothing but
// the system. All strings are UTF-8.

#include <optional>
#include <string>
#include <vector>

namespace Slic3r { namespace Onslicer {

class ChildProcess
{
public:
    ChildProcess() = default;
    ChildProcess(ChildProcess &&other) noexcept { swap(other); }
    ChildProcess &operator=(ChildProcess &&other) noexcept { swap(other); return *this; }
    ~ChildProcess(); // the program keeps running

    // argv[0] is the full path of the program. `folder` is its working folder, by default the one of this process.
    // `hidden`: no console window on Windows. False with a reason when it did not start.
    bool start(const std::vector<std::string> &argv, std::string &error, const std::string &folder = {}, bool hidden = false);

    // The exit code, or nothing while it runs. A crash is a code other than 0.
    std::optional<int> poll();
    std::optional<int> wait(double seconds);
    void               kill();
    long               pid() const { return m_pid; }

private:
    void swap(ChildProcess &other) noexcept;

    long               m_pid{0};
    void              *m_handle{nullptr}; // Windows
    std::optional<int> m_exit_code;
};

// Is there a process with this id? One that has ended but was not collected yet by its parent counts as running.
bool process_is_running(long pid);

// Ids of the other processes that run the program at this path.
std::vector<long> other_processes_of(const std::string &program);
// The same for all programs below this folder.
std::vector<long> processes_in(const std::string &folder);

// Full path of the running program.
std::string this_program();
// Its arguments, without the program.
std::vector<std::string> this_arguments();
long        this_process();

void sleep_seconds(double seconds);

#ifdef _WIN32
std::wstring widen_utf8(const std::string &text);
std::string  narrow_utf8(const std::wstring &text);
#endif

}} // namespace Slic3r::Onslicer

#endif // onslicer_process_Process_hpp_
