#include "Names.hpp"

#include <sstream>
#include <stdexcept>

namespace Onslicer { namespace Theme {

static const char *const OUR_NAME = "Onslicer";
// Upstream's name, and how the translations that change it write it.
static const char *const THEIR_NAMES[] = { "Bambu Studio", "Studio Bambu", "Bambu St\xC3\xBA" "di\xC3\xB3", "Bambu St\xC3\xBC" "dyo" };

std::vector<std::string> keys_of(const std::string &names_file, const std::string &path)
{
    std::istringstream       in(names_file);
    std::vector<std::string> out;
    std::string              line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind(path + ": ", 0) == 0)
            out.push_back(line.substr(path.size() + 2));
    }
    return out;
}

static bool rename_line(std::string &line)
{
    bool found = false;
    for (const std::string name : THEIR_NAMES)
        for (size_t at = line.find(name); at != std::string::npos; at = line.find(name, at)) {
            line.replace(at, name.size(), OUR_NAME);
            found = true;
        }
    return found;
}

std::string rename_keys(const std::string &text, const std::vector<std::string> &keys)
{
    std::string out = text;
    for (const std::string &key : keys) {
        const std::string start = "\"" + key + "\":";
        bool              found = false;
        std::string       next;
        for (size_t begin = 0; begin < out.size();) {
            const size_t end  = out.find('\n', begin);
            std::string  line = out.substr(begin, end == std::string::npos ? std::string::npos : end + 1 - begin);
            begin += line.size();
            const size_t first = line.find_first_not_of(" \t");
            if (first != std::string::npos && line.compare(first, start.size(), start) == 0)
                found = rename_line(line) || found;
            next += line;
        }
        if (!found)
            throw std::runtime_error("no line of the key " + key + " has upstream's name any more");
        out = std::move(next);
    }
    return out;
}

}} // namespace Onslicer::Theme
