#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <iterator>
#include <map>
#include <vector>

#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/onslicer/SharedPresets.hpp"
#include "onslicer/shell/SettingsFolder.hpp"

using namespace Slic3r;
namespace fs = boost::filesystem;

namespace {

// Name, content and time of everything below a folder.
std::map<std::string, std::string> look(const fs::path &folder)
{
    std::map<std::string, std::string> out;
    for (const fs::directory_entry &entry : fs::recursive_directory_iterator(folder)) {
        const std::string name = entry.path().lexically_relative(folder).generic_string();
        if (fs::is_directory(entry.path())) {
            out[name] = "folder";
            continue;
        }
        fs::ifstream in(entry.path(), std::ios::binary);
        out[name] = std::to_string(fs::last_write_time(entry.path())) + " " + std::string((std::istreambuf_iterator<char>(in)), {});
    }
    return out;
}

struct UserFolder
{
    fs::path    root   = fs::temp_directory_path() / fs::unique_path("onslicer-presets-%%%%%%%%");
    fs::path    user   = root / "official" / "user";
    fs::path    own    = root / "own";
    std::string before = data_dir();

    explicit UserFolder(bool shared)
    {
        fs::create_directories(own);
        if (shared) {
            fs::create_directories(user);
            REQUIRE(::Onslicer::link_presets({ own, root / "official" }) == ::Onslicer::LinkResult::Linked);
        } else
            user = own / "user";
        for (const char *type : { "filament", "machine", "process" })
            fs::create_directories(user / "default" / type);
        set_data_dir(own.string());
        // What the official app may have there: a file that it is still writing, one with a structure that this version does
        // not know, one of a much newer version, and two that upstream rewrites while it loads them (a filament without
        // printers, and an .info file without a time).
        write("filament/half.json", "{\"type\": \"filament\", \"name\": \"half\", \"version\": \"2.9.0.0\", \"nozzle_tempe");
        write("filament/half.info", "sync_info = \nuser_id = 1\nsetting_id = a\nbase_id = b\nupdated_time = 5\n");
        write("filament/empty.json", "");
        write("filament/new structure.json", "{\"type\": \"filament\", \"name\": \"new structure\", \"from\": \"User\", \"version\": \"2.10.0.0\", "
                                             "\"nozzle_temperature\": {\"left\": [\"220\"]}, \"inherits\": \"\"}");
        write("filament/new type.json", "{\"type\": \"filament\", \"name\": {\"en\": \"new type\"}, \"version\": 3, \"inherits\": \"\"}");
        write("process/new structure.json", "[{\"type\": \"process\", \"layers\": 3}]");
        write("filament/far future.json", "{\"type\": \"filament\", \"name\": \"far future\", \"from\": \"User\", \"version\": \"99.0.0.0\", \"inherits\": \"\"}");
        write("filament/Mine @Some Printer.json", "{\"type\": \"filament\", \"name\": \"Mine @Some Printer\", \"from\": \"User\", \"version\": \"2.9.0.0\", "
                                                  "\"filament_id\": \"P1\", \"inherits\": \"\", \"filament_settings_id\": [\"Mine @Some Printer\"], \"nozzle_temperature\": [\"221\"]}");
        write("filament/Mine @Some Printer.info", "sync_info = \nuser_id = 1\nsetting_id = c\nbase_id = \nupdated_time = 0\n");
    }
    ~UserFolder()
    {
        set_data_dir(before);
        boost::system::error_code ec;
        fs::remove_all(root, ec);
    }
    void write(const std::string &name, const std::string &text)
    {
        fs::ofstream(user / "default" / name, std::ios::binary) << text;
        fs::last_write_time(user / "default" / name, 1700000000);
    }
};

} // namespace

TEST_CASE("Loading presets leaves the official app's folder as it is", "[presets]")
{
    UserFolder folder(true);
    const auto before = look(folder.user);
    PresetBundle bundle;
    CHECK_NOTHROW(bundle.load_user_presets("default", ForwardCompatibilitySubstitutionRule::EnableSilent));
    CHECK(look(folder.user) == before);
    CHECK(Slic3r::Onslicer::presets_shared());

    // The good one is there. The others are not there with wrong values.
    const Preset *mine = bundle.filaments.find_preset("Mine @Some Printer", false);
    REQUIRE(mine != nullptr);
    CHECK(mine->config.opt_serialize("nozzle_temperature") == "221");
    for (const char *name : { "half", "empty", "new type", "far future" })
        CHECK(bundle.filaments.find_preset(name, false) == nullptr);
    CHECK(bundle.prints.find_preset("new structure", false) == nullptr);

    // Other things that upstream does by itself, after a sign-in, a sign-out or a sync.
    bundle.filaments.set_sync_info_and_save("Mine @Some Printer", "other id", "update", 7);
    bundle.remove_user_presets_directory("default");
    bundle.filaments.reset(true);
    CHECK(look(folder.user) == before);
}

