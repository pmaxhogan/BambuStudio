#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <iterator>
#include <set>
#include <string>

// Only the app shows these pages, so they do not look at the user agent.
TEST_CASE("The bundled pages do not look at the user agent", "[hooks]")
{
    for (const char *file : { "guide/js/globalapi.js", "helio/js/index.js", "include/globalapi.js", "login/js/globalapi.js" }) {
        INFO(file);
        boost::filesystem::ifstream in(boost::filesystem::path(ONSLICER_SOURCE_DIR) / "resources/web" / file, std::ios::binary);
        const std::string           text((std::istreambuf_iterator<char>(in)), {});
        const size_t                begin = text.find("function IsInSlicer()");
        REQUIRE(begin != std::string::npos);
        const std::string body = text.substr(begin, text.find('}', begin) - begin);
        CHECK(body.find("userAgent") == std::string::npos);
        CHECK(body.find("true") != std::string::npos);
    }
}

// After a change of the theme the app gives every web view its user agent again. The window with the check keeps its name.
TEST_CASE("A change of the theme leaves the check's window its name", "[hooks]")
{
    boost::filesystem::ifstream in(boost::filesystem::path(ONSLICER_SOURCE_DIR) / "src/slic3r/GUI/Widgets/WebView.cpp", std::ios::binary);
    const std::string           text((std::istreambuf_iterator<char>(in)), {});
    const size_t                begin = text.find("void WebView::RecreateAll()");
    REQUIRE(begin != std::string::npos);
    const std::string body = text.substr(begin, text.find("\n}", begin) - begin);
    size_t set = 0, kept = 0;
    for (size_t at = body.find("SetUserAgent("); at != std::string::npos; at = body.find("SetUserAgent(", at + 1)) ++set;
    for (size_t at = body.find("    webView->SetUserAgent(Slic3r::GUI::Onslicer::keep_own_name(webView, "); at != std::string::npos; at = body.find("    webView->SetUserAgent(Slic3r::GUI::Onslicer::keep_own_name(webView, ", at + 1)) ++kept;
    CHECK(set == 1);
    CHECK(kept == 1);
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
