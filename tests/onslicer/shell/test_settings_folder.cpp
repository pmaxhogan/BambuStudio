#include <catch2/catch.hpp>

#include <fstream>
#include <map>
#include <sstream>

#include <boost/filesystem.hpp>

#include "onslicer/handoff/ForkSettings.hpp"
#include "deep_text.hpp"
#include "libslic3r/onslicer/Json.hpp"
#include "onslicer/shell/SettingsFolder.hpp"

namespace fs = boost::filesystem;
using namespace Onslicer;
using json = nlohmann::json;

namespace {

struct TempRoot
{
    fs::path path = fs::temp_directory_path() / fs::unique_path("onslicer-shell-%%%%%%%%");
    TempRoot() { fs::create_directories(path); }
    ~TempRoot()
    {
        boost::system::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write(const fs::path &file, const std::string &text)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file.string(), std::ios::binary) << text;
}

std::string read(const fs::path &file)
{
    std::ifstream     in(file.string(), std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

SettingsFolders folders_in(const TempRoot &root) { return settings_folders(root.path / "BambuStudio"); }

} // namespace

TEST_CASE("Settings mode: only the exact word shares", "[settings]")
{
    CHECK(parse_settings_mode(nullptr, SettingsMode::Own) == SettingsMode::Own);
    CHECK(parse_settings_mode(nullptr, SettingsMode::Shared) == SettingsMode::Shared);
    CHECK(parse_settings_mode("", SettingsMode::Shared) == SettingsMode::Shared);
    CHECK(parse_settings_mode("shared", SettingsMode::Own) == SettingsMode::Shared);
    CHECK(parse_settings_mode("own", SettingsMode::Shared) == SettingsMode::Own);
    CHECK(parse_settings_mode("Shared", SettingsMode::Shared) == SettingsMode::Own);
    CHECK(parse_settings_mode("1", SettingsMode::Shared) == SettingsMode::Own);
}

TEST_CASE("Sharing is off until the user turns it on", "[settings]")
{
    TempRoot                          root;
    const SettingsFolders             folders = folders_in(root);
    const Slic3r::Onslicer::ForkSettings settings(folders.own);
    CHECK(chosen_settings_mode(folders.own, SettingsMode::Own) == SettingsMode::Own); // no file
    REQUIRE(settings.set("handoff", "target", "ask"));
    CHECK(chosen_settings_mode(folders.own, SettingsMode::Own) == SettingsMode::Own); // no such key
    REQUIRE(settings.set(share_setting_section(), share_setting_key(), true));
    CHECK(chosen_settings_mode(folders.own, SettingsMode::Own) == SettingsMode::Shared);
    REQUIRE(settings.set(share_setting_section(), share_setting_key(), false));
    CHECK(chosen_settings_mode(folders.own, SettingsMode::Shared) == SettingsMode::Own);
    write(settings.file(), "{\"settings\": {\"share_with_stock\": \"yes\"}}");
    CHECK(chosen_settings_mode(folders.own, SettingsMode::Own) == SettingsMode::Own);
    write(settings.file(), "{broken");
    CHECK(chosen_settings_mode(folders.own, SettingsMode::Own) == SettingsMode::Own);
}

TEST_CASE("The whole start, with the user's choice", "[settings]")
{
    // Not the folder of a real installation: the names below are made up in a temporary folder.
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.stock / "BambuStudio.conf", "{\"app\": {\"units\": \"1\"}}");
    fs::create_directories(folders.stock / "user" / "default");
    const std::string stock = folders.stock.string();

    CHECK(prepare_settings_folder(stock) == folders.own.string());
    CHECK_FALSE(is_link(folders.own / "user"));
    CHECK_FALSE(fs::exists(folders.own / "BambuStudio.conf"));

    REQUIRE(Slic3r::Onslicer::ForkSettings(folders.own).set(share_setting_section(), share_setting_key(), true));
    prepare_settings_folder(stock);
    CHECK(is_link(folders.own / "user"));
    CHECK(shared_preset_folder() == "default");
    CHECK(json::parse(read(folders.own / "BambuStudio.conf"))["app"]["units"] == "1");

    REQUIRE(Slic3r::Onslicer::ForkSettings(folders.own).set(share_setting_section(), share_setting_key(), false));
    prepare_settings_folder(stock);
    CHECK_FALSE(is_link(folders.own / "user"));
    CHECK(fs::is_directory(folders.stock / "user" / "default"));
}

namespace {

// Every file, folder and link below a folder, with what is in it. Links are not followed.
std::map<std::string, std::string> all_of(const fs::path &folder)
{
    std::map<std::string, std::string> all;
    if (!fs::exists(folder))
        return all;
    for (auto entry = fs::recursive_directory_iterator(folder); entry != fs::recursive_directory_iterator(); ++entry) {
        const fs::path &path = entry->path();
        all[path.string()]   = is_link(path) ? "link" : fs::is_directory(path) ? "folder" : read(path);
    }
    return all;
}

} // namespace

TEST_CASE("Sharing that does not work leaves a reason and touches nothing of the stock app", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.stock / "BambuStudio.conf", "{\"app\": {\"units\": \"1\"}}");
    write(folders.stock / "user" / "default" / "filament" / "PLA.json", "{\"name\": \"PLA\"}");
    REQUIRE(Slic3r::Onslicer::ForkSettings(folders.own).set(share_setting_section(), share_setting_key(), true));
    SharingProblem::Kind expected = SharingProblem::NotShared;

