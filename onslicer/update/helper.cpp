// onslicer-updater: replaces the app after it has quit. See Swap.hpp. The packaging and the updater of an installed
// version use the other commands, so these and their exit codes have to stay:
//   --version                 prints "onslicer-updater <version> build <number>"; the same text is in the file, in one piece.
//                             Installed versions read the whole line there, up to the end of the line (README.md)
//   --is-build <number>       0 when that is its build number, else 1
//   --write-file-list <app>   see FileList.hpp
//   --check-file-list <app>   0 when the list and the folder name the same files, else 1 and the differences
// 2: the arguments make no sense.
#include "../process/Process.hpp"
#include "FileList.hpp"
#include "Swap.hpp"

#include <cstdlib>

// Set in app.cmake.
#ifndef ONSLICER_UPDATER_VERSION
#define ONSLICER_UPDATER_VERSION "0"
#endif
#ifndef ONSLICER_UPDATER_BUILD
#define ONSLICER_UPDATER_BUILD 0
#endif
#define ONSLICER_TEXT_(x) #x
#define ONSLICER_TEXT(x) ONSLICER_TEXT_(x)

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <csignal>
#include <cstdio>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif
#endif

using namespace Slic3r::Onslicer;

namespace {

// The one place with the build number. Installed versions look for this whole line, with the end of the line, in the file of
// this program, so its form has to stay: README.md, "What installed versions rely on". onslicer/ci/check-package.py looks for
// "<version> build <number>" there, because the release is made on a system that cannot start it. Read through a volatile
// pointer, so that the compiler keeps the text in one piece.
const char                 VERSION_LINE[] = "onslicer-updater " ONSLICER_UPDATER_VERSION " build " ONSLICER_TEXT(ONSLICER_UPDATER_BUILD) "\n";
const char *const volatile version_line = VERSION_LINE;

std::string own_build()
{
    const std::string line = version_line;
    const size_t      from = line.rfind(' ') + 1;
    return line.substr(from, line.size() - 1 - from);
}

void print(const std::string &text)
{
#ifdef _WIN32
    // A program without a console: this reaches a pipe or a file, not a console window.
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text.data(), DWORD(text.size()), &written, nullptr);
#else
    std::fputs(text.c_str(), stdout);
#endif
}

// True when the window was up and was closed.
bool show(const std::string &text)
{
#ifdef _WIN32
    return MessageBoxW(nullptr, widen_utf8(text).c_str(), L"Update", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND) != 0;
#elif defined(__APPLE__)
    CFStringRef         message = CFStringCreateWithCString(nullptr, text.c_str(), kCFStringEncodingUTF8);
    CFOptionFlags       answer  = 0;
    if (!message) return false;
    const bool shown = CFUserNotificationDisplayAlert(0, kCFUserNotificationCautionAlertLevel, nullptr, nullptr, nullptr, CFSTR("Update"), message, nullptr, nullptr, nullptr, &answer) == 0;
    CFRelease(message);
    return shown;
#else
    print(text + "\n"); // no window there
    return true;
#endif
}

int run(const std::vector<std::string> &argv)
{
    std::string error;
    if (argv.size() == 2 && argv[1] == "--version") {
        print(version_line);
        return 0;
    }
    if (argv.size() == 3 && argv[1] == "--is-build")
        return argv[2] == own_build() ? 0 : 1;
    if (argv.size() == 3 && argv[1] == "--write-file-list") {
        if (write_file_list(path_from_utf8(argv[2]), error)) return 0;
        print(error + "\n");
        return 1;
    }
    if (argv.size() == 3 && argv[1] == "--check-file-list") {
        std::vector<std::string> extra, missing;
        if (!compare_with_list(path_from_utf8(argv[2]), extra, missing, error)) print(error + "\n");
        for (const std::string &name : extra) print("not on the list: " + name + "\n");
        for (const std::string &name : missing) print("missing: " + name + "\n");
        return error.empty() && extra.empty() && missing.empty() ? 0 : 1;
    }
    SwapPlan plan;
    if (!from_arguments(argv, plan))
        return 2;
    plan.tell = show;
    return run_swap(plan) ? 0 : 1;
}

// The outermost place. run_swap() has put things right by itself.
template<class Arguments> int run_safely(Arguments &&arguments) noexcept
{
    try {
        return run(arguments());
    } catch (...) {
        return 1;
    }
}

} // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    return run_safely([] {
        int                      argc = 0;
        wchar_t                **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::vector<std::string> argv;
        for (int i = 0; wide && i < argc; ++i) argv.push_back(narrow_utf8(wide[i]));
        return argv;
    });
}
#else
int main(int argc, char **args)
{
    // It outlives the app that starts it.
    std::signal(SIGHUP, SIG_IGN);
    return run_safely([&] { return std::vector<std::string>(args, args + argc); });
}
#endif
