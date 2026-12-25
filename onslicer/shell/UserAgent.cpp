#include "UserAgent.hpp"

#include <sstream>

namespace Slic3r { namespace Onslicer {

std::string own_user_agent(const std::string &upstream, const std::string &own)
{
    if (upstream.find(own) != std::string::npos && upstream.find("BBL-") == std::string::npos)
        return upstream;

    std::string        out;
    bool               named = false;
    auto               add   = [&out](const std::string &word) { out += (out.empty() ? "" : " ") + word; };
    std::istringstream words(upstream);
    for (std::string word; words >> word;) {
        if (word.find("BBL-") == std::string::npos)
            add(word);
        else if (!named) {
            add(own);
            named = true;
        }
    }
    if (!named)
        add(own);
    return out;
}

}} // namespace Slic3r::Onslicer