    SECTION("it works") { expected = SharingProblem::None; }
    SECTION("the stock app has no presets") { fs::remove_all(folders.stock / "user"); }
    SECTION("the stock app has no settings file") { fs::remove(folders.stock / "BambuStudio.conf"); }
    SECTION("the stock app's settings file is broken") { write(folders.stock / "BambuStudio.conf", "{\"app\": "); }
    SECTION("the presets that the settings name are not there") { write(folders.stock / "BambuStudio.conf", "{\"app\": {\"preset_folder\": \"123\"}}"); }
    SECTION("there are two sets of own presets")
    {
        write(folders.own / "user" / "default" / "a.json", "{}");
        write(folders.own / "user.own" / "default" / "b.json", "{}");
    }
    SECTION("the own settings file is broken")
    {
        write(folders.own / "BambuStudio.conf", "{\"app\": ");
        expected = SharingProblem::OnlyPresets;
    }
#ifndef _WIN32
    SECTION("nothing can be written into the own folder")
    {
        fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
    }
    SECTION("own presets cannot be moved away")
    {
        write(folders.own / "user" / "default" / "a.json", "{}");
        fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
    }
    SECTION("a link to somewhere else cannot be taken away")
    {
        fs::create_directories(root.path / "elsewhere");
        fs::create_directory_symlink(root.path / "elsewhere", folders.own / "user");
        fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
        expected = SharingProblem::OldLink;
    }
    SECTION("the link cannot be taken away again")
    {
        prepare_settings_folder(folders.stock.string());
        write(folders.stock / "BambuStudio.conf", "{\"app\": ");
        fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
        expected = SharingProblem::StillLinked;
    }
    SECTION("a link to a place that is gone cannot be taken away")
    {
        fs::create_directory_symlink(root.path / "gone", folders.own / "user");
        fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
        expected = SharingProblem::OldLink;
    }
    SECTION("no copy of the settings can be written")
    {
        prepare_settings_folder(folders.stock.string());
        write(folders.stock / "BambuStudio.conf", "{\"app\": {\"units\": \"0\"}}");
        fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
        expected = SharingProblem::OnlyPresets;
    }
#endif

