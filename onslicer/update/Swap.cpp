#include "Swap.hpp"

#include "../process/Process.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>

namespace Slic3r { namespace Onslicer {

namespace fs = std::filesystem;

const char STARTED_FILE[] = "started";
const char RESULT_FILE[]  = "result.txt";
const char LOG_FILE[]     = "log.txt";

std::string path_to_utf8(const fs::path &path)
{
#ifdef _WIN32
    return narrow_utf8(path.wstring());
#else
    return path.string();
#endif
}

fs::path path_from_utf8(const std::string &text)
{
#ifdef _WIN32
    return fs::path(widen_utf8(text));
#else
    return fs::path(text);
#endif
}

bool swap_folders(const fs::path &installed, const fs::path &fresh, std::string &error)
{
    std::error_code ec;
    if (!fs::is_directory(installed, ec) || !fs::is_directory(fresh, ec)) {
        error = "a folder is missing";
        return false;
    }
#ifdef __APPLE__
    if (renamex_np(installed.c_str(), fresh.c_str(), RENAME_SWAP) == 0)
        return true;
    if (errno != ENOTSUP) { // else a disk format without this call
        error = std::strerror(errno);
        return false;
    }
#endif
    fs::path aside = fresh;
    aside += ".old";
    fs::rename(installed, aside, ec);
    if (ec) {
        error = "moving the old app: " + ec.message();
        return false;
    }
    fs::rename(fresh, installed, ec);
    if (ec) {
        error = "moving the new app: " + ec.message();
        std::error_code back;
        for (int i = 0; i < 100; ++i) {
            fs::rename(aside, installed, back);
            if (!back) break;
            sleep_seconds(0.1);
        }
        if (back) error += "; the old app is in " + path_to_utf8(aside);
        return false;
    }
    fs::rename(aside, fresh, ec);
    return true;
}

bool run_swap(const SwapPlan &plan)
{
    auto log = [&](const std::string &line) {
        char              text[32] = "";
        const std::time_t now      = std::time(nullptr);
        std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S ", std::localtime(&now));
        std::ofstream(plan.state / LOG_FILE, std::ios::app | std::ios::binary) << text << line << "\n";
    };
    auto finish = [&](const std::string &result) {
        log(result);
        std::ofstream(plan.state / RESULT_FILE, std::ios::binary) << result << "\n";
        return result == "updated";
    };
    const bool with_open = !plan.launch.empty() && plan.launch.front() == "/usr/bin/open"; // macOS: `open -W ...`, not the app itself
    auto start_old = [&] {
        std::string              error;
        ChildProcess             app;
        std::vector<std::string> launch = plan.launch;
        if (with_open) launch.erase(std::remove(launch.begin(), launch.end(), "-W"), launch.end()); // nobody waits for it
        if (!app.start(launch, error)) log("the old app did not start: " + error);
    };
    std::error_code ec;
    fs::remove(plan.state / STARTED_FILE, ec);
    fs::remove(plan.state / RESULT_FILE, ec);

    log("waiting for process " + std::to_string(plan.pid));
    for (double waited = 0.; process_is_running(plan.pid); waited += 0.1) {
        if (waited > plan.quit_timeout) // Still in use: nothing may be touched, and nothing started.
            return finish("failed: the app did not quit");
        sleep_seconds(0.1);
    }

    std::string error;
    bool        swapped = swap_folders(plan.installed, plan.fresh, error);
    for (double waited = 0.; !swapped && waited < plan.lock_timeout; waited += 0.5) {
        sleep_seconds(0.5);
        swapped = swap_folders(plan.installed, plan.fresh, error);
    }
    if (!swapped) {
        const bool result = finish("failed: " + error);
        start_old();
        return result;
    }
    log("swapped");

    ChildProcess app;
    bool         up = false;
    if (app.start(plan.launch, error)) {
        while (!(up = fs::exists(plan.state / STARTED_FILE, ec)) && !app.poll())
            sleep_seconds(0.2);
        // It may have come up and quit between the two looks.
        up = up || fs::exists(plan.state / STARTED_FILE, ec);
        if (!up) error = "the new version ended with code " + std::to_string(*app.poll()) + " before it was up";
    }
    if (up) {
        if (with_open) app.kill();
        return finish("updated");
    }

    log(error);
    std::string back;
    bool        restored = swap_folders(plan.installed, plan.fresh, back);
    for (double waited = 0.; !restored && waited < plan.lock_timeout; waited += 0.5) {
        sleep_seconds(0.5);
        restored = swap_folders(plan.installed, plan.fresh, back);
    }
    finish("failed: " + error + (restored ? "" : "; the old version could not be put back: " + back));
    if (restored) start_old();
    return false;
}

std::vector<std::string> to_arguments(const std::string &helper, const SwapPlan &plan)
{
    std::vector<std::string> out{ helper, std::to_string(plan.pid), path_to_utf8(plan.installed), path_to_utf8(plan.fresh), path_to_utf8(plan.state) };
    out.insert(out.end(), plan.launch.begin(), plan.launch.end());
    return out;
}

bool from_arguments(const std::vector<std::string> &argv, SwapPlan &plan)
{
    if (argv.size() < 6)
        return false;
    char *end      = nullptr;
    plan.pid       = std::strtol(argv[1].c_str(), &end, 10);
    plan.installed = path_from_utf8(argv[2]);
    plan.fresh     = path_from_utf8(argv[3]);
    plan.state     = path_from_utf8(argv[4]);
    plan.launch.assign(argv.begin() + 5, argv.end());
    return *end == 0 && plan.pid > 1 && plan.installed.is_absolute() && plan.fresh.is_absolute() && plan.state.is_absolute();
}

}} // namespace Slic3r::Onslicer
