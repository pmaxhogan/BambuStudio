#include <catch2/catch.hpp>

#include "onslicer/update/Update.hpp"

#include <nlohmann/json.hpp>

using namespace Slic3r::Onslicer;
using nlohmann::json;

namespace {

const std::string BASE = "https://github.com/pmaxhogan/BambuStudio/releases/download/";
const Feed        FEED{ BASE + "x", BASE, false };

json good()
{
    return { { "schema", 1 }, { "version", "02.09.02.65" }, { "build", 12 }, { "tag", "onslicer-v02.09.02.65-b12" },
             { "notes", "- one\n- two" }, { "notes_url", "https://github.com/pmaxhogan/BambuStudio/releases/tag/t" },
             { "min_os", { { "macos", "11.0" }, { "windows", "10.0" } } },
             { "assets", { { "macos-arm64", { { "name", "a.zip" }, { "url", BASE + "t/a.zip" }, { "size", 1000 }, { "sha256", std::string(64, 'A') } } } } } };
}

CheckResult read(const json &j, int build = 11, const std::string &platform = "macos-arm64", const std::string &os = "27.2") { return read_manifest(j.dump(), FEED, build, platform, os); }

} // namespace

TEST_CASE("A newer build is offered", "[update][manifest]")
{
    const CheckResult r = read(good());
    CHECK(r.error.empty());
    REQUIRE(r.release);
    CHECK(r.release->build == 12);
    CHECK(r.release->version == "02.09.02.65");
    CHECK(r.release->notes == "- one\n- two");
    CHECK(r.release->size == 1000);
    CHECK(r.release->sha256 == std::string(64, 'a'));
    CHECK(r.release->package_url == BASE + "t/a.zip");
}

TEST_CASE("No offer, and no error, when there is nothing for this computer", "[update][manifest]")
{
    for (const CheckResult &r : { read(good(), 12), read(good(), 13), read(good(), 11, "windows-x64"), read(good(), 11, "macos-arm64", "10.15.7") }) {
        CHECK_FALSE(r.release);
        CHECK(r.error.empty());
    }
    json j = good();
    // Builds for one system can come days before those for the other.
    j["assets"]["windows-x64"] = nullptr;
    CHECK(read(j).release);
    CHECK_FALSE(read(j, 11, "windows-x64").release);
    CHECK(read(j, 11, "windows-x64").error.empty());
    j["assets"] = json::object();
    CHECK_FALSE(read(j).release);
    CHECK(read(j).error.empty());
    j.erase("assets");
    CHECK_FALSE(read(j).release);
    CHECK(read(j).error.empty());
    j                    = good();
    j["min_os"]["macos"] = "27.10";
    CHECK_FALSE(read(j).release); // 27.2 is older than 27.10
    j["min_os"]["macos"] = "27.2.0";
    CHECK(read(j).release);
    j.erase("min_os");
    CHECK(read(j).release);
}

TEST_CASE("A manifest that is wrong gives an error and no offer", "[update][manifest]")
{
    std::vector<json> wrong(12, good());
    json &a = wrong[0]["assets"]["macos-arm64"];
    a["url"] = "https://example.com/a.zip";
    wrong[1]["assets"]["macos-arm64"]["url"]    = "http://github.com/pmaxhogan/BambuStudio/releases/download/t/a.zip";
    wrong[2]["assets"]["macos-arm64"]["url"]    = BASE + "../../../../someone/else.zip";
    wrong[3]["assets"]["macos-arm64"]["sha256"] = "abc";
    wrong[4]["assets"]["macos-arm64"]["sha256"] = std::string(64, 'x');
    wrong[5]["assets"]["macos-arm64"]["size"]   = 0;
    wrong[6]["assets"]["macos-arm64"]["size"]   = -5;
    wrong[7]["assets"]["macos-arm64"]["size"]   = "1000";
    wrong[8]["assets"]["macos-arm64"]           = "a.zip";
    wrong[9]["schema"]                          = 2;
    wrong[10]["build"]                          = "12";
    wrong[11].erase("version");
    for (const json &j : wrong) {
        INFO(j.dump());
        const CheckResult r = read(j);
        CHECK_FALSE(r.release);
        CHECK_FALSE(r.error.empty());
    }
    for (const std::string text : { "", "<html>", "[]", "null", "{}", "{\"schema\":1" }) {
        const CheckResult r = read_manifest(text, FEED, 1, "macos-arm64", "27.2");
        CHECK_FALSE(r.release);
        CHECK_FALSE(r.error.empty());
    }
}

TEST_CASE("A manifest that is too deep, too long or no JSON is refused", "[update][manifest]")
{
    const auto  nested = [](size_t levels) { std::string text = good().dump(); text.pop_back(); return text + ",\"new\":" + std::string(levels, '[') + std::string(levels, ']') + "}"; };
    const auto  refuse = [](const std::string &text) {
        INFO(text.substr(0, 60) << " (" << text.size() << " bytes)");
        const CheckResult r = read_manifest(text, FEED, 11, "macos-arm64", "27.2");
        CHECK_FALSE(r.release);
        CHECK(r.error == "the release information cannot be read");
    };
    const std::string text = good().dump();
    refuse(nested(100000));
    refuse(nested(100));
    refuse(text + std::string(256 * 1024, ' '));
    for (const size_t cut : { size_t(0), size_t(1), text.size() / 2, text.size() - 1 }) refuse(text.substr(0, cut));
    refuse("<html>Not Found</html>");
    refuse("[]");
    refuse("12");
    // Room for something new in a later release.
    CHECK(read_manifest(nested(20), FEED, 11, "macos-arm64", "27.2").release);
}

TEST_CASE("A manifest with the wrong kind of value never gives an offer that cannot be used", "[update][manifest]")
{
    const json wrong[] = { 7, -1, 1.5, true, nullptr, "text", json::array({ 1 }), { { "a", 1 } } };
    for (const char *key : { "schema", "version", "build", "tag", "published_at", "notes", "notes_url", "min_os", "assets" })
        for (const json &value : wrong) {
            json j = good();
            j[key] = value;
            INFO(key << ": " << value.dump());
            const CheckResult r = read(j);
            if (r.release) { // only what is no more than text for the user
                CHECK(r.release->build == 12);
                CHECK(r.release->version == (std::string(key) == "version" ? "text" : "02.09.02.65"));
                CHECK(r.release->package_url == BASE + "t/a.zip");
            }
        }
    for (const char *key : { "url", "size", "sha256" })
        for (const json &value : wrong) {
            json j = good();
            j["assets"]["macos-arm64"][key] = value;
            INFO(key << ": " << value.dump());
            CHECK((!read(j).release || (std::string(key) == "size" && value == 7)));
        }
    for (const json &value : wrong) {
        json j = good();
        j["assets"]["macos-arm64"] = value;
        INFO(value.dump());
        CHECK_FALSE(read(j).release);
    }
}

TEST_CASE("Only https in a release build, and a computer has a key and a version", "[update][manifest]")
{
    CHECK(release_feed().manifest_url.rfind("https://github.com/pmaxhogan/BambuStudio/", 0) == 0);
    CHECK_FALSE(release_feed().allow_http);
    CHECK(build_number() == 0);
    CHECK(platform_key().find('-') != std::string::npos);
#if defined(_WIN32) || defined(__APPLE__)
    CHECK(os_version().find('.') != std::string::npos);
#endif
}
