#ifndef ONSLICER_PLATES_HPP
#define ONSLICER_PLATES_HPP

#include "Policy.hpp"

#include <optional>

namespace Onslicer {

// Where the app puts the plates of a project: in a grid that is as square as possible, a fifth of a plate apart.
struct PlateGrid
{
    Slic3r::Vec2d                         min = Slic3r::Vec2d::Zero(), size = Slic3r::Vec2d::Zero(); // printable area of the first plate
    double                                height = 0;
    std::vector<Slic3r::BoundingBoxf>     excluded; // on the first plate
    int                                   count = 1;
    static constexpr size_t               MaxCount = 36; // MAX_PLATES_COUNT of the app

    Slic3r::Vec2d origin(int index) const; // index from 0
    Slic3r::Vec2d origin_of_loose() const; // where the app keeps objects that are on no plate
    // Whether a box in world coordinates is inside of the plate, seen from above.
    bool          contains(int index, const Slic3r::BoundingBoxf3 &box) const;
};

// From the project settings. Nothing when they have no printable area.
std::optional<PlateGrid> read_plate_grid(const std::string &project_settings, int plates);

struct Place
{
    int           plate = -1;
    Slic3r::Vec2d corner = Slic3r::Vec2d::Zero();
};
// Finds free places, on the plates that exist first and then on new ones. Returns the plate and the place of the lower
// left corner on it, or plate -1 for a box that is too large. `occupied`: for each plate what is there. All in
// coordinates of the first plate.
std::vector<Place> place_on_plates(const std::vector<Slic3r::Vec3d> &sizes, const PlateGrid &grid, std::vector<std::vector<Slic3r::BoundingBoxf>> occupied, double spacing);

} // namespace Onslicer

#endif