    const auto before = all_of(folders.stock);
    CHECK(prepare_settings_folder(folders.stock.string()) == folders.own.string());
    fs::permissions(folders.own, fs::owner_all);
    CHECK(all_of(folders.stock) == before);
    CHECK(sharing_problem().kind == expected);
    CHECK(sharing_problem().reason.empty() == (expected == SharingProblem::None));
    CHECK(shared_preset_folder().empty() == (expected != SharingProblem::None && expected != SharingProblem::OnlyPresets));
    // Whose presets the app reads.
    boost::system::error_code gone;
    CHECK(fs::equivalent(folders.own / "user", folders.stock / "user", gone) ==
          (expected == SharingProblem::None || expected == SharingProblem::OnlyPresets || expected == SharingProblem::StillLinked));
    CHECK(is_link(folders.own / "user") == (expected != SharingProblem::NotShared)); // "uses its own ones"

    // Not asked for: no problem either.
    REQUIRE(Slic3r::Onslicer::ForkSettings(folders.own).set(share_setting_section(), share_setting_key(), false));
    prepare_settings_folder(folders.stock.string());
    CHECK(sharing_problem().kind == SharingProblem::None);
    CHECK(all_of(folders.stock) == before);
}

#ifndef _WIN32
TEST_CASE("Sharing that cannot be turned off leaves a reason and touches nothing of the stock app", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.stock / "BambuStudio.conf", "{\"app\": {\"units\": \"1\"}}");
    write(folders.stock / "user" / "default" / "filament" / "PLA.json", "{\"name\": \"PLA\"}");
    const Slic3r::Onslicer::ForkSettings settings(folders.own);
    REQUIRE(settings.set(share_setting_section(), share_setting_key(), true));
    prepare_settings_folder(folders.stock.string());
    REQUIRE(sharing_problem().kind == SharingProblem::None);
    REQUIRE(settings.set(share_setting_section(), share_setting_key(), false));

    SharingProblem::Kind expected = SharingProblem::StillShared;
    SECTION("the link cannot be taken away") {}
    SECTION("a link to somewhere else cannot be taken away") // these are not the stock app's presets
    {
        fs::remove(folders.own / "user");
        fs::create_directories(root.path / "elsewhere");
        fs::create_directory_symlink(root.path / "elsewhere", folders.own / "user");
        expected = SharingProblem::None;
    }
    const auto before = all_of(folders.stock);
    fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
    prepare_settings_folder(folders.stock.string());
    fs::permissions(folders.own, fs::owner_all);
    CHECK(sharing_problem().kind == expected);
    CHECK(sharing_problem().reason.empty() == (expected == SharingProblem::None));
    CHECK(fs::equivalent(folders.own / "user", folders.stock / "user") == (expected == SharingProblem::StillShared));
    CHECK(all_of(folders.stock) == before);

    prepare_settings_folder(folders.stock.string()); // now it can be taken away
    CHECK(sharing_problem().kind == SharingProblem::None);
    CHECK_FALSE(is_link(folders.own / "user"));
    CHECK(all_of(folders.stock) == before);
}
#endif

TEST_CASE("A choice about sharing that cannot be read has a reason of its own", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.stock / "BambuStudio.conf", "{\"app\": {\"units\": \"1\"}}");
    write(folders.stock / "user" / "default" / "filament" / "PLA.json", "{\"name\": \"PLA\"}");
    REQUIRE(Slic3r::Onslicer::ForkSettings(folders.own).set(share_setting_section(), share_setting_key(), true));
    prepare_settings_folder(folders.stock.string());
    REQUIRE(sharing_problem().kind == SharingProblem::None);
    REQUIRE(is_link(folders.own / "user"));

    write(folders.own / "onslicer" / "settings.json", "{\"settings\": {\"share_wi");
    const auto before = all_of(folders.stock);
