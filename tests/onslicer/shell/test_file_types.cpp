#include <catch2/catch.hpp>

#include "onslicer/shell/FileTypes.hpp"

#include <fstream>
#include <iterator>
#include <map>
#include <set>

#ifdef _WIN32
#include <cstdlib>
#endif

using namespace Onslicer;

namespace {

using Values = std::map<std::pair<std::wstring, std::wstring>, std::wstring>;

// A registry made of memory.
class Memory : public Registry
{
public:
    Values user, machine;
    std::set<std::wstring> emptied; // keys of the user that lost their last value
    std::set<std::pair<std::wstring, std::wstring>> refused; // values that cannot be written

    static std::optional<std::wstring> find(const Values &values, const std::wstring &key, const std::wstring &name)
    {
        const auto found = values.find({ key, name });
        return found == values.end() ? std::nullopt : std::optional<std::wstring>(found->second);
    }
    std::optional<std::wstring> value(const std::wstring &key, const std::wstring &name) const override { return find(user, key, name); }
    std::optional<std::wstring> machine_value(const std::wstring &key, const std::wstring &name) const override
    {
        return find(machine, key, name);
    }
    static bool below(const std::wstring &at, const std::wstring &key) { return at == key || at.rfind(key + L"\\", 0) == 0; }
    static bool any_below(const Values &values, const std::wstring &key)
    {
        for (const auto &[at, text] : values)
            if (below(at.first, key))
                return true;
        return false;
    }
    bool has_key(const std::wstring &key) const override
    {
        for (const std::wstring &one : emptied)
            if (below(one, key))
                return true;
        return any_below(user, key) || any_below(machine, key);
    }
    bool remove_key_if_empty(const std::wstring &key) override { return !any_below(user, key) && emptied.erase(key) > 0; }
    bool set(const std::wstring &key, const std::wstring &name, const std::wstring &text) override
    {
        if (refused.count({ key, name }))
            return false;
        user[{ key, name }] = text;
        return true;
    }
    bool remove_value(const std::wstring &key, const std::wstring &name) override
    {
        if (user.erase({ key, name }) == 0)
            return false;
        emptied.insert(key);
        return true;
    }
    bool remove_key(const std::wstring &key) override
    {
        bool removed = false;
        for (auto it = user.begin(); it != user.end();)
            if (below(it->first.first, key)) {
                it      = user.erase(it);
                removed = true;
            } else
                ++it;
        return removed;
    }
};

const std::wstring COMMAND = L"\"C:\\a\\app.exe\" \"%1\"";
const std::wstring OURS    = L" Onslicer.1";
const std::wstring OTHER   = L" Other.1";
const std::wstring CLASSES = L"Software\\Classes\\";
const std::wstring PROGRAM = CLASSES + OURS;

std::wstring type(const std::wstring &extension) { return CLASSES + L"." + extension; }
std::wstring open_with(const std::wstring &extension) { return type(extension) + L"\\OpenWithProgids"; }

// What another program registered for .3mf, and keeps.
Values others()
{
    return { { { type(L"3mf"), L"Content Type" }, L"model/3mf" },
             { { open_with(L"3mf"), L" Third.1" }, L"" },
             { { CLASSES + OTHER + L"\\Shell\\Open\\Command", L"" }, L"other" } };
}

bool all_there(const Values &user, const Values &wanted)
{
    for (const auto &[at, text] : wanted)
        if (Memory::find(user, at.first, at.second) != text)
            return false;
    return true;
}

} // namespace

TEST_CASE("A ticked file type box keeps the earlier default under Open with", "[file_types]")
{
    Memory registry;
    registry.user                        = others();
    registry.user[{ type(L"3mf"), L"" }] = OTHER;

    CHECK(tick_in(registry, L"3mf", COMMAND));
    CHECK(registry.value(type(L"3mf"), L"") == OURS);
    CHECK(registry.value(open_with(L"3mf"), OURS) == std::wstring());
    CHECK(registry.value(open_with(L"3mf"), OTHER) == std::wstring());
    CHECK(registry.value(PROGRAM, L"") == std::wstring(L"Onslicer"));
    CHECK(registry.value(PROGRAM + L"\\Shell\\Open\\Command", L"") == COMMAND);
    CHECK(all_there(registry.user, others()));
    CHECK(registry.machine.empty());

    // At the next start: nothing to do.
    const Values before = registry.user;
    CHECK_FALSE(register_file_type(registry, L"3mf", COMMAND));
    CHECK(registry.user == before);
}

