#ifndef slic3r_onslicer_PaintLimits_hpp_
#define slic3r_onslicer_PaintLimits_hpp_

// How deep the triangles of a mesh are split by their paint. A project can come from anybody.

#include "libslic3r/Model.hpp"

#include <utility>
#include <vector>

namespace Slic3r { namespace Recut {

constexpr size_t MaxPaintDepth = 64; // real projects have up to 11

// The paint is that of FacetsAnnotation::get_data().
inline bool is_paint_within_limits(const std::pair<std::vector<std::pair<int, int>>, std::vector<bool>> &paint)
{
    const std::vector<bool> &bits = paint.second;
    for (const auto &[triangle, first_bit] : paint.first) {
        size_t     at   = size_t(first_bit);
        const auto next = [&bits, &at] {
            int out = 0;
            for (int i = 0; i < 4; ++i, ++at)
                if (at < bits.size() && bits[at])
                    out |= 1 << i;
            return out;
        };
        std::vector<int> open; // the parts still to come of each split triangle around this place
        do {
            const int code = next();
            if (const int sides = code & 3; sides > 0) {
                if (open.size() == MaxPaintDepth)
                    return false;
                open.push_back(sides + 1);
                continue;
            }
            if (code >> 2 == 3) // a high state goes on in the next digits
                while (next() == 15) {}
            while (!open.empty() && --open.back() == 0)
                open.pop_back();
        } while (!open.empty() && at < bits.size());
    }
    return true;
}

inline bool is_paint_within_limits(const ModelVolume &volume)
{
    for (const FacetsAnnotation *layer : { &volume.supported_facets, &volume.seam_facets, &volume.mmu_segmentation_facets, &volume.fuzzy_skin_facets })
        if (!is_paint_within_limits(layer->get_data()))
            return false;
    return true;
}

inline bool is_painted(const ModelVolume &volume)
{
    return !volume.supported_facets.empty() || !volume.seam_facets.empty() || !volume.mmu_segmentation_facets.empty() || !volume.fuzzy_skin_facets.empty();
}

}} // namespace Slic3r::Recut

#endif
