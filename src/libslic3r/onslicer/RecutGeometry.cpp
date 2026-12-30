// Measuring and comparing meshes, and the view: clip a solid by the cut planes and map it.
#include "RecutDetail.hpp"
#include "RecutRemember.hpp"

#include "../Geometry.hpp"
#include "../TriangleMeshSlicer.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <Eigen/Geometry>
#include <tbb/blocked_range.h>
#include <tbb/parallel_reduce.h>

namespace Slic3r { namespace Recut {

using Geometry::rotation_transform;
using Geometry::translation_transform;

// ---- Mesh measurements ---------------------------------------------------------------------

double mesh_volume(const indexed_triangle_set &its)
{
    double v = 0.;
    for (const stl_triangle_vertex_indices &f : its.indices) {
        const Vec3d a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
        v += a.dot(b.cross(c)) / 6.;
    }
    return v;
}

double face_area(const indexed_triangle_set &its, const stl_triangle_vertex_indices &f)
{
    const Vec3d a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
    return 0.5 * (b - a).cross(c - a).norm();
}

double mesh_area(const indexed_triangle_set &its)
{
    double area = 0.;
    for (const stl_triangle_vertex_indices &f : its.indices)
        area += face_area(its, f);
    return area;
}

BoundingBoxf3 used_bounding_box(const indexed_triangle_set &its)
{
    BoundingBoxf3 bb;
    for (const stl_triangle_vertex_indices &f : its.indices)
        for (int i = 0; i < 3; ++i)
            bb.merge(Vec3d(its.vertices[f[i]].cast<double>()));
    return bb;
}

Fingerprint fingerprint(const indexed_triangle_set &its)
{
    Fingerprint fp;
    fp.facets = its.indices.size();
    if (its.indices.empty())
        return fp;
    Vec3d first = Vec3d::Zero();
    for (const stl_triangle_vertex_indices &f : its.indices) {
        const Vec3d  a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
        const double v = a.dot(b.cross(c)) / 6.;
        fp.volume += v;
        first += v * (a + b + c) / 4.;
        for (int i = 0; i < 3; ++i)
            fp.second_moments[i] += v / 10. * (a[i] * a[i] + b[i] * b[i] + c[i] * c[i] + a[i] * b[i] + b[i] * c[i] + c[i] * a[i]);
    }
    fp.area = mesh_area(its);
    if (std::abs(fp.volume) > 1e-12)
        fp.centroid = first / fp.volume;
    const BoundingBoxf3 bb = used_bounding_box(its);
    fp.bb_min = bb.min;
    fp.bb_max = bb.max;
    return fp;
}

bool close_rel(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance * std::max({ std::abs(a), std::abs(b), 1e-9 }); }
bool close_abs(const Vec3d &a, const Vec3d &b, double tolerance) { return (a - b).cwiseAbs().maxCoeff() <= tolerance; }

bool same_shape(const Fingerprint &a, const Fingerprint &b)
{
    return a.facets == b.facets && close_rel(a.volume, b.volume, 1e-5) && close_rel(a.area, b.area, 1e-5) &&
           close_abs(a.bb_min, b.bb_min, 1e-3) && close_abs(a.bb_max, b.bb_max, 1e-3) && close_abs(a.centroid, b.centroid, 1e-3) &&
           close_rel(a.second_moments.x(), b.second_moments.x(), 1e-4) && close_rel(a.second_moments.y(), b.second_moments.y(), 1e-4) &&
           close_rel(a.second_moments.z(), b.second_moments.z(), 1e-4);
}

indexed_triangle_set translated(indexed_triangle_set its, const Vec3d &by)
{
    if (by != Vec3d::Zero())
        for (stl_vertex &v : its.vertices)
            v = (v.cast<double>() + by).cast<float>();
    return its;
}

bool is_rigid(const Transform3d &t)
{
    const Matrix3d m = t.linear();
    return (m * m.transpose() - Matrix3d::Identity()).cwiseAbs().maxCoeff() < 1e-6 && m.determinant() > 0.;
}

bool is_solid(const ModelVolume &v) { return v.is_model_part() && !v.cut_info.is_connector && !v.mesh().empty(); }

Tree build_tree(const indexed_triangle_set &its)
{
    return AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(its.vertices, its.indices);
}

double distance_to(const indexed_triangle_set &its, const Tree &tree, const Vec3d &p)
{
    size_t idx = 0;
    Vec3d  hit = Vec3d::Zero();
    return std::sqrt(std::max(0., AABBTreeIndirect::squared_distance_to_indexed_triangle_set(its.vertices, its.indices, tree, p, idx, hit)));
}

Deviation compare(const indexed_triangle_set &a, const indexed_triangle_set &b)
{
    Deviation out;
    if (a.indices.empty() || b.indices.empty()) {
        out.max_dev = out.volume_rel = a.indices.empty() == b.indices.empty() ? 0. : std::numeric_limits<double>::infinity();
        return out;
    }
    auto one_way = [](const indexed_triangle_set &from, const indexed_triangle_set &to) {
        std::vector<Vec3d> points = points_of(from);
        for (const stl_triangle_vertex_indices &f : from.indices)
            points.push_back((from.vertices[f[0]].cast<double>() + from.vertices[f[1]].cast<double>() + from.vertices[f[2]].cast<double>()) / 3.);
        const Tree tree = build_tree(to);
        return tbb::parallel_reduce(tbb::blocked_range<size_t>(0, points.size(), 256), 0., [&](const tbb::blocked_range<size_t> &range, double dev) {
            for (size_t i = range.begin(); i < range.end(); ++i)
                dev = std::max(dev, distance_to(to, tree, points[i]));
            return dev;
        }, [](double a, double b) { return std::max(a, b); });
    };
    out.max_dev = std::max(one_way(a, b), one_way(b, a));
    const double va = mesh_volume(a), vb = mesh_volume(b);
    out.volume_rel  = std::abs(va - vb) / std::max({ std::abs(va), std::abs(vb), 1e-9 });
    return out;
}

PointGrid::PointGrid(const std::vector<Vec3d> &points, double cell) : m_cell(cell)
{
    for (const Vec3d &p : points)
        m_map[key(p, 0, 0, 0)].push_back(p);
}

const Vec3d *PointGrid::find(const Vec3d &p, double limit) const
{
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z)
                if (auto it = m_map.find(key(p, x, y, z)); it != m_map.end())
                    for (const Vec3d &q : it->second)
                        if ((q - p).squaredNorm() <= limit * limit)
                            return &q;
    return nullptr;
}

std::array<int64_t, 3> PointGrid::key(const Vec3d &p, int x, int y, int z) const
{
    return { int64_t(std::floor(p.x() / m_cell)) + x, int64_t(std::floor(p.y() / m_cell)) + y, int64_t(std::floor(p.z() / m_cell)) + z };
}

std::vector<Vec3d> points_of(const indexed_triangle_set &its)
{
    std::vector<char> used(its.vertices.size(), 0);
    for (const auto &f : its.indices)
        used[f[0]] = used[f[1]] = used[f[2]] = 1;
    std::vector<Vec3d> out;
    for (size_t i = 0; i < used.size(); ++i)
        if (used[i])
            out.push_back(its.vertices[i].cast<double>());
    return out;
}

// ---- View ----------------------------------------------------------------------------------

bool has_view(const Journal &journal, int &op, int output)
{
    if (journal.ops[op].mode == Mode::Unsupported)
        return false;
    const Input &input = journal.ops[op].inputs[journal.ops[op].outputs[output].input];
    if (input.op < 0)
        return true;
    int parent = input.op;
    if (has_view(journal, parent, input.output))
        return true;
    op = parent;
    return false;
}

struct PlaneStep { Transform3d matrix; bool upper; };

// The cells of one side. Mirrors the sequence of plane cuts in Cut::perform_with_groove().
Chain chain_of(const Op &op, const std::vector<Chain> &earlier)
{
    Chain out { 1, 0 };
    for (const Input &in : op.inputs)
        if (in.op >= 0) {
            out.cuts      = std::max(out.cuts, earlier[in.op].cuts + 1);
            out.dovetails = std::max(out.dovetails, earlier[in.op].dovetails);
        }
    out.dovetails += op.mode == Mode::Groove ? 1 : 0;
    return out;
}
Chain chain_of(const Op &op, const Journal &journal)
{
    std::vector<Chain> all;
    for (const Op &o : journal.ops)
        all.push_back(chain_of(o, all));
    return chain_of(op, all);
}

static std::vector<std::vector<PlaneStep>> side_cells(const Op &op, bool upper)
{
    if (op.mode == Mode::Split)
        return { {} };
    if (op.mode == Mode::Planar)
        return { { { op.C, upper } } };

    const Groove &g          = op.groove;
    const double  half_depth = 0.5 * double(g.depth);
    const double  side       = 0.5 * double(g.width + g.depth / std::tan(g.flaps_angle));
    const double  side_tol   = side - 0.5 * double(g.width_tolerance);
    auto shifted = [&op](const Vec3d &v) { return Transform3d(translation_transform(op.rotation_m * v) * op.C); };
    const Transform3d rot1 = rotation_transform(Vec3d(0, -g.flaps_angle, -g.angle));
    const Transform3d rot2 = rotation_transform(Vec3d(0, g.flaps_angle, g.angle));
    const Transform3d top = shifted(half_depth * Vec3d::UnitZ()), bottom = shifted(-half_depth * Vec3d::UnitZ());
    const Transform3d left = shifted(-side * Vec3d::UnitX()) * rot1, right = shifted(side * Vec3d::UnitX()) * rot2;
    if (upper)
        return { { { top, true } },
                 { { top, false }, { bottom, true }, { left, false }, { right, false }, { shifted(-(half_depth - double(g.depth_tolerance)) * Vec3d::UnitZ()), true },
                   { shifted(-side_tol * Vec3d::UnitX()) * rot1, false }, { shifted(side_tol * Vec3d::UnitX()) * rot2, false } } };
    return { { { top, false }, { bottom, false } },
             { { top, false }, { bottom, true }, { left, true } },
             { { top, false }, { bottom, true }, { left, false }, { right, true } } };
}

// Plane z = 0 of `matrix`, with x_plane = matrix^-1 * M * x_cad.
static HalfSpace to_half_space(const PlaneStep &step, const Transform3d &M)
{
    const Transform3d t = step.matrix.inverse() * M;
    const Vec3d       n = t.linear().row(2).transpose();
    const double      l = n.norm();
    return { n / l, -t.translation().z() / l, step.upper };
}

View derive_view(const Journal &journal, int op_idx, int output, OutputId from)
{
    count_view();
    const Op &   op    = journal.ops[op_idx];
    const Input &input = op.inputs[op.outputs[output].input];
    View         view;
    if (input.op < 0 || OutputId(input.op, input.output) == from) {
        view.solid = input.solid;
        view.cells = { Cell() };
        view.M     = op.I0 * input.X;
    } else {
        view   = derive_view(journal, input.op, input.output, from);
        view.M = op.I0 * input.X * view.M;
    }
    std::vector<Cell> cells;
    for (const Cell &parent : view.cells)
        for (const std::vector<PlaneStep> &steps : side_cells(op, op.outputs[output].upper)) {
            Cell cell = parent;
            for (const PlaneStep &step : steps)
                cell.push_back(to_half_space(step, view.M));
            cells.push_back(std::move(cell));
        }
    view.cells = std::move(cells);
    return view;
}

Transform3d to_out(const Journal &journal, int op, int output)
{
    Transform3d out = Transform3d::Identity();
    while (op >= 0) {
        const Input &input = journal.ops[op].inputs[journal.ops[op].outputs[output].input];
        out                = out * journal.ops[op].I0 * input.X;
        op                 = input.op;
        output             = input.output;
    }
    return out;
}

Transform3d plane_frame(const HalfSpace &h)
{
    // Maps CAD to a frame where the plane is z = 0 and its normal is +z.
    Transform3d t = Transform3d::Identity();
    t.linear()        = Eigen::Quaterniond::FromTwoVectors(h.n, Vec3d::UnitZ()).toRotationMatrix();
    t.translation()   = Vec3d(0., 0., -h.d);
    return t;
}

static indexed_triangle_set clip_together(const indexed_triangle_set &mesh, const Cell &cell, double snap, WorkCount *work)
{
    indexed_triangle_set current = mesh;
    for (const HalfSpace &h : cell) {
        if (current.indices.empty())
            break;
        if (work)
            work->cut(current.indices.size());
        const Transform3d frame = plane_frame(h);
        its_transform(current, frame);
        // cut_mesh() returns doubled or missing caps when a face lies next to the plane but not on it
        // (0 < |z| < about 0.001 mm). Exactly on the plane it works.
        for (stl_vertex &v : current.vertices)
            if (std::abs(v.z()) < float(snap))
                v.z() = 0.f;
        indexed_triangle_set kept;
        cut_mesh(current, 0.f, h.upper ? &kept : nullptr, h.upper ? nullptr : &kept);
        its_transform(kept, frame.inverse());
        current = std::move(kept);
    }
    return current;
}

indexed_triangle_set clip(const indexed_triangle_set &mesh, const Cell &cell, double snap, WorkCount *work)
{
    indexed_triangle_set piece = clip_together(mesh, cell, snap, work);
    if (its_num_open_edges(piece) == 0 || its_num_open_edges(mesh) > 0)
        return piece;
    // The outlines of touching bodies are triangulated together, which can leave edges with three faces.
    if (work)
        work->split(mesh.indices.size());
    const std::vector<indexed_triangle_set> bodies = split_solid(mesh);
    if (bodies.size() < 2)
        return piece;
    indexed_triangle_set merged;
    for (const indexed_triangle_set &body : bodies) {
        const indexed_triangle_set part = clip_together(body, cell, snap, work);
        if (its_num_open_edges(part) > 0)
            return piece;
        its_merge(merged, part);
    }
    return merged;
}

indexed_triangle_set apply_view(const View &view, const indexed_triangle_set &solid, double snap, WorkCount *work)
{
    indexed_triangle_set out;
    for (const Cell &cell : view.cells)
        its_merge(out, clip(solid, cell, snap, work));
    its_transform(out, view.M);
    if (view.M.linear().determinant() < 0.)
        its_flip_triangles(out);
    return out;
}

double deviation_off_planes(const indexed_triangle_set &a, const indexed_triangle_set &b, const Cell &faces, double at_plane)
{
    if (a.indices.empty() || b.indices.empty())
        return a.indices.empty() == b.indices.empty() ? 0. : std::numeric_limits<double>::infinity();
    double dev = 0.;
    for (const auto &[from, to] : { std::make_pair(&a, &b), std::make_pair(&b, &a) }) {
        const Tree tree = build_tree(*to);
        for (const Vec3d &p : points_of(*from))
            if (std::none_of(faces.begin(), faces.end(), [&](const HalfSpace &h) { return std::abs(h.n.dot(p) - h.d) <= at_plane; }))
                dev = std::max(dev, distance_to(*to, tree, p));
    }
    return dev;
}

Cell faces_in_out(const View &view)
{
    Cell              out;
    const Transform3d inv = view.M.inverse();
    for (const Cell &cell : view.cells)
        for (const HalfSpace &h : cell) {
            // n.x_cad = d with x_cad = inv * x_out
            const Vec3d  n = (h.n.transpose() * inv.linear()).transpose();
            const double d = h.d - h.n.dot(inv.translation()), l = n.norm();
            out.push_back({ n / l, d / l, h.upper });
        }
    return out;
}

}} // namespace Slic3r::Recut
