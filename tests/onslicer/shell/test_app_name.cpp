// The app gives itself a display name of its own, for the menus. The folders and files that it shares with the official
// app go by the other name, which stays.
#include <catch2/catch.hpp>

#include "onslicer/theme/Ours.hpp"

#include <wx/app.h>
#include <wx/stdpaths.h>

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <iterator>
#include <string>

namespace {
struct NamedApp : wxAppConsole
{
    int OnRun() override { return 0; }
};
}

TEST_CASE("A display name of its own moves no folder of the app", "[app_name]")
{
    wxAppConsole *const before = wxAppConsole::GetInstance();
    {
        NamedApp app;
        wxAppConsole::SetInstance(&app);
        app.SetAppName("BambuStudio");
        const wxString data = wxStandardPaths::Get().GetUserDataDir(), local = wxStandardPaths::Get().GetUserLocalDataDir(),
                       config = wxStandardPaths::Get().GetUserConfigDir();
        app.SetAppDisplayName("Onslicer");
        CHECK(app.GetAppDisplayName() == "Onslicer");
        CHECK(app.GetAppName() == "BambuStudio");
        CHECK(wxStandardPaths::Get().GetUserDataDir() == data);
        CHECK(wxStandardPaths::Get().GetUserLocalDataDir() == local);
        CHECK(wxStandardPaths::Get().GetUserConfigDir() == config);
        CHECK(data.EndsWith("BambuStudio"));
    }
    wxAppConsole::SetInstance(before);
}

// Only wx reads the display name, for labels and titles. Code of the app that read it would follow the fork's name.
TEST_CASE("No code of the app reads the display name", "[app_name]")
{
    namespace fs = boost::filesystem;
    size_t files = 0;
    for (const char *folder : { "src", "onslicer" })
        for (fs::recursive_directory_iterator it(fs::path(ONSLICER_SOURCE_DIR) / folder), end; it != end; ++it) {
            const std::string extension = it->path().extension().string();
            if (it->path().filename() == "node_modules" || it->path().filename() == "target") {
                it.disable_recursion_pending();
                continue;
            }
            if (extension != ".cpp" && extension != ".hpp" && extension != ".h" && extension != ".mm")
                continue;
            fs::ifstream      in(it->path(), std::ios::binary);
            const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
            INFO(it->path().string());
            CHECK(text.find("GetAppDisplayName") == std::string::npos);
            ++files;
        }
    CHECK(files > 500);
}

TEST_CASE("A listed text shows the fork's name, also in a translation that changes upstream's", "[app_name]")
{
    CHECK(Onslicer::ours(wxString("Keep only one Bambu Studio instance")) == "Keep only one Onslicer instance");
    CHECK(Onslicer::ours("BambuStudio - Settings") == "Onslicer - Settings");
    CHECK(Onslicer::ours(wxString::FromUTF8("Bambu St\xC3\xBC" "dyo")) == "Onslicer");
    CHECK(Onslicer::ours(std::string("Studio Bambu, Bambu Lab")) == "Onslicer, Bambu Lab");
}
