#include "Copies.hpp"

#include "../Model.hpp"

#include <algorithm>
#include <map>
#include <mutex>

namespace Slic3r { namespace Recut {

static std::mutex                         s_mutex;
static std::map<std::string, std::string> s_copies; // copy, original

void note_copy(const ModelVolume &of, const ModelVolume &copy)
{
    if (of.part_guid().empty() || copy.part_guid().empty() || of.part_guid() == copy.part_guid())
        return;
    std::lock_guard<std::mutex> lock(s_mutex);
    s_copies[copy.part_guid()] = of.part_guid();
}

void note_copies(const ModelObject &of, const ModelObject &copy)
{
    for (size_t i = 0; i < std::min(of.volumes.size(), copy.volumes.size()); ++i)
        note_copy(*of.volumes[i], *copy.volumes[i]);
}

std::string original_of(const std::string &guid)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto                  it = s_copies.find(guid);
    return it == s_copies.end() ? std::string() : it->second;
}

}} // namespace Slic3r::Recut
