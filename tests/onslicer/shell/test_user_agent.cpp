#include <catch2/catch.hpp>

#include "onslicer/shell/UserAgent.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <iterator>
#include <set>
#include <string>

using Slic3r::Onslicer::own_user_agent;

namespace {
const std::string own = "Onslicer/1.2 (fork of Bambu Studio 1.2)";
}

TEST_CASE("A web view has the fork's name and not the official app's", "[user_agent]")
{
    CHECK(own_user_agent("Mozilla/5.0 (Macintosh) AppleWebKit/605 (KHTML, like Gecko) BBL-Slicer/v1.2 (dark) BBL-Language/en", own) ==
          "Mozilla/5.0 (Macintosh) AppleWebKit/605 (KHTML, like Gecko) " + own + " (dark)");
    CHECK(own_user_agent("Mozilla/5.0 Edg/107.0.1 BBL-Slicer/v1.2 (light) BBL-Language/de", own) == "Mozilla/5.0 Edg/107.0.1 " + own + " (light)");
}

TEST_CASE("Upstream's changes to the user agent do not bring its name back", "[user_agent]")
{
    CHECK(own_user_agent("Mozilla/5.0 (light)", own) == "Mozilla/5.0 (light) " + own);
    CHECK(own_user_agent("BBL-Studio/v2 Mozilla/5.0 (BBL-Slicer/v3;", own) == own + " Mozilla/5.0");
    CHECK(own_user_agent("", own) == own);
    const std::string once = own_user_agent("Mozilla/5.0 BBL-Slicer/v1.2 (dark)", own);
    CHECK(own_user_agent(once, own) == once);
}

TEST_CASE("Every web view passes the place where the name is set", "[user_agent][hooks]")
{
    boost::filesystem::ifstream in(boost::filesystem::path(ONSLICER_SOURCE_DIR) / "src/slic3r/GUI/Widgets/WebView.cpp", std::ios::binary);
    const std::string           text((std::istreambuf_iterator<char>(in)), {});
    const size_t                hook = text.find("#include \"slic3r/GUI/onslicer/WebUserAgent.hpp\"");
    REQUIRE(hook != std::string::npos);
    size_t calls = 0;
    for (size_t at = text.find("SetUserAgent(wxString"); at != std::string::npos; at = text.find("SetUserAgent(wxString", at + 1), ++calls)
        CHECK(at > hook);
    CHECK(calls > 0);
    // The classes of upstream that have the function come first: the hook would rename them.
    CHECK(text.find("bool SetUserAgent(", hook) == std::string::npos);
    CHECK(text.find("BBL-") > hook);
}

// Windows keeps the data of a web view in a folder that the maker of the view chooses. new_web_view() and WebView.cpp name
// the one of the fork.
TEST_CASE("Web views are made in two places only", "[webdata][hooks]")
{
    namespace fs = boost::filesystem;
    std::set<std::string> places;
    for (const fs::directory_entry &entry : fs::recursive_directory_iterator(fs::path(ONSLICER_SOURCE_DIR) / "src/slic3r")) {
        const std::string type = entry.path().extension().string();
        if (type != ".cpp" && type != ".mm")
            continue;
        fs::ifstream      in(entry.path(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        if (text.find("wxWebView::New(") != std::string::npos)
            places.insert(entry.path().filename().string());
    }
    CHECK(places == std::set<std::string>{ "OwnTraces.cpp", "WebView.cpp" });
}
