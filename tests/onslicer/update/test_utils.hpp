#ifndef onslicer_update_test_utils_hpp_
#define onslicer_update_test_utils_hpp_

#include <catch2/catch.hpp>

#include "stand_ins.hpp"

#include "onslicer/process/Process.hpp"
#include "onslicer/update/Update.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>

struct TempFolder
{
    const std::filesystem::path           path{ next() }; // what the end of the test clears away, so nobody changes it
    bool                                  stays{ false }; // a program in it could not be started, or never ran
    std::chrono::steady_clock::time_point begin{ std::chrono::steady_clock::now() };

    TempFolder() { std::filesystem::create_directories(path); }
    TempFolder(const TempFolder &) = delete;
    static std::filesystem::path next()
    {
        static int n = 0;
        return std::filesystem::canonical(std::filesystem::temp_directory_path()) / (TEST_FOLDER + std::to_string(Slic3r::Onslicer::this_process()) + "-" + std::to_string(n++));
    }
    // See stand_ins.hpp.
    ~TempFolder()
    {
        if (!wait_until_running(path)) stays = true;
        if (!end_programs_in(path)) stays = true;
        // The app ends a program that does not answer, after 60 seconds at the earliest. Such a program may never have run.
        if (std::chrono::steady_clock::now() - begin > std::chrono::seconds(50)) stays = true;
        if (stays) {
            std::cerr << "This folder of a test stays: " << Slic3r::Onslicer::path_to_utf8(path) << std::endl;
            return;
        }
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// Until it is true. False when that takes too long. For what another program or the system does: a test does not know how long
// that takes, so it waits for it and says so when it does not come.
template<class What> bool comes_true(What &&what, double seconds = 20.)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!what()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        Slic3r::Onslicer::sleep_seconds(0.02);
    }
    return true;
}

// Another program can have a file of a new folder open for a moment, for example a virus scanner. Windows does not move the
// folder then. A test tries again for so long, and elsewhere not at all.
#ifdef _WIN32
const double HELD_SECONDS = 20.;
inline bool  is_held(const std::error_code &ec) { return ec.value() == ERROR_SHARING_VIOLATION || ec.value() == ERROR_ACCESS_DENIED; }
#else
const double HELD_SECONDS = 0.;
inline bool  is_held(const std::error_code &) { return false; }
#endif

// Counts the tries that were refused, and at the end writes one line about them to the log. A script looks for its beginning
// and for the number of programs that were still running in the folder, the largest one at any of these tries.
// That is 0 when the exchange is right: run_swap() begins the way back only after app.poll() has the exit code, so nothing
// runs there at the first rename. A program that has ended and is still in the list of processes does not count, because
// the process itself is asked.
struct RefusedRenames
{
    std::chrono::steady_clock::time_point begin{ std::chrono::steady_clock::now() };
    int                                   times{ 0 };
    size_t                                programs{ 0 };
    std::string                           folder, why;

    RefusedRenames() = default;
    RefusedRenames(const RefusedRenames &) = delete;
    void add(const std::filesystem::path &from, const std::string &reason)
    {
        ++times;
        folder = Slic3r::Onslicer::path_to_utf8(from);
        why    = reason;
        size_t running = 0;
        for (const long pid : Slic3r::Onslicer::processes_in(folder)) running += Slic3r::Onslicer::process_is_running(pid);
        programs = std::max(programs, running);
    }
    ~RefusedRenames()
    {
        if (times == 0) return;
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
        std::cerr << "A rename was refused " << times << " times in " << double(ms) / 1000 << " s, programs still running in the folder: " << programs
                  << ", folder: " << folder << ", reason: " << why << std::endl;
    }
};