#ifndef _WIN32
    fs::permissions(folders.own, fs::owner_read | fs::owner_exe);
    prepare_settings_folder(folders.stock.string());
    fs::permissions(folders.own, fs::owner_all);
    CHECK(sharing_problem().kind == SharingProblem::ChoiceUnknownLinked);
    CHECK(fs::equivalent(folders.own / "user", folders.stock / "user"));
#endif
    prepare_settings_folder(folders.stock.string());
    CHECK(sharing_problem().kind == SharingProblem::ChoiceUnknown);
    CHECK_FALSE(sharing_problem().reason.empty());
    CHECK_FALSE(is_link(folders.own / "user"));
    CHECK(shared_preset_folder().empty());
    CHECK(all_of(folders.stock) == before);

    fs::remove(folders.own / "onslicer" / "settings.json"); // nobody chose anything
    prepare_settings_folder(folders.stock.string());
    CHECK(sharing_problem().kind == SharingProblem::None);

#ifndef _WIN32
    // Nobody can look into the folder with the choice, so it is not known whether there is one.
    REQUIRE(Slic3r::Onslicer::ForkSettings(folders.own).set(share_setting_section(), share_setting_key(), true));
    prepare_settings_folder(folders.stock.string());
    REQUIRE(is_link(folders.own / "user"));
    fs::permissions(folders.own / "onslicer", fs::no_perms);
    prepare_settings_folder(folders.stock.string());
    fs::permissions(folders.own / "onslicer", fs::owner_all);
    CHECK(sharing_problem().kind == SharingProblem::ChoiceUnknown);
    CHECK_FALSE(is_link(folders.own / "user"));
#endif
}

TEST_CASE("Both readers of settings.json take the same files", "[settings]")
{
    TempRoot                             root;
    const SettingsFolders                folders = folders_in(root);
    const Slic3r::Onslicer::ForkSettings settings(folders.own);
    const std::string                    whole = "{\"settings\": {\"share_with_stock\": false}}";
    // Not read: the default, here to share. Read: the choice in the file.
    const auto check = [&](const std::string &text, bool is_read) {
        INFO(text.substr(0, 80));
        write(settings.file(), text);
        CHECK((chosen_settings_mode(folders.own, SettingsMode::Shared) == SettingsMode::Own) == is_read);
        CHECK(settings.flag(share_setting_section(), share_setting_key(), true) == !is_read);
    };
    check(whole, true);
    check(whole + "\r\n\n", true);
    check(whole + "\n# MD5 checksum 0\n", false); // only the settings of the app have such a line
    check(whole + " }", false);
    check(whole + whole, false);
    check("[" + whole + "]", false);
    // The limits, from both sides. The file itself is one level.
    const auto nested = [](int levels) { return "{\"settings\": {\"share_with_stock\": false}, \"new\": " + deep_list(size_t(levels - 1)) + "}"; };
    check(nested(Slic3r::Recut::MaxJsonDepth), true);
    check(nested(Slic3r::Recut::MaxJsonDepth + 1), false);
    check(whole + std::string(Slic3r::Recut::MaxJsonBytes - whole.size(), ' '), true);
    check(whole + std::string(Slic3r::Recut::MaxJsonBytes - whole.size() + 1, ' '), false);
}

TEST_CASE("Sharing with an own folder that cannot be made", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.stock / "BambuStudio.conf", "{\"app\": {\"units\": \"1\"}}");
    write(folders.own, "a file"); // so the user's choice cannot be there either
    const auto before = all_of(folders.stock);
    CHECK(prepare_settings_folder(folders.stock.string()) == folders.own.string());
    CHECK(all_of(folders.stock) == before);
    CHECK(sharing_problem().kind == SharingProblem::None);
}

TEST_CASE("The fork's folder sits next to the stock app's", "[settings]")
{
    const SettingsFolders folders = settings_folders(fs::path("base") / "BambuStudio");
    CHECK(folders.stock == fs::path("base") / "BambuStudio");
    CHECK(folders.own == fs::path("base") / "Onslicer");

    const SettingsFolders moved = settings_folders(fs::path("base") / "BambuStudio", "elsewhere");
    CHECK(moved.stock == fs::path("elsewhere") / "BambuStudio");
    CHECK(moved.own == fs::path("elsewhere") / "Onslicer");
}

