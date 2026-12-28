#include "Recolor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace Onslicer { namespace Theme {

namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool is_word(char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c & 0x80) != 0; }

Rgb    make(int r, int g, int b) { return Rgb(r) << 16 | Rgb(g) << 8 | Rgb(b); }
int    part(Rgb color, int i) { return int(color >> (16 - 8 * i) & 0xFF); }
Rgb    swapped(Rgb color) { return make(part(color, 2), part(color, 1), part(color, 0)); }
Rgb    from_hex(const std::string &digits) { return Rgb(std::strtoul(digits.c_str(), nullptr, 16)); }
size_t skip_space(const std::string &s, size_t at)
{
    while (at < s.size() && is_space(s[at]))
        ++at;
    return at;
}

struct Number
{
    size_t begin { 0 }, digits_end { 0 }, end { 0 }; // end: with a trailing f and "/ 255.0f"
    double value { 0. };
    bool   has_point { false }, by_255 { false }, is_hex { false };
};

// A plain number: 174, 0.68f, 1.f
std::optional<Number> plain_number(const std::string &s, size_t at)
{
    Number n;
    n.begin = at;
    if (at + 2 < s.size() && s[at] == '0' && (s[at + 1] == 'x' || s[at + 1] == 'X') && is_hex(s[at + 2])) { // 0xAE
        n.is_hex     = true;
        n.digits_end = at + (at + 3 < s.size() && is_hex(s[at + 3]) ? 4 : 3);
        if (n.digits_end < s.size() && is_word(s[n.digits_end]))
            return {};
        n.value = double(from_hex(s.substr(at + 2, n.digits_end - at - 2)));
        n.end   = n.digits_end;
        return n;
    }
    size_t digits = 0;
    for (; at < s.size() && (is_digit(s[at]) || (s[at] == '.' && !n.has_point)); ++at)
        (s[at] == '.' ? n.has_point = true : ++digits > 0);
    if (digits == 0 || digits > 12)
        return {};
    n.digits_end = at;
    n.value      = std::strtod(s.substr(n.begin, at - n.begin).c_str(), nullptr);
    if (n.has_point && at < s.size() && (s[at] == 'f' || s[at] == 'F'))
        ++at;
    if (at < s.size() && (is_word(s[at]) || s[at] == '.' || s[at] == '%'))
        return {};
    n.end = at;
    return n;
}

std::optional<Number> number(const std::string &s, size_t at)
{
    std::optional<Number> n = plain_number(s, at);
    if (!n)
        return {};
    size_t next = skip_space(s, n->end);
    if (next < s.size() && s[next] == '/') {
        const std::optional<Number> by = plain_number(s, skip_space(s, next + 1));
        if (by && by->value == 255.) {
            n->by_255 = true;
            n->end    = by->end;
        }
    }
    return n;
}

struct Match
{
    Rgb                                  color { 0 };
    size_t                               end { 0 };
    std::function<std::string(Rgb color)> write;      // the same text with another color
};

std::string hex(Rgb color, const std::string &like)
{
    char text[8];
    const bool lower = std::any_of(like.begin(), like.end(), [](char c) { return c >= 'a' && c <= 'f'; });
    std::snprintf(text, sizeof(text), lower ? "%06x" : "%06X", unsigned(color));
    return text;
}

// wxColour reads a number as 0xBBGGRR, StateColor as 0xRRGGBB. Is this number for a wxColour?
bool is_wx_number(const std::string &s, size_t at)
{
    const size_t      line = at == 0 ? std::string::npos : s.rfind('\n', at - 1);
    const std::string before = s.substr(line == std::string::npos ? 0 : line + 1, at - (line == std::string::npos ? 0 : line + 1));
    static const std::regex pattern(R"((Colour|wxColor|TextForeground|TextBackground|wxPen|wxBrush|darkModeColorFor|lightModeColorFor)(\s+\w+)?\s*[({=]\s*$|wxColou?r\s*,\s*int\s*>\s*[({]\s*$)");
    return std::regex_search(before, pattern);
}

