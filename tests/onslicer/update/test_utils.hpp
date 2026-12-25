#ifndef onslicer_update_test_utils_hpp_
#define onslicer_update_test_utils_hpp_

#include "onslicer/process/Process.hpp"
#include "onslicer/update/Update.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

struct TempFolder
{
    std::filesystem::path path;
    TempFolder()
    {
        static int n = 0;
        path = std::filesystem::canonical(std::filesystem::temp_directory_path()) / ("onslicer-update-test-" + std::to_string(Slic3r::Onslicer::this_process()) + "-" + std::to_string(n++));
        std::filesystem::create_directories(path);
    }
    ~TempFolder() { std::error_code ec; std::filesystem::remove_all(path, ec); }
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
