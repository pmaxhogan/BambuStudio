#ifndef onslicer_update_test_utils_hpp_
#define onslicer_update_test_utils_hpp_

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