// Three numbers with commas.
std::optional<Match> bytes_at(const std::string &s, size_t at, const std::function<Rgb(const double (&)[3])> &nearest)
{
    Number n[3];
    size_t next = at;
    for (int i = 0; i < 3; ++i) {
        if (i > 0) {
            next = skip_space(s, next);
            while (next < s.size() && s[next] == '\\') // "rgba\(0\,174\,66": the name of a class
                ++next;
            if (next >= s.size() || s[next] != ',')
                return {};
            next = skip_space(s, next + 1);
        }
        const std::optional<Number> found = number(s, next);
        if (!found)
            return {};
        n[i] = *found;
        next = found->end;
    }
    // "0, 174 / 255.f, 66 / 255.f": a zero needs no division.
    const Number *divided = nullptr;
    for (const Number &x : n)
        if (x.by_255)
            divided = &x;
    for (const Number &x : n)
        if (divided != nullptr && !x.by_255 && x.value != 0.)
            return {};
    const bool by_255 = divided != nullptr;
    const bool whole  = divided != nullptr || (!n[0].has_point && !n[1].has_point && !n[2].has_point);
    Match      out;
    out.end = next;
    if (whole) {
        for (const Number &x : n)
            if (x.value > 255. || x.value != std::floor(x.value))
                return {};
        out.color = make(int(n[0].value), int(n[1].value), int(n[2].value));
    } else {
        for (const Number &x : n)
            if (x.value > 1.)
                return {};
        out.color = nearest({ n[0].value, n[1].value, n[2].value });
    }
    const Number a = n[0], b = n[1], c = n[2];
    const std::string text = s.substr(at, next - at);
    out.write = [a, b, c, text, whole, at, by_255](Rgb color) {
        std::string result;
        size_t      done = at;
        const Number all[3] = { a, b, c };
        for (int i = 0; i < 3; ++i) {
            result += text.substr(done - at, all[i].begin - done);
            char value[32];
            if (all[i].is_hex)
                std::snprintf(value, sizeof(value), "0x%s", hex(Rgb(part(color, i)), text).substr(4).c_str());
            else if (whole)
                std::snprintf(value, sizeof(value), "%d%s", part(color, i), all[i].has_point ? ".0" : "");
            else
                std::snprintf(value, sizeof(value), "%.3f", part(color, i) / 255.);
            result += value;
            done = all[i].digits_end;
            if (by_255 && !all[i].by_255) { // the zero
                result += std::string(all[i].has_point ? "" : ".0") + "f / 255.0f";
                done = all[i].end;
            }
        }
        return result + text.substr(done - at);
    };
    return out;
}

// The color that is written at this place. `nearest`: for fractions like 0.68, which are rounded.
std::optional<Match> color_at(const std::string &s, size_t at, const std::function<Rgb(const double (&)[3])> &nearest,
                              const std::function<bool(Rgb)> &is_theme)
{
    const auto digits_from = [&s](size_t i) {
        size_t end = i;
        while (end < s.size() && end < i + 9 && is_hex(s[end]))
            ++end;
        return end < s.size() && is_word(s[end]) ? size_t(0) : end - i;
    };
    // "%23" is a "#" in a picture that is part of a web page.
    const std::string sign = s[at] == '#' ? "#" : s.compare(at, 3, "%23") == 0 ? "%23" : "";
    if (!sign.empty()) {
        const size_t start = at + sign.size(), n = digits_from(start);
        if (n != 6 && n != 8)
            return {};
        const std::string text = s.substr(start, 6), rest = s.substr(start + 6, n - 6);
        return Match{ from_hex(text), start + n, [sign, text, rest](Rgb c) { return sign + hex(c, text) + rest; } };
    }
    if (at > 0 && (is_word(s[at - 1]) || s[at - 1] == '.'))
        return {};
    if (s[at] == '0' && at + 1 < s.size() && (s[at + 1] == 'x' || s[at + 1] == 'X')) {
        const size_t n = digits_from(at + 2);
        if (n != 6 && n != 8)
            return bytes_at(s, at, nearest);
        const std::string text = s.substr(at + 2, n), start = s.substr(at, 2);
        if (n == 6 && is_wx_number(s, at)) {
            // Read as a green of the theme in either order.
            const Rgb  color = from_hex(text);
            const auto write = [text, start](Rgb c) { return start + hex(swapped(c), text); };
            return Match{ is_theme(color) ? color : swapped(color), at + 8, write };
        }
        if (n == 6)
            return Match{ from_hex(text), at + 8, [text, start](Rgb c) { return start + hex(c, text); } };
        return Match{ swapped(from_hex(text.substr(2))), at + 10, [text, start](Rgb c) { return start + text.substr(0, 2) + hex(swapped(c), text); } };
    }
    if (!is_digit(s[at]) && s[at] != '.')
        return {};
    return bytes_at(s, at, nearest);
}

