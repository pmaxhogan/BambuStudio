// Build tool, see theme.cmake.
//
//   onslicer_recolor source <colors.txt> <keep.txt> <root> <path below root> <copy>   one C++ file
//   onslicer_recolor names  <colors.txt> <keep.txt> <root> <header>                   the colors by name, for headers
//   onslicer_recolor folder <colors.txt> <keep.txt> <root> <path below root> <copy>   pictures or web pages: only those that change
//   onslicer_recolor check  <colors.txt> <keep.txt> <root> <path below root> ...      lists greens that would stay
//
// A copy is only written when its content is new, so that nothing is compiled again without need.
#include "Recolor.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace Onslicer::Theme;

static std::string read(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read " + path.u8string());
    return { std::istreambuf_iterator<char>(in), {} };
}

static bool is_same(const fs::path &path, const std::string &text)
{
    std::error_code error;
    return fs::file_size(path, error) == text.size() && !error && read(path) == text;
}

static void write(const fs::path &path, const std::string &text)
{
    if (fs::exists(path) && is_same(path, text))
        return;
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    if (!out.flush())
        throw std::runtime_error("cannot write " + path.u8string());
}

static std::string ending(const fs::path &path)
{
    std::string out = path.extension().u8string();
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return out;
}
static bool is_code(const fs::path &path) { return std::set<std::string>{ ".cpp", ".hpp", ".h", ".mm" }.count(ending(path)) > 0; }
static bool is_page(const fs::path &path) { return std::set<std::string>{ ".svg", ".css", ".html", ".htm", ".js" }.count(ending(path)) > 0; }

// Outside of comments.
static bool has_green(const std::string &text, const Table &table, const std::vector<Place> &keep)
{
    const std::string code = std::regex_replace(text, std::regex("//[^\n]*"), "");
    return recolor(code, table, keep) != code;
}

// The tools for the web pages are in the source tree too.
static bool is_tool(const fs::path &path) { return std::find(path.begin(), path.end(), fs::path("node_modules")) != path.end(); }

int main(int argc, char **argv)
try {
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() < 5)
        throw std::runtime_error("too few arguments");
    const std::string what = args[0], keep = read(fs::u8path(args[2]));
    Table             table;
    try {
        table = read_table(read(fs::u8path(args[1])));
    } catch (const std::exception &e) {
        throw std::runtime_error(args[1] + ": " + e.what());
    }
    const fs::path root = fs::u8path(args[3]);
    const auto     name = [&root](const fs::path &path) { return path.lexically_relative(root).generic_u8string(); };

    if (what == "source" && args.size() == 6) {
        const fs::path path = root / fs::u8path(args[4]);
        write(fs::u8path(args[5]), source_copy(read(path), path.generic_u8string(), table, places(keep, name(path), table)));
        return 0;
    }
    if (what == "names" && args.size() == 5) {
        write(fs::u8path(args[4]), names_header(table));
        return 0;
    }
    if (what == "folder" && args.size() == 6) {
        const fs::path     from = root / fs::u8path(args[4]), to = fs::u8path(args[5]);
        std::set<fs::path> known;
        for (const fs::directory_entry &entry : fs::recursive_directory_iterator(from)) {
            if (!entry.is_regular_file() || !is_page(entry.path()) || is_tool(entry.path()))
                continue;
            const fs::path    copy = to / entry.path().lexically_relative(from);
            const std::string text = read(entry.path()), other = recolor(text, table, places(keep, name(entry.path()), table));
            if (other == text)
                continue;
            known.insert(copy);
            write(copy, other);
        }
        fs::create_directories(to);
        std::vector<fs::path> old;
        for (const fs::directory_entry &entry : fs::recursive_directory_iterator(to))
            if (entry.is_regular_file() && known.count(entry.path()) == 0)
                old.push_back(entry.path());
        for (const fs::path &path : old)
            fs::remove(path);
        return 0;
    }
    if (what == "check") {
        int found = 0;
        for (size_t i = 4; i < args.size(); ++i)
            for (const fs::directory_entry &entry : fs::recursive_directory_iterator(root / fs::u8path(args[i]))) {
                if (!entry.is_regular_file() || !(is_code(entry.path()) || is_page(entry.path())) || is_tool(entry.path()))
                    continue;
                const std::string              path = name(entry.path()), text = read(entry.path());
                const std::vector<Place>       kept = places(keep, path, table);
                for (const Found &green : unknown_greens(text, table, kept)) {
                    std::cout << path << ":" << green.line << ": " << to_text(green.color) << " is a green that is not in colors.txt\n";
                    ++found;
                }
                // Headers are not copied. What is in a header has to use onslicer/ThemeColors.hpp.
                if (std::set<std::string>{ ".hpp", ".h" }.count(ending(entry.path())) > 0 && has_green(text, table, kept)) {
                    std::cout << path << ": has a green of the theme. A header has to take it from onslicer/ThemeColors.hpp\n";
                    ++found;
                }
                for (const Place &k : kept)
                    if (k.text != "*" && text.find(k.text) == std::string::npos) {
                        std::cout << path << ": keep.txt names a text that is no longer there: " << k.text << "\n";
                        ++found;
                    }
            }
        std::cout << (found == 0 ? "No green is left.\n" : std::to_string(found) + " to decide about: add them to colors.txt or keep.txt\n");
        return found == 0 ? 0 : 1;
    }
    throw std::runtime_error("unknown call");
} catch (const std::exception &e) {
    std::cerr << "onslicer_recolor: error: " << e.what() << "\n";
    return 2;
}
