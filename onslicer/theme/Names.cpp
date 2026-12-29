#include "Names.hpp"

#include <cctype>
#include <sstream>
#include <stdexcept>

namespace Onslicer { namespace Theme {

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

// Behind the closing bracket of a call whose arguments are only text: literals, spaces and comments. 0: it is not such a call.
static size_t end_of_call(const std::string &code, size_t at)
{
    while (at < code.size()) {
        if (code[at] == ')')
            return at + 1;
        if (std::isspace(static_cast<unsigned char>(code[at])))
            ++at;
        else if (code.compare(at, 2, "//") == 0)
            at = code.find('\n', at);
        else if (code[at] == '"') {
            for (++at; at < code.size() && code[at] != '"'; ++at)
                if (code[at] == '\\')
                    ++at;
            ++at;
        } else
            return 0;
    }
    return 0;
}

std::string wrap_texts(const std::string &code, const std::vector<std::string> &entries)
{
    const std::string before = "::Onslicer::ours(";
    std::string       out    = code;
    for (const std::string &entry : entries) {
        const bool text  = !entry.empty() && entry.front() == '"';
        size_t     found = 0;
        for (size_t at = out.find(entry); at != std::string::npos; at = out.find(entry, at)) {
            size_t begin = at, end = at + entry.size();
            if (text) {
                // Back to "_L(" or "_u8L(".
                size_t open = at;
                while (open > 0 && std::isspace(static_cast<unsigned char>(out[open - 1])))
                    --open;
                begin = std::string::npos;
                for (const std::string call : { "_L(", "_u8L(" })
                    if (open >= call.size() && out.compare(open - call.size(), call.size(), call) == 0)
                        begin = open - call.size();
                end = begin == std::string::npos ? 0 : end_of_call(out, at);
                if (end == 0) {
                    at += entry.size();
                    continue;
                }
            }
            out.insert(end, ")");
            out.insert(begin, before);
            at = end + before.size() + 1;
            ++found;
        }
        if (found == 0)
            throw std::runtime_error("this is no longer there: " + entry);
    }
    return out;
}

}} // namespace Onslicer::Theme
