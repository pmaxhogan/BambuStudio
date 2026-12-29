#include <catch2/catch.hpp>

#include "onslicer/theme/Names.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

using namespace Onslicer::Theme;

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
    CHECK(wrap_texts(code, { "\"Bambu Studio one\"", "\"Bambu Studio \\\"two\\\" (\"", "wxString(NAME)" }) ==
          "a(::Onslicer::ours(_L(\"Bambu Studio one\")), _L(\"Bambu Studio one, and more\"), L(\"Bambu Studio one\"));\n"
          "b(::Onslicer::ours(_u8L(\"Bambu Studio \\\"two\\\" (\"\n  \"three)\")), ::Onslicer::ours(wxString(NAME)) + x);\n");
    CHECK(wrap_texts(code, {}) == code);
    CHECK_THROWS_WITH(wrap_texts(code, { "\"gone\"" }), Catch::Contains("gone"));
    CHECK_THROWS_AS(wrap_texts("L(\"x\")", { "\"x\"" }), std::runtime_error);
    CHECK_THROWS_AS(wrap_texts("_L(\"x\" MACRO)", { "\"x\"" }), std::runtime_error);
}

// Two calls can start with the same literal, and only one of them name the app: one call for each line has to.
TEST_CASE("Every listed text of the C++ files is there and has upstream's name", "[names]")
{
    std::istringstream lines(read("onslicer/theme/names.txt"));
    std::string        line;
    size_t             count = 0;
    while (std::getline(lines, line)) {
        if (line.rfind("src/", 0) != 0)
            continue;
        INFO(line);
        const std::string at    = line.substr(0, line.find(": "));
        std::string       entry = line.substr(at.size() + 2), wrapped;
        if (!entry.empty() && entry.back() == '\r')
            entry.pop_back();
        REQUIRE_NOTHROW(wrapped = wrap_texts(read(at), { entry }));
        const std::string open  = "::Onslicer::ours(";
        bool              named = false;
        for (size_t begin = wrapped.find(open); begin != std::string::npos; begin = wrapped.find(open, begin + 1)) {
            size_t end = begin + open.size();
            for (int depth = 1; end < wrapped.size() && depth > 0; ++end)
                if (wrapped[end] == '"') {
                    for (++end; end < wrapped.size() && wrapped[end] != '"'; ++end)
                        if (wrapped[end] == '\\')
                            ++end;
                } else
                    depth += wrapped[end] == '(' ? 1 : wrapped[end] == ')' ? -1 : 0;
            const std::string call = wrapped.substr(begin, end - begin);
            for (const char *name : { "SLIC3R_APP_NAME", "Bambu Studio", "BambuStudio" })
                named = named || call.find(name) != std::string::npos;
        }
        CHECK(named);
        ++count;
    }
    CHECK(count > 30);
}
