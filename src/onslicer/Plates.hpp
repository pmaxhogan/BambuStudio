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

    Slic3r::Vec2d origin(int index) const; // index from 0
    // Whether a box in world coordinates is inside of the plate, seen from above.
    bool          contains(int index, const Slic3r::BoundingBoxf3 &box) const;
};

// From the project settings. Nothing when they have no printable area.
std::optional<PlateGrid> read_plate_grid(const std::string &project_settings, int plates);

// Puts boxes in rows on as few plates as this simple method can. Returns the plate and the place of the lower left
// corner on that plate, or plate -1 for a box that is too large.
struct Place
{
    int           plate = -1;
    Slic3r::Vec2d corner = Slic3r::Vec2d::Zero();
};
std::vector<Place> place_in_rows(const std::vector<Slic3r::Vec3d> &sizes, const PlateGrid &grid, double spacing);

} // namespace Onslicer

#endif
