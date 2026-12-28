#include "Swap.hpp"

#include "../process/DiskFile.hpp"
#include "../process/Process.hpp"
#include "FileList.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <iterator>

#ifdef __APPLE__
#include <stdio.h> // renamex_np()
#endif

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

namespace {

const char FROM_BEFORE[] = "Your version from before", NEWER[] = "The newer version";
const char NO_APP[]      = "Changing to the other version did not work, and there is no app in its place now.";

// Also true for something that cannot be looked at.
bool is_there(const fs::path &path)
{
    std::error_code ec;
    return fs::symlink_status(path, ec).type() != fs::file_type::not_found;
}

fs::path aside_of(const fs::path &fresh)
{
    fs::path aside = fresh;
    aside += ".old";
    return aside;
}

// Beside the app's place while there may be no app in it. If the computer stops then, nothing of ours runs any more.
fs::path note_of(const fs::path &installed) { return installed.parent_path() / path_from_utf8(path_to_utf8(installed.filename()) + " - where is it.txt"); }
// The same text until all of it is on the disk.
fs::path new_note_of(const fs::path &installed)
{
    fs::path note = note_of(installed);
    note += ".new";
    return note;
}

// Again and again until `action` returns true or the time is over. At least once.
template<class Action> bool within(double seconds, double pause, Action &&action)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!action()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        sleep_seconds(pause);
    }
    return true;
}

// For what must not stop the rest. Not the guard of the app: that one needs the app's log.
template<class Action> bool quietly(Action &&action) noexcept
{
    try {
        action();
        return true;
    } catch (...) {
        return false;
    }
}

// What the user can do, for the message and for the text file. `occupied`: an app is in the place.
std::string way_out(const fs::path &installed, const fs::path &folder, const std::string &which, bool occupied)
{
    const auto        quoted = [](const fs::path &path) { return "\"" + path_to_utf8(path) + "\""; };
    const std::string place  = quoted(installed.parent_path());
    int               number = 0;
    const auto        step   = [&] { return std::to_string(++number) + ". "; };
    std::string       text   = which + " is this folder:\n\n" + path_to_utf8(folder) + "\n\nTo bring it back:\n";
    if (occupied) text += step() + "Move " + quoted(installed.filename()) + " out of the folder " + place + ", for example to the desktop.\n";
    text += step() + "Move the folder from above into the folder " + place + ".\n";
    if (folder.filename() != installed.filename()) text += step() + "Rename it to " + quoted(installed.filename()) + ".\n";
    text += "\nThe folder from above is inside a hidden one. ";
#if defined(_WIN32)
    text += "To see it, paste this path into the address bar of the Explorer:";
#elif defined(__APPLE__)
    text += "To see it, choose Go > Go to Folder in the Finder and paste this path:";
#else
    text += "To see it, open this path in the file manager:";
#endif
    return text + "\n\n" + path_to_utf8(folder.parent_path()) + "\n\nIf a step is refused, another program may be using these folders: close it, or restart the computer, and try again.";
}

bool write_beside(const fs::path &installed, const std::string &text)
{
    // A text that is there stays as it is until the new one is complete.
    const fs::path note    = note_of(installed);
    Written        written = replace_file(note, new_note_of(installed), text, true);
    if (written == Written::No && !is_there(note)) {
        // It cannot take its place in one step. Where there is none, a text in two steps is better than none.
        written = write_and_flush(note, text, true);
        std::error_code ec;
        if (written == Written::No) fs::remove(note, ec); // there may be a part of it
    }
    return written == Written::OnDisk;
}

bool note_has(const fs::path &installed, const std::string &text)
{
    std::error_code ec;
    if (!fs::is_regular_file(note_of(installed), ec)) return false;
    std::ifstream in(note_of(installed));
    return std::string(std::istreambuf_iterator<char>(in), {}).find(text) != std::string::npos;
}

} // namespace

bool write_note(const fs::path &installed, const fs::path &folder, const std::string &which)
{
    // It is written while the app is still here, and the computer may also stop before that changes.
    return write_beside(installed, "If \"" + path_to_utf8(installed.filename()) + "\" is not in this folder: an update of it was interrupted. It is not lost. " +
                                       way_out(installed, folder, which, false) + "\n\nWhen the app is back, you can delete this text.\n");
}

void drop_note(const fs::path &installed)
{
    std::error_code ec;
    if (!is_there(installed)) return;
    fs::remove(note_of(installed), ec);
    fs::remove(new_note_of(installed), ec);
}

