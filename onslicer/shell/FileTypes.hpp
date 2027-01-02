#ifndef ONSLICER_SHELL_FILE_TYPES_HPP
#define ONSLICER_SHELL_FILE_TYPES_HPP

// The file type boxes of the preferences on Windows. The fork shares the file types with other programs, so it adds its
// own values and takes away only its own. No key or value of another program is deleted.

#include <optional>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace Onslicer {

// The fork's program id. The space in front comes from the form of upstream's id.
inline constexpr const wchar_t *FILE_TYPE_ID = L" Onslicer.1";

// The registrations of one user. Keys are paths like Software\Classes\.3mf; the name "" is a key's default value.
class Registry
{
public:
    virtual ~Registry() = default;
    // Nothing: there is no such value. A value that is no text reads as "".
    virtual std::optional<std::wstring> value(const std::wstring &key, const std::wstring &name) const = 0;
    // The same path in what was registered for all users of the computer. Only read.
    virtual std::optional<std::wstring> machine_value(const std::wstring &key, const std::wstring &name) const = 0;
    // In the user's or the computer's registrations.
    virtual bool has_key(const std::wstring &key) const = 0;
    // Makes the key if needed. False: not written, also for a value that is there and is no text.
    virtual bool set(const std::wstring &key, const std::wstring &name, const std::wstring &text) = 0;
    virtual bool remove_value(const std::wstring &key, const std::wstring &name) = 0;
    // With everything below it. Only for keys that are the fork's own.
    virtual bool remove_key(const std::wstring &key) = 0;
    // Only a key without values and keys below it.
    virtual bool remove_key_if_empty(const std::wstring &key) = 0;
};

// The command of the program id.
std::wstring open_command(const std::wstring &program);
// "associate_3mf" -> "3mf". Empty: the setting is no file type box.
std::wstring extension_of_setting(const std::string &setting);

// The extension is "3mf", "stl", "gcode" or "step", which means "stp" too. Both return true when something changed, and
// stop where a value cannot be written.

// The user has just ticked the box: the fork becomes the default and is listed under "Open with", and so is the program
// that was the default before. A default that was the user's own is remembered.
bool tick_in(Registry &registry, const std::wstring &extension, const std::wstring &command);
// A box that is ticked from earlier, at a start or after the preferences: the fork's own keys are brought up to date.
// The default is written only when nobody else has it.
bool register_file_type(Registry &registry, const std::wstring &extension, const std::wstring &command);
// No tick any more. A default that is still the fork's goes back to the remembered program, or goes when there is none;
// another program's default stays. The fork's entry under "Open with" goes, and its program id when no file type has it.
bool unregister_file_type(Registry &registry, const std::wstring &extension);
// The user's part of the registry names the fork as the default, with "step" for both endings. Another app that the user chose
// in the settings of Windows still comes first, and is not seen here.
bool is_default(const Registry &registry, const std::wstring &extension);

#ifdef _WIN32
// The user's part and the computer's part are each a key below a hive; "" is the hive itself.
class WindowsRegistry : public Registry
{
public:
    WindowsRegistry(HKEY user, std::wstring user_root, HKEY machine, std::wstring machine_root);
    std::optional<std::wstring> value(const std::wstring &key, const std::wstring &name) const override;
    std::optional<std::wstring> machine_value(const std::wstring &key, const std::wstring &name) const override;
    bool set(const std::wstring &key, const std::wstring &name, const std::wstring &text) override;
    bool remove_value(const std::wstring &key, const std::wstring &name) override;
    bool remove_key(const std::wstring &key) override;
    bool has_key(const std::wstring &key) const override;
    bool remove_key_if_empty(const std::wstring &key) override;

private:
    HKEY         m_user, m_machine;
    std::wstring m_user_root, m_machine_root;
};

// On the real file types, for the program that runs, and Windows is told of a change. claim_file_type() is for the
// click that ticks a box: false when is_default() does not hold after it. Other settings are ignored, with true.
bool claim_file_type(const std::string &setting);
void refresh_file_type(const std::wstring &extension);
void untick_file_type(const std::wstring &extension);
#endif

} // namespace Onslicer

#endif
