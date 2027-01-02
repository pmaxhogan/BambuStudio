#include "NoPrint.hpp"

#include "ForkSettings.hpp"
#include "Handoff.hpp"
#include "../process/Guard.hpp"

#include "libslic3r/Utils.hpp"

#include <boost/log/trivial.hpp>

namespace Slic3r { namespace Onslicer {

bool prints_here() noexcept
{
    try {
        const std::string folder = data_dir();
        return !folder.empty() && target_from_string(ForkSettings(boost::filesystem::path(folder)).get("handoff", "target", "")) == Target::Here;
    } catch (...) {
        return false;
    }
}

bool refuse_print(const char *entry)
{
    if (prints_here()) return false;
    guarded("a line in the log", [&] { BOOST_LOG_TRIVIAL(warning) << "onslicer: refused " << entry << ", prints are handed to the official app"; });
    return true;
}

bool refuse_upload(const char *entry, const std::string &project_name, bool has_progress_callback)
{
    return project_name == "verify_job" && !has_progress_callback ? false : refuse_print(entry);
}

}} // namespace Slic3r::Onslicer