TEST_CASE("Without shared presets upstream's behaviour stays, so the test above tests something", "[presets]")
{
    UserFolder   folder(false);
    PresetBundle bundle;
    bundle.load_user_presets("default", ForwardCompatibilitySubstitutionRule::EnableSilent);
    const auto after = look(folder.user);
    CHECK(after.count("default/filament/half.json") == 0);
    CHECK(after.count("default/filament/half.info") == 0);
    CHECK(after.count("default/filament/new type.json") == 0);
    CHECK(after.at("default/filament/Mine @Some Printer.json").find("compatible_printers") != std::string::npos);
}

TEST_CASE("What the user does to a shared preset happens, and the old file is kept", "[presets]")
{
    UserFolder folder(true);
    PresetBundle bundle;
    bundle.load_user_presets("default", ForwardCompatibilitySubstitutionRule::EnableSilent);
    const auto before = look(folder.user);

    REQUIRE(bundle.filaments.select_preset_by_name("Mine @Some Printer", true));
    bundle.filaments.get_edited_preset().config.set_deserialize_strict("nozzle_temperature", "233");
    bundle.filaments.save_current_preset("Mine @Some Printer");
    auto after = look(folder.user);
    // With the quotes: the time in front of the text has only digits.
    CHECK(after.at("default/filament/Mine @Some Printer.json").find("\"233\"") != std::string::npos);

    // It stays the official app's file: no change without the user, and a copy before each change.
    after = look(folder.user);
    bundle.filaments.set_sync_info_and_save("Mine @Some Printer", "other id", "update", 7);
    CHECK(look(folder.user) == after);

    // A new one is the fork's own in this session.
    bundle.filaments.save_current_preset("New one @Some Printer");
    CHECK(fs::exists(folder.user / "default/filament/New one @Some Printer.json"));
    CHECK(bundle.filaments.delete_current_preset());
    CHECK_FALSE(fs::exists(folder.user / "default/filament/New one @Some Printer.json"));

    CHECK(bundle.filaments.delete_preset("Mine @Some Printer"));
    after = look(folder.user);
    CHECK(after.count("default/filament/Mine @Some Printer.json") == 0);
    CHECK(after.at("default/filament/half.json") == before.at("default/filament/half.json"));

    std::vector<std::string> kept;
    for (const fs::directory_entry &entry : fs::recursive_directory_iterator(folder.own / "onslicer/replaced-presets"))
        if (fs::is_regular_file(entry.path()))
            fs::last_write_time(entry.path(), 1798221221); // the numbers below must not be found in it
    for (const auto &[name, text] : look(folder.own / "onslicer/replaced-presets"))
        if (fs::path(name).filename() == "Mine @Some Printer.json")
            kept.push_back(text.find("\"221\"") != std::string::npos ? "221" : text.find("\"233\"") != std::string::npos ? "233" : "other");
    CHECK(kept == std::vector<std::string>{ "221", "233" });
}

TEST_CASE("Importing a preset bundle leaves the temporary files of the official app alone", "[presets]")
{
    for (const bool shared : { true, false }) {
        CAPTURE(shared);
        UserFolder presets(shared);
        // Both apps use these two names for the same purpose.
        for (const char *folder : { "Temp", "default/temp" })
            fs::create_directories(presets.user / folder);
        presets.write("temp/of the other app.json", "{}");
        const auto     before = look(presets.user);
        const fs::path bundle = presets.root / "presets.bbscfg"; // an empty archive
        fs::ofstream(bundle, std::ios::binary) << "PK\5\6" << std::string(18, '\0');

        PresetBundle             bundles;
        std::vector<std::string> files{ bundle.string() };
        bundles.import_presets(files, [](const std::string &) { return 1; }, ForwardCompatibilitySubstitutionRule::Enable);
        if (shared)
            CHECK(look(presets.user) == before);
        else
            CHECK_FALSE(fs::exists(presets.user / "default" / "temp")); // as upstream does it

        // The export has its folder from here.
        const fs::path usual = fs::path(data_dir()) / "user" / "Temp", used = Slic3r::Onslicer::preset_temp_folder(usual);
        CHECK((used == usual) == !shared);
        CHECK(Slic3r::Onslicer::preset_temp_folder(usual / "a.json") == used / "a.json");
        fs::create_directory(used);
        CHECK(fs::canonical(used).string().find(fs::canonical(presets.user).string()) == (shared ? std::string::npos : 0));
    }
}
