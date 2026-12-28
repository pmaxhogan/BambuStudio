#ifndef slic3r_onslicer_GCodeName_hpp_
#define slic3r_onslicer_GCodeName_hpp_

#include "libslic3r/Config.hpp"

#include <initializer_list>
#include <string>
#include <vector>

namespace Onslicer {

// A name as it is written to G-code: on one line. Each control character, and each line or paragraph separator of Unicode
// (U+0085, U+2028, U+2029), becomes an underscore. All other bytes stay as they are.
inline std::string on_one_line(const std::string &name)
{
    std::string out;
    out.reserve(name.size());
    for (size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (c < 0x20 || c == 0x7f)
            out += '_';
        else if (name.compare(i, 2, "\xC2\x85") == 0) {
            out += '_';
            i += 1;
        } else if (name.compare(i, 3, "\xE2\x80\xA8") == 0 || name.compare(i, 3, "\xE2\x80\xA9") == 0) {
            out += '_';
            i += 2;
        } else
            out += name[i];
    }
    return out;
}

// An object name where G-code has it as a value: also without the characters that start a comment, quote or escape, and at
// most 200 bytes long, because it is written several times for each layer. A character of UTF-8 is never cut in two.
inline std::string gcode_name(const std::string &name)
{
    // Only the first 201 bytes of the clean name matter below, and on_one_line() makes one byte of at most three. So more than
    // 3 * 201 bytes of a long name are never read.
    std::string out = on_one_line(name.substr(0, 603));
    if (size_t end = 200; out.size() > end) {
        for (int i = 0; i < 3 && (static_cast<unsigned char>(out[end]) & 0xC0) == 0x80; ++i) --end;
        out.resize(end);
    }
    for (char &c : out)
        if (c == ';' || c == '#' || c == '"' || c == '\'' || c == '\\')
            c = '_';
    return out;
}

// on_one_line() for the names that custom G-code can use as placeholders.
template<class Config> void put_on_one_line(Config &config, std::initializer_list<const char *> keys)
{
    for (const char *key : keys)
        if (config.has(key))
            config.opt_string(key) = on_one_line(config.opt_string(key));
}

// The same for settings that are lists of texts. The parser finds its own values before the ones of all settings, so these
// stay as they are.
template<class Parser> void put_lists_on_one_line(Parser &parser, std::initializer_list<const char *> keys)
{
    for (const char *key : keys) {
        const Slic3r::ConfigOption *option = parser.option(key);
        if (!option && parser.external_config()) option = parser.external_config()->option(key);
        const auto *list = dynamic_cast<const Slic3r::ConfigOptionStrings *>(option);
        if (!list) continue;
        std::vector<std::string> values = list->values;
        for (std::string &value : values) value = on_one_line(value);
        parser.set(key, values);
    }
}

} // namespace Onslicer

#endif // slic3r_onslicer_GCodeName_hpp_