TEST_CASE("The default of all users is kept under Open with too", "[file_types]")
{
    Memory registry;
    registry.machine[{ type(L"stl"), L"" }] = OTHER;
    CHECK(tick_in(registry, L"stl", COMMAND));
    CHECK(registry.value(open_with(L"stl"), OTHER) == std::wstring());

    // The user's own default goes first.
    Memory second;
    second.machine[{ type(L"stl"), L"" }] = OTHER;
    second.user[{ type(L"stl"), L"" }]    = L" Third.1";
    tick_in(second, L"stl", COMMAND);
    CHECK(second.value(open_with(L"stl"), L" Third.1") == std::wstring());
    CHECK_FALSE(second.value(open_with(L"stl"), OTHER));
}

TEST_CASE("Without an earlier default only the fork is listed under Open with", "[file_types]")
{
    for (const bool empty : { false, true }) {
        Memory registry;
        if (empty)
            registry.user[{ type(L"stl"), L"" }] = L"";
        tick_in(registry, L"stl", COMMAND);
        size_t listed = 0;
        for (const auto &[at, text] : registry.user)
            listed += at.first == open_with(L"stl");
        CHECK(listed == 1);
        CHECK(registry.value(type(L"stl"), L"") == OURS);
    }
}

TEST_CASE("A box that is not ticked any more removes only the fork's values", "[file_types]")
{
    Memory registry;
    registry.user                        = others();
    registry.user[{ type(L"3mf"), L"" }] = OTHER;
    tick_in(registry, L"3mf", COMMAND);

    CHECK(unregister_file_type(registry, L"3mf"));
    CHECK(registry.value(type(L"3mf"), L"") == OTHER);
    CHECK_FALSE(registry.value(open_with(L"3mf"), OURS));
    CHECK_FALSE(registry.value(open_with(L"3mf"), OTHER));
    CHECK(registry.value(open_with(L"3mf"), L" Third.1") == std::wstring());
    CHECK_FALSE(registry.value(PROGRAM, L""));
    CHECK_FALSE(registry.value(PROGRAM + L"\\Shell\\Open\\Command", L""));
    CHECK(all_there(registry.user, others()));

    CHECK_FALSE(unregister_file_type(registry, L"3mf"));
}

TEST_CASE("A default that another program has taken stays when the box is not ticked any more", "[file_types]")
{
    Memory registry;
    registry.user = others();
    tick_in(registry, L"3mf", COMMAND);
    registry.user[{ type(L"3mf"), L"" }] = OTHER;

    CHECK(unregister_file_type(registry, L"3mf"));
    CHECK(registry.value(type(L"3mf"), L"") == OTHER);
    CHECK(all_there(registry.user, others()));
    CHECK_FALSE(registry.value(open_with(L"3mf"), OURS));
}

TEST_CASE("The fork's program id stays while a file type has it", "[file_types]")
{
    Memory registry;
    tick_in(registry, L"3mf", COMMAND);
    tick_in(registry, L"stl", COMMAND);
    // Another program has the default of .stl now; the fork is still listed there.
    registry.user[{ type(L"stl"), L"" }] = OTHER;

    unregister_file_type(registry, L"3mf");
    CHECK(registry.value(PROGRAM + L"\\Shell\\Open\\Command", L"") == COMMAND);
    unregister_file_type(registry, L"stl");
    CHECK_FALSE(registry.value(PROGRAM + L"\\Shell\\Open\\Command", L""));

    tick_in(registry, L"gcode", COMMAND);
    tick_in(registry, L"3mf", COMMAND);
    unregister_file_type(registry, L"3mf");
    CHECK(registry.value(PROGRAM + L"\\Shell\\Open\\Command", L"") == COMMAND);
}

