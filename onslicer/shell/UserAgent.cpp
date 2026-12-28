#include "UserAgent.hpp"

#include <algorithm>
#include <sstream>

namespace Slic3r { namespace Onslicer {

std::string own_user_agent(const std::string &upstream, const std::string &own)
{
    // It is there already. The rest decides, because a short name can be a part of another word.
    if (const size_t at = upstream.find(own); at != std::string::npos &&
        (upstream.substr(0, at) + " " + upstream.substr(at + own.size())).find("BBL-") == std::string::npos)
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

std::string client_text(const std::string &chosen, const std::string &fallback)
{
    const size_t first = chosen.find_first_not_of(' ');
    if (first == std::string::npos)
        return fallback;
    const std::string text = chosen.substr(first, chosen.find_last_not_of(' ') - first + 1);
    const bool        good = text.size() <= MaxClientText && std::all_of(text.begin(), text.end(), [](char c) { return c >= ' ' && c <= '~'; });
    return good ? text : fallback;
}

std::map<std::string, std::string> with_client_name(std::map<std::string, std::string> headers, const std::string &name)
{
    headers["X-BBL-Client-Name"] = name;
    return headers;
}

}} // namespace Slic3r::Onslicer
