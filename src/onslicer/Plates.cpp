#include "Plates.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>

using namespace Slic3r;

namespace Onslicer {

static std::vector<Vec2d> read_points(const Json &settings, const char *key)
{
    std::vector<Vec2d> out;
    const auto         value = settings.find(key);
    if (value == settings.end() || !value->is_array())
        return out;
    for (const Json &item : *value)
        if (item.is_string()) {
            const std::string text = item.get<std::string>(); // "256x0"
            if (const size_t x = text.find('x'); x != std::string::npos)
                out.emplace_back(std::atof(text.substr(0, x).c_str()), std::atof(text.substr(x + 1).c_str()));
        }
    return out;
}

std::optional<PlateGrid> read_plate_grid(const std::string &project_settings, int plates)
{
    const Json settings = Json::parse(project_settings, nullptr, false);
    if (!settings.is_object())
        return {};
    const std::vector<Vec2d> area = read_points(settings, "printable_area");
    if (area.size() < 3)
        return {};
    BoundingBoxf box;
    for (const Vec2d &p : area)
        box.merge(p);
    PlateGrid out;
    out.min   = box.min;
    out.size  = box.size();
    out.count = std::max(plates, 1);
    if (const auto height = settings.find("printable_height"); height != settings.end() && height->is_string())
        out.height = std::atof(height->get<std::string>().c_str());
    // Several areas follow each other, four points each.
    const std::vector<Vec2d> excluded = read_points(settings, "bed_exclude_area");
    for (size_t i = 0; i + 4 <= excluded.size(); i += 4) {
        BoundingBoxf area_box;
        for (size_t k = i; k < i + 4; ++k)
            area_box.merge(excluded[k]);
        if (area_box.size().x() > 0. && area_box.size().y() > 0.)
            out.excluded.push_back(area_box);
    }
    return out;
}

Vec2d PlateGrid::origin(int index) const
{
    const int columns = int(std::ceil(std::sqrt(double(count)) - 1e-6));
    return { double(index % columns) * size.x() * 1.2, -double(index / columns) * size.y() * 1.2 };
}

bool PlateGrid::contains(int index, const BoundingBoxf3 &box) const
{
    const Vec2d low = origin(index) + min, high = low + size;
    return box.min.x() >= low.x() - 1e-3 && box.min.y() >= low.y() - 1e-3 && box.max.x() <= high.x() + 1e-3 && box.max.y() <= high.y() + 1e-3 &&
           (height <= 0. || box.max.z() <= height + 1e-3);
}

Vec2d PlateGrid::origin_of_loose() const
{
    const int columns = int(std::ceil(std::sqrt(double(count)) - 1e-6));
    if (count < columns * columns)
        return origin(count);
    // The grid is full: at the right end of the first row, where the next column would be.
    PlateGrid larger = *this;
    larger.count     = (columns + 1) * (columns + 1);
    return larger.origin(count + columns - 1);
}

std::vector<Place> place_on_plates(const std::vector<Vec3d> &sizes, const PlateGrid &grid, std::vector<std::vector<BoundingBoxf>> occupied, double spacing)
{
    std::vector<Place>  out(sizes.size());
    std::vector<size_t> order(sizes.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&sizes](size_t a, size_t b) { return sizes[a].y() > sizes[b].y(); });
    const Vec2d low = grid.min + Vec2d(spacing, spacing), high = grid.min + grid.size - Vec2d(spacing, spacing);

    // The lowest free place, and there the one that is farthest to the left. Each is beside something or at the edge.
    const auto put = [&](const std::vector<BoundingBoxf> &boxes, const Vec3d &size) -> std::optional<Vec2d> {
        std::set<double> xs{ low.x() }, ys{ low.y() };
        const auto       add = [&](const BoundingBoxf &box, double gap) {
            xs.insert(box.max.x() + gap);
            ys.insert(box.max.y() + gap);
        };
        for (const BoundingBoxf &box : boxes)
            add(box, spacing);
        for (const BoundingBoxf &box : grid.excluded)
            add(box, spacing);
        const auto free = [&](double x, double y, const BoundingBoxf &box, double gap) {
            return x >= box.max.x() + gap - 1e-6 || x + size.x() <= box.min.x() - gap + 1e-6 || y >= box.max.y() + gap - 1e-6 || y + size.y() <= box.min.y() - gap + 1e-6;
        };
        for (const double y : ys)
            for (const double x : xs)
                if (x >= low.x() && y >= low.y() && x + size.x() <= high.x() + 1e-6 && y + size.y() <= high.y() + 1e-6 &&
                    std::all_of(boxes.begin(), boxes.end(), [&](const BoundingBoxf &box) { return free(x, y, box, spacing); }) &&
                    std::all_of(grid.excluded.begin(), grid.excluded.end(), [&](const BoundingBoxf &box) { return free(x, y, box, 0.); }))
                    return Vec2d(x, y);
        return {};
    };
    for (const size_t i : order) {
        const Vec3d &size = sizes[i];
        if ((grid.height > 0. && size.z() > grid.height) || !put({}, size))
            continue;
        for (size_t p = 0; out[i].plate < 0; ++p) {
            if (p == occupied.size())
                occupied.emplace_back();
            if (const std::optional<Vec2d> corner = put(occupied[p], size)) {
                out[i] = { int(p), *corner };
                occupied[p].emplace_back(*corner, Vec2d(*corner + size.head<2>()));
            }
        }
    }
    if (occupied.size() > PlateGrid::MaxCount)
        throw Error("this needs more plates than the app allows");
    return out;
}

} // namespace Onslicer
