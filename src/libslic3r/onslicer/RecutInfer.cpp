// Pose and planes of a piece that was cut without a record.
#include "RecutDetail.hpp"

#include "../Geometry.hpp"

#include <algorithm>
#include <cmath>

#include <Eigen/Geometry>

namespace Slic3r { namespace Recut {

static Transform3d frame_of(const Vec3d &a, const Vec3d &b, const Vec3d &c)
{
    Transform3d t = Transform3d::Identity();
    const Vec3d x = (b - a).normalized(), z = (b - a).cross(c - a).normalized();
    t.linear().col(0) = x;
    t.linear().col(1) = z.cross(x);
    t.linear().col(2) = z;
    t.translation()   = a;
    return t;
}

std::optional<Inferred> infer_view(const indexed_triangle_set &piece, const indexed_triangle_set &file, const Options &options)
{
    constexpr double Near = 0.005; // mm, vertex on vertex
    if (piece.indices.empty() || file.indices.empty())
        return {};
    const indexed_triangle_set source = normalized(file);
    auto corner = [](const indexed_triangle_set &its, size_t f, int i) { return Vec3d(its.vertices[its.indices[f][i % 3]].cast<double>()); };
    // Triangles by their longest edge, rotated so that this edge comes first.
    auto longest = [&corner](const indexed_triangle_set &its, size_t f) {
        int best = 0;
        for (int i = 1; i < 3; ++i)
            if ((corner(its, f, i + 1) - corner(its, f, i)).norm() > (corner(its, f, best + 1) - corner(its, f, best)).norm() + 1e-6)
                best = i;
        return best;
    };
    struct Edge { double length; size_t face; int first; };
    std::vector<Edge> edges;
    for (size_t f = 0; f < source.indices.size(); ++f)
        for (int i = 0; i < 3; ++i) // every rotation, so that ties in length do not matter
            edges.push_back({ (corner(source, f, i + 1) - corner(source, f, i)).norm(), f, i });
    std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) { return a.length < b.length; });