// One rename for the test, however many tries it takes. Any other error is handed on at once. Not for folders that the test
// itself holds, and not in a case about a folder that is held.
// What this can hide on Windows: the exchange moves the folder of a version that it has started and that still runs, and
// that version ends within these seconds. Then only the line in the log shows it. "A slow new version is left alone while
// it runs" is the case about that, and it does not use this.
inline void rename_when_free(const std::filesystem::path &from, const std::filesystem::path &to, std::error_code &ec)
{
    RefusedRenames refused;
    const bool     over = comes_true([&] {
        std::filesystem::rename(from, to, ec);
        if (!is_held(ec)) return true;
        refused.add(from, ec.message());
        return false;
    }, HELD_SECONDS);
    if (!over)
        FAIL_CHECK("for " << HELD_SECONDS << " seconds this could not be moved, " << Slic3r::Onslicer::path_to_utf8(from) << ", " << ec.message());
}

inline void rename_when_free(const std::filesystem::path &from, const std::filesystem::path &to)
{
    std::error_code ec;
    rename_when_free(from, to, ec);
    INFO(Slic3r::Onslicer::path_to_utf8(from) << ", " << ec.message());
    REQUIRE_FALSE(ec);
}

// swap_folders() with its own renames. Its first one has one try, and run_swap() makes the call again. So does this, but only
// after a rename that was refused: `error` begins with "moving " then.
// Its last one only gives the other version its usual name, and it gives that up after a second. The exchange is done then.
// On Windows this gives the name in its place, as soon as the folder is free, and a line in the log begins with "An exchange
// left a folder under its other name". A script counts these lines. This does not hide a file that swap_folders() itself
// keeps open: in "An exchange says why the other version did not get its usual name back" the wait is inside of the call, so
// the file is still open then, and that case fails.
inline bool swap_when_free(const std::filesystem::path &installed, const std::filesystem::path &fresh, std::string &error)
{
    RefusedRenames                  refused;
    Slic3r::Onslicer::ExchangeFacts facts;
    bool                            done = false;
    comes_true([&] {
        facts = {};
        done  = Slic3r::Onslicer::swap_folders(installed, fresh, error, 1., {}, Slic3r::Onslicer::Exchange::Update, &facts);
        if (done || error.rfind("moving ", 0) != 0) return true;
        refused.add(error.rfind("moving the other app", 0) == 0 ? fresh : installed, error);
        return false;
    }, HELD_SECONDS);
    if (done && !facts.still_aside.empty()) {
        std::filesystem::path aside = fresh;
        aside += ".old";
        std::cerr << "An exchange left a folder under its other name: " << Slic3r::Onslicer::path_to_utf8(aside) << ", reason: " << facts.still_aside << std::endl;
#ifdef _WIN32
        rename_when_free(aside, fresh);
#else
        FAIL_CHECK("the other version did not get its usual name back: " << facts.still_aside);
#endif
    }
    return done;
}

inline std::string random_text(size_t size)
{
    std::mt19937 random(1);
    std::string  out(size, 0);
    for (char &c : out) c = char(random());
    return out;
}

inline std::string read_file(const std::filesystem::path &file)
{
    std::ifstream in(file, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), {} };
}

inline void write_file(const std::filesystem::path &file, const std::string &text)
{
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

// The folder `name` in `source` as the package of a release, made with the tools that the updater unpacks it with.
inline void pack_app(const std::filesystem::path &source, const std::string &name, const std::filesystem::path &package)
{
    using namespace Slic3r::Onslicer;
    ChildProcess tool;
    std::string  error;
#ifdef __APPLE__
    REQUIRE(tool.start({ "/usr/bin/ditto", "-c", "-k", "--keepParent", (source / name).string(), package.string() }, error));
#elif defined(_WIN32)
    wchar_t system[MAX_PATH] = L"";
    GetSystemDirectoryW(system, MAX_PATH);
    REQUIRE(tool.start({ path_to_utf8(std::filesystem::path(system) / "tar.exe"), "-a", "-cf", path_to_utf8(package), "-C", path_to_utf8(source), name }, error, {}, true));
#else
    REQUIRE(tool.start({ "/usr/bin/zip", "-qry", package.string(), name }, error, source.string()));
#endif
    REQUIRE(tool.wait(120.) == 0);
}

inline size_t files_in(const std::filesystem::path &folder)
{
    return size_t(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()));
}

#endif // onslicer_update_test_utils_hpp_
