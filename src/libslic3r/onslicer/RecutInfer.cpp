// Pose and planes of a piece that was cut without a record.
#include "RecutDetail.hpp"

#include "../Geometry.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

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

bool same_planes(const Cell &a, const Cell &b)
{
    auto in = [](const HalfSpace &h, const Cell &cell) {
        return std::any_of(cell.begin(), cell.end(), [&h](const HalfSpace &o) {
            const double dot = h.n.dot(o.n);
            return std::abs(dot) > 0.99999 && std::abs((dot < 0. ? -o.d : o.d) - h.d) < 0.05;
        });
    };
    return a.size() == b.size() && std::all_of(a.begin(), a.end(), [&](const HalfSpace &h) { return in(h, b); }) &&
           std::all_of(b.begin(), b.end(), [&](const HalfSpace &h) { return in(h, a); });
}

bool has_likely(const std::vector<Reading> &readings)
{
    auto unturned = [](const Reading &r) { return r.turn < 0.05; }; // degrees
    return !readings.empty() && unturned(readings.front()) && std::count_if(readings.begin(), readings.end(), unturned) == 1;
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
    std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) { return std::tie(a.length, a.face, a.first) < std::tie(b.length, b.face, b.first); });

    // The largest triangles give the best poses. Those with few twins on the source are tried first.
    std::vector<size_t> order(piece.indices.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return face_area(piece, piece.indices[a]) > face_area(piece, piece.indices[b]); });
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
            if (matched * double(sample.size()) > 5.5) // six
                poses.push_back({ to_cad, matched });
        }
    }
    if (poses.empty())
        return {};
    std::stable_sort(poses.begin(), poses.end(), [](const Pose &a, const Pose &b) { return a.matched > b.matched; });
    std::vector<Transform3d> distinct;
    const Vec3d              last_point = piece_points.front();
    for (const Pose &p : poses)
        if (p.matched > poses.front().matched - 0.01 &&
            std::none_of(distinct.begin(), distinct.end(), [&](const Transform3d &t) { return (t.linear() - p.to_cad.linear()).cwiseAbs().maxCoeff() < 1e-2 && (t * last_point - p.to_cad * last_point).norm() < 0.1; }))
            distinct.push_back(p.to_cad);

    // One triangle fixes the pose only roughly at the far end of the part; all shared vertices do better.
    auto refine = [&grid](Transform3d &to_cad, const std::vector<Vec3d> &points) {
        // Far steps find the pairs. In the near ones the false neighbours drop out, which would tilt the pose.
        for (double limit : { 0.05, 0.02, 0.005, 0.001, 0.0003 }) {
            std::vector<std::pair<Vec3d, Vec3d>> pairs;
            for (const Vec3d &p : points)
                if (const Vec3d *q = grid.find(to_cad * p, limit))
                    pairs.emplace_back(p, *q);
            if (pairs.size() < 4)
                return limit < 0.02; // keep what the last step gave
            Eigen::Matrix3Xd from(3, pairs.size()), to(3, pairs.size());
            for (size_t i = 0; i < pairs.size(); ++i) {
                from.col(i) = pairs[i].first;
                to.col(i)   = pairs[i].second;
            }
            to_cad.matrix() = Eigen::umeyama(from, to, false);
        }
        return true;
    };
    const Tree                              tree   = build_tree(source);
    const std::vector<indexed_triangle_set> bodies = split_shells(source);
    auto read = [&](Transform3d to_cad) -> std::optional<Inferred> {
        if (!refine(to_cad, piece_points))
            return {};
        Inferred out;
        out.matched = share(piece_points, to_cad, Near);
        out.view.M  = to_cad.inverse();

        // Cut faces: triangles inside the source. Coplanar ones make one plane.
        indexed_triangle_set in_cad = piece;
        its_transform(in_cad, to_cad);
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
        const size_t whole = source.indices.size();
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
        // At the planes as in record_cut(): the outline may lie elsewhere where a shallow face meets the plane.
        const indexed_triangle_set again = apply_view(out.view, out.solid, options.plane_snap);
        const Deviation            dev   = compare(piece, again);
        out.reproduced = dev.within(5e-3, 1e-3) || (dev.within(0.05, 1e-3) && deviation_off_planes(piece, again, faces_in_out(out.view)) <= 5e-3);
        return out;
    };
    auto turn_of = [](const Transform3d &t) { return Eigen::AngleAxisd(Matrix3d(t.linear())).angle() * 180. / PI; };

    // The first that reproduces the piece. The one with the most vertices has the last word when none of them does.
    const Transform3d best = distinct.front();
    std::stable_sort(distinct.begin(), distinct.end(), [&](const Transform3d &a, const Transform3d &b) { return std::lround(turn_of(a) * 10.) < std::lround(turn_of(b) * 10.); });
    constexpr size_t        MostTries = 16; // each costs a cut and a comparison
    std::optional<Inferred> out;
    size_t                  first = 0;
    for (; first < std::min(distinct.size(), MostTries); ++first)
        if (out = read(distinct[first]); out && out->reproduced)
            break;
    if (!out || !out->reproduced) {
        out = read(best);
        if (!out || !out->reproduced)
            return out;
        first = size_t(std::find_if(distinct.begin(), distinct.end(), [&best](const Transform3d &t) { return t.matrix() == best.matrix(); }) - distinct.begin());
    }

    // The other poses put the same faces somewhere else in the file, or turn the part around in the same planes.
    auto planes_at = [&out](const Transform3d &to_cad) {
        const Transform3d move = to_cad * out->view.M;
        Cell              cell = out->view.cells.front();
        for (HalfSpace &h : cell) {
            h.n = move.linear() * h.n;
            h.d += h.n.dot(move.translation());
        }
        return cell;
    };
    struct Group { Cell planes; std::vector<Transform3d> poses; };
    std::vector<Group> groups { { out->view.cells.front(), { distinct[first] } } };
    for (size_t i = first + 1; i < distinct.size(); ++i) {
        Transform3d pose = distinct[i];
        if (!refine(pose, sample))
            continue;
        const Cell planes = planes_at(pose);
        auto       same   = std::find_if(groups.begin(), groups.end(), [&planes](const Group &g) { return same_planes(g.planes, planes); });
        if (same == groups.end())
            groups.push_back({ planes, { pose } });
        else
            same->poses.push_back(pose);
    }
    out->readings.push_back({ out->view.cells.front(), 1, turn_of(out->view.M), out->matched, out->view.M });
    size_t tries = 0;
    for (Group &g : groups) {
        const bool own  = &g == &groups.front(); // its first pose is `out`
        int        ways = own ? 1 : 0;
        for (size_t i = own ? 1 : 0; i < g.poses.size() && tries < MostTries; ++i) {
            ++tries;
            const std::optional<Inferred> other = read(g.poses[i]);
            if (!other || !other->reproduced)
                continue;
            if (ways == 0) {
                const bool same_bodies = other->solid.indices == out->solid.indices && other->solid.vertices == out->solid.vertices;
                out->readings.push_back({ other->view.cells.front(), 1, turn_of(other->view.M), other->matched, same_bodies ? std::optional<Transform3d>(other->view.M) : std::nullopt });
            }
            // The rest of a group is the same symmetry again.
            ways = own ? int(g.poses.size()) : int(g.poses.size() - i);
            break;
        }
        if (ways > 0) {
            out->readings[own ? 0 : out->readings.size() - 1].ways = ways;
            out->poses += ways;
        }
    }
    // A box fits itself in many ways. "Split to parts" does not turn a mesh, so the way without a turn is the one.
    if (out->view.cells.front().empty())
        if (std::optional<Located> at = locate_in_file(normalized(piece), source, Vec3d::Zero(), options.same_vertex)) {
            out->shift = at->shift;
            out->file  = source;
            out->solid = std::move(at->solid);
        }
    return out;
}

}} // namespace Slic3r::Recut