    // The largest triangles give the best poses. Those with few twins on the source are tried first.
    std::vector<size_t> order(piece.indices.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return face_area(piece, piece.indices[a]) > face_area(piece, piece.indices[b]); });
    order.resize(std::min<size_t>(order.size(), 2000));
    struct Seed { size_t face; int first; std::vector<Edge> twins; };
    std::vector<Seed> seeds;
    for (size_t f : order) {
        Seed        seed { f, longest(piece, f), {} };
        const Vec3d a = corner(piece, f, seed.first), b = corner(piece, f, seed.first + 1), c = corner(piece, f, seed.first + 2);
        const double ab = (b - a).norm(), bc = (c - b).norm(), ca = (a - c).norm();
        for (auto it = std::lower_bound(edges.begin(), edges.end(), ab - 1e-3, [](const Edge &e, double l) { return e.length < l; }); it != edges.end() && it->length < ab + 1e-3; ++it) {
            const Vec3d p = corner(source, it->face, it->first), q = corner(source, it->face, it->first + 1), r = corner(source, it->face, it->first + 2);
            if (std::abs((r - q).norm() - bc) < 1e-3 && std::abs((p - r).norm() - ca) < 1e-3)
                seed.twins.push_back(*it);
        }
        if (!seed.twins.empty())
            seeds.push_back(std::move(seed));
    }
    std::stable_sort(seeds.begin(), seeds.end(), [](const Seed &a, const Seed &b) { return a.twins.size() < b.twins.size(); });

    const std::vector<Vec3d> piece_points = points_of(piece), source_points = points_of(source);
    const PointGrid          grid(source_points, 0.5);
    std::vector<Vec3d>       sample;
    for (size_t i = 0; i < piece_points.size(); i += std::max<size_t>(1, piece_points.size() / 500))
        sample.push_back(piece_points[i]);
    auto share = [&grid](const std::vector<Vec3d> &points, const Transform3d &to_cad, double limit) {
        size_t n = 0;
        for (const Vec3d &p : points)
            n += grid.find(to_cad * p, limit) != nullptr;
        return double(n) / double(points.size());
    };
    struct Pose { Transform3d to_cad; double matched; };
    std::vector<Pose> poses;
    int               tried = 0;
    for (const Seed &seed : seeds) {
        const Transform3d from = frame_of(corner(piece, seed.face, seed.first), corner(piece, seed.face, seed.first + 1), corner(piece, seed.face, seed.first + 2));
        for (const Edge &e : seed.twins) {
            if (++tried > 5000)
                break;
            const Transform3d to_cad  = frame_of(corner(source, e.face, e.first), corner(source, e.face, e.first + 1), corner(source, e.face, e.first + 2)) * from.inverse();
            const double      matched = share(sample, to_cad, 0.05);
            // Three points always fit. A deeply cut piece keeps few others, and a wrong pose fails to reproduce anyway.
            if (matched * double(sample.size()) >= 6.)
                poses.push_back({ to_cad, matched });
        }
    }
    if (poses.empty())
        return {};
    std::stable_sort(poses.begin(), poses.end(), [](const Pose &a, const Pose &b) { return a.matched > b.matched; });
    Inferred out;
    std::vector<Transform3d> distinct;
    const Vec3d              last_point = piece_points.front();
    for (const Pose &p : poses)
        if (p.matched > poses.front().matched - 0.01 &&
            std::none_of(distinct.begin(), distinct.end(), [&](const Transform3d &t) { return (t.linear() - p.to_cad.linear()).cwiseAbs().maxCoeff() < 1e-2 && (t * last_point - p.to_cad * last_point).norm() < 0.1; }))
            distinct.push_back(p.to_cad);
    out.poses = int(distinct.size());

    // One triangle fixes the pose only roughly at the far end of the part; all shared vertices do better.
    Transform3d to_cad = poses.front().to_cad;
    for (double limit : { 0.05, 0.02 }) {
        std::vector<std::pair<Vec3d, Vec3d>> pairs;
        for (const Vec3d &p : piece_points)
            if (const Vec3d *q = grid.find(to_cad * p, limit))
                pairs.emplace_back(p, *q);
        if (pairs.size() < 4)
            return {};
        Eigen::Matrix3Xd from(3, pairs.size()), to(3, pairs.size());
        for (size_t i = 0; i < pairs.size(); ++i) {
            from.col(i) = pairs[i].first;
            to.col(i)   = pairs[i].second;
        }
        to_cad.matrix() = Eigen::umeyama(from, to, false);
    }
    out.matched = share(piece_points, to_cad, Near);
    out.view.M  = to_cad.inverse();

    // Cut faces: triangles inside the source. Coplanar ones make one plane.
    indexed_triangle_set in_cad = piece;
    its_transform(in_cad, to_cad);
    const Tree tree = build_tree(source);
    struct Plane { Vec3d n; double d; double area; };
    std::vector<Plane> planes;
    for (size_t f = 0; f < in_cad.indices.size(); ++f) {
        const Vec3d  a = corner(in_cad, f, 0), b = corner(in_cad, f, 1), c = corner(in_cad, f, 2);
        const Vec3d  cross = (b - a).cross(c - a);
        const double area  = 0.5 * cross.norm();
        // The normal of a sliver is noise.
        if (area < 1e-3 || 2. * area / std::max({ (b - a).norm(), (c - b).norm(), (a - c).norm() }) < 0.02 || distance_to(source, tree, (a + b + c) / 3.) < 0.02)
            continue;
        const Vec3d n    = cross.normalized();
        const double d   = n.dot((a + b + c) / 3.);
        auto        same = std::find_if(planes.begin(), planes.end(), [&](const Plane &p) { return p.n.dot(n) > 0.99999 && std::abs(p.n.dot((a + b + c) / 3.) - p.d) < 0.02; });
        if (same == planes.end())
            planes.push_back({ n, d, area });
        else {
            // The largest triangle defines the plane best, so a running mean by area is used.
            const double total = same->area + area;
            same->n            = (same->n * same->area + n * area).normalized();
            same->d            = (same->d * same->area + d * area) / total;
            same->area         = total;
        }
    }
    Cell cell;
    for (const Plane &p : planes)
        if (p.area > 0.5)
            cell.push_back({ p.n, p.d, false }); // the normal points out of the piece
    out.view.cells = { cell };

    // The planes say nothing about other bodies of the file: only those that show in the piece were cut.
    const size_t                      whole  = source.indices.size();
    std::vector<indexed_triangle_set> bodies = split_shells(source);
    if (bodies.size() > 1) {
        for (const indexed_triangle_set &body : bodies) {
            const indexed_triangle_set part = clip(body, cell, options.plane_snap);
            if (!part.indices.empty() && surface_agreement(part, in_cad, 0.05) >= options.body_min_agreement)
                its_merge(out.solid, body);
        }
        out.solid = normalized(std::move(out.solid));
    } else
        out.solid = source;
    out.whole_file = out.solid.indices.size() == whole;
    out.reproduced = compare(piece, apply_view(out.view, out.solid, options.plane_snap)).within(5e-3, 1e-3);
    // A box fits itself in many ways. "Split to parts" does not turn a mesh, so the way without a turn is the one.
    if (cell.empty())
        if (std::optional<Located> at = locate_in_file(normalized(piece), source, Vec3d::Zero(), options.same_vertex)) {
            out.shift = at->shift;
            out.file  = source;
            out.solid = std::move(at->solid);
        }
    return out;
}

}} // namespace Slic3r::Recut
