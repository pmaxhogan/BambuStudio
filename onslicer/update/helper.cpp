// onslicer-updater: replaces the app after it has quit. See Swap.hpp.
#include "../process/Process.hpp"
#include "Swap.hpp"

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
#else
#include <csignal>

int main(int argc, char **args)
{
    // It outlives the app that starts it.
    std::signal(SIGHUP, SIG_IGN);
    std::vector<std::string> argv(args, args + argc);
#endif
    Slic3r::Onslicer::SwapPlan plan;
    if (!Slic3r::Onslicer::from_arguments(argv, plan))
        return 2;
    return Slic3r::Onslicer::run_swap(plan) ? 0 : 1;
}