TEST_CASE("The box for step files covers stp", "[file_types]")
{
    Memory registry;
    tick_in(registry, L"step", COMMAND);
    CHECK(registry.value(type(L"step"), L"") == OURS);
    CHECK(registry.value(type(L"stp"), L"") == OURS);
    unregister_file_type(registry, L"step");
    CHECK_FALSE(registry.value(type(L"step"), L""));
    CHECK_FALSE(registry.value(type(L"stp"), L""));
    CHECK_FALSE(registry.value(PROGRAM, L""));
}

TEST_CASE("A start does not take the default back from another program", "[file_types]")
{
    Memory registry;
    registry.user = others();
    tick_in(registry, L"3mf", COMMAND);
    registry.user[{ type(L"3mf"), L"" }] = OTHER;

    register_file_type(registry, L"3mf", L"moved");
    CHECK(registry.value(type(L"3mf"), L"") == OTHER);
    CHECK(registry.value(PROGRAM + L"\\Shell\\Open\\Command", L"") == std::wstring(L"moved"));
    CHECK(registry.value(open_with(L"3mf"), OURS) == std::wstring());

    unregister_file_type(registry, L"3mf");
    CHECK(registry.value(type(L"3mf"), L"") == OTHER);
    CHECK(all_there(registry.user, others()));
}

TEST_CASE("A start writes the default only where nobody else is", "[file_types]")
{
    Memory empty;
    register_file_type(empty, L"3mf", COMMAND);
    CHECK(empty.value(type(L"3mf"), L"") == OURS);

    Memory machine;
    machine.machine[{ type(L"3mf"), L"" }] = OTHER;
    register_file_type(machine, L"3mf", COMMAND);
    CHECK_FALSE(machine.value(type(L"3mf"), L""));
    CHECK(machine.value(open_with(L"3mf"), OURS) == std::wstring());
}

TEST_CASE("Tick and untick leave the default as it was", "[file_types]")
{
    const Values program = { { { CLASSES + OTHER + L"\\Shell\\Open\\Command", L"" }, L"other" } };

    Memory nothing;
    tick_in(nothing, L"3mf", COMMAND);
    unregister_file_type(nothing, L"3mf");
    CHECK(nothing.user.empty());

    // The user's own default comes back, and nothing else is left, not even an empty key: an older program cannot
    // remove the key of a file type that has a key below it.
    Memory own;
    own.user                        = program;
    own.user[{ type(L"3mf"), L"" }] = OTHER;
    const Values wanted             = own.user;
    tick_in(own, L"3mf", COMMAND);
    // A second tick, and a start, keep what is remembered.
    tick_in(own, L"3mf", COMMAND);
    register_file_type(own, L"3mf", COMMAND);
    unregister_file_type(own, L"3mf");
    CHECK(own.user == wanted);
    CHECK_FALSE(own.has_key(open_with(L"3mf")));

    // An entry that was there before the tick stays.
    Memory listed;
    listed.user                                 = wanted;
    listed.user[{ open_with(L"3mf"), OTHER }]   = L"";
    const Values with_entry                     = listed.user;
    tick_in(listed, L"3mf", COMMAND);
    unregister_file_type(listed, L"3mf");
    CHECK(listed.user == with_entry);

    // The default of all users counts again by itself.
    Memory all;
    all.machine                        = program;
    all.machine[{ type(L"3mf"), L"" }] = OTHER;
    tick_in(all, L"3mf", COMMAND);
    unregister_file_type(all, L"3mf");
    CHECK(all.user.empty());
    CHECK_FALSE(all.has_key(open_with(L"3mf")));

    // A program that is gone does not get the default back.
    Memory gone;
    gone.user[{ type(L"3mf"), L"" }] = OTHER;
    tick_in(gone, L"3mf", COMMAND);
    unregister_file_type(gone, L"3mf");
    CHECK_FALSE(gone.value(type(L"3mf"), L""));
}