TEST_CASE("Linked presets are the stock app's files", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    fs::create_directories(folders.own);
    write(folders.stock / "user" / "123" / "process" / "a.json", "stock");

    REQUIRE(link_presets(folders) == LinkResult::Linked);
    CHECK(is_link(folders.own / "user"));
    CHECK(read(folders.own / "user" / "123" / "process" / "a.json") == "stock");

    write(folders.own / "user" / "123" / "process" / "b.json", "fork");
    CHECK(read(folders.stock / "user" / "123" / "process" / "b.json") == "fork");

    SECTION("a second start changes nothing")
    {
        CHECK(link_presets(folders) == LinkResult::Linked);
        CHECK(is_link(folders.own / "user"));
    }
    SECTION("unlinking leaves the stock app's files alone")
    {
        unlink_presets(folders);
        CHECK_FALSE(fs::exists(folders.own / "user"));
        CHECK(read(folders.stock / "user" / "123" / "process" / "a.json") == "stock");
    }
    SECTION("deleting the fork's folder leaves the stock app's files alone")
    {
        fs::remove_all(folders.own);
        CHECK(read(folders.stock / "user" / "123" / "process" / "a.json") == "stock");
    }
}

TEST_CASE("The fork's own presets survive sharing", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.stock / "user" / "123" / "a.json", "stock");
    write(folders.own / "user" / "default" / "mine.json", "mine");

    REQUIRE(link_presets(folders) == LinkResult::Linked);
    CHECK(read(folders.own / "user.own" / "default" / "mine.json") == "mine");
    CHECK_FALSE(fs::exists(folders.stock / "user" / "default"));

    unlink_presets(folders);
    CHECK_FALSE(is_link(folders.own / "user"));
    CHECK(read(folders.own / "user" / "default" / "mine.json") == "mine");
    CHECK_FALSE(fs::exists(folders.own / "user.own"));
}

TEST_CASE("Without stock presets nothing is linked", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.own / "user" / "default" / "mine.json", "mine");

    CHECK(link_presets(folders) == LinkResult::NoStockPresets);
    CHECK(read(folders.own / "user" / "default" / "mine.json") == "mine");
    CHECK_FALSE(fs::exists(folders.stock));
}

TEST_CASE("A link to a folder that is gone is replaced", "[settings]")
{
    TempRoot              root;
    const SettingsFolders old_place = settings_folders(root.path / "old" / "BambuStudio");
    write(old_place.stock / "user" / "a.json", "old");
    SettingsFolders folders = folders_in(root);
    fs::create_directories(folders.own);
    REQUIRE(link_presets({ folders.own, old_place.stock }) == LinkResult::Linked);
    fs::remove_all(root.path / "old");

    write(folders.stock / "user" / "a.json", "new");
    REQUIRE(link_presets(folders) == LinkResult::Linked);
    CHECK(read(folders.own / "user" / "a.json") == "new");
}

TEST_CASE("Settings are imported once per change", "[settings]")
{
    std::map<std::string, std::string> seen;
    json own   = json::object();
    json stock = { { "header", "Stock 1" },
                   { "app", { { "units", "0" }, { "dark_color_mode", "1" } } },
                   { "models", json::array({ { { "model", "M" } } }) },
                   { "presets", { { "machine", "A" } } } };

    import_settings(own, stock, seen);
    CHECK(own["app"]["units"] == "0");
    CHECK(own["models"] == stock["models"]);
    CHECK(own["presets"]["machine"] == "A");
    CHECK_FALSE(own.contains("header"));

    SECTION("a change in the fork stays")
    {
        own["app"]["units"] = "1";
        import_settings(own, stock, seen);
        CHECK(own["app"]["units"] == "1");
    }
    SECTION("a later change in the stock app wins")
    {
        own["app"]["units"]   = "1";
        stock["app"]["units"] = "2";
        import_settings(own, stock, seen);
        CHECK(own["app"]["units"] == "2");
        CHECK(own["app"]["dark_color_mode"] == "1");
    }
    SECTION("a setting that the stock app dropped stays in the fork")
    {
        stock["app"].erase("units");
        import_settings(own, stock, seen);
        CHECK(own["app"]["units"] == "0");
    }
}

