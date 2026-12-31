#include "Names.hpp"

#include <algorithm>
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
    const std::string renamed = ::Onslicer::ours(line);
    const bool        found   = renamed != line;
    line                      = renamed;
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

// Which letters are in a comment or inside of a literal: code does not start there.
static std::vector<bool> not_code(const std::string &code)
{
    std::vector<bool> out(code.size(), false);
    const auto        mark = [&](size_t from, size_t to) {
        for (size_t i = from; i < std::min(to, code.size()); ++i)
            out[i] = true;
    };
    for (size_t at = 0; at < code.size();) {
        size_t end = at + 1;
        if (code.compare(at, 2, "//") == 0) {
            end = std::min(code.find('\n', at), code.size());
            mark(at, end);
        } else if (code.compare(at, 2, "/*") == 0) {
            const size_t close = code.find("*/", at + 2);
            end                = close == std::string::npos ? code.size() : close + 2;
            mark(at, end);
        } else if (code.compare(at, 2, "R\"") == 0 && code.find('(', at) != std::string::npos) {
            const std::string last  = ")" + code.substr(at + 2, code.find('(', at) - at - 2) + "\"";
            const size_t      close = code.find(last, at + 2);
            end                     = close == std::string::npos ? code.size() : close + last.size();
            mark(at + 1, end);
        } else if (code[at] == '"' || (code[at] == '\'' && (at == 0 || !std::isalnum(static_cast<unsigned char>(code[at - 1]))))) {
            while (end < code.size() && code[end] != code[at] && code[end] != '\n')
                end += code[end] == '\\' ? 2 : 1;
            ++end;
            mark(at + 1, end);
        }
        at = end;
    }
    return out;
}

std::string wrap_texts(const std::string &code, const std::vector<std::string> &entries)
{
    const std::string before = "::Onslicer::ours(";
    std::string       out    = code;
    for (const std::string &line : entries) {
        const size_t space = line.find(' ');
        if (space == 0 || space == std::string::npos || line.find_first_not_of("0123456789") != space)
            throw std::runtime_error("no number in front: " + line);
        const size_t      count = std::stoul(line.substr(0, space));
        std::string       entry    = line.substr(space + 1);
        const bool        assigned = entry.rfind("= \"", 0) == 0;
        if (assigned)
            entry.erase(0, 2);
        const bool        text = !assigned && !entry.empty() && entry.front() == '"';
        std::vector<bool> skip  = not_code(out);
        size_t            found = 0;
        for (size_t at = out.find(entry); at != std::string::npos; at = out.find(entry, at)) {
            if (skip[at]) {
                at += entry.size();
                continue;
            }
            size_t begin = at, end = at + entry.size();
            if (assigned) {
                size_t sign = at;
                while (sign > 0 && std::isspace(static_cast<unsigned char>(out[sign - 1])))
                    --sign;
                if (sign == 0 || out[sign - 1] != '=') {
                    at += entry.size();
                    continue;
                }
            }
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
            skip = not_code(out);
        }
        if (found != count)
            throw std::runtime_error("there " + std::to_string(found) + " times, not " + std::to_string(count) + ": " + entry);
    }
    return out;
}

}} // namespace Onslicer::Theme
