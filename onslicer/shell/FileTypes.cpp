#include "FileTypes.hpp"

#include "onslicer/process/Guard.hpp"

#include <initializer_list>
#include <vector>

#ifdef _WIN32
#include <shlobj.h>
#endif

namespace Onslicer {

namespace {

std::wstring key_of(const std::wstring &extension) { return L"Software\\Classes\\." + extension; }
std::wstring open_with_of(const std::wstring &extension) { return key_of(extension) + L"\\OpenWithProgids"; }
std::wstring program_key() { return std::wstring(L"Software\\Classes\\") + FILE_TYPE_ID; }

// The preferences have one box for both endings of step files.
std::vector<std::wstring> extensions_of(const std::wstring &box)
{
    if (box == L"step")
        return { L"step", L"stp" };
    return { box };
}

// Where the default from before a tick is kept, with the extension as the name.
std::wstring before_key() { return program_key() + L"\\Before"; }
// The id that a tick listed under "Open with" itself, with the extension as the name.
std::wstring added_key() { return program_key() + L"\\Added"; }

// False: the value is not as wanted and could not be written.
bool ensure(Registry &registry, const std::wstring &key, const std::wstring &name, const std::wstring &text, bool &changed)
{
    if (registry.value(key, name) == text)
        return true;
    if (!registry.set(key, name, text))
        return false;
    changed = true;
    return true;
}

// An entry under "Open with" is the name alone, so one that is there stays as it is.
bool list(Registry &registry, const std::wstring &extension, const std::wstring &id, bool &changed)
{
    return registry.value(open_with_of(extension), id) || ensure(registry, open_with_of(extension), id, L"", changed);
}

// Drops what a tick remembered, with the entry that it wrote for the earlier default.
void forget(Registry &registry, const std::wstring &extension, bool &changed)
{
    const std::wstring added = registry.value(added_key(), extension).value_or(L"");
    if (!added.empty()) {
        changed |= registry.remove_value(open_with_of(extension), added);
        changed |= registry.remove_value(added_key(), extension);
    }
    changed |= registry.remove_value(before_key(), extension);
}

bool in_use(const Registry &registry)
{
    for (const wchar_t *extension : { L"3mf", L"stl", L"step", L"stp", L"gcode" })
        if (registry.value(key_of(extension), L"") == std::wstring(FILE_TYPE_ID) ||
            registry.value(open_with_of(extension), FILE_TYPE_ID))
            return true;
    return false;
}

bool write(Registry &registry, const std::wstring &extension, const std::wstring &command, bool ticked)
{
    bool changed = false;
    if (!ensure(registry, program_key(), L"", L"Onslicer", changed) ||
        !ensure(registry, program_key() + L"\\Shell\\Open\\Command", L"", command, changed))
        return changed;
    for (const std::wstring &one : extensions_of(extension)) {
        const std::wstring own     = registry.value(key_of(one), L"").value_or(L"");
        const std::wstring current = own.empty() ? registry.machine_value(key_of(one), L"").value_or(L"") : own;
        const bool         others  = !current.empty() && current != FILE_TYPE_ID;
        if (ticked && own != FILE_TYPE_ID) {
            forget(registry, one, changed);
            // Written down first: an entry of ours that nothing remembers would stay for good.
            if (others && !registry.value(open_with_of(one), current) &&
                !(ensure(registry, added_key(), one, current, changed) && list(registry, one, current, changed)))
                continue;
            if (!own.empty() && !ensure(registry, before_key(), one, own, changed))
                continue;
        } else if (others)
            forget(registry, one, changed);
        if (list(registry, one, FILE_TYPE_ID, changed) && (ticked || !others))
            ensure(registry, key_of(one), L"", FILE_TYPE_ID, changed);
    }
    return changed;
}

} // namespace

std::wstring open_command(const std::wstring &program) { return L"\"" + program + L"\" \"%1\""; }

std::wstring extension_of_setting(const std::string &setting)
{
    for (const char *extension : { "3mf", "stl", "step" })
        if (setting == std::string("associate_") + extension)
            return std::wstring(extension, extension + std::string(extension).size());
    return {};
}

bool tick_in(Registry &registry, const std::wstring &extension, const std::wstring &command)
{
    return write(registry, extension, command, true);
}

bool register_file_type(Registry &registry, const std::wstring &extension, const std::wstring &command)
{
    return write(registry, extension, command, false);
}

bool unregister_file_type(Registry &registry, const std::wstring &extension)
{
    bool changed = false;
    for (const std::wstring &one : extensions_of(extension)) {
        bool not_written = false;
        if (registry.value(key_of(one), L"") == std::wstring(FILE_TYPE_ID)) {
            const std::wstring before = registry.value(before_key(), one).value_or(L"");
            const bool         back   = !before.empty() && registry.has_key(L"Software\\Classes\\" + before);
            not_written               = back && !registry.set(key_of(one), L"", before);
            if (!back || not_written)
                changed |= registry.remove_value(key_of(one), L"");
            else
                changed = true;
        }
        if (!not_written)
            forget(registry, one, changed);
        changed |= registry.remove_value(open_with_of(one), FILE_TYPE_ID);
        // A key below the extension's keeps older programs from deleting that one.
        changed |= registry.remove_key_if_empty(open_with_of(one));
    }
    if (!in_use(registry))
        changed |= registry.remove_key(program_key());
    return changed;
}

bool is_default(const Registry &registry, const std::wstring &extension)
{
    for (const std::wstring &one : extensions_of(extension))
        if (registry.value(key_of(one), L"") != std::wstring(FILE_TYPE_ID))
            return false;
    return true;
}

#ifdef _WIN32
namespace {

std::wstring below(const std::wstring &root, const std::wstring &key) { return root.empty() ? key : root + L"\\" + key; }

std::optional<std::wstring> read_value(HKEY hive, const std::wstring &key, const std::wstring &name)
{
    DWORD      type = 0, size = 0;
    const auto flags = RRF_RT_ANY | RRF_NOEXPAND;
    LSTATUS    status = ::RegGetValueW(hive, key.c_str(), name.c_str(), flags, &type, nullptr, &size);
    if (status == ERROR_FILE_NOT_FOUND)
        return std::nullopt;
    if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
        return std::wstring();
    std::wstring text(size / sizeof(wchar_t) + 1, L'\0');
    size   = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    status = ::RegGetValueW(hive, key.c_str(), name.c_str(), flags, &type, &text[0], &size);
    if (status != ERROR_SUCCESS)
        return std::wstring();
    text.resize(wcslen(text.c_str()));
    return text;
}

WindowsRegistry real_file_types() { return { HKEY_CURRENT_USER, L"", HKEY_LOCAL_MACHINE, L"" }; }

// Windows is told only when something changed.
void tell_windows(bool changed)
{
    if (changed)
        ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

} // namespace

WindowsRegistry::WindowsRegistry(HKEY user, std::wstring user_root, HKEY machine, std::wstring machine_root)
    : m_user(user), m_machine(machine), m_user_root(std::move(user_root)), m_machine_root(std::move(machine_root))
{}

std::optional<std::wstring> WindowsRegistry::value(const std::wstring &key, const std::wstring &name) const
{
    return read_value(m_user, below(m_user_root, key), name);
}

std::optional<std::wstring> WindowsRegistry::machine_value(const std::wstring &key, const std::wstring &name) const
{
    return read_value(m_machine, below(m_machine_root, key), name);
}

bool WindowsRegistry::set(const std::wstring &key, const std::wstring &name, const std::wstring &text)
{
    const std::wstring path = below(m_user_root, key);
    DWORD              type = 0;
    const LSTATUS      status = ::RegGetValueW(m_user, path.c_str(), name.c_str(), RRF_RT_ANY | RRF_NOEXPAND, &type, nullptr, nullptr);
    if (status != ERROR_FILE_NOT_FOUND && (status != ERROR_SUCCESS || type != REG_SZ))
        return false;
    return ::RegSetKeyValueW(m_user, path.c_str(), name.c_str(), REG_SZ, text.c_str(),
                             static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool WindowsRegistry::remove_value(const std::wstring &key, const std::wstring &name)
{
    return ::RegDeleteKeyValueW(m_user, below(m_user_root, key).c_str(), name.c_str()) == ERROR_SUCCESS;
}

bool WindowsRegistry::remove_key(const std::wstring &key)
{
    return ::RegDeleteTreeW(m_user, below(m_user_root, key).c_str()) == ERROR_SUCCESS;
}

bool WindowsRegistry::has_key(const std::wstring &key) const
{
    const auto there = [&key](HKEY hive, const std::wstring &root) {
        HKEY opened = nullptr;
        if (::RegOpenKeyExW(hive, below(root, key).c_str(), 0, KEY_QUERY_VALUE, &opened) != ERROR_SUCCESS)
            return false;
        ::RegCloseKey(opened);
        return true;
    };
    return there(m_user, m_user_root) || there(m_machine, m_machine_root);
}

bool WindowsRegistry::remove_key_if_empty(const std::wstring &key)
{
    const std::wstring path   = below(m_user_root, key);
    HKEY               opened = nullptr;
    if (::RegOpenKeyExW(m_user, path.c_str(), 0, KEY_QUERY_VALUE, &opened) != ERROR_SUCCESS)
        return false;
    DWORD         keys = 0, values = 0;
    const LSTATUS status = ::RegQueryInfoKeyW(opened, nullptr, nullptr, nullptr, &keys, nullptr, nullptr, &values, nullptr, nullptr, nullptr,
                                              nullptr);
    ::RegCloseKey(opened);
    return status == ERROR_SUCCESS && keys == 0 && values == 0 && ::RegDeleteKeyW(m_user, path.c_str()) == ERROR_SUCCESS;
}

namespace {

// Empty: the path of the program that runs could not be read whole.
std::wstring command_of_this_program()
{
    std::wstring program(32768, L'\0');
    const DWORD  length = ::GetModuleFileNameW(nullptr, &program[0], static_cast<DWORD>(program.size()));
    if (length == 0 || length >= program.size())
        return {};
    program.resize(length);
    return open_command(program);
}

} // namespace

bool claim_file_type(const std::string &setting)
{
    bool taken = false;
    Slic3r::Onslicer::guarded("taking a file type", [&] {
        const std::wstring extension = extension_of_setting(setting), command = command_of_this_program();
        taken                        = extension.empty();
        if (extension.empty() || command.empty())
            return;
        WindowsRegistry registry = real_file_types();
        tell_windows(tick_in(registry, extension, command));
        taken = is_default(registry, extension);
    });
    return taken;
}

void refresh_file_type(const std::wstring &extension)
{
    Slic3r::Onslicer::guarded("the entry of a file type", [&] {
        const std::wstring command = command_of_this_program();
        if (command.empty())
            return;
        WindowsRegistry registry = real_file_types();
        tell_windows(register_file_type(registry, extension, command));
    });
}

void untick_file_type(const std::wstring &extension)
{
    Slic3r::Onslicer::guarded("giving back a file type", [&] {
        WindowsRegistry registry = real_file_types();
        tell_windows(unregister_file_type(registry, extension));
    });
}
#endif

} // namespace Onslicer