TEST_CASE("The first settings make the fork's folder", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    write(folders.stock / "BambuStudio.conf", R"({"app": {"units": "1"}})");
    REQUIRE_FALSE(fs::exists(folders.own));
    REQUIRE(import_settings_file(folders));
    CHECK(json::parse(read(folders.own / "BambuStudio.conf"))["app"]["units"] == "1");
    CHECK(fs::exists(folders.own / "onslicer" / "stock-settings-seen.json"));
}

TEST_CASE("The fork's own values stay when it is not known which settings are new", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    const auto            own     = [&folders] { return read(folders.own / "BambuStudio.conf"); };
    write(folders.stock / "BambuStudio.conf", R"({"app": {"units": "1", "language": "de"}})");
    fs::create_directories(folders.own); // as prepare_settings_folder() does
    REQUIRE(import_settings_file(folders));
    write(folders.own / "BambuStudio.conf", R"({"app": {"units": "0", "language": "de", "sync_user_preset": false}})"); // units: changed in the fork
    const std::string before = own();
    const fs::path    seen   = folders.own / "onslicer" / "stock-settings-seen.json";
    REQUIRE(fs::exists(seen));

    SECTION("cut off") { write(seen, "{\"app/un"); }
    SECTION("empty") { write(seen, ""); }
    SECTION("nested too deep") { write(seen, "{\"x\": " + deep_list() + "}"); }
    write(folders.stock / "BambuStudio.conf", R"({"app": {"units": "1", "language": "fr"}})");
    CHECK_FALSE(import_settings_file(folders));
    CHECK(own() == before);

    CHECK(import_settings_file(folders)); // the next start
    CHECK(own() == before);
    write(folders.stock / "BambuStudio.conf", R"({"app": {"units": "1", "language": "it"}})");
    CHECK(import_settings_file(folders));
    CHECK(json::parse(own())["app"]["language"] == "it");
    CHECK(json::parse(own())["app"]["units"] == "0");
}

TEST_CASE("Settings are taken over with the list of seen ones or not at all", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    const fs::path        own = folders.own / "BambuStudio.conf", list = folders.own / "onslicer" / "stock-settings-seen.json";
    const std::string     mine = R"({"app": {"units": "0"}})";
    // Nothing can be written beside this file, so it cannot be replaced.
    const auto block   = [](const fs::path &file) { write(file.string() + ".new/in the way", ""); };
    const auto unblock = [](const fs::path &file) { fs::remove_all(file.string() + ".new"); };
    write(folders.stock / "BambuStudio.conf", R"({"app": {"units": "1"}})");
    write(own, mine);

    SECTION("the folder of the list cannot be made")
    {
        write(folders.own / "onslicer", "");
        CHECK_FALSE(import_settings_file(folders));
        CHECK(read(own) == mine);
    }
    SECTION("the list cannot be written")
    {
        block(list);
        CHECK_FALSE(import_settings_file(folders));
        CHECK(read(own) == mine);
        CHECK_FALSE(fs::exists(list));
    }
    SECTION("the first settings cannot be written")
    {
        block(own);
        CHECK_FALSE(import_settings_file(folders));
        CHECK(read(own) == mine);
        CHECK_FALSE(fs::exists(list));
        unblock(own);
        CHECK(import_settings_file(folders)); // the next start
        CHECK(json::parse(read(own))["app"]["units"] == "1");
    }
    SECTION("later settings cannot be written")
    {
        REQUIRE(import_settings_file(folders));
        const std::string settings = read(own), seen = read(list);
        write(folders.stock / "BambuStudio.conf", R"({"app": {"units": "2"}})");
        block(own);
        CHECK_FALSE(import_settings_file(folders));
        CHECK(read(own) == settings);
        CHECK(read(list) == seen);
        unblock(own);
        CHECK(import_settings_file(folders));
        CHECK(json::parse(read(own))["app"]["units"] == "2");
    }
}

