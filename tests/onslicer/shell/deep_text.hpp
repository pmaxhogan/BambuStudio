#ifndef ONSLICER_DEEP_TEXT_HPP
#define ONSLICER_DEEP_TEXT_HPP

#include <string>

// A list in a list in a list... Enough levels to use up the stack of a program that copies the value.
inline std::string deep_list(size_t levels = 200000) { return std::string(levels, '[') + std::string(levels, ']'); }

#endif
