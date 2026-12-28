#include "Check.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace Onslicer { namespace Theme {

std::string read_file(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read " + path.u8string());
    return { std::istreambuf_iterator<char>(in), {} };
}

static std::string ending(const fs::path &path)
{
    std::string out = path.extension().u8string();
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return out;
}

static bool has_part(const fs::path &path, const char *part) { return std::find(path.begin(), path.end(), fs::path(part)) != path.end(); }
static bool is_header(const fs::path &path) { return std::set<std::string>{ ".hpp", ".h" }.count(ending(path)) > 0; }
static bool is_code(const fs::path &path) { return is_header(path) || std::set<std::string>{ ".cpp", ".mm" }.count(ending(path)) > 0; }
bool        is_page(const fs::path &path) { return std::set<std::string>{ ".svg", ".css", ".html", ".htm", ".js" }.count(ending(path)) > 0; }
bool        is_tool(const fs::path &path) { return has_part(path, "node_modules"); }
// What a page is made from. Not what only its developers see.
static bool is_page_source(const fs::path &path)
{
    return std::set<std::string>{ ".ts", ".tsx" }.count(ending(path)) > 0 && !has_part(path, "tests") && !has_part(path, "dev");
}

// The build copies this folder, see src/slic3r/GUI/DeviceWeb/CMakeLists.txt. The copy is not in git: it is not there before the
// build, and after it a file that upstream removed can still be in it.
static std::string source_of(const std::string &path)
{
    static const std::string copy = "resources/web/device_page_html/", source = "src/slic3r/GUI/DeviceWeb/DeviceWebHtml/web/";
    return path.compare(0, copy.size(), copy) == 0 ? source + path.substr(copy.size()) : path;
}

// Outside of comments.
static bool has_green(const std::string &text, const Table &table, const std::vector<Place> &keep)
{
    const std::string code = std::regex_replace(text, std::regex("//[^\n]*"), "");
    return recolor(code, table, keep) != code;
}

std::vector<std::string> check_folders(const fs::path &root, const std::vector<std::string> &folders, const Table &table, const std::string &keep_file)
{
    std::vector<std::string> out;
    for (const std::string &folder : folders)
        for (const fs::directory_entry &entry : fs::recursive_directory_iterator(root / fs::u8path(folder))) {
            const fs::path relative = entry.path().lexically_relative(root);
            if (!entry.is_regular_file() || !(is_code(relative) || is_page(relative) || is_page_source(relative)) || is_tool(relative))
                continue;
            const std::string        path = relative.generic_u8string(), text = read_file(entry.path());
            const std::vector<Place> kept = places(keep_file, path, table);
            for (const Found &green : unknown_greens(text, table, kept))
                out.push_back(path + ":" + std::to_string(green.line) + ": " + to_text(green.color) + " is a green that is not in colors.txt");
            // Headers are not copied. What is in a header has to use onslicer/ThemeColors.hpp.
            if (is_header(relative) && has_green(text, table, kept))
                out.push_back(path + ": has a green of the theme. A header has to take it from onslicer/ThemeColors.hpp");
            if (is_page_source(relative) && std::any_of(kept.begin(), kept.end(), [](const Place &k) { return k.color.has_value(); }))
                out.push_back(path + ": keep.txt gives a shade to the source of a page. Only a line for the page that the build makes can do that");
            for (const Place &k : kept)
                if (k.text != "*" && text.find(k.text) == std::string::npos)
                    out.push_back(path + ": keep.txt names a text that is no longer there: " + k.text);
        }
    // The lines of a file that upstream has removed. Not of one that the build makes: it is not there before that.
    std::set<std::string> known;
    std::istringstream    in(keep_file);
    for (std::string line; std::getline(in, line);) {
        const size_t end = line.find(':');
        if (end == std::string::npos || line[0] == '#')
            continue;
        const std::string path = line.substr(0, end);
        if (known.insert(path).second && !has_part(fs::u8path(path), "dist") && !fs::exists(root / fs::u8path(source_of(path))))
            out.push_back(path + ": this file is no longer there. Remove its lines from keep.txt");
    }
    return out;
}

}} // namespace Onslicer::Theme
