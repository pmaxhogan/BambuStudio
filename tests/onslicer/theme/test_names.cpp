#include <catch2/catch.hpp>

#include "onslicer/theme/Names.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

using namespace Onslicer::Theme;
namespace Theme = Onslicer::Theme;

static std::string read(const std::string &path)
{
    std::ifstream in(std::string(ONSLICER_SOURCE_DIR) + "/" + path, std::ios::binary);
    REQUIRE(in);
    return { std::istreambuf_iterator<char>(in), {} };
}

TEST_CASE("The fork's name in the lines of listed text keys", "[names]")
{
    const std::string text = "\t\t\"t1\": \"Welcome to Bambu Studio\",\r\n\t\t\"t10\": \"Bambu Studio\",\n\t\t\"t1\": \"Benvenuti allo Studio Bambu\",\n";
    CHECK(rename_keys(text, { "t1" }) == "\t\t\"t1\": \"Welcome to Onslicer\",\r\n\t\t\"t10\": \"Bambu Studio\",\n\t\t\"t1\": \"Benvenuti allo Onslicer\",\n");
    CHECK(rename_keys(text, {}) == text);
    CHECK_THROWS_WITH(rename_keys(text, { "t2" }), Catch::Contains("t2"));
    CHECK_THROWS_WITH(rename_keys("\"t2\": \"Bambu Lab\",\n", { "t2" }), Catch::Contains("t2"));
    CHECK(keys_of("# a: b\r\nweb/a.js: t1\r\nweb/b.js: t2\nweb/a.js: t3\n", "web/a.js") == std::vector<std::string>{ "t1", "t3" });
}

TEST_CASE("Every listed text of the real pages gets the fork's name, in every language", "[names]")
{
    const std::string              page = "resources/web/data/text.js";
    const std::vector<std::string> keys = keys_of(read("onslicer/theme/names.txt"), page);
    REQUIRE_FALSE(keys.empty());
    const std::string renamed = rename_keys(read(page), keys);
    for (const std::string &key : keys) {
        std::istringstream lines(renamed);
        std::string        line;
        size_t             count = 0;
        while (std::getline(lines, line))
            if (line.find("\"" + key + "\":") != std::string::npos) {
                INFO(line);
                CHECK(line.find("Bambu") == std::string::npos);
                ++count;
            }
        CHECK(count > 10); // one for each language
    }
    // What means the official app or Bambu's service stays: the terms page is Bambu Lab's.
    CHECK(renamed.find("before using Bambu Studio") != std::string::npos);
}

TEST_CASE("Listed calls in C++ code are wrapped, and nothing else", "[names]")
{
    const std::string code = "a(_L(\"Bambu Studio one\"), _L(\"Bambu Studio one, and more\"), L(\"Bambu Studio one\"));\n"
                             "b(_u8L(\"Bambu Studio \\\"two\\\" (\"\n  \"three)\"), wxString(NAME) + x);\n";
    CHECK(wrap_texts(code, { "1 \"Bambu Studio one\"", "1 \"Bambu Studio \\\"two\\\" (\"", "1 wxString(NAME)" }) ==
          "a(::Onslicer::ours(_L(\"Bambu Studio one\")), _L(\"Bambu Studio one, and more\"), L(\"Bambu Studio one\"));\n"
          "b(::Onslicer::ours(_u8L(\"Bambu Studio \\\"two\\\" (\"\n  \"three)\")), ::Onslicer::ours(wxString(NAME)) + x);\n");
    CHECK(wrap_texts(code, {}) == code);
    CHECK_THROWS_WITH(wrap_texts(code, { "1 \"gone\"" }), Catch::Contains("gone"));
    CHECK_THROWS_AS(wrap_texts("L(\"x\")", { "1 \"x\"" }), std::runtime_error);
    CHECK_THROWS_AS(wrap_texts("_L(\"x\" MACRO)", { "1 \"x\"" }), std::runtime_error);
    // A literal that is not translated: the one that is assigned, not the one in a call.
    CHECK(wrap_texts("a = _L(\"x y\"); b =\n  \"x y\"; // = \"x y\"\n", { "1 = \"x y\"" }) ==
          "a = _L(\"x y\"); b =\n  ::Onslicer::ours(\"x y\"); // = \"x y\"\n");
    CHECK_THROWS_WITH(wrap_texts("f(\"x\")", { "1 = \"x\"" }), Catch::Contains("0 times"));

    // Comments do not count, and the number of places is part of the entry.
    const std::string more = "// wxString(NAME)\n/* wxString(NAME) */ f('\"', 1'0, wxString(NAME)); // \"wxString(NAME)\n";
    CHECK(wrap_texts(more, { "1 wxString(NAME)" }) ==
          "// wxString(NAME)\n/* wxString(NAME) */ f('\"', 1'0, ::Onslicer::ours(wxString(NAME))); // \"wxString(NAME)\n");
    CHECK_THROWS_WITH(wrap_texts(more, { "2 wxString(NAME)" }), Catch::Contains("1 times, not 2"));
    CHECK_THROWS_WITH(wrap_texts("// _L(\"x\")\n", { "1 \"x\"" }), Catch::Contains("0 times"));
    CHECK_THROWS_WITH(wrap_texts("a(NAME, NAME)", { "1 NAME" }), Catch::Contains("2 times, not 1"));
}

