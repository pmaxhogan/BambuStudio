// What is installed on this Windows computer, and how to start it.
#include "Handoff.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/convert.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

namespace Slic3r { namespace Onslicer {

namespace fs = boost::filesystem;
using boost::nowide::narrow;
using boost::nowide::widen;

namespace {

const wchar_t STUDIO_EXE[] = L"bambu-studio.exe";

std::wstring read_string(HKEY root, const std::wstring &key, const wchar_t *value, DWORD view)
{
    DWORD size = 0;
    if (RegGetValueW(root, key.c_str(), value, RRF_RT_REG_SZ | view, nullptr, nullptr, &size) != ERROR_SUCCESS || size < sizeof(wchar_t))
        return {};
    std::wstring text(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, key.c_str(), value, RRF_RT_REG_SZ | view, nullptr, text.data(), &size) != ERROR_SUCCESS)
        return {};
    text.resize(wcsnlen(text.c_str(), text.size()));
    return text;
}

// `"C:\dir\file.exe",0` or `"C:\dir\file.exe" /S` -> C:\dir
fs::path folder_of(std::wstring command)
{
    if (!command.empty() && command.front() == L'"') {
        command.erase(0, 1);
        command.resize(std::min(command.find(L'"'), command.size()));
    } else {
        command.resize(std::min(command.find(L','), command.size()));
    }
    return fs::path(command).parent_path();
}

void add(std::vector<StudioCandidate> &out, const fs::path &folder)
{
    boost::system::error_code ec;
    const fs::path            exe = folder / STUDIO_EXE;
    if (!folder.empty() && fs::is_regular_file(exe, ec))
        out.push_back({ narrow(exe.wstring()), true });
}

// The vendor's installer leaves an uninstall entry. The fork is a zip and leaves none, so whatever is found is official.
std::vector<StudioCandidate> studio_candidates()
{
    std::vector<StudioCandidate> out;
    const std::wstring           uninstall = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER })
        for (const auto &[open_view, read_view] : { std::pair<REGSAM, DWORD>(KEY_WOW64_64KEY, RRF_SUBKEY_WOW6464KEY), std::pair<REGSAM, DWORD>(KEY_WOW64_32KEY, RRF_SUBKEY_WOW6432KEY) }) {
            HKEY key = nullptr;
            if (RegOpenKeyExW(root, uninstall.c_str(), 0, KEY_READ | open_view, &key) != ERROR_SUCCESS)
                continue;
            wchar_t name[256];
            for (DWORD i = 0, size = 256; RegEnumKeyExW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i, size = 256) {
                const std::wstring entry = uninstall + L"\\" + name;
                if (read_string(root, entry, L"DisplayName", read_view).rfind(L"Bambu Studio", 0) != 0)
                    continue;
                add(out, read_string(root, entry, L"InstallLocation", read_view));
                add(out, folder_of(read_string(root, entry, L"DisplayIcon", read_view)));
                add(out, folder_of(read_string(root, entry, L"UninstallString", read_view)));
            }
            RegCloseKey(key);
        }
    for (const wchar_t *variable : { L"ProgramW6432", L"ProgramFiles" }) {
        wchar_t folder[MAX_PATH] = {};
        if (const DWORD n = GetEnvironmentVariableW(variable, folder, MAX_PATH); n > 0 && n < MAX_PATH)
            add(out, fs::path(folder) / L"Bambu Studio");
    }
    return out;
}

// Only the URL scheme is documented, so that is what is looked for.
std::optional<std::string> connect_app()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, L"bambu-connect\\shell\\open\\command", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return std::nullopt;
    RegCloseKey(key);
    return std::string("bambu-connect");
}

// The quoting rules of CommandLineToArgvW().
std::wstring quoted(const std::wstring &argument)
{
    std::wstring out = L"\"";
    size_t       slashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'"')
            out.append(slashes + 1, L'\\');
        slashes = c == L'\\' ? slashes + 1 : 0;
        out += c;
    }
    out.append(slashes, L'\\');
    return out + L"\"";
}

bool run(const Command &command, std::string &error)
{
    if (command.program.empty()) {
        const std::wstring url = widen(command.arguments.front());
        if ((INT_PTR) ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32)
            return true;
        error = "ShellExecute failed with error " + std::to_string(GetLastError());
        return false;
    }
    const std::wstring program = widen(command.program);
    std::wstring       line    = quoted(program);
    for (const std::string &argument : command.arguments)
        line += L" " + quoted(widen(argument));
    // Not this app's folder: a program that runs in it would block the next update.
    const std::wstring  folder = fs::path(program).parent_path().wstring();
    STARTUPINFOW        startup{};
    PROCESS_INFORMATION process{};
    startup.cb = sizeof(startup);
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(), &startup, &process)) {
        error = "CreateProcess failed with error " + std::to_string(GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

} // namespace

System this_computer()
{
    System system;
    system.platform = Platform::Windows;
    wchar_t own[32768];
    if (const DWORD n = GetModuleFileNameW(nullptr, own, 32768); n > 0 && n < 32768)
        system.own_path = narrow(std::wstring(own, n));
    system.studio_candidates = studio_candidates;
    system.connect_app       = connect_app;
    system.exists            = [](const std::string &path) { boost::system::error_code ec; return fs::exists(fs::path(widen(path)), ec); };
    system.run               = run;
    return system;
}

}} // namespace Slic3r::Onslicer