TEST_CASE("What was remembered goes with the tick, also when another program has the default", "[file_types]")
{
    Memory registry;
    registry.user[{ CLASSES + OTHER, L"" }] = L"Other";
    registry.user[{ type(L"3mf"), L"" }]    = OTHER;
    tick_in(registry, L"3mf", COMMAND);
    registry.user[{ type(L"3mf"), L"" }] = L" Third.1";
    unregister_file_type(registry, L"3mf");
    CHECK(registry.value(type(L"3mf"), L"") == std::wstring(L" Third.1"));
    // Ticked again with nobody before: nothing old comes back.
    registry.user.erase({ type(L"3mf"), L"" });
    tick_in(registry, L"3mf", COMMAND);
    unregister_file_type(registry, L"3mf");
    CHECK_FALSE(registry.value(type(L"3mf"), L""));
}

TEST_CASE("A start that sees another program's default forgets the earlier one", "[file_types]")
{
    Memory registry;
    registry.user[{ CLASSES + OTHER, L"" }] = L"Other";
    registry.user[{ type(L"3mf"), L"" }]    = OTHER;
    tick_in(registry, L"3mf", COMMAND);
    registry.user[{ type(L"3mf"), L"" }] = L" Third.1";
    register_file_type(registry, L"3mf", COMMAND);
    CHECK_FALSE(registry.value(open_with(L"3mf"), OTHER));
    // That program goes, and the next start finds nobody.
    registry.user.erase({ type(L"3mf"), L"" });
    register_file_type(registry, L"3mf", COMMAND);
    unregister_file_type(registry, L"3mf");
    CHECK_FALSE(registry.value(type(L"3mf"), L""));
}

TEST_CASE("A second tick over another program takes back what the first one listed", "[file_types]")
{
    Memory registry;
    registry.user[{ CLASSES + OTHER, L"" }] = L"Other";
    registry.user[{ type(L"3mf"), L"" }]    = OTHER;
    tick_in(registry, L"3mf", COMMAND);
    registry.user[{ type(L"3mf"), L"" }] = L" Third.1";
    registry.user[{ CLASSES + L" Third.1", L"" }] = L"Third";
    tick_in(registry, L"3mf", COMMAND);
    unregister_file_type(registry, L"3mf");
    CHECK(registry.value(type(L"3mf"), L"") == std::wstring(L" Third.1"));
    CHECK_FALSE(registry.has_key(open_with(L"3mf")));
}

TEST_CASE("An untick that cannot write the earlier default back removes the fork's", "[file_types]")
{
    Memory registry;
    registry.user[{ CLASSES + OTHER, L"" }] = L"Other";
    registry.user[{ type(L"3mf"), L"" }]    = OTHER;
    tick_in(registry, L"3mf", COMMAND);
    registry.refused.insert({ type(L"3mf"), L"" });
    unregister_file_type(registry, L"3mf");
    CHECK_FALSE(registry.value(type(L"3mf"), L""));
    CHECK(registry.value(open_with(L"3mf"), OTHER) == std::wstring());
}

TEST_CASE("A step that cannot be written stops the ones after it", "[file_types]")
{
    Memory start;
    start.user[{ type(L"3mf"), L"" }] = OTHER;
    for (const std::pair<std::wstring, std::wstring> &at :
         { std::pair<std::wstring, std::wstring>{ PROGRAM, L"" }, { PROGRAM + L"\\Shell\\Open\\Command", L"" },
           { open_with(L"3mf"), OTHER }, { PROGRAM + L"\\Before", L"3mf" }, { PROGRAM + L"\\Added", L"3mf" }, { open_with(L"3mf"), OURS } }) {
        Memory registry = start;
        registry.refused.insert(at);
        tick_in(registry, L"3mf", COMMAND);
        CHECK(registry.value(type(L"3mf"), L"") == OTHER);
        CHECK_FALSE(is_default(registry, L"3mf")); // so the tick goes back
    }
}