bool swap_folders(const fs::path &installed, const fs::path &fresh, std::string &error, double patience, const Rename &given, Exchange kind, ExchangeFacts *facts)
{
    const Rename    rename = given ? given : Rename([](const fs::path &from, const fs::path &to, std::error_code &ec) { fs::rename(from, to, ec); });
    const fs::path  aside  = aside_of(fresh);
    std::error_code ec;
    struct DropNote { const fs::path &installed; ~DropNote() { quietly([this] { drop_note(installed); }); } } at_the_end{ installed };
    // An earlier call stopped after the first rename: go on there.
    const bool half_done = !is_there(installed) && is_there(aside) && is_there(fresh);
    if (!half_done) {
        // An earlier call stopped before the last rename.
        if (is_there(aside) && is_there(installed) && !is_there(fresh)) rename(aside, fresh, ec);
        else if (is_there(aside) && !is_there(installed)) rename(aside, installed, ec);
        if (ec) {
            error = "moving a folder: " + ec.message();
            return false;
        }
        if (!fs::is_directory(installed, ec) || !fs::is_directory(fresh, ec)) {
            error = "a folder is missing";
            return false;
        }
#ifdef __APPLE__
        if (!given) {
            if (renamex_np(installed.c_str(), fresh.c_str(), RENAME_SWAP) == 0)
                return true;
            if (errno != ENOTSUP) { // else a disk format without this call
                error = std::strerror(errno);
                return false;
            }
        }
#endif
        const bool noted = write_note(installed, kind == Exchange::Update ? aside : fresh, kind == Exchange::Undo ? NEWER : FROM_BEFORE);
        if (facts) facts->noted = noted;
        if (facts) facts->moved = true;
        rename(installed, aside, ec);
        if (ec) {
            error = "moving the installed app: " + ec.message();
            return false;
        }
    }
    // There is no app now. Either of the two may take the place.
    bool done = false;
    if (!within(patience, 0.1, [&] {
            std::error_code failed;
            rename(fresh, installed, ec);
            done = !ec;
            if (ec) error = "moving the other app: " + ec.message();
            if (ec) rename(aside, installed, failed);
            return !ec || !failed;
        }))
        error += "; neither version could be moved back";
    if (!done)
        return false;
    // Only the name. swap_folders() and its callers also know the other one. The exchange is done, whatever happens here.
    quietly([&] {
        std::string why = "it ended in an exception";
        quietly([&] {
            if (within(std::min(patience, 2.), 0.1, [&] { rename(aside, fresh, ec); return !ec; })) why.clear();
            else why = ec.message();
        });
        if (facts) facts->still_aside = why;
    });
    return true;
}