#ifndef _WIN32
TEST_CASE("Nothing is taken over when the system cannot say whether a file is there", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    const fs::path        own = folders.own / "BambuStudio.conf", list = folders.own / "onslicer" / "stock-settings-seen.json";
    write(folders.stock / "BambuStudio.conf", R"({"app": {"units": "1"}})");
    // A link to itself: nobody can say what is there, but a new file could take its place.
    const auto unclear = [](const fs::path &file) {
        fs::remove(file);
        fs::create_symlink(file, file);
        boost::system::error_code ec;
        REQUIRE(fs::status(file, ec).type() == fs::status_error);
    };
    write(own, R"({"app": {"units": "0"}})");
    write(list, "{}");
    const std::string mine = read(own);

    SECTION("the list")
    {
        unclear(list);
        CHECK_FALSE(import_settings_file(folders));
        CHECK(read(own) == mine);
        CHECK(fs::is_symlink(fs::symlink_status(list)));
    }
    SECTION("the fork's own settings")
    {
        unclear(own);
        CHECK_FALSE(import_settings_file(folders));
        CHECK(fs::is_symlink(fs::symlink_status(own)));
        CHECK(read(list) == "{}");
    }
}
#endif

TEST_CASE("Settings that belong to one app are never imported", "[settings]")
{
    std::map<std::string, std::string> seen;
    json own = { { "app", { { "version", "9" }, { "last_backup_path", "mine" } } } };
    json stock = { { "app",
                     { { "version", "1" },
                       { "last_backup_path", "live backup of the stock app" },
                       { "slicer_uuid", "stock" },
                       { "installed_networking", "1" },
                       { "update_network_plugin", true },
                       { "sync_user_preset", true },
                       { "associate_3mf", true },
                       { "preset_folder", "123" },
                       { "window_mainframe", "0;0" },
                       { "enable_webview_devtools", true },
                       { "internal_developer_mode", true },
                       { "units", "1" } } },
                   { "recent_projects", { { "001", "a.3mf" } } },
                   { "upgrade", { { "version", "2" } } } };
    import_settings(own, stock, seen);
    CHECK(own["app"]["version"] == "9");
    CHECK(own["app"]["last_backup_path"] == "mine");
    CHECK(own["app"]["units"] == "1");
    for (const char *key : { "slicer_uuid", "installed_networking", "update_network_plugin", "associate_3mf", "preset_folder", "window_mainframe",
                             "enable_webview_devtools", "internal_developer_mode" })
        CHECK_FALSE(own["app"].contains(key));
    CHECK_FALSE(own.contains("recent_projects"));
    CHECK_FALSE(own.contains("upgrade"));
    // The stock app syncs the shared presets with the cloud. Two apps doing that at once can upload one twice.
    CHECK(own["app"]["sync_user_preset"] == false);
}

TEST_CASE("Sections that belong to one app are never imported", "[settings]")
{
    std::map<std::string, std::string> seen;
    json own   = json::object();
    json stock = { { "access_code", { { "printer", "topsecret" } } },
                   { "user_access_code", { { "printer", "topsecret" } } },
                   { "ip_address", { { "printer", "topsecret" } } },
                   { "app", { { "helio_api_other", "topsecret" } } } };
    import_settings(own, stock, seen);
    CHECK(own.dump().find("topsecret") == std::string::npos);
    CHECK(seen.empty());
}

