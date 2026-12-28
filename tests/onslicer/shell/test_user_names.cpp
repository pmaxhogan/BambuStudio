// The settings folder is below the user's home folder, whose name can have any letters.
#include <catch2/catch.hpp>

#include <condition_variable>
#include <mutex>

#include <boost/filesystem.hpp>
#include <boost/nowide/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include "onslicer/shell/EngineHost.hpp"
#include "onslicer/shell/LinkFile.hpp"
#include "onslicer/shell/SettingsFolder.hpp"

namespace fs = boost::filesystem;
using namespace Onslicer;

TEST_CASE("Folders with letters outside ASCII", "[names]")
{
    boost::nowide::nowide_filesystem(); // as the app does at its start: paths are UTF-8, also on Windows
    const fs::path root = fs::temp_directory_path() / fs::unique_path("onslicer J\xC3\xBCrgen \xE5\xB1\xB1 %%%%%%%%");
    const auto     put  = [](const fs::path &file, const std::string &text) {
        fs::create_directories(file.parent_path());
        boost::nowide::ofstream(file.string(), std::ios::binary) << text;
    };

    const SettingsFolders folders = settings_folders(root / "BambuStudio");
    put(folders.stock / "BambuStudio.conf", R"({"app":{"language":"de","preset_folder":"123"}})");
    put(folders.stock / "user" / "123" / "process" / "Gr\xC3\xBCn.json", "{}");
    fs::create_directories(folders.own);
    REQUIRE(link_presets(folders) == LinkResult::Linked);
    CHECK(fs::exists(folders.own / "user" / "123" / "process" / "Gr\xC3\xBCn.json"));
    CHECK(stock_preset_folder(folders.stock) == "123");
    CHECK(import_settings_file(folders));
    CHECK(fs::exists(folders.own / "BambuStudio.conf"));
    unlink_presets(folders);
    CHECK_FALSE(is_link(folders.own / "user"));
    CHECK(fs::exists(folders.stock / "user" / "123" / "process" / "Gr\xC3\xBCn.json"));

    put(link_file(root), R"({"schema":"onslicer.link/1","project_id":"p_1"})");
    CHECK(read_project_id(link_file(root)) == "p_1");

    boost::system::error_code ec;
    fs::remove_all(root, ec);
}

// The copy of the engine stays: the system may still look at the file of a new program while it starts, so it must not go
// right after a run. It is only made again when the engine was built again.
static fs::path engine_in(const char *folder)
{
    const fs::path engine = ONSLICER_STUB_ENGINE;
    const fs::path copy   = engine.parent_path() / folder / engine.filename();
    if (!fs::exists(copy) || fs::last_write_time(copy) < fs::last_write_time(engine)) {
        fs::create_directories(copy.parent_path());
        fs::remove(copy); // a new file, because macOS remembers the signature of the old one
        fs::copy_file(engine, copy);
    }
    return copy;
}

TEST_CASE("The engine in a folder with letters outside ASCII", "[names][new-program]")
{
    boost::nowide::nowide_filesystem();
    // Its program, an argument and its log.
    const fs::path program = engine_in("onslicer J\xC3\xBCrgen \xE5\xB1\xB1");
    const fs::path root    = fs::temp_directory_path() / fs::unique_path("onslicer J\xC3\xBCrgen \xE5\xB1\xB1 %%%%%%%%");
    fs::create_directories(root);
    EngineConfig config;
    config.command       = { program.string(), "serve", (root / "data").string() };
    config.log_file      = root / "engine.log";
    config.start_timeout = std::chrono::seconds(15);
    std::mutex              mutex;
    std::condition_variable changed;
    EngineStatus            last;
    {
        EngineHost host(config, [&](const EngineStatus &status) {
            std::lock_guard<std::mutex> lock(mutex);
            last = status;
            changed.notify_all();
        });
        host.start();
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(20), [&] { return last.state == EngineStatus::Running || last.state == EngineStatus::Failed; });
        CHECK(last.message.empty());
        CHECK(last.state == EngineStatus::Running);
        lock.unlock();
        host.stop();
    }
    CHECK(fs::file_size(config.log_file) > 0);

    boost::system::error_code ec;
    fs::remove_all(root, ec);
}