TEST_CASE("A tick stays only when the fork is the default for all of its endings", "[file_types]")
{
    Memory registry;
    CHECK_FALSE(is_default(registry, L"step"));
    Memory half = registry;
    half.refused.insert({ type(L"stp"), L"" });
    tick_in(half, L"step", COMMAND);
    CHECK(half.value(type(L"step"), L"") == OURS);
    CHECK_FALSE(is_default(half, L"step"));
    tick_in(registry, L"step", COMMAND);
    CHECK(is_default(registry, L"step"));
    CHECK_FALSE(is_default(registry, L"3mf"));
}

TEST_CASE("The command Windows starts, and the settings that are file type boxes", "[file_types]")
{
    CHECK(open_command(L"C:\\Program Files\\a b\\onslicer.exe") == L"\"C:\\Program Files\\a b\\onslicer.exe\" \"%1\"");
    CHECK(extension_of_setting("associate_3mf") == L"3mf");
    CHECK(extension_of_setting("associate_step") == L"step");
    CHECK(extension_of_setting("associate_stl") == L"stl");
    CHECK(extension_of_setting("sync_user_preset").empty());
}

// The app is compiled only on Windows. That its two functions end in the fork's is seen in the source.
TEST_CASE("The app's ticks go through the fork", "[file_types]")
{
    std::ifstream in(std::string(ONSLICER_SOURCE_DIR) + "/src/slic3r/GUI/GUI_App.cpp", std::ios::binary);
    REQUIRE(in);
    const std::string app{ std::istreambuf_iterator<char>(in), {} };
    CHECK(app.find("return ::Onslicer::refresh_file_type(extend); // fork code") != std::string::npos);
    CHECK(app.find("return ::Onslicer::untick_file_type(extend); // fork code") != std::string::npos);
    // Only the click that ticks a box takes a default over.
    std::ifstream     handler(std::string(ONSLICER_SOURCE_DIR) + "/src/slic3r/GUI/Preferences.cpp", std::ios::binary);
    const std::string click{ std::istreambuf_iterator<char>(handler), {} };
    const size_t      claim = click.find("Onslicer::file_type_clicked(*checkbox, param);");
    CHECK(claim != std::string::npos);
    CHECK(claim < click.find("wxGetApp().associate_files(L\"3mf\");"));
    CHECK(app.find("claim_file_type") == std::string::npos);
    CHECK(app.find("file_type_clicked") == std::string::npos);
    std::ifstream     source(std::string(ONSLICER_SOURCE_DIR) + "/src/slic3r/GUI/onslicer/Shell.cpp", std::ios::binary);
    const std::string shell{ std::istreambuf_iterator<char>(source), {} };
    const size_t      asks = shell.find("    if (!box.GetValue() || !uses_normal_settings_folder())\n        return;\n");
    REQUIRE(asks != std::string::npos);
    CHECK(asks < shell.find("taken = ::Onslicer::claim_file_type(setting);"));
    CHECK(shell.find("wxGetApp().app_config->set_bool(setting, false);", asks) != std::string::npos); // upstream's code below the hook reads it
    // All three boxes say where Windows has the last word.
    std::ifstream      preferences(std::string(ONSLICER_SOURCE_DIR) + "/src/slic3r/GUI/Preferences.cpp", std::ios::binary);
    const std::string  boxes{ std::istreambuf_iterator<char>(preferences), {} };
    const std::string  added = "+ onslicer_default_apps, 50, \"associate_";
    size_t             count = 0;
    for (size_t at = boxes.find(added); at != std::string::npos; at = boxes.find(added, at + 1))
        ++count;
    CHECK(count == 3);
    CHECK(boxes.find("_L(\"If Windows keeps opening these files with another app, choose Onslicer under Windows Settings > Default apps.\")") !=
          std::string::npos);
    // What upstream's code asks for at a start: the same id.
    CHECK(app.find("prog_id             = L\" Onslicer.1\";") != std::string::npos);
}