TEST_CASE("Fingerprints do not reveal settings", "[settings]")
{
    std::map<std::string, std::string> seen;
    json own   = json::object();
    json stock = { { "app", { { "download_path", "topsecret" } } } };
    import_settings(own, stock, seen);
    CHECK(own["app"]["download_path"] == "topsecret");
    for (const auto &entry : seen)
        CHECK(entry.second.find("topsecret") == std::string::npos);
}

TEST_CASE("Settings files", "[settings]")
{
    TempRoot              root;
    const SettingsFolders folders = folders_in(root);
    fs::create_directories(folders.own);
    // The Windows build adds a checksum line after the JSON.
    const std::string stock_text = "{\"app\": {\"units\": \"1\", \"preset_folder\": \"123\"}}\n# MD5 checksum 00\n";
    write(folders.stock / "BambuStudio.conf", stock_text);

    SECTION("first start")
    {
        REQUIRE(import_settings_file(folders));
        CHECK(json::parse(read(folders.own / "BambuStudio.conf"))["app"]["units"] == "1");
        CHECK(read(folders.stock / "BambuStudio.conf") == stock_text);
        // What the next start sees is what the fork last saved.
        write(folders.own / "BambuStudio.conf", "{\"app\": {\"units\": \"0\"}}");
        REQUIRE(import_settings_file(folders));
        CHECK(json::parse(read(folders.own / "BambuStudio.conf"))["app"]["units"] == "0");
    }
    SECTION("a broken stock file changes nothing")
    {
        write(folders.stock / "BambuStudio.conf", "{\"app\": ");
        write(folders.own / "BambuStudio.conf", "{\"app\": {\"units\": \"0\"}}");
        CHECK_FALSE(import_settings_file(folders));
        CHECK(read(folders.own / "BambuStudio.conf") == "{\"app\": {\"units\": \"0\"}}");
    }
    SECTION("so does one that is nested too deep")
    {
        write(folders.stock / "BambuStudio.conf", "{\"app\": {\"units\": \"1\", \"new\": " + deep_list() + "}}");
        CHECK_FALSE(import_settings_file(folders));
        CHECK_FALSE(fs::exists(folders.own / "BambuStudio.conf"));
        CHECK(stock_preset_folder(folders.stock).empty());
        write(folders.own / "onslicer" / "settings.json", "{\"settings\": {\"share_with_stock\": true, \"new\": " + deep_list() + "}}");
        CHECK(chosen_settings_mode(folders.own, SettingsMode::Own) == SettingsMode::Own);
    }
    SECTION("and one that is too long")
    {
        write(folders.own / "onslicer" / "settings.json", "{\"settings\": {\"share_with_stock\": true}}" + std::string(16 * 1024 * 1024, ' '));
        CHECK(chosen_settings_mode(folders.own, SettingsMode::Own) == SettingsMode::Own);
    }
    SECTION("a broken own file is left for the app to report")
    {
        write(folders.own / "BambuStudio.conf", "{\"app\": ");
        CHECK_FALSE(import_settings_file(folders));
        CHECK(read(folders.own / "BambuStudio.conf") == "{\"app\": ");
    }
    SECTION("preset folder of the stock app")
    {
        CHECK(stock_preset_folder(folders.stock).empty()); // named in the settings, but not on disk
        fs::create_directories(folders.stock / "user" / "123");
        CHECK(stock_preset_folder(folders.stock) == "123");
        write(folders.stock / "BambuStudio.conf", "{\"app\": {\"preset_folder\": \"..\"}}");
        CHECK(stock_preset_folder(folders.stock).empty());
        write(folders.stock / "BambuStudio.conf", "{\"app\": {\"preset_folder\": \"\"}}");
        fs::create_directories(folders.stock / "user" / "default");
        CHECK(stock_preset_folder(folders.stock) == "default");
    }
}
