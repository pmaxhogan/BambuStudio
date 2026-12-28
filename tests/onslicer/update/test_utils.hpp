#ifndef onslicer_update_test_utils_hpp_
#define onslicer_update_test_utils_hpp_

#include <catch2/catch.hpp>

#include "stand_ins.hpp"

#include "onslicer/process/Process.hpp"
#include "onslicer/update/Update.hpp"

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

// One rename for the test, however many tries it takes. Any other error is handed on at once. Not for folders that the test
// itself holds. When one try was not enough, the log has a line that begins with "A rename was refused ".
inline void rename_when_free(const std::filesystem::path &from, const std::filesystem::path &to, std::error_code &ec)
{
    const auto  begin   = std::chrono::steady_clock::now();
    int         refused = 0;
    std::string why;
    const bool  over    = comes_true([&] {
        std::filesystem::rename(from, to, ec);
        if (!is_held(ec)) return true;
        ++refused;
        why = ec.message();
        return false;
    }, HELD_SECONDS);
    if (refused > 0) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
        std::cerr << "A rename was refused " << refused << " times in " << double(ms) / 1000 << " s: " << why << std::endl;
    }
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

inline size_t files_in(const std::filesystem::path &folder)
{
    return size_t(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()));
}

#endif // onslicer_update_test_utils_hpp_