#ifdef _WIN32
// Writes into the registry, below a root that it makes up and takes away again, never below the real file types. Only on
// GitHub's computers all the same.
TEST_CASE("The file types in the registry of Windows", "[file_types][github]")
{
    const char *github = std::getenv("GITHUB_ACTIONS");
    const char *runner = std::getenv("RUNNER_ENVIRONMENT");
    if (github == nullptr || std::string(github) != "true" || runner == nullptr || std::string(runner) != "github-hosted") {
        WARN("Left out: this is not a computer of GitHub.");
        return;
    }
    const std::wstring root = L"Software\\OnslicerTest-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
                              std::to_wstring(::GetTickCount64());
    struct Cleanup
    {
        std::wstring key;
        ~Cleanup() { ::RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str()); ::RegDeleteKeyW(HKEY_CURRENT_USER, key.c_str()); }
    } cleanup{ root };
    WindowsRegistry registry(HKEY_CURRENT_USER, root + L"\\user", HKEY_CURRENT_USER, root + L"\\machine");
    WindowsRegistry machine(HKEY_CURRENT_USER, root + L"\\machine", HKEY_CURRENT_USER, root + L"\\machine");

    REQUIRE(machine.set(type(L"3mf"), L"", OTHER));
    REQUIRE(registry.set(type(L"3mf"), L"Content Type", L"model/3mf"));
    CHECK_FALSE(registry.value(type(L"3mf"), L""));
    CHECK(registry.machine_value(type(L"3mf"), L"") == OTHER);
    CHECK(registry.has_key(type(L"3mf")));
    CHECK_FALSE(registry.has_key(CLASSES + L".none"));

    // A start leaves the default of all users; the click takes it.
    CHECK(register_file_type(registry, L"3mf", COMMAND));
    CHECK_FALSE(registry.value(type(L"3mf"), L""));
    CHECK(tick_in(registry, L"3mf", COMMAND));
    CHECK(registry.value(type(L"3mf"), L"") == OURS);
    CHECK(registry.value(open_with(L"3mf"), OTHER) == std::wstring());
    CHECK(registry.value(open_with(L"3mf"), OURS) == std::wstring());
    CHECK(registry.value(PROGRAM + L"\\Shell\\Open\\Command", L"") == COMMAND);
    CHECK_FALSE(register_file_type(registry, L"3mf", COMMAND));

    CHECK(unregister_file_type(registry, L"3mf"));
    CHECK_FALSE(registry.value(type(L"3mf"), L""));
    CHECK_FALSE(registry.value(open_with(L"3mf"), OURS));
    CHECK_FALSE(registry.value(open_with(L"3mf"), OTHER));
    CHECK_FALSE(registry.has_key(open_with(L"3mf")));
    CHECK(registry.value(type(L"3mf"), L"Content Type") == std::wstring(L"model/3mf"));
    CHECK_FALSE(registry.value(PROGRAM, L""));

    // The user's own default comes back, and an empty "Open with" key goes.
    REQUIRE(registry.set(CLASSES + OTHER + L"\\Shell\\Open\\Command", L"", L"other"));
    REQUIRE(registry.set(type(L"gcode"), L"", OTHER));
    CHECK(tick_in(registry, L"gcode", COMMAND));
    CHECK(unregister_file_type(registry, L"gcode"));
    CHECK(registry.value(type(L"gcode"), L"") == OTHER);
    CHECK_FALSE(registry.has_key(open_with(L"gcode")));
    CHECK(tick_in(registry, L"step", COMMAND));
    CHECK(unregister_file_type(registry, L"step"));
    CHECK_FALSE(registry.has_key(open_with(L"step")));
    CHECK_FALSE(registry.has_key(open_with(L"stp")));

    // A default that is no text is somebody's own affair.
    const DWORD        number = 7;
    const std::wstring at     = root + L"\\user\\" + type(L"stl");
    REQUIRE(::RegSetKeyValueW(HKEY_CURRENT_USER, at.c_str(), nullptr, REG_DWORD, &number, sizeof(number)) == ERROR_SUCCESS);
    CHECK(registry.value(type(L"stl"), L"") == std::wstring());
    CHECK_FALSE(registry.set(type(L"stl"), L"", OURS));
    CHECK(registry.value(type(L"stl"), L"") == std::wstring());
}
#endif
