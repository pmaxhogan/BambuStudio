#include <catch2/catch.hpp>

#include "onslicer/theme/Names.hpp"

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
