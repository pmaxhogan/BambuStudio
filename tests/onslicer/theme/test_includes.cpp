#include <catch2/catch.hpp>

#include "onslicer/theme/Check.hpp"

#include <algorithm>
#include <filesystem>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// The lines that include a header of the fork while the code is only for some systems. The others do not get it, and that
// shows only when the app is built there.
static std::vector<std::string> includes_for_some(const std::string &text)
{
    static const std::regex condition(R"(^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*))"), include(R"(^\s*#\s*include\s*["<][^">]*\bonslicer/[^">]*[">])");
    static const std::regex system("__APPLE__|_WIN32|_WIN64|\\bWIN32\\b|_MSC_VER|__linux__|__WXMAC__|__WXOSX__|__WXMSW__|__WXGTK__");
    std::vector<std::string> out;
    std::vector<bool>        for_some;
    std::istringstream       in(text);
    std::string              line;
    for (std::smatch found; std::getline(in, line);)
        if (std::regex_search(line, found, condition)) {
            const std::string word = found[1];
            if (word == "endif") {
                if (!for_some.empty())
                    for_some.pop_back();
            } else if (word.rfind("if", 0) == 0)
                for_some.push_back(std::regex_search(line, system));
            else if (!for_some.empty() && std::regex_search(line, system)) // else stays what the if was
                for_some.back() = true;
        } else if (std::find(for_some.begin(), for_some.end(), true) != for_some.end() && std::regex_search(line, include))
            out.push_back(line.substr(0, line.find('\r')));
    return out;
}

TEST_CASE("An include of the fork that only some systems get is found", "[includes]")
{
    using Lines = std::vector<std::string>;
    const std::string line = "#include \"slic3r/GUI/onslicer/A.hpp\"";
    CHECK(includes_for_some(line + "\n#ifdef __APPLE__\n#include \"MacIME.hpp\"\n#endif\n" + line).empty());
    CHECK(includes_for_some("#ifdef __APPLE__\n#include \"MacIME.hpp\"\n" + line + "\n#endif\n") == Lines{ line });
    CHECK(includes_for_some("#ifndef _WIN32\n#else\n#ifdef X\n" + line + "\n#endif\n#endif\n") == Lines{ line });
    CHECK(includes_for_some("#ifndef a_hpp_\n#ifdef X\n" + line + "\n#endif\n#endif\n").empty());
}

TEST_CASE("Every system gets the headers of the fork in the files of the app", "[includes]")
{
    // Right as they are: everything that uses the header is for the same system only.
    const std::map<std::string, std::vector<std::string>> known = {
        { "src/slic3r/GUI/wxMediaCtrl2.cpp", { "#include \"slic3r/GUI/onslicer/OwnTraces.hpp\" // fork code" } }, // the registry of Windows
    };
    int with_fork = 0;
    for (const char *folder : { "src/slic3r", "src/libslic3r" })
        for (const fs::directory_entry &entry : fs::recursive_directory_iterator(fs::path(ONSLICER_SOURCE_DIR) / folder)) {
            const std::string path = entry.path().lexically_relative(ONSLICER_SOURCE_DIR).generic_u8string(), ending = entry.path().extension().u8string();
            if (path.find("/onslicer/") != std::string::npos || path.find("/node_modules/") != std::string::npos || (ending != ".cpp" && ending != ".hpp" && ending != ".h" && ending != ".mm"))
                continue;
            const std::string text = Onslicer::Theme::read_file(entry.path());
            if (text.find("onslicer/") == std::string::npos)
                continue;
            ++with_fork;
            INFO(path);
            const auto right = known.find(path);
            CHECK(includes_for_some(text) == (right == known.end() ? std::vector<std::string>() : right->second));
        }
    CHECK(with_fork > 5); // it looked in the right place
}
