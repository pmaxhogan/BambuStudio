// onslicer-updater: replaces the app after it has quit. See Swap.hpp.
#include "../process/Process.hpp"
#include "Swap.hpp"

// Set in app.cmake.
#ifndef ONSLICER_UPDATER_VERSION
#define ONSLICER_UPDATER_VERSION "0 build 0"
#endif
static const char VERSION_LINE[] = "onslicer-updater " ONSLICER_UPDATER_VERSION "\n";

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int                      argc = 0;
    wchar_t                **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> argv;
    for (int i = 0; wide && i < argc; ++i) argv.push_back(Slic3r::Onslicer::narrow_utf8(wide[i]));
    if (argv.size() == 2 && argv[1] == "--version") {
        // A program without a console: this reaches a pipe or a file, not a console window.
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), VERSION_LINE, DWORD(sizeof(VERSION_LINE) - 1), &written, nullptr);
        return 0;
    }
#else
#include <csignal>
#include <cstdio>

int main(int argc, char **args)
{
    // It outlives the app that starts it.
    std::signal(SIGHUP, SIG_IGN);
    std::vector<std::string> argv(args, args + argc);
    if (argv.size() == 2 && argv[1] == "--version") {
        std::fputs(VERSION_LINE, stdout);
        return 0;
    }
#endif
    Slic3r::Onslicer::SwapPlan plan;
    if (!Slic3r::Onslicer::from_arguments(argv, plan))
        return 2;
    return Slic3r::Onslicer::run_swap(plan) ? 0 : 1;
}