TEST_CASE("The fork's name in a translated text", "[names]")
{
    CHECK(Onslicer::ours("BambuStudio - Settings") == "Onslicer - Settings");
    CHECK(Onslicer::ours(std::string("Studio Bambu, Bambu Lab")) == "Onslicer, Bambu Lab");
    CHECK(Onslicer::ours("Bambu Studi\xC3\xB3" "ba") == "Onslicerba");
    for (const char *name : Theme::THEIR_NAMES)
        CHECK(Onslicer::ours(name) == "Onslicer");
}

// The entries of names.txt for C++ files: the file, and "<count> <what>".
static std::vector<std::pair<std::string, std::string>> code_entries()
{
    std::istringstream                               lines(read("onslicer/theme/names.txt"));
    std::string                                      line;
    std::vector<std::pair<std::string, std::string>> out;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t colon = line.find(": ");
        if (line.rfind("src/", 0) == 0)
            out.emplace_back(line.substr(0, colon), line.substr(colon + 2));
    }
    return out;
}

// The lines of hints.ini whose text names upstream's app, as the translations have them.
static std::vector<std::string> hints_of_the_app()
{
    std::istringstream       lines(read("resources/data/hints.ini"));
    std::vector<std::string> out;
    std::string              line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("text = ", 0) == 0 && line.find("Bambu Studio") != std::string::npos) {
            std::string id = line.substr(7);
            for (size_t at = id.find('"'); at != std::string::npos; at = id.find('"', at + 2))
                if (at == 0 || id[at - 1] != '\\')
                    id.insert(at, "\\");
            out.push_back(id);
        }
    }
    return out;
}

// Texts that are changed in upstream's own file, because no themed copy is made of it (HOOKS.md).
static std::vector<std::string> hand_wrapped()
{
    const std::string        code = read("src/slic3r/Config/Snapshot.cpp");
    const std::string        open = "::Onslicer::ours(_L(\"";
    std::vector<std::string> out;
    for (size_t at = code.find(open); at != std::string::npos; at = code.find(open, at + 1))
        out.push_back(code.substr(at + open.size(), code.find("\"))", at + open.size()) - at - open.size()));
    return out;
}

// The literals of one piece of text, joined and still with their escapes: what a .po file has too.
static std::string literals(const std::string &code, size_t at)
{
    std::string out;
    while (at < code.size() && code[at] != ')') {
        if (code.compare(at, 2, "//") == 0)
            at = code.find('\n', at);
        else if (code[at] == '"') {
            for (++at; at < code.size() && code[at] != '"'; ++at) {
                if (code[at] == '\\')
                    out += code[at++];
                out += code[at];
            }
            ++at;
        } else
            ++at;
    }
    return out;
}

