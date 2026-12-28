#ifndef onslicer_update_stand_ins_hpp_
#define onslicer_update_stand_ins_hpp_

// For each test that starts a program. The rule: no file of a program is moved or removed before the program has run its
// first line and has ended, and every wait has a limit. The system may look at the file of a new program before it runs.
//
// TempFolder (test_utils.hpp) holds it at the end of a test. In between the test has to: wait_until_running() before it
// ends a program or moves its folder. For that, the programs that stand in for the app (test_app.cpp) leave a mark when
// they run: a file with the number of their process in the folder "ran" of the test.
//
// A program that ended before its first line leaves no mark, and wait_until_running() does not notice that. Apps in
// test_swap.cpp does: the folder stays, and an exchange in the test itself is left before it moves anything more. Three things
// stay open. The helper is a program of its own and moves the folder of such a program at once. The version that an exchange
// starts last is not checked, except where the test waits for it with starts(). And when the same copy of the helper is
// started twice, only the first start is checked (test_install.cpp).

#include "onslicer/process/Process.hpp"
#include "onslicer/update/Swap.hpp"

#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN // else it brings the old socket header, and boost/asio.hpp refuses to come after that
#endif
#include <windows.h>
#else
#include <signal.h>
#endif

inline std::filesystem::path marks_in(const std::filesystem::path &folder) { return folder / "ran"; }

// Until each program that was started from this folder runs or has ended. False when that takes too long. Without a folder
// for the marks there is nothing to wait for.
inline bool wait_until_running(const std::filesystem::path &folder, double seconds = 20.)
{
    std::error_code none;
    if (!std::filesystem::exists(marks_in(folder), none)) return true;
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    for (;; Slic3r::Onslicer::sleep_seconds(0.02)) {
        bool all = true;
        for (const long pid : Slic3r::Onslicer::processes_in(Slic3r::Onslicer::path_to_utf8(folder))) {
            std::error_code ec;
            all = std::filesystem::exists(marks_in(folder) / std::to_string(pid), ec) && all;
        }
        if (all) return true;
        if (std::chrono::steady_clock::now() >= end) return false;
    }
}

const char TEST_FOLDER[] = "onslicer-update-test-"; // how the name of each TempFolder begins

// Ends the programs that were started from this folder of a test. False when one of them is still there after a few seconds,
// and for any other folder: an empty path would stand for all programs of the computer.
inline bool end_programs_in(const std::filesystem::path &folder)
{
    if (!folder.is_absolute() || folder.filename().string().rfind(TEST_FOLDER, 0) != 0) return false;
    for (int i = 0; i < 100; ++i) {
        const std::vector<long> pids = Slic3r::Onslicer::processes_in(Slic3r::Onslicer::path_to_utf8(folder));
        if (pids.empty()) return true;
        for (const long pid : pids) {
#ifdef _WIN32
            if (HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, DWORD(pid))) {
                TerminateProcess(process, 1);
                CloseHandle(process);
            }
#else
            ::kill(pid_t(pid), SIGKILL);
#endif
        }
        Slic3r::Onslicer::sleep_seconds(0.05);
    }
    return false;
}

// The helper of the updater. It starts other programs, so it does not outlive its test. When it has not ended by itself, it
// may be about to start one that is not in the folder of the test yet, so that nobody sees it. Then the folder stays.
struct Helper : Slic3r::Onslicer::ChildProcess
{
    bool &folder_stays;

    explicit Helper(bool &stays) : folder_stays(stays) {}
    ~Helper()
    {
        if (!poll()) folder_stays = true;
        kill();
        wait(5.);
    }
};

#endif // onslicer_update_stand_ins_hpp_
