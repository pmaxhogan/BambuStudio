#ifndef onslicer_handoff_Handoff_hpp_
#define onslicer_handoff_Handoff_hpp_

// The fork writes the sliced plates to a file and opens that file in software the vendor supports: the official Bambu
// Studio, or Bambu Connect. With the third choice, Here, nothing is handed over: upstream's own print path runs, see
// NoPrint.hpp. This part knows no GUI, so all of it can be tested.
// Paths and names are UTF-8 strings.

#include "../process/Guard.hpp"

#include <boost/filesystem/path.hpp>

#include <ctime>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r { namespace Onslicer {

enum class Target { Ask, Studio, Connect, Here };

// The words in the settings file. Anything else reads as Ask.
std::string to_string(Target target);
Target      target_from_string(std::string_view text);
const char *display_name(Target target);

// A copy of the official Bambu Studio, or of something that only looks like it: a local build has the same bundle id.
struct StudioCandidate
{
    std::string path;            // macOS: the .app folder. Windows: the .exe file.
    bool        official{false}; // macOS: signed by the vendor. Windows: installed by the vendor's installer.
};

// The copy to open files in: official, not this app itself, and not one that goes away (disk image, trash).
// Of several, one in an applications folder wins, then the first.
std::optional<std::string> pick_studio(const std::vector<StudioCandidate> &candidates, const std::string &own_path);

// What encodeURIComponent() does in JavaScript. The vendor's page asks for exactly that.
std::string encode_uri_component(std::string_view text);

// https://wiki.bambulab.com/en/software/third-party-integration
// The page shows no Windows path. `C:\a\b.3mf` is passed as it is, encoded.
std::string connect_import_url(const std::string &file, const std::string &name);

// A program and its arguments. Never run through a shell. With an empty program, arguments[0] is a URL that the
// system opens with whatever is registered for it.
struct Command
{
    std::string              program;
    std::vector<std::string> arguments;
};

enum class Platform { MacOS, Windows };

// The program was started, but told later that it could not do its work. Called from another thread, or never.
using LateFailure = std::function<void(const std::string &error)>;

// `app` is where the target is installed. Bambu Connect on Windows is only known by its URL scheme.
Command open_command(Platform platform, Target target, const std::string &app, const std::string &file, const std::string &name);

// A name that both systems accept as a file name, never empty. The extension is added to it.
std::string file_name_for(const std::string &project_name, const std::string &extension);

// <temp>/onslicer-handoff/<time>-<n>/, created. The other program reads the file again when the user prints, so it has
// to stay for a while: prune_handoff_folders() deletes only what is older than `days`, and only folders made here.
boost::filesystem::path make_handoff_folder(const boost::filesystem::path &temp, std::time_t now);
void                    prune_handoff_folders(const boost::filesystem::path &temp, std::time_t now, int days = 14);

// What the hand-off needs from the computer. Tests replace it.
struct System
{
    Platform                                        platform;
    std::string                                     own_path; // this app, in the form of StudioCandidate::path
    std::function<std::vector<StudioCandidate>()>   studio_candidates;
    std::function<std::optional<std::string>()>     connect_app;
    std::function<bool(const std::string &)>        exists;
    // Does not wait for the program.
    std::function<bool(const Command &, const LateFailure &, std::string &error)> run;
};
System this_computer();

// Where the target is, or nothing. `configured` is a path from the settings file and wins when it exists.
std::optional<std::string> find_target(const System &system, Target target, const std::string &configured = {});

// Opens `file` in `target` and returns at once. On failure `error` says why, for the log. `started` becomes true as soon
// as the other app was asked to open it: whether it does is not known here.
bool open_in_target(const System &system, Target target, const std::string &app, const std::string &file, const std::string &name, std::string &error, const LateFailure &late = {}, bool *started = nullptr);

// Runs work(started) under the guard. When it goes wrong, failed(started) tells the user what is known: was the other app
// asked to open the file by then?
template<class Work, class Failed> bool guarded_handoff(Work &&work, Failed &&failed) noexcept
{
    bool started = false;
    return guarded("the hand-off", [&] { work(started); }, [&](const std::string &) { failed(started); });
}

// With a step of the app in the middle that opens windows of its own, like saving the project. That one is not guarded:
// what goes wrong there is told by the app. before(started) and asks() return whether to go on.
template<class Before, class Asks, class After, class Failed> void guarded_handoff_around(Before &&before, Asks &&asks, After &&after, Failed &&failed)
{
    bool go_on = false;
    if (guarded_handoff([&](bool &started) { go_on = before(started); }, failed) && go_on && asks())
        guarded_handoff(after, failed);
}

}} // namespace Slic3r::Onslicer

#endif // onslicer_handoff_Handoff_hpp_
