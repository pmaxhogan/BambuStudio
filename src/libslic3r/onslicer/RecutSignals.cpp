// How sure is a refresh? Compares old and new solids and pieces.
#include "Random.hpp"
#include "RecutDetail.hpp"

#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../TriangleMeshSlicer.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <set>

namespace Slic3r { namespace Recut {

static constexpr double SectionOffset = 0.02; // mm from the plane

double surface_agreement(const indexed_triangle_set &a, const indexed_triangle_set &b, double limit, const Cell &skip)
{
    if (a.indices.empty() || b.indices.empty())
        return 0.;
    std::vector<double> prefix;
    prefix.reserve(a.indices.size());
    double total = 0.;
    for (const stl_triangle_vertex_indices &f : a.indices) {
        const Vec3d center = (a.vertices[f[0]] + a.vertices[f[1]] + a.vertices[f[2]]).cast<double>() / 3.;
        bool        on_cut = false;
        for (const HalfSpace &h : skip) {
            double dev = std::abs(h.n.dot(center) - h.d);
            for (int i = 0; i < 3; ++i)
                dev = std::max(dev, std::abs(h.n.dot(a.vertices[f[i]].cast<double>()) - h.d));
            on_cut |= dev < 2e-3;
        }
        total += on_cut ? 0. : face_area(a, f);
        prefix.push_back(total);
    }
    if (total <= 0.)
        return 0.;
    const Tree       tree = build_tree(b);
    constexpr size_t N    = 4000;
    Random           rng(1);
    size_t hits = 0;
    for (size_t i = 0; i < N; ++i) {
        const double at   = (double(i) + rng.unit()) / double(N) * total;
        const size_t face = std::min(size_t(std::upper_bound(prefix.begin(), prefix.end(), at) - prefix.begin()), prefix.size() - 1);
        double       u    = rng.unit();
        double       v    = rng.unit();
        if (u + v > 1.) { u = 1. - u; v = 1. - v; }
        const Vec3d p0 = a.vertices[a.indices[face][0]].cast<double>(), p1 = a.vertices[a.indices[face][1]].cast<double>(), p2 = a.vertices[a.indices[face][2]].cast<double>();
        hits += distance_to(b, tree, p0 + u * (p1 - p0) + v * (p2 - p0)) <= limit;
    }
    return double(hits) / double(N);
}

static ExPolygons section(const indexed_triangle_set &piece, const Transform3d &C, double z)
{
    MeshSlicingParamsEx params;
    params.trafo = C.inverse();
    return slice_mesh_ex(piece, { float(z) }, params).front();
}

static double unscaled_area(const ExPolygons &p) { return area(p) * SCALING_FACTOR * SCALING_FACTOR; }

PieceSignals piece_signals(const indexed_triangle_set &old_piece, const indexed_triangle_set &new_piece, const Op &op, bool upper, const Cell &faces)
{
    PieceSignals s;
    s.empty      = new_piece.indices.empty();
    s.volume_old = mesh_volume(old_piece);
    if (s.empty)
        return s;
    s.volume_new    = mesh_volume(new_piece);
    s.volume_change = std::abs(s.volume_new - s.volume_old) / std::max(std::abs(s.volume_old), 1e-9);
    s.agreement     = surface_agreement(old_piece, new_piece, 0.05, faces);
    // A dovetail has no single cut face. C goes through the tongue, and the shoulders are half a depth away.
    std::vector<double> levels { SectionOffset };
    if (op.mode == Mode::Split)
        levels.clear();
    if (op.mode == Mode::Groove)
        levels.push_back(0.5 * double(op.groove.depth) + SectionOffset);
    auto holes = [](const ExPolygons &p) { int n = 0; for (const ExPolygon &e : p) n += int(e.holes.size()); return n; };
    for (double level : levels) {
        const ExPolygons so = section(old_piece, op.C, upper ? level : -level), sn = section(new_piece, op.C, upper ? level : -level);
        s.section_old += unscaled_area(so);
        s.section_new += unscaled_area(sn);
        const double joined = unscaled_area(union_ex(so, sn));
        s.section_iou       = std::min(s.section_iou, joined > 1e-6 ? unscaled_area(intersection_ex(so, sn)) / joined : 1.);
        s.outlines_old += int(so.size());
        s.outlines_new += int(sn.size());
        s.holes_old += holes(so);
        s.holes_new += holes(sn);
    }
    s.shells_old     = int(split_shells(old_piece).size());
    s.shells_new     = int(split_shells(new_piece).size());
    s.open_edges_old = its_num_open_edges(old_piece);
    s.open_edges_new = its_num_open_edges(new_piece);
    for (const ConnectorDef &c : op.connectors) {
        s.connectors_old.push_back(check_connector(c, op, upper, old_piece));
        s.connectors_new.push_back(check_connector(c, op, upper, new_piece));
    }
    return s;
}

// Distance from the edge of a disk to the outline of the island its center lies in. Negative: it sticks out.
static double disk_clearance(const ExPolygons &section, const Vec2d &center, double radius)
{
    const Point p(scaled(center.x()), scaled(center.y()));
    double      nearest = std::numeric_limits<double>::infinity();
    bool        inside  = false;
    for (const ExPolygon &e : section) {
        const bool here = e.contains(p);
        double     d    = std::numeric_limits<double>::infinity();
        for (const Line &l : e.lines())
            d = std::min(d, unscaled(l.distance_to(p)));
        if (here && !inside)
            nearest = d;
        else if (here == inside)
            nearest = std::min(nearest, d);
        inside |= here;
    }
    return (inside ? nearest : -nearest) - radius;
}

ConnectorCheck check_connector(const ConnectorDef &c, const Op &op, bool upper, const indexed_triangle_set &piece_out)
{
    const Vec3d          in_plane = op.C.inverse() * c.pos;
    const Vec2d          center   = in_plane.head<2>();
    auto                 at       = [&](double depth) { return disk_clearance(section(piece_out, op.C, upper ? depth : -depth), center, c.radius); };
    const double         on_plane = at(SectionOffset);
    ConnectorCheck       check { on_plane, on_plane };
    // A plug stands on the lower piece and reaches into the upper one only; a dowel into both.
    if (upper || c.type == int(CutConnectorType::Dowel)) {
        const double tip = c.height + c.height_tolerance;
        for (double share : { 0.25, 0.5, 0.75, 1. })
            check.along_depth = std::min(check.along_depth, at(share * tip));
    }
    return check;
}

MoveEvidence move_evidence(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source, const Vec3d &shift, const Options &options, const std::optional<BoundingBoxf3> &new_box)
{
    auto normal = [](const indexed_triangle_set &its, const stl_triangle_vertex_indices &f) {
        const Vec3d a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
        return Vec3d((b - a).cross(c - a).normalized());
    };
    MoveEvidence out;
    if (old_source.indices.empty() || new_source.indices.empty() || shift.norm() == 0.)
        return out;
    const BoundingBoxf3 was = used_bounding_box(old_source), is = new_box ? *new_box : used_bounding_box(new_source);
    bool one_stayed = false;
    for (int axis = 0; axis < 3; ++axis) {
        const double low = is.min[axis] - was.min[axis], high = is.max[axis] - was.max[axis], by = shift[axis];
        if (std::abs(by) <= options.moved_distance) {
            out.moved[axis] = by;
            continue;
        }
        // The same way as the shift, at both ends.
        const bool went = low * by > 0. && high * by > 0. && std::min(std::abs(low), std::abs(high)) > 0.5 * std::abs(by);
        out.ends_moved |= went;
        if (went)
            out.moved[axis] = by;
        one_stayed |= !went;
    }
    out.all_moved = out.ends_moved && !one_stayed;
    auto at_end = [&](const stl_triangle_vertex_indices &f, int axis, double side) {
        const double end = side > 0. ? was.max[axis] : was.min[axis];
        auto         there = [&](int v) { return std::abs(old_source.vertices[v][axis] - end) <= options.moved_distance; };
        return there(f[0]) || there(f[1]) || there(f[2]);
    };
    const Tree       tree  = build_tree(new_source);
    constexpr size_t N     = 2000;
    // Less than the distance by which the shift moves the least inclined of these faces.
    const double     stay_range = std::min(options.stayed_distance, 0.25 * shift.norm());
    // Of the faces that look along `along`, and against it: the share that stayed, and the lower one of those that landed.
    // `axis`: only the faces at both ends of the part on this axis.
    auto look = [&](const Vec3d &along, int axis = -1) {
        double stayed_area = 0., all_area = 0., all_landed = 1.;
        for (double side : { 1., -1. }) {
            std::vector<int>    across;
            std::vector<double> prefix;
            double              total = 0.;
            for (size_t f = 0; f < old_source.indices.size(); ++f)
                if (side * normal(old_source, old_source.indices[f]).dot(along) > 0.5 && (axis < 0 || at_end(old_source.indices[f], axis, side))) {
                    across.push_back(int(f));
                    prefix.push_back(total += face_area(old_source, old_source.indices[f]));
                }
            if (total <= 0.) {
                if (axis >= 0) // an end without such a face tells nothing
                    all_landed = 0.;
                continue;
            }
            Random rng(1);
            size_t stayed = 0, landed = 0;
            for (size_t i = 0; i < N; ++i) {
                const double at   = (double(i) + rng.unit()) / double(N) * total;
                const size_t face = std::min(size_t(std::upper_bound(prefix.begin(), prefix.end(), at) - prefix.begin()), prefix.size() - 1);
                const stl_triangle_vertex_indices &f = old_source.indices[across[face]];
                double u = rng.unit();
                double v = rng.unit();
                if (u + v > 1.) { u = 1. - u; v = 1. - v; }
                const Vec3d p0 = old_source.vertices[f[0]].cast<double>(), p1 = old_source.vertices[f[1]].cast<double>(), p2 = old_source.vertices[f[2]].cast<double>();
                const Vec3d p = p0 + u * (p1 - p0) + v * (p2 - p0), n = normal(old_source, f);
                // A plate of 2 mm that moved by 2 mm has its new bottom where its old top was. That face did not stay.
                auto on_new = [&](const Vec3d &q, double limit) {
                    size_t       hit = 0;
                    Vec3d        point;
                    const double d2 = AABBTreeIndirect::squared_distance_to_indexed_triangle_set(new_source.vertices, new_source.indices, tree, q, hit, point);
                    return d2 >= 0. && d2 <= limit * limit && normal(new_source, new_source.indices[hit]).dot(n) > 0.9;
                };
                stayed += on_new(p, stay_range);
                landed += on_new(p + shift, options.moved_distance);
            }
            stayed_area += total * double(stayed) / double(N);
            all_area += total;
            all_landed = std::min(all_landed, double(landed) / double(N));
        }
        return std::make_pair(all_area > 0. ? stayed_area / all_area : 1., all_landed);
    };
    std::tie(out.stayed, out.landed) = look(shift.normalized());
    // With a lug at the end where it came from, both ends did not go. But then the faces across this axis are where the
    // shift brings them, also those at the old ends, and none is where it was. The ends of a part that got longer on both
    // sides are not there. When it has moved on another axis anyway, the faces are enough.
    if (!out.all_moved)
        for (int axis = 0; axis < 3; ++axis)
            if (shift[axis] != 0. && out.moved[axis] == 0.)
                if (const auto [stayed, landed] = look(Vec3d::Unit(axis)); stayed <= options.moved_max_stayed && landed >= options.moved_sure_landed && (out.ends_moved || look(Vec3d::Unit(axis), axis).second >= options.moved_end_landed))
                    out.moved[axis] = shift[axis];
    return out;
}

std::optional<Vec3d> frame_shift(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source, const Options &options, std::optional<Vec3d> *grew, const std::vector<indexed_triangle_set> *bodies, MoveCertainty *certain)
{
    if (certain)
        *certain = {};
    constexpr double Cell = 0.02; // mm
    if (old_source.indices.empty() || new_source.indices.empty())
        return {};
    auto agreement = [&](const Vec3d &by) { return surface_agreement(translated(old_source, by), new_source, options.moved_distance); };
    // The usual case: all of the part is where it was. Most of it is not enough: a flat part that slides in its own plane
    // has nearly all of its surface on itself. Its rim is too small for the samples, so the size has a say, too.
    const double        stayed = agreement(Vec3d::Zero());
    // The old solid can be some bodies of a file. Then only those count that it lies on.
    std::vector<size_t> here;
    auto                box_at = [&](const Vec3d &by, std::vector<size_t> &which) {
        BoundingBoxf3              box;
        const indexed_triangle_set there = translated(old_source, by);
        for (size_t i = 0; i < bodies->size(); ++i)
            if (surface_agreement((*bodies)[i], there, options.moved_distance) >= options.body_min_agreement) {
                box.merge(used_bounding_box((*bodies)[i]));
                which.push_back(i);
            }
        return which.empty() ? used_bounding_box(new_source) : box;
    };
    const BoundingBoxf3 was = used_bounding_box(old_source), is = bodies ? box_at(Vec3d::Zero(), here) : used_bounding_box(new_source);
    if (stayed >= 1. && close_abs(was.min, is.min, options.moved_distance) && close_abs(was.max, is.max, options.moved_distance))
        return {};
    // Old vertices, drawn by the area around them: a finely tessellated hole must not outvote the rest of the part.
    std::vector<double> prefix;
    double              total = 0.;
    for (const stl_triangle_vertex_indices &f : old_source.indices)
        prefix.push_back(total += face_area(old_source, f));
    Random        rng(1);
    std::set<int> drawn;
    // Time and memory go with drawn times new vertices, so a dense part gets fewer of both.
    constexpr size_t   MaxVotes = 4000000;
    std::vector<Vec3d> now      = points_of(new_source);
    const int          draws    = int(std::clamp<size_t>(MaxVotes / std::max<size_t>(now.size(), 1), 60, 400));
    if (now.size() * size_t(draws) > MaxVotes) {
        rng.shuffle(now);
        now.resize(MaxVotes / size_t(draws));
    }
    for (int i = 0; i < draws; ++i) {
        const size_t face = std::min(size_t(std::upper_bound(prefix.begin(), prefix.end(), (i + rng.unit()) / draws * total) - prefix.begin()), prefix.size() - 1);
        drawn.insert(old_source.indices[face][i % 3]);
    }
    // Every pair of old and new vertex votes for its displacement. The true one gets a vote from each vertex that
    // was not edited; the others are spread out.
    std::vector<uint64_t> votes;
    votes.reserve(drawn.size() * now.size());
    constexpr int64_t Half = 1 << 20; // cells; about 20 m
    for (int v : drawn)
        for (const Vec3d &q : now) {
            const Vec3d d = (q - old_source.vertices[v].cast<double>()) / Cell;
            if (d.cwiseAbs().maxCoeff() < double(Half - 1))
                votes.push_back(uint64_t(std::lround(d.x()) + Half) << 42 | uint64_t(std::lround(d.y()) + Half) << 21 | uint64_t(std::lround(d.z()) + Half));
        }
    std::sort(votes.begin(), votes.end());
    std::vector<std::pair<int, uint64_t>> ranked;
    for (size_t i = 0, k = 0; i < votes.size(); i = k) {
        while (k < votes.size() && votes[k] == votes[i])
            ++k;
        ranked.emplace_back(int(k - i), votes[i]);
    }
    const size_t top = std::min<size_t>(ranked.size(), 12);
    std::partial_sort(ranked.begin(), ranked.begin() + top, ranked.end(), std::greater<>());

    double       best   = 0.;
    Vec3d        shift  = Vec3d::Zero();
    for (size_t i = 0; i < top; ++i) {
        const uint64_t key = ranked[i].second, mask = 2 * Half - 1;
        const Vec3d    by  = Vec3d(double(int64_t(key >> 42 & mask) - Half), double(int64_t(key >> 21 & mask) - Half), double(int64_t(key & mask) - Half)) * Cell;
        if (by.norm() < 2.5 * Cell)
            continue;
        if (const double a = agreement(by); a > best) {
            best  = a;
            shift = by;
        }
    }
    if (best <= std::min(options.moved_min_agreement, options.moved_min_share) || best < stayed)
        return {};
    // The votes are counted in cells. A plane that follows the part may lie on a face of it, so that is not enough: the
    // vertices that were not edited have the shift. The median, as an edit can bring another vertex close.
    auto exact = [&](const Vec3d &by) {
        const PointGrid                    grid(points_of(new_source), 0.5);
        std::array<std::vector<double>, 3> off;
        for (const Vec3d &p : points_of(old_source))
            if (const Vec3d *q = grid.find(p + by, 1.5 * Cell))
                for (int axis = 0; axis < 3; ++axis)
                    off[size_t(axis)].push_back((*q)[axis] - p[axis]);
        Vec3d out = by;
        if (off[0].size() >= 3)
            for (int axis = 0; axis < 3; ++axis) {
                std::vector<double> &all = off[size_t(axis)];
                std::nth_element(all.begin(), all.begin() + all.size() / 2, all.end());
                out[axis] = all[all.size() / 2];
            }
        return out;
    };
    // In a flat part far less of the surface can tell. Then both ends of the part have to have gone the same way, and
    // the faces across the move have to be where it brings them, or else the whole surface.
    const bool clear = best > stayed + options.moved_min_gain;
    // Walls along the shift lie on the new part with and without it, so the faces across the shift decide. When a part
    // got thicker, its top face and what stands on it go up, but the bottom stays: it grew, it did not move. When the
    // bottom goes the other way, nothing can tell, see Options::moved_clear_landed. In a regular pattern that moved by
    // its pitch, many faces seem to have stayed, but both ends moved.
    std::optional<BoundingBoxf3> box;
    std::vector<size_t>          there;
    if (bodies)
        box = box_at(shift, there);
    const MoveEvidence evidence = move_evidence(old_source, new_source, shift, options, box);
    // An equal body beside a part that stayed is none that it moved to: then a body that it lay on is not one of those after
    // the move. Other bodies alone say nothing: a small one can be off its old place when a large one still lies on it.
    if (evidence.stayed > options.moved_max_stayed && !std::includes(there.begin(), there.end(), here.begin(), here.end()))
        return {};
    // Small parts of a shift alone are no move.
    if (certain && evidence.moved.cwiseAbs().maxCoeff() > options.moved_distance)
        certain->by = exact(shift).cwiseProduct(evidence.moved.unaryExpr([](double v) { return v == 0. ? 0. : 1.; }));
    if (certain)
        certain->sure = evidence.all_moved && best > options.moved_min_agreement && (clear || evidence.landed >= options.moved_sure_landed || best >= 1.);
    // On a thin plate that got thicker on both sides, only one of the two large faces is where a move brings it.
    const bool off = evidence.stayed <= options.moved_max_stayed;
    if (best <= options.moved_min_agreement && !off)
        return {};
    if ((off && evidence.landed >= options.moved_clear_landed) ||
        (evidence.ends_moved && (clear ? evidence.landed >= options.moved_min_landed : evidence.landed >= options.moved_clear_landed || best >= 1.))) {
        if (certain)
            certain->enough = best > options.moved_min_agreement && ((evidence.ends_moved && evidence.landed >= (clear ? options.moved_min_landed : options.moved_sure_landed)) ||
                                                                     (evidence.ends_moved && best >= 1.) || (off && clear && evidence.landed >= options.moved_sure_landed));
        return exact(shift);
    }
    // A flat part that got longer at one end lies on the new one best where it was, so this is not said of it.
    if (grew && (clear || evidence.ends_moved))
        *grew = shift;
    return {};
}

bool is_clear_change(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source, const Options &options)
{
    if (old_source.indices.empty() || new_source.indices.empty())
        return false;
    const BoundingBoxf3  was = used_bounding_box(old_source), is = used_bounding_box(new_source);
    for (int axis = 0; axis < 3; ++axis) {
        const double before = was.size()[axis], now = is.size()[axis];
        if (before <= 0. || now <= 0. || std::max(now / before, before / now) > 1. + options.clear_stretch)
            return false;
    }
    return stretched_fit(old_source, new_source, options.fit_distance) >= options.min_fit;
}

double stretched_fit(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source, double distance)
{
    const BoundingBoxf3  was = used_bounding_box(old_source), is = used_bounding_box(new_source);
    indexed_triangle_set stretched = old_source;
    for (int axis = 0; axis < 3; ++axis) {
        const double before = was.size()[axis], now = is.size()[axis];
        if (before <= 0. || now <= 0.)
            return 0.;
        for (stl_vertex &v : stretched.vertices)
            v[axis] = float((double(v[axis]) - was.min[axis]) * now / before + is.min[axis]);
    }
    return source_fit(stretched, new_source, distance);
}

double source_fit(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source, double distance)
{
    const Fingerprint fp    = fingerprint(old_source);
    const double      limit = distance * (fp.bb_max - fp.bb_min).norm();
    return std::min(surface_agreement(old_source, new_source, limit), surface_agreement(new_source, old_source, limit));
}

}} // namespace Slic3r::Recut
