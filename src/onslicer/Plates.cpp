#include "Plates.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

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

std::vector<Place> place_in_rows(const std::vector<Vec3d> &sizes, const PlateGrid &grid, double spacing)
{
    struct Row
    {
        double y, depth, x;
    };
    struct Used
    {
        std::vector<Row> rows;
        double           y;
    };
    std::vector<Place>  out(sizes.size());
    std::vector<Used>   plates;
    std::vector<size_t> order(sizes.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&sizes](size_t a, size_t b) { return sizes[a].y() > sizes[b].y(); });
    const Vec2d low = grid.min + Vec2d(spacing, spacing), high = grid.min + grid.size - Vec2d(spacing, spacing);

    // Moves x to the right until the box is clear of the excluded areas.
    auto free_x = [&](double x, double y, const Vec3d &size) {
        for (bool again = true; again;) {
            again = false;
            for (const BoundingBoxf &e : grid.excluded)
                if (x < e.max.x() && x + size.x() > e.min.x() && y < e.max.y() && y + size.y() > e.min.y()) {
                    x     = e.max.x() + spacing;
                    again = true;
                }
        }
        return x;
    };
    auto put = [&](Used &plate, size_t i, int index) {
        const Vec3d &size = sizes[i];
        for (Row &row : plate.rows)
            if (const double x = free_x(row.x, row.y, size); size.y() <= row.depth && x + size.x() <= high.x() + 1e-6) {
                out[i] = { index, Vec2d(x, row.y) };
                row.x  = x + size.x() + spacing;
                return true;
            }
        if (plate.y + size.y() > high.y() + 1e-6)
            return false;
        const double x = free_x(low.x(), plate.y, size);
        if (x + size.x() > high.x() + 1e-6)
            return false;
        out[i] = { index, Vec2d(x, plate.y) };
        plate.rows.push_back({ plate.y, size.y(), x + size.x() + spacing });
        plate.y += size.y() + spacing;
        return true;
    };
    for (const size_t i : order) {
        if (grid.height > 0. && sizes[i].z() > grid.height)
            continue;
        bool done = false;
        for (size_t p = 0; p < plates.size() && !done; ++p)
            done = put(plates[p], i, int(p));
        if (!done) {
            Used fresh{ {}, low.y() };
            if (put(fresh, i, int(plates.size())))
                plates.push_back(std::move(fresh));
        }
    }
    return out;
}

} // namespace Onslicer
