#include <catch2/catch.hpp>

#include "onslicer/shell/ClientChoice.hpp"
#include "onslicer/shell/UserAgent.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <iterator>
#include <set>
#include <string>

using namespace Slic3r::Onslicer;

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

TEST_CASE("A web view takes the user agent that the user chose", "[user_agent]")
{
    // Also a short one that is a part of another word. A second time changes nothing.
    for (const std::string chosen : { "MyFork/3", "My Fork (test)", "a" }) {
        INFO(chosen);
        const std::string once = own_user_agent("Mozilla/5.0 (Macintosh) BBL-Slicer/v1.2 (dark) BBL-Language/en", chosen);
        CHECK(once == "Mozilla/5.0 (Macintosh) " + chosen + " (dark)");
        CHECK(own_user_agent(once, chosen) == once);
    }
}

TEST_CASE("The name in web requests is the user's one or the fork's own", "[user_agent]")
{
    CHECK(client_text("MyFork", own) == "MyFork");
    CHECK(client_text("  My Fork/2 (test)  ", own) == "My Fork/2 (test)");
    CHECK(client_text(std::string(200, 'a'), own) == std::string(200, 'a'));
    SECTION("nothing chosen")
    {
        CHECK(client_text("", own) == own);
        CHECK(client_text("   ", own) == own);
    }
    SECTION("a text that cannot be sent")
    {
        CHECK(client_text("MyFork\r\nX-Other: 1", own) == own); // it would be one more header
        CHECK(client_text("MyFork\n", own) == own);
        CHECK(client_text("My\tFork", own) == own);
        CHECK(client_text(std::string("My\0Fork", 7), own) == own);
        CHECK(client_text("My\x7f" "Fork", own) == own);
        CHECK(client_text("F\xc3\xb6rk", own) == own);
        CHECK(client_text(std::string(201, 'a'), own) == own);
    }
}

TEST_CASE("The default names are the fork's honest ones, and the warning about others stays", "[user_agent][hooks]")
{
    const auto read = [](const char *file) {
        boost::filesystem::ifstream in(boost::filesystem::path(ONSLICER_SOURCE_DIR) / file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), {});
    };
    const std::string header = read("src/slic3r/GUI/onslicer/ClientName.hpp"), rows = read("src/slic3r/GUI/onslicer/ClientName.cpp");
    CHECK(header.find("#define ONSLICER_CLIENT_NAME \"Onslicer\"\n") != std::string::npos);
    CHECK(header.find("#define ONSLICER_USER_AGENT ONSLICER_CLIENT_NAME \"/\" SLIC3R_VERSION \" (fork of Bambu Studio \" SLIC3R_VERSION \")\"\n") != std::string::npos);
    CHECK(header.find("NOT TESTED and NOT RECOMMENDED") != std::string::npos);
    CHECK(rows.find("_L(\"Not recommended: a change here is not tested. ") != std::string::npos);
    // Without a choice of the user the names are these two.
    CHECK(rows.find("defaults{ ONSLICER_CLIENT_NAME, ONSLICER_USER_AGENT };") != std::string::npos);
    CHECK(rows.find("chosen_client_name(data_dir(), defaults)") != std::string::npos);
}

TEST_CASE("The app's name in web requests is one value", "[user_agent][hooks]")
{
    boost::filesystem::ifstream in(boost::filesystem::path(ONSLICER_SOURCE_DIR) / "src/slic3r/GUI/GUI_App.cpp", std::ios::binary);
    const std::string           text((std::istreambuf_iterator<char>(in)), {});
    const auto                  count = [&text](const std::string &what) {
        int n = 0;
        for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
            ++n;
        return n;
    };
    // One list has it, and everything that gets the list gets it unchanged.
    CHECK(count("\"X-BBL-Client-Name\"") == 1);
    CHECK(count("std::make_pair(\"X-BBL-Client-Name\", Onslicer::client_name().name)") == 1);
    CHECK(count("Http::set_extra_headers(extra_headers);") == 2);
    CHECK(count("m_agent->set_extra_http_header(extra_headers);") == 2);
}

TEST_CASE("The names in web requests are saved and read again", "[user_agent]")
{
    namespace fs = boost::filesystem;
    struct Folder
    {
        fs::path path = fs::temp_directory_path() / fs::unique_path("onslicer-client-%%%%%%%%");
        ~Folder() { boost::system::error_code ec; fs::remove_all(path, ec); }
    } folder;
    const ClientName defaults{ "Onslicer", own };
    const auto       names = [&] { return chosen_client_name(folder.path, defaults); };
    CHECK(names().name == "Onslicer"); // no file yet
    CHECK(names().user_agent == own);

    save_client_choice(folder.path, ClientNameKey, " MyFork ");
    CHECK(names().name == "MyFork");
    CHECK(names().user_agent == own); // each one by itself
    save_client_choice(folder.path, ClientAgentKey, "MyFork/3 (test)");
    CHECK(names().user_agent == "MyFork/3 (test)");

    SECTION("a text that cannot be sent leaves the choice before")
    {
        for (const std::string &refused : { std::string("My\nFork"), std::string("\t"), std::string("\r\n"), std::string(201, 'a') }) {
            save_client_choice(folder.path, ClientNameKey, refused);
            CHECK(names().name == "MyFork");
        }
    }
    SECTION("an empty field is the default again")
    {
        const std::string empty = GENERATE("", "   ");
        save_client_choice(folder.path, ClientNameKey, empty);
        CHECK(names().name == "Onslicer");
        CHECK(names().user_agent == "MyFork/3 (test)");
    }
    SECTION("a settings file that was changed by hand")
    {
        const ForkSettings settings(folder.path);
        REQUIRE(settings.set(ClientSection, ClientNameKey, "MyFork\r\nX-Other: 1"));
        CHECK(names().name == "Onslicer");
        REQUIRE(settings.set(ClientSection, ClientNameKey, 3));
        CHECK(names().name == "Onslicer");
    }
}

// The user can choose any name, so a page of the app must not look for one.
TEST_CASE("The bundled pages do not ask for a name in the user agent", "[user_agent][hooks]")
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