// Two calls can start with the same literal, and only one of them name the app: one call for each line has to.
TEST_CASE("Every listed text of the C++ files is there and has upstream's name", "[names]")
{
    size_t count = 0;
    for (const auto &[file, entry] : code_entries()) {
        INFO(file << ": " << entry);
        std::string wrapped;
        REQUIRE_NOTHROW(wrapped = wrap_texts(read(file), { entry }));
        const std::string open  = "::Onslicer::ours(";
        bool              named = false;
        for (size_t begin = wrapped.find(open); begin != std::string::npos; begin = wrapped.find(open, begin + 1)) {
            const std::string text = literals(wrapped, begin + open.size());
            const std::string call = wrapped.substr(begin, 200);
            named = named || text.find("Bambu Studio") != std::string::npos || text.find("BambuStudio") != std::string::npos ||
                    call.find("SLIC3R_APP_NAME") != std::string::npos ||
                    // The hints: their texts come from hints.ini.
                    (call.find("_utf8(fulltext)") != std::string::npos && !hints_of_the_app().empty());
        }
        CHECK(named);
        ++count;
    }
    CHECK(count > 30);
}

TEST_CASE("The hints and the token tooltip that name the app get the fork's name", "[names]")
{
    const std::string names = read("onslicer/theme/names.txt");
    const auto        copy  = [&names](const std::string &file) { return wrap_texts(read(file), keys_of(names, file)); };
    CHECK(hints_of_the_app().size() == 3);
    CHECK(copy("src/slic3r/GUI/HintNotification.cpp").find("fulltext = ::Onslicer::ours(_utf8(fulltext));") != std::string::npos);
    CHECK(copy("src/slic3r/GUI/HelioReleaseNote.cpp").find("::Onslicer::ours(_L(\"Personal Access Token (PAT)") != std::string::npos);
}

// Plain literals do not go through the translation, so these are changed in upstream's files (HOOKS.md).
TEST_CASE("Titles and messages that are not translated say the fork's name", "[names]")
{
    const std::string app = read("src/slic3r/GUI/GUI_App.cpp");
    CHECK(app.find("\"Switching Onslicer to language \"") != std::string::npos);
    CHECK(app.find("\"Onslicer - Switching language failed\"") != std::string::npos);
    CHECK(app.find("\"Onslicer\", wxICON_QUESTION | wxYES_NO") != std::string::npos);
    CHECK(app.find("Switching Bambu Studio") == std::string::npos);
    CHECK(app.find("\"Bambu Studio - ") == std::string::npos);
    CHECK(app.find("\"BambuStudio\", wxICON") == std::string::npos);
    const std::string guide = read("src/slic3r/GUI/WebGuideDialog.cpp");
    CHECK(guide.find("wxID_ANY, \"Onslicer\", wxDefaultPosition") != std::string::npos);
    CHECK(guide.find("wxID_ANY, \"BambuStudio\"") == std::string::npos);
}

TEST_CASE("Help > Report issue opens the fork's page", "[names]")
{
    const std::string frame = read("src/slic3r/GUI/MainFrame.cpp");
    CHECK(frame.find("wxLaunchDefaultBrowser(Onslicer::issues_page());") != std::string::npos);
    CHECK(frame.find("bambulab/BambuStudio/issues") == std::string::npos);
    CHECK(read("src/slic3r/GUI/onslicer/UpdateActions.cpp").find("\"https://github.com/pmaxhogan/BambuStudio/issues\"") != std::string::npos);
}