bool is_kept(const std::string &line, const std::vector<Place> &keep)
{
    return std::any_of(keep.begin(), keep.end(), [&line](const Place &k) { return k.text == "*" || (k.whole_line && line.find(k.text) != std::string::npos); });
}

// The places in `line` that are decided on their own: where each begins, and which one it is.
std::map<size_t, const Place *> own_places(const std::string &line, const std::vector<Place> &keep)
{
    std::map<size_t, const Place *> out;
    for (const Place &k : keep)
        if (!k.whole_line)
            for (size_t at = line.find(k.text); at != std::string::npos; at = line.find(k.text, at + k.text.size()))
                out.emplace(at, &k);
    return out;
}

// Calls `visit` for each color. It returns the color to write instead, or nothing.
std::string walk(const std::string &s, const std::vector<Place> &keep, const std::function<Rgb(const double (&)[3])> &nearest,
                 const std::function<bool(Rgb)> &is_theme, const std::function<std::optional<Rgb>(Rgb, size_t line)> &visit)
{
    std::string out;
    out.reserve(s.size() + s.size() / 64);
    size_t line = 0, line_begin = 0, line_end = 0;
    bool   kept = false;
    std::map<size_t, const Place *> own;
    for (size_t at = 0; at < s.size();) {
        if (at >= line_end) {
            ++line;
            const size_t end = s.find('\n', at);
            line_end         = end == std::string::npos ? s.size() : end + 1;
            line_begin       = at;
            const std::string whole = s.substr(at, line_end - at);
            kept             = is_kept(whole, keep);
            own              = own_places(whole, keep);
        }
        if (kept) {
            out.append(s, at, line_end - at);
            at = line_end;
            continue;
        }
        if (const auto place = own.find(at - line_begin); place != own.end()) {
            const std::string &text = place->second->text;
            const auto         color = place->second->color;
            out += color ? walk(text, {}, nearest, is_theme, [&color](Rgb, size_t) { return color; }) : text;
            at += text.size();
            continue;
        }
        const char c = s[at];
        if (c == '#' || c == '%' || c == '.' || is_digit(c))
            if (const std::optional<Match> found = color_at(s, at, nearest, is_theme))
                if (const std::optional<Rgb> color = visit(found->color, line)) {
                    out += found->write(*color);
                    // The color may go on over the next lines.
                    for (size_t end = s.find('\n', at); end != std::string::npos && end < found->end; end = s.find('\n', end + 1)) {
                        ++line;
                        const size_t next = s.find('\n', end + 1);
                        line_end          = next == std::string::npos ? s.size() : next + 1;
                    }
                    at = found->end;
                    continue;
                }
        out += c;
        ++at;
    }
    return out;
}

Rgb rounded(const double (&v)[3]) { return make(int(std::lround(v[0] * 255)), int(std::lround(v[1] * 255)), int(std::lround(v[2] * 255))); }

std::string trimmed(const std::string &s)
{
    size_t begin = 0, end = s.size();
    while (begin < end && is_space(s[begin]))
        ++begin;
    while (end > begin && is_space(s[end - 1]))
        --end;
    return s.substr(begin, end - begin);
}

std::optional<Rgb> literal(const std::string &s)
{
    if (s.size() != 7 || s[0] != '#' || !std::all_of(s.begin() + 1, s.end(), is_hex))
        return {};
    return from_hex(s.substr(1));
}

} // namespace

std::string to_text(Rgb color) { return "#" + hex(color, ""); }

bool is_green(Rgb color)
{
    const double r = part(color, 0), g = part(color, 1), b = part(color, 2);
    const double low = std::min(r, b), delta = g - low;
    if (g <= r || g <= b || delta < 12. || g < 40.) // nobody sees that these are green
        return false;
    const double hue = 120. + 60. * (b - r) / delta;
    return hue > 74. && hue < 180.;
}

