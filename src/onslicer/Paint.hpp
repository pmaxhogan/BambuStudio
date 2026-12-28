#ifndef ONSLICER_PAINT_HPP
#define ONSLICER_PAINT_HPP

#include "Geometry.hpp"

namespace Slic3r { class ModelVolume; }

namespace Onslicer {

// Whether the paint is split too deeply to work with it, see PaintLimits.hpp. The error names the part.
bool              is_paint_too_deep(const Slic3r::ModelVolume &volume);
[[noreturn]] void refuse_deep_paint(const std::string &part);

// The content of <mesh> for a new mesh that takes over the paint of the old one: every point of the new surface
// gets the paint of the nearest point of the old surface. new = old + shift.
std::string mesh_to_xml_with_paint(const indexed_triangle_set &its, const Mesh &old, const std::vector<std::vector<std::string>> &old_paint, const Slic3r::Vec3d &shift,
                                   const std::string &part);

// The same for a mesh that has its paint already.
std::string mesh_to_xml_with_paint(const Slic3r::ModelVolume &volume, bool with_paint = true);

// The paint of each triangle, in the order of PaintLayers.
extern const char *const PaintLayers[4];
std::vector<std::vector<std::string>> read_paint(std::string_view mesh_content);

} // namespace Onslicer

#endif
