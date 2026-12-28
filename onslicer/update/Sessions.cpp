// Has the version of the last update proven itself? The one before it stays until two sessions have lasted 90 seconds.
#include "Update.hpp"

#include <fstream>

namespace Slic3r { namespace Onslicer {

namespace fs = std::filesystem;

namespace {

// "<build that is kept> <starts that ended early> <sessions that lasted>". Written by prepare_update().
const char PREVIOUS_FILE[] = "previous.txt";

struct Previous
{
    int build{0}, ended_early{0}, lasted{0};
};

// Nothing after the user went back: then the kept folder holds the version that did not work.
std::optional<Previous> read_previous(const fs::path &installed, int own_build)
{
    Previous      previous;
    std::ifstream in(state_folder(installed) / PREVIOUS_FILE);
    if (!installed.empty() && other_owner(installed).empty() && in >> previous.build >> previous.ended_early >> previous.lasted && previous.build != own_build)
        return previous;
    return std::nullopt;
}

void write_previous(const fs::path &installed, const Previous &previous)
{
    std::ofstream(state_folder(installed) / PREVIOUS_FILE, std::ios::binary) << previous.build << ' ' << previous.ended_early << ' ' << previous.lasted << '\n';
}

} // namespace

void remember_previous(const fs::path &installed, int build) { write_previous(installed, { build, 0, 0 }); }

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
    ++previous->ended_early; // until it lasts, or ends in good order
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

bool session_lasted(const fs::path &installed, int own_build)
{
    std::optional<Previous> previous = read_previous(installed, own_build);
    if (!previous) return other_owner(installed).empty();
    previous->ended_early = 0;
    ++previous->lasted;
    write_previous(installed, *previous);
    return previous->lasted >= 2;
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
