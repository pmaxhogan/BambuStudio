#include "OpenedFiles.hpp"

#include <mutex>
#include <set>

namespace Slic3r { namespace Recut {

static std::mutex            s_mutex;
static std::set<std::string> s_opened;

void note_opened(const std::string &path)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    s_opened.insert(path);
}

bool was_opened(const std::string &path)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_opened.count(path) != 0;
}

}} // namespace Slic3r::Recut
