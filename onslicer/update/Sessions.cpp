// Has the version of the last update proven itself? The one before it stays until two sessions have lasted 90 seconds.
#include "Update.hpp"

#include <algorithm>
#include <fstream>

namespace Slic3r { namespace Onslicer {

namespace fs = std::filesystem;

// "<build that is kept> <starts that ended early> <sessions that lasted> <build that they belong to>". Written by use_update().
const char PREVIOUS_FILE[] = "previous.txt";

namespace {

struct Previous
{
    int build{0}, ended_early{0}, lasted{0};
    int counted{0}; // the build whose starts and sessions these are. 0 before its first one.
};

bool read_count(const fs::path &file, Previous &previous)
{
    std::ifstream in(file);
    if (!(in >> previous.build >> previous.ended_early >> previous.lasted)) return false;
    if (!(in >> previous.counted)) previous.counted = 0;
    return true;
}

// Nothing after the user went back: then the kept folder holds the version that did not work. A build whose count this is
// not, for example one that the user put in place by hand, begins its own.
std::optional<Previous> read_previous(const fs::path &installed, int own_build)
{
    Previous previous;
    if (!installed.empty() && other_owner(installed).empty() && read_count(state_folder(installed) / PREVIOUS_FILE, previous) && previous.build != own_build) {
        if (previous.counted != own_build) return Previous{ previous.build, 0, 0, own_build };
        previous.ended_early = std::min(previous.ended_early, 3); // see session_started(). A version before that rule counted on.
        return previous;
    }
    return std::nullopt;
}

// In one step: a full disk leaves the last count.
bool write_previous(const fs::path &installed, const Previous &previous)
{
    const fs::path  file = state_folder(installed) / PREVIOUS_FILE, next = state_folder(installed) / "previous.new";
    std::error_code ec;
    std::ofstream   out(next, std::ios::binary);
    out << previous.build << ' ' << previous.ended_early << ' ' << previous.lasted << ' ' << previous.counted << '\n';
    out.close();
    if (out) fs::rename(next, file, ec);
    return out && !ec;
}

// It is there, but says nothing. So nobody knows whether the version from before is still needed.
bool cannot_be_read(const fs::path &installed)
{
    const fs::path  file = state_folder(installed) / PREVIOUS_FILE;
    std::error_code ec;
    Previous        previous;
    return fs::exists(fs::symlink_status(file, ec)) && !read_count(file, previous);
}

} // namespace

bool remember_previous(const fs::path &installed, int build) { return write_previous(installed, { build, 0, 0, 0 }); }

bool was_updated(const fs::path &installed, int own_build)
{
    std::error_code ec;
    if (installed.empty() || !other_owner(installed).empty()) return false;
    return read_previous(installed, own_build) || fs::is_regular_file(state_folder(installed) / RESULT_FILE, ec);
}

int session_started(const fs::path &installed, int own_build)
{
    std::optional<Previous> previous = read_previous(installed, own_build);
    if (!previous) return 0;
    const bool offer = previous->ended_early >= 2 && plan_to_go_back(installed, own_build);
    if (previous->ended_early < 3) ++previous->ended_early; // until it lasts, or ends in good order. Not more: a No takes two away.
    write_previous(installed, *previous);
    return offer ? previous->build : 0;
}

void session_ended(const fs::path &installed, int own_build)
{
    if (std::optional<Previous> previous = read_previous(installed, own_build); previous && previous->ended_early > 0) {
        --previous->ended_early;
        write_previous(installed, *previous);
    }
}

bool session_lasted(const fs::path &installed, int own_build, bool *counted)
{
    if (counted) *counted = true;
    std::optional<Previous> previous = read_previous(installed, own_build);
    if (!previous) return other_owner(installed).empty() && !cannot_be_read(installed);
    previous->ended_early = 0;
    ++previous->lasted;
    const bool written = write_previous(installed, *previous);
    if (counted) *counted = written;
    return written && previous->lasted >= 2;
}

std::optional<SwapPlan> plan_to_go_back(const fs::path &installed, int own_build)
{
    const std::optional<Previous> previous = read_previous(installed, own_build);
    if (!previous) return std::nullopt;
    SwapPlan plan;
    plan.build     = previous->build;
    plan.way_back  = true;
    plan.installed = installed;
    plan.state     = state_folder(installed);
    if (is_half_used(plan.state, own_build)) return std::nullopt;
    std::error_code ec;
    for (fs::directory_iterator it(plan.state / "new", ec), end; !ec && it != end; it.increment(ec))
        if (fs::is_directory(it->symlink_status(ec))) {
            if (!plan.fresh.empty()) return std::nullopt;
            plan.fresh = it->path();
        }
    if (ec || plan.fresh.empty()) return std::nullopt;
    return plan;
}

}} // namespace Slic3r::Onslicer
