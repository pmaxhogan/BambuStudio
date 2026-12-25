#include "NoPrint.hpp"

#include <boost/log/trivial.hpp>

namespace Slic3r { namespace Onslicer {

bool refuse_print(const char *entry)
{
    BOOST_LOG_TRIVIAL(warning) << "onslicer: refused " << entry << ", prints are handed to the official app";
    return true;
}

bool refuse_upload(const char *entry, const std::string &project_name, bool has_progress_callback)
{
    return project_name == "verify_job" && !has_progress_callback ? false : refuse_print(entry);
}

}} // namespace Slic3r::Onslicer
