// The threads of the updater. What goes wrong in them is a result, and none outlives its object.
#include "Update.hpp"

#include "../process/Guard.hpp"

namespace Slic3r { namespace Onslicer {

namespace {

const char UNEXPECTED[] = "an unexpected error"; // the log has the reason

} // namespace

CheckResult guarded_check(const std::function<CheckResult()> &work)
{
    CheckResult result;
    if (!guarded("the update check", [&] { result = work(); }))
        result = { {}, UNEXPECTED };
    return result;
}

BackgroundUpdate::BackgroundUpdate(Prepare prepare)
{
    m_thread = std::thread([this, prepare = std::move(prepare)] {
        guarded("preparing the update", [&] { m_plan = prepare([this](uint64_t bytes, uint64_t) { m_bytes = bytes; return !m_stopped; }, m_error); },
                [this](const std::string &) { m_error = UNEXPECTED; });
        m_done = true;
    });
}

BackgroundUpdate::~BackgroundUpdate()
{
    stop();
    if (m_thread.joinable()) m_thread.join();
    guarded("removing an update that was not used", [this] { if (m_plan) drop_update(m_plan->installed, m_plan->state); });
}

std::optional<SwapPlan> BackgroundUpdate::take(std::string &error)
{
    if (m_thread.joinable()) m_thread.join();
    error.clear();
    if (m_stopped) return std::nullopt; // the end of this object removes it
    error = m_error;
    std::optional<SwapPlan> plan;
    plan.swap(m_plan);
    return plan;
}

}} // namespace Slic3r::Onslicer
