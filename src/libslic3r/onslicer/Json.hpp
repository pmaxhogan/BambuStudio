#ifndef slic3r_onslicer_Json_hpp_
#define slic3r_onslicer_Json_hpp_

// Reads JSON that comes from a project. The project may be somebody else's, so nothing in it may crash the program:
// nlohmann copies, compares and writes a value by calling itself for each level, and enough levels use up the stack.
// The information about a new release and the settings file of the fork are read this way, too.

#include <nlohmann/json.hpp>

#include <string>

namespace Slic3r { namespace Recut {

constexpr int    MaxJsonDepth = 64;               // our own texts have less than 10
constexpr size_t MaxJsonBytes = 16 * 1024 * 1024; // a cut takes about 2 KB

// Discarded, see is_discarded() and is_object(), for a text that is no JSON, too deep or too long. Never throws for it.
template<class Json = nlohmann::json> Json parse_json(const std::string &text)
{
    if (text.size() > MaxJsonBytes)
        return Json(Json::value_t::discarded);
    int  depth  = 0;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\')
                ++i;
            else if (c == '"')
                quoted = false;
        } else if (c == '"')
            quoted = true;
        else if (((c == ']' || c == '}') && --depth < 0) || ((c == '[' || c == '{') && ++depth > MaxJsonDepth))
            return Json(Json::value_t::discarded); // also one that closes more than it opened
    }
    return Json::parse(text, nullptr, false);
}

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_Json_hpp_
