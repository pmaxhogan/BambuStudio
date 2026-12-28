#include "Paint.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/onslicer/PaintLimits.hpp"

using namespace Slic3r;

namespace Onslicer {

const char *const PaintLayers[4] = { "paint_supports", "paint_seam", "paint_color", "paint_fuzzy_skin" };

bool is_paint_too_deep(const ModelVolume &volume) { return !Recut::is_paint_within_limits(volume); }

void refuse_deep_paint(const std::string &part) { throw Error("the paint of " + part + " is split too deeply; remove it in the project, or update with --set paint=drop"); }

std::string mesh_to_xml_with_paint(const indexed_triangle_set &its, const Mesh &old, const std::vector<std::vector<std::string>> &old_paint, const Vec3d &shift, const std::string &part)
{
    // Both meshes have to be in the same frame for this.
    indexed_triangle_set moved = to_its(old);
    for (stl_vertex &v : moved.vertices)
        v += shift.cast<float>();
    Model        model;
    ModelVolume *volume = model.add_object()->add_volume(TriangleMesh(moved), false);
    auto         layers = [volume] { return std::array<FacetsAnnotation *, 4>{ &volume->supported_facets, &volume->seam_facets, &volume->mmu_segmentation_facets, &volume->fuzzy_skin_facets }; };
    for (size_t layer = 0; layer < 4; ++layer) {
        layers()[layer]->reserve(int(old_paint.size()));
        for (size_t i = 0; i < old_paint.size(); ++i)
            if (!old_paint[i].empty() && !old_paint[i][layer].empty())
                layers()[layer]->set_triangle_from_string(int(i), old_paint[i][layer]);
        layers()[layer]->shrink_to_fit();
    }
    if (is_paint_too_deep(*volume))
        refuse_deep_paint(part);
    if (!volume->set_mesh_keep_paint(TriangleMesh(its)))
        throw Error("cannot move the paint to the new mesh");

    return mesh_to_xml_with_paint(*volume);
}

std::string mesh_to_xml_with_paint(const ModelVolume &volume, bool with_paint)
{
    const indexed_triangle_set &its = volume.mesh().its;
    std::string                 text = mesh_to_xml(its), out;
    if (!with_paint)
        return text;
    const std::array<const FacetsAnnotation *, 4> layers{ &volume.supported_facets, &volume.seam_facets, &volume.mmu_segmentation_facets, &volume.fuzzy_skin_facets };
    const size_t begin = text.find("<triangles>");
    out.reserve(text.size());
    out.append(text, 0, begin);
    size_t at = begin;
    for (size_t i = 0; i < its.indices.size(); ++i) {
        const size_t end = text.find("/>", at);
        out.append(text, at, end - at);
        for (size_t layer = 0; layer < 4; ++layer)
            if (const std::string paint = layers[layer]->get_triangle_as_string(int(i)); !paint.empty())
                out += " " + std::string(PaintLayers[layer]) + "=\"" + paint + "\"";
        out += "/>";
        at = end + 2;
    }
    out.append(text, at, std::string::npos);
    return out;
}

std::vector<std::vector<std::string>> read_paint(std::string_view content)
{
    std::vector<std::vector<std::string>> out;
    size_t                                at = content.find("<triangles");
    while (at != std::string_view::npos && (at = content.find("<triangle ", at)) != std::string_view::npos) {
        const size_t           end = content.find('>', at);
        const std::string_view row = content.substr(at, end - at);
        out.emplace_back();
        for (size_t layer = 0; layer < 4; ++layer) {
            const std::string key = std::string(" ") + PaintLayers[layer] + "=\"";
            if (const size_t begin = row.find(key); begin != std::string_view::npos) {
                out.back().resize(4);
                const size_t value = begin + key.size();
                out.back()[layer]  = std::string(row.substr(value, row.find('"', value) - value));
            }
        }
        at = end;
    }
    return out;
}

} // namespace Onslicer