double contrast(Rgb a, Rgb b)
{
    const auto light = [](Rgb color) {
        double sum = 0.;
        for (int i = 0; i < 3; ++i) {
            const double c = part(color, i) / 255.;
            sum += (i == 0 ? 0.2126 : i == 1 ? 0.7152 : 0.0722) * (c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
        }
        return sum;
    };
    const double x = light(a), y = light(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

Table read_table(const std::string &text)
{
    Table                      out;
    std::map<std::string, Rgb> names;
    std::istringstream         in(text);
    std::string                line;
    for (int number = 1; std::getline(in, line); ++number) {
        const auto fail = [number](const std::string &why) { throw std::runtime_error("line " + std::to_string(number) + ": " + why); };
        line = trimmed(line);
        const size_t equals = line.find('=');
        if (line.empty() || line == "#" || line.rfind("# ", 0) == 0)
            continue; // a comment
        if (equals == std::string::npos)
            fail("no =");
        const std::string name = trimmed(line.substr(0, equals));
        std::istringstream words(line.substr(equals + 1));
        std::string        base, percent, in_word, ground, more;
        words >> base >> percent >> in_word >> ground >> more;
        Rgb color = 0;
        if (base == "keep" && percent.empty() && literal(name))
            color = *literal(name);
        else if (const auto known = names.find(base); known != names.end())
            color = known->second;
        else if (const std::optional<Rgb> given = literal(base))
            color = *given;
        else
            fail("unknown color " + base);
        if (!percent.empty()) {
            char *     end  = nullptr;
            const double share = std::strtod(percent.c_str(), &end) / 100.;
            const std::optional<Rgb> under = literal(ground);
            if (std::string(end) != "%" || share < 0. || share > 1. || in_word != "in" || !under || !more.empty())
                fail("expected \"<color> 80% in #FFFFFF\"");
            int mixed[3];
            for (int i = 0; i < 3; ++i)
                mixed[i] = int(std::lround(part(color, i) * share + part(*under, i) * (1. - share)));
            color = make(mixed[0], mixed[1], mixed[2]);
        }
        if (const std::optional<Rgb> green = literal(name)) {
            if (!out.colors.emplace(*green, color).second)
                fail(name + " is there twice");
        } else if (name.empty() || !std::all_of(name.begin(), name.end(), is_word) || !names.emplace(name, color).second)
            fail("not a color, or there twice: " + name);
    }
    if (names.count("main") == 0)
        throw std::runtime_error("no line with the main color");
    out.main  = names["main"];
    out.names = names;
    return out;
}

std::string recolor(const std::string &text, const Table &table, const std::vector<Place> &keep)
{
    const auto nearest = [&table](const double (&v)[3]) {
        double best = 0.0036; // 0.68 for 174 / 255
        Rgb    out  = rounded(v);
        for (const auto &[green, color] : table.colors) {
            double off = 0.;
            for (int i = 0; i < 3; ++i)
                off = std::max(off, std::abs(part(green, i) / 255. - v[i]));
            if (off < best) {
                best = off;
                out  = green;
            }
        }
        return out;
    };
    return walk(text, keep, nearest, [&table](Rgb color) { return table.colors.count(color) > 0; }, [&table](Rgb color, size_t) -> std::optional<Rgb> {
        const auto found = table.colors.find(color);
        return found == table.colors.end() || found->second == color ? std::nullopt : std::optional<Rgb>(found->second);
    });
}

std::string source_copy(const std::string &text, const std::string &path, const Table &table, const std::vector<Place> &keep)
{
    const std::string mark  = "\xEF\xBB\xBF";
    const size_t      start = text.compare(0, mark.size(), mark) == 0 ? mark.size() : 0;
    return text.substr(0, start) + "#line 1 \"" + path + "\"\n" + recolor(text.substr(start), table, keep);
}

std::string names_header(const Table &table)
{
    std::string out = "// Made by onslicer_recolor from onslicer/theme/colors.txt.\n#pragma once\n";
    for (const auto &[green, color] : table.colors) {
        if (green == color)
            continue;
        const std::string name = hex(green, "");
        out += "#define ONSLICER_" + name + " " + std::to_string(part(color, 0)) + ", " + std::to_string(part(color, 1)) + ", " + std::to_string(part(color, 2)) + "\n";
        out += "#define ONSLICER_ABGR_" + name + " 0xFF" + hex(swapped(color), "") + "\n";
    }
    return out;
}

std::vector<Found> unknown_greens(const std::string &text, const Table &table, const std::vector<Place> &keep)
{
    const auto is_theme = [&table](Rgb color) {
        const auto found = table.colors.find(color);
        return found != table.colors.end() && found->second != color;
    };
    const std::string  after    = recolor(text, table, keep);
    std::vector<Found> out;
    // A number is only a color if its line says so. #RRGGBB always is one.
    static const std::regex about_color(R"(colou?r|_col|Col_|rgb|ImVec4|IM_COL|foreground|background|wxPen|wxBrush)", std::regex::icase);
    static const std::regex comment(R"(^\s*//)");
    std::vector<size_t>     starts { 0 };
    for (size_t end = after.find('\n'); end != std::string::npos; end = after.find('\n', end + 1))
        starts.push_back(end + 1);
    walk(after, keep, rounded, is_theme, [&](Rgb color, size_t line) -> std::optional<Rgb> {
        const auto decided = table.colors.find(color);
        if (is_green(color) && (decided == table.colors.end() || decided->second != color)) {
            const std::string text = after.substr(starts[line - 1], line < starts.size() ? starts[line] - starts[line - 1] : std::string::npos);
            if (!std::regex_search(text, comment) && (text.find(to_text(color)) != std::string::npos || text.find("#" + hex(color, "a")) != std::string::npos || std::regex_search(text, about_color)))
                out.push_back({ color, line });
        }
        return color; // goes on behind these numbers; nobody looks at the text that comes out
    });

    // A green of the theme that is still there is written in a form that color_at does not know: as three numbers in a
    // row, or as six digits.
    static const std::regex token(R"(0[xX][0-9a-fA-F]{1,2}(?![0-9a-zA-Z_])|[0-9]+(?![0-9a-zA-Z_.])|[0-9]+(?=[uUlL]+(?![0-9a-zA-Z_])))");
    std::istringstream      in(after);
    std::string             line;
    for (size_t number = 1; std::getline(in, line); ++number) {
        for (const auto &[at, place] : own_places(line, keep))
            line.replace(at, place->text.size(), place->text.size(), ' ');
        if (is_kept(line, keep) || std::any_of(out.begin(), out.end(), [number](const Found &f) { return f.line == number; }))
            continue;
        std::optional<Rgb> color;
        for (size_t at = 0; at + 6 <= line.size() && !color; ++at)
            if (is_hex(line[at]) && (at == 0 || !is_word(line[at - 1]))) {
                size_t end = at;
                while (end < line.size() && is_word(line[end]))
                    ++end;
                if (end - at == 6 && std::all_of(line.begin() + at, line.begin() + end, is_hex) && is_theme(from_hex(line.substr(at, 6))))
                    color = from_hex(line.substr(at, 6));
                at = std::max(at, end == at ? at : end - 1);
            }
        int  last[3] = { -1, -1, -1 };
        // Long lines are drawings and packed scripts, whose numbers are no colors.
        for (std::sregex_iterator it(line.begin(), line.end(), token), none; it != none && !color && line.size() < 1000; ++it) {
            const size_t      begin = size_t(it->position());
            const std::string value = it->str();
            if (begin > 0 && (is_word(line[begin - 1]) || line[begin - 1] == '.'))
                continue;
            last[0] = last[1];
            last[1] = last[2];
            last[2] = value.size() > 6 ? -1 : int(std::strtol(value.c_str(), nullptr, value.size() > 1 && (value[1] == 'x' || value[1] == 'X') ? 16 : 10));
            if (last[0] >= 0 && last[0] < 256 && last[1] >= 0 && last[1] < 256 && last[2] >= 0 && last[2] < 256 && is_theme(make(last[0], last[1], last[2])))
                color = make(last[0], last[1], last[2]);
        }
        if (color)
            out.push_back({ *color, number });
    }
    std::stable_sort(out.begin(), out.end(), [](const Found &a, const Found &b) { return a.line < b.line; });
    return out;
}

Place::Place(std::string text_, std::optional<Rgb> color_) : text(std::move(text_)), whole_line(true), color(color_)
{
    walk(text, {}, rounded, [](Rgb) { return false; }, [this](Rgb, size_t) -> std::optional<Rgb> {
        whole_line = false;
        return {};
    });
}

std::vector<Place> places(const std::string &keep_file, const std::string &path, const Table &table)
{
    std::vector<Place> out;
    std::istringstream in(keep_file);
    std::string        line;
    while (std::getline(in, line)) {
        line = trimmed(line);
        if (line.rfind(path + ":", 0) != 0)
            continue;
        const std::string text  = trimmed(line.substr(path.size() + 1));
        const size_t      arrow = text.rfind(" => ");
        if (arrow == std::string::npos) {
            out.emplace_back(text);
            continue;
        }
        const auto shade = table.names.find(trimmed(text.substr(arrow + 4)));
        if (shade == table.names.end())
            throw std::runtime_error("keep.txt: no shade has this name: " + line);
        out.emplace_back(trimmed(text.substr(0, arrow)), shade->second);
        if (out.back().whole_line)
            throw std::runtime_error("keep.txt: there is no color before the =>: " + line);
    }
    return out;
}

}} // namespace Onslicer::Theme
