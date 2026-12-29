// Build tool, see theme.cmake.
//
//   onslicer_recolor source <colors.txt> <keep.txt> <root> <path below root> <copy> [<names.txt>]
//                                    one C++ file, with the fork's name where names.txt asks for it
//   onslicer_recolor names  <colors.txt> <keep.txt> <root> <header>                   the colors by name, for headers
//   onslicer_recolor folder <colors.txt> <keep.txt> <root> <path below root> <copy> [<names.txt>]
//                                    pictures or web pages: only those that change, in color or by name (Names.hpp)
//   onslicer_recolor check  <colors.txt> <keep.txt> <root> <path below root> ...      lists greens that would stay
//
// A copy is only written when its content is new, so that nothing is compiled again without need.
#include "Check.hpp"
#include "Names.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace Onslicer::Theme;

static bool is_same(const fs::path &path, const std::string &text)
{
    std::error_code error;
    return fs::file_size(path, error) == text.size() && !error && read_file(path) == text;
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

int main(int argc, char **argv)
try {
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() < 5)
        throw std::runtime_error("too few arguments");
    const std::string what = args[0], keep = read_file(fs::u8path(args[2]));
    Table             table;
    try {
        table = read_table(read_file(fs::u8path(args[1])));
    } catch (const std::exception &e) {
        throw std::runtime_error(args[1] + ": " + e.what());
    }
    const fs::path root = fs::u8path(args[3]);
    const auto     name = [&root](const fs::path &path) { return path.lexically_relative(root).generic_u8string(); };

    if (what == "source" && (args.size() == 6 || args.size() == 7)) {
        const fs::path                 path  = root / fs::u8path(args[4]);
        const std::vector<std::string> texts = args.size() == 7 ? keys_of(read_file(fs::u8path(args[6])), name(path)) : std::vector<std::string>();
        std::string                    copy  = source_copy(wrap_texts(read_file(path), texts), path.generic_u8string(), table, places(keep, name(path), table));
        if (!texts.empty())
            copy.insert(copy.find("#line "), "#include \"onslicer/theme/Ours.hpp\"\n");
        write(fs::u8path(args[5]), copy);
        return 0;
    }
    if (what == "names" && args.size() == 5) {
        write(fs::u8path(args[4]), names_header(table));
        return 0;
    }
    if (what == "folder" && (args.size() == 6 || args.size() == 7)) {
        const fs::path     from = root / fs::u8path(args[4]), to = fs::u8path(args[5]);
        const std::string  names = args.size() == 7 ? read_file(fs::u8path(args[6])) : std::string();
        std::set<fs::path> known;
        for (const fs::directory_entry &entry : fs::recursive_directory_iterator(from)) {
            if (!entry.is_regular_file() || !is_page(entry.path()) || is_tool(entry.path()))
                continue;
            const fs::path    copy = to / entry.path().lexically_relative(from);
            const std::string text = read_file(entry.path());
            const std::string other = rename_keys(recolor(text, table, places(keep, name(entry.path()), table)), keys_of(names, name(entry.path())));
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
        const std::vector<std::string> problems = check_folders(root, { args.begin() + 4, args.end() }, table, keep);
        for (const std::string &problem : problems)
            std::cout << problem << "\n";
        std::cout << (problems.empty() ? "No green is left.\n" : std::to_string(problems.size()) + " to decide about: see the top of colors.txt and keep.txt\n");
        return problems.empty() ? 0 : 1;
    }
    throw std::runtime_error("unknown call");
} catch (const std::exception &e) {
    std::cerr << "onslicer_recolor: error: " << e.what() << "\n";
    return 2;
}