bool run_swap(const SwapPlan &plan)
{
    auto step      = [&] { if (plan.step) plan.step(); };
    auto write_log = [&](const std::string &line) {
        char              text[32] = "";
        const std::time_t now      = std::time(nullptr);
        std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S ", std::localtime(&now));
        std::ofstream(plan.state / LOG_FILE, std::ios::app | std::ios::binary) << text << line << "\n";
    };
    bool written = false; // the result
    auto log     = [&](const std::string &line) { step(); write_log(line); };
    auto finish  = [&](const std::string &result) {
        log(result);
        std::ofstream(plan.state / RESULT_FILE, std::ios::binary) << result << "\n";
        written = true;
        return result == "updated";
    };
    const bool with_open = !plan.launch.empty() && plan.launch.front() == "/usr/bin/open"; // macOS: `open -W ...`, not the app itself
    // Not the helper's own folder, which is removed later.
    const std::string folder    = path_to_utf8(plan.installed);
    auto              start_old = [&] {
        step();
        std::string              error;
        ChildProcess             app;
        std::vector<std::string> launch = plan.launch;
        if (with_open) launch.erase(std::remove(launch.begin(), launch.end(), "-W"), launch.end()); // nobody waits for it
        else if (!launch.empty()) launch.front() = plan.program; // the new version may have another name
        if (!app.start(launch, error, folder)) log("the old app did not start: " + error);
        step();
    };
    std::string   error;
    Exchange      last      = plan.way_back ? Exchange::Back : Exchange::Update; // the last exchange that was tried
    bool          done_last = false;                                             // and is it done?
    ExchangeFacts facts;                                                         // of it
    auto          swap      = [&](Exchange kind) {
        step();
        last      = kind;
        done_last = false;
        facts     = {};
        done_last = within(plan.lock_timeout, 0.5, [&] { return swap_folders(plan.installed, plan.fresh, error, std::min(plan.lock_timeout, 10.), plan.rename, kind, &facts); });
        step();
        if (!facts.noted) log("the text beside the app may not be on the disk");
        if (!facts.still_aside.empty()) log("the version that made way may still have the name " + path_to_utf8(aside_of(plan.fresh).filename()) + ": " + facts.still_aside);
        return done_last;
    };
    // The version that the user should have is not where it belongs, and only the user can change that now.
    bool told      = false;
    bool keep_note = false; // the user needs the text beside the app, also after the message: its path can be copied
    auto tell      = [&](const std::string &what, const std::string &which, const fs::path &wanted) {
        const std::string steps = way_out(plan.installed, wanted, which, is_there(plan.installed)), why = "\n\n(" + error + ")";
        std::string       also;
        quietly([&] { write_log(what + " " + steps + why); });
        // First the text, because showing the message may end in an exception or never.
        quietly([&] { write_beside(plan.installed, what + " " + steps + why + "\n"); });
        keep_note = is_there(note_of(plan.installed));
        quietly([&] {
            if (note_has(plan.installed, steps))
                also = "\n\nThese steps are also in the text file \"" + path_to_utf8(note_of(plan.installed).filename()) + "\" in the folder \"" + path_to_utf8(plan.installed.parent_path()) + "\".";
        });
        told = plan.tell && plan.tell(what + " " + steps + also + why); // not before it was shown
        if (!told) quietly([&] { write_log("the message was not shown"); });
        step();
    };
    auto tell_not_restored = [&] {
        tell(plan.way_back ? "The version from before does not start, and the newer one was not put back." : "The new version does not start, and the old one was not put back.",
             plan.way_back ? NEWER : FROM_BEFORE, is_there(plan.fresh) ? plan.fresh : aside_of(plan.fresh));
    };
    ChildProcess   app;              // the version that is started after the exchange
    bool           launched = false;
    bool           up       = false; // it has said so
    bool           not_up   = false; // it ended without that
    const bool     note_was_there = is_there(note_of(plan.installed));
    const fs::path started        = plan.state / STARTED_FILE;
    auto           says_up        = [&] {
        int build = 0;
        return bool(std::ifstream(started) >> build) && build == plan.build;
    };
    // From here on it is about bringing back the other version.
    auto ended = [&] {
        not_up    = true;
        done_last = false;
        facts     = {};
    };

    try {
        std::error_code ec;
        fs::remove(plan.state / RESULT_FILE, ec);

        log("waiting for process " + std::to_string(plan.pid));
        if (!within(plan.quit_timeout, 0.1, [&] { return !process_is_running(plan.pid); })) // Still in use: nothing may be touched, and nothing started.
            return finish("failed: the app did not quit");
        // Another window, or the same app opened again while it quit. It would lose the files it runs from.
        if (!within(plan.lock_timeout, 0.5, [&] { return processes_in(folder).empty(); })) {
            if (!other_processes_of(plan.program).empty())
                return finish("failed: another window of the app was open");
            finish("failed: a program from the app's folder was still running");
            start_old();
            return false;
        }
        if (const std::string reason = why_not_replaceable(plan.installed); !reason.empty()) {
            finish("failed: " + reason);
            start_old();
            return false;
        }

        if (!swap(plan.way_back ? Exchange::Back : Exchange::Update)) {
            // The old app may stand aside. It comes first now.
            const fs::path aside  = aside_of(plan.fresh);
            const Rename   rename = plan.rename ? plan.rename : Rename([](const fs::path &from, const fs::path &to, std::error_code &failed) { fs::rename(from, to, failed); });
            auto           back   = [&] {
                if (!is_there(plan.installed)) rename(aside, plan.installed, ec);
                return is_there(plan.installed);
            };
            finish("failed: " + error);
            if (!within(plan.lock_timeout, 0.5, back)) {
                tell(NO_APP, FROM_BEFORE, plan.way_back ? plan.fresh : aside);
                back(); // the message may have been open for a while
            }
            drop_note(plan.installed);
            if (is_there(plan.installed)) start_old();
            return false;
        }
        log("swapped");

        auto is_up = [&] { step(); return says_up(); };
        fs::remove(started, ec);
        // After a step back the version from before is the one that was started, and the newer one returns.
        const std::string started_now = plan.way_back ? "the version from before" : "the new version", other = plan.way_back ? "the newer version" : "the old version";
        launched = app.start(plan.launch, error, folder);
        if (launched) {
            while (!(up = is_up()) && !app.poll())
                sleep_seconds(0.2);
            // It may have come up and quit between the two looks.
            up = up || is_up();
            if (!up) error = started_now + " ended with code " + std::to_string(*app.poll()) + " before it was up";
        }
        if (up) {
            if (with_open) app.kill();
            return finish("updated");
        }

        ended();
        log(error);
        const std::string why      = error;
        const bool        restored = swap(plan.way_back ? Exchange::Undo : Exchange::Back);
        finish("failed: " + why + (restored ? "" : "; " + other + " could not be put back: " + error));
        if (restored)
            start_old();
        else
            tell_not_restored();
        return false;
    } catch (const std::exception &e) {
        quietly([&] { error = std::string("an unexpected error: ") + e.what(); });
    } catch (...) {
        quietly([&] { error = "an unexpected error"; });
    }

    // Something unexpected, perhaps before anybody looked how the version that was started is doing.
    quietly([&] {
        if (!launched || up || not_up) return;
        const bool over = app.poll().has_value(); // first, because it may come up and end between the two looks
        quietly([&] { step(); });                 // nothing in the app. A test lets it come up and end here.
        up = says_up();
        if (!up && over) ended();
    });
    // Each version is a complete folder at any time, so what is left to do is to have one of them in its place. No other
    // exchange, and nothing is started.
    quietly([&] { write_log(error); });
    quietly([&] { if (!written) std::ofstream(plan.state / RESULT_FILE, std::ios::binary) << (up ? "updated" : "failed: " + error) << "\n"; });
    if (up) return true;
    quietly([&] {
        const fs::path aside = aside_of(plan.fresh);
        // The one that the text beside the app names, else the other one.
        const bool     first_aside = last == Exchange::Update;
        const fs::path first = first_aside ? aside : plan.fresh, second = first_aside ? plan.fresh : aside;
        auto           put_back = [&](const fs::path &folder) {
            quietly([&] {
                std::error_code failed;
                if (is_there(plan.installed) || !is_there(folder)) return;
                if (plan.rename) plan.rename(folder, plan.installed, failed);
                else fs::rename(folder, plan.installed, failed);
            });
            return is_there(plan.installed);
        };
        if (!within(plan.lock_timeout, 0.5, [&] { return put_back(first); }) && !put_back(second)) {
            const bool  use_first = is_there(first);
            const char *which     = (last == Exchange::Undo) == use_first ? NEWER : FROM_BEFORE;
            write_note(plan.installed, use_first ? first : second, which);
            if (!told) tell(NO_APP, which, use_first ? first : second);
            put_back(first); // the message may have been open for a while
        }
    });
    // The one that does not start cannot tell this itself. The other one is in `fresh`, or still aside when the way back has
    // not begun. After that, what is aside is the one that does not start.
    quietly([&] {
        const bool not_restored = not_up && !done_last && (is_there(plan.fresh) || (!facts.moved && is_there(aside_of(plan.fresh))));
        if (not_restored && !told) tell_not_restored();
        else if (!not_restored && is_there(plan.installed)) keep_note = false; // what an earlier text says is over
    });
    quietly([&] { if (!note_was_there && !keep_note) drop_note(plan.installed); });
    return false;
}

