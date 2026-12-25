#ifndef slic3r_onslicer_GCodeName_hpp_
#define slic3r_onslicer_GCodeName_hpp_

#include <string>

namespace Onslicer {

// An object name as it is written to G-code: one token on one line. Each control character, and each line or paragraph
// separator of Unicode (U+2028, U+2029), becomes an underscore. All other bytes stay as they are.
inline std::string gcode_name(const std::string &name)
{
    std::string out;
    out.reserve(name.size());
    for (size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (c < 0x20 || c == 0x7f)
            out += '_';
        else if (name.compare(i, 3, "\xE2\x80\xA8") == 0 || name.compare(i, 3, "\xE2\x80\xA9") == 0) {
            out += '_';
            i += 2;
        } else
            out += name[i];
    }
    return out;
}

} // namespace Onslicer

#endif // slic3r_onslicer_GCodeName_hpp_