// A text that upstream adds with its name has to be looked at. Only texts of the catalog: not plain literals or web pages.
TEST_CASE("Every text of the catalog with upstream's name is on one of the two lists", "[names]")
{
    std::vector<std::string> listed = hints_of_the_app();
    CHECK(hand_wrapped().size() == 2);
    for (const std::string &text : hand_wrapped())
        listed.push_back(text);
    for (const auto &[file, entry] : code_entries()) {
        // Only an entry that is a text: the literal inside an expression says nothing about which texts are looked at.
        const std::string what = entry.substr(entry.find(' ') + 1);
        const size_t      from = what.rfind("= \"", 0) == 0 ? 2 : 0;
        if (what[from] == '"')
            listed.push_back(what.substr(from + 1, what.size() - from - 2));
    }
    std::vector<std::string> stays;
    std::istringstream       in(read("onslicer/theme/stays.txt"));
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty() && line.front() != '#')
            stays.push_back(line);
    }
    const auto starts = [](const std::string &text, const std::string &start) { return text.rfind(start, 0) == 0; };

    std::set<std::string> ids;
    std::istringstream    lines(read("bbl/i18n/BambuStudio.pot"));
    std::string           line, id;
    bool                  in_id = false;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("msgid \"", 0) == 0) {
            id    = line.substr(7, line.size() - 8);
            in_id = true;
        } else if (in_id && line.size() > 1 && line.front() == '"')
            id += line.substr(1, line.size() - 2);
        else if (in_id) {
            if (id.find("Bambu Studio") != std::string::npos || id.find("BambuStudio") != std::string::npos)
                ids.insert(id);
            in_id = false;
        }
    }
    CHECK(ids.size() > 40);
    for (const std::string &text : ids) {
        INFO(text);
        CHECK((std::any_of(listed.begin(), listed.end(), [&](const std::string &start) { return starts(text, start); }) ||
               std::any_of(stays.begin(), stays.end(), [&](const std::string &start) { return starts(text, start); })));
    }
    // A line that no text starts with any more is stale.
    for (const std::string &start : stays) {
        INFO(start);
        CHECK(std::any_of(ids.begin(), ids.end(), [&](const std::string &text) { return starts(text, start); }));
    }
}

TEST_CASE("No translation of a listed text keeps upstream's name", "[names]")
{
    const std::vector<std::string> hints = hints_of_the_app();
    std::set<std::string>          messages(hints.begin(), hints.end());
    for (const std::string &text : hand_wrapped())
        messages.insert(text);
    for (const auto &[file, entry] : code_entries()) {
        const std::string wanted = entry.substr(entry.find(' ') + 1);
        if (wanted.front() != '"')
            continue;
        const std::string code = read(file);
        for (size_t at = code.find(wanted); at != std::string::npos; at = code.find(wanted, at + 1))
            messages.insert(literals(code, at));
    }
    // Upstream's name in any form, so that a spelling that THEIR_NAMES lacks is seen: the Latin word (but not the
    // company, "Bambu Lab"), and how Korean, Japanese, Russian and Chinese write it.
    const std::regex theirs("Bambu(?! Lab)|Bamboo|\xEB\xB1\x80\xEB\xB6\x80|\xE3\x83\x90\xE3\x83\xB3\xE3\x83\x96\xE3\x83\xBC|"
                            "\xD0\x91\xD0\xB0\xD0\xBC\xD0\xB1\xD1\x83|\xE6\x8B\x93\xE7\xAB\xB9");
    size_t           languages = 0, translations = 0, translated_hints = 0;
    for (const auto &folder : std::filesystem::directory_iterator(std::string(ONSLICER_SOURCE_DIR) + "/bbl/i18n")) {
        if (!folder.is_directory())
            continue;
        const std::string  name = folder.path().filename().u8string();
        std::istringstream lines(read("bbl/i18n/" + name + "/BambuStudio_" + name + ".po"));
        std::string        line, id, text, *part = nullptr;
        const auto         check = [&] {
            if (messages.count(id) && !text.empty()) {
                INFO(name << ": " << text);
                CHECK_FALSE(std::regex_search(Onslicer::ours(text), theirs));
                ++translations;
                translated_hints += std::count(hints.begin(), hints.end(), id);
            }
        };
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.rfind("msgid \"", 0) == 0) {
                check();
                id = line.substr(7, line.size() - 8);
                text.clear();
                part = &id;
            } else if (line.rfind("msgstr \"", 0) == 0 || line.rfind("msgstr[0] \"", 0) == 0) {
                const size_t quote = line.find('"');
                text = line.substr(quote + 1, line.size() - quote - 2);
                part = &text;
            } else if (part && line.size() > 1 && line.front() == '"')
                *part += line.substr(1, line.size() - 2);
            else
                part = nullptr;
        }
        check();
        ++languages;
    }
    CHECK(messages.size() > 25);
    CHECK(translated_hints > 20);
    CHECK(languages > 20);
    CHECK(translations > 500);
}