std::vector<std::string> to_arguments(const std::string &helper, const SwapPlan &plan)
{
    std::vector<std::string> out{ helper, std::to_string(plan.pid), std::to_string(plan.build), plan.way_back ? "back" : "update", path_to_utf8(plan.installed), path_to_utf8(plan.fresh), path_to_utf8(plan.state), plan.program };
    out.insert(out.end(), plan.launch.begin(), plan.launch.end());
    return out;
}

bool from_arguments(const std::vector<std::string> &argv, SwapPlan &plan)
{
    if (argv.size() < 9 || (argv[3] != "update" && argv[3] != "back"))
        return false;
    char *end = nullptr, *build_end = nullptr;
    plan.pid         = std::strtol(argv[1].c_str(), &end, 10);
    plan.build       = int(std::strtol(argv[2].c_str(), &build_end, 10));
    plan.way_back    = argv[3] == "back";
    plan.installed   = path_from_utf8(argv[4]);
    plan.fresh       = path_from_utf8(argv[5]);
    plan.state       = path_from_utf8(argv[6]);
    plan.program     = argv[7];
    plan.launch.assign(argv.begin() + 8, argv.end());
    return *end == 0 && *build_end == 0 && plan.pid > 1 && plan.build > 0 && plan.installed.is_absolute() && plan.fresh.is_absolute() && plan.state.is_absolute();
}

}} // namespace Slic3r::Onslicer
