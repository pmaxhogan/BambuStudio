#include "Geometry.hpp"

#include "Files.hpp"

#include "libslic3r/AABBTreeIndirect.hpp"

#include <algorithm>
#include <array>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <cstdio>
#include <map>
#include <numeric>
#include <random>
#include <unordered_map>

using namespace Slic3r;

namespace Onslicer {

TriangleMesh load_mesh_file(const std::string &path)
{
    if (!boost::filesystem::is_regular_file(path))
        throw Error("there is no mesh file " + path);
    if (!boost::algorithm::iends_with(path, ".stl"))
        throw Error("only STL files are supported: " + path);
    TriangleMesh mesh;
    if (!mesh.ReadSTLFile(path.c_str()) || mesh.empty())
        throw Error("cannot read the mesh file " + path);
    return mesh;
}

SourceMesh load_source(const std::string &path)
{
    TriangleMesh mesh = load_mesh_file(path);
    SourceMesh   out;
    out.name            = boost::filesystem::path(path).filename().string();
    out.center          = mesh.bounding_box().center();
    out.volume          = mesh.volume();
    out.open_edges      = mesh.stats().open_edges;
    const Vec3f by      = -out.center.cast<float>();
    out.its             = std::move(mesh.its);
    for (stl_vertex &v : out.its.vertices)
        v += by;
    return out;
}

indexed_triangle_set to_its(const Mesh &mesh)
{
    indexed_triangle_set out;
    out.vertices.assign(mesh.vertices.begin(), mesh.vertices.end());
    out.indices.assign(mesh.triangles.begin(), mesh.triangles.end());
    return out;
}

SourceMesh load_source(const std::string &name, const std::string &content)
{
    const TempFolder folder;
    const std::string path = folder.path() + "/mesh.stl";
    write_file(path, content);
    SourceMesh out = load_source(path);
    out.name       = name;
    return out;
}

std::string mesh_to_xml(const indexed_triangle_set &its)
{
    std::string out = "\n    <vertices>\n";
    out.reserve(its.vertices.size() * 60 + its.indices.size() * 45 + 100);
    char row[256];
    for (const stl_vertex &v : its.vertices) {
        // Nine digits bring back the same float.
        std::snprintf(row, sizeof(row), "     <vertex x=\"%.9g\" y=\"%.9g\" z=\"%.9g\"/>\n", v.x(), v.y(), v.z());
        out += row;
    }
    out += "    </vertices>\n    <triangles>\n";
    for (const stl_triangle_vertex_indices &t : its.indices) {
        std::snprintf(row, sizeof(row), "     <triangle v1=\"%d\" v2=\"%d\" v3=\"%d\"/>\n", t[0], t[1], t[2]);
        out += row;
    }
    out += "    </triangles>\n   ";
    return out;
}

BoundingBoxf3 box_of(const indexed_triangle_set &its, const Transform3d &transform)
{
    BoundingBoxf3 box;
    for (const stl_vertex &v : its.vertices)
        box.merge(Vec3d(transform * v.cast<double>()));
    return box;
}

static double triangle_area(const indexed_triangle_set &its, size_t i)
{
    const auto &t = its.indices[i];
    const Vec3d a = its.vertices[t[0]].cast<double>(), b = its.vertices[t[1]].cast<double>(), c = its.vertices[t[2]].cast<double>();
    return 0.5 * (b - a).cross(c - a).norm();
}

Fingerprint fingerprint(const indexed_triangle_set &its)
{
    Fingerprint out;
    out.vertices  = its.vertices.size();
    out.triangles = its.indices.size();
    if (its.vertices.empty())
        return out;
    const BoundingBoxf3 box = box_of(its);
    out.size                = box.size();
    for (const stl_vertex &v : its.vertices)
        out.centroid += v.cast<double>() - box.center();
    out.centroid /= double(its.vertices.size());
    for (const auto &t : its.indices)
        out.volume += (its.vertices[t[0]].cast<double>() - box.center()).dot((its.vertices[t[1]].cast<double>() - box.center()).cross(its.vertices[t[2]].cast<double>() - box.center())) / 6.;
    return out;
}

bool same(const Fingerprint &a, const Fingerprint &b, double tolerance)
{
    return a.vertices == b.vertices && a.triangles == b.triangles && (a.size - b.size).cwiseAbs().maxCoeff() <= tolerance &&
           (a.centroid - b.centroid).cwiseAbs().maxCoeff() <= tolerance && std::abs(a.volume - b.volume) <= tolerance * std::max(1., std::abs(a.volume));
}

namespace {

// Finds the vertex at a place, within a tolerance.
class VertexGrid
{
public:
    VertexGrid(const std::vector<stl_vertex> &points, double tolerance) : m_points(points), m_tolerance(tolerance), m_cell(std::max(4. * tolerance, 1e-6))
    {
        m_grid.reserve(points.size());
        for (size_t i = 0; i < points.size(); ++i)
            m_grid.emplace(key(points[i].cast<double>()), int(i));
    }
    int find(const Vec3d &p) const
    {
        int    best = -1;
        double limit = m_tolerance;
        // The cell is four tolerances wide, so the match is in the cell of one of these corners.
        std::array<Key, 8> seen;
        size_t             count = 0;
        for (int corner = 0; corner < 8; ++corner) {
            const Key k = key(p + m_tolerance * Vec3d(corner & 1 ? 1 : -1, corner & 2 ? 1 : -1, corner & 4 ? 1 : -1));
            if (std::find(seen.begin(), seen.begin() + count, k) != seen.begin() + count)
                continue;
            seen[count++] = k;
            for (auto [it, end] = m_grid.equal_range(k); it != end; ++it)
                if (const double d = (m_points[size_t(it->second)].cast<double>() - p).cwiseAbs().maxCoeff(); d <= limit) {
                    best  = it->second;
                    limit = d;
                }
        }
        return best;
    }

private:
    using Key = std::array<long long, 3>;
    struct Hash
    {
        size_t operator()(const Key &k) const { return size_t(k[0]) * 73856093u ^ size_t(k[1]) * 19349663u ^ size_t(k[2]) * 83492791u; }
    };
    Key key(const Vec3d &p) const { return { std::llround(std::floor(p.x() / m_cell)), std::llround(std::floor(p.y() / m_cell)), std::llround(std::floor(p.z() / m_cell)) }; }

    const std::vector<stl_vertex>          &m_points;
    double                                  m_tolerance, m_cell;
    std::unordered_multimap<Key, int, Hash> m_grid;
};

// Random points on the surface, the same ones in every run.
template<class Use> void sample_surface(const indexed_triangle_set &its, size_t count, Use use)
{
    std::vector<double> sums(its.indices.size());
    double              total = 0.;
    for (size_t i = 0; i < sums.size(); ++i)
        sums[i] = total += triangle_area(its, i);
    if (total <= 0.)
        return;
    std::mt19937 random(1);
    auto         uniform = [&random] { return double(random()) / 4294967296.; };
    for (size_t i = 0; i < count; ++i) {
        const double at   = (double(i) + uniform()) / double(count) * total;
        const size_t face = std::min(size_t(std::upper_bound(sums.begin(), sums.end(), at) - sums.begin()), sums.size() - 1);
        use(face, uniform(), uniform());
    }
}

std::array<int, 3> sorted_by_first(int a, int b, int c)
{
    if (a <= b && a <= c)
        return { a, b, c };
    return b <= c ? std::array<int, 3>{ b, c, a } : std::array<int, 3>{ c, a, b };
}

} // namespace

bool same_mesh(const indexed_triangle_set &a, const indexed_triangle_set &b, const Vec3d &shift, double tolerance)
{
    if (a.indices.empty() || b.indices.empty())
        return false;
    // One vertex of b stands for all that are at the same place.
    std::map<std::array<float, 3>, int> places;
    std::vector<stl_vertex>             unique;
    std::vector<int>                    of_b(b.vertices.size());
    for (size_t i = 0; i < b.vertices.size(); ++i) {
        const stl_vertex &v            = b.vertices[i];
        const auto [it, inserted]      = places.emplace(std::array<float, 3>{ v.x(), v.y(), v.z() }, int(unique.size()));
        if (inserted)
            unique.push_back(v);
        of_b[i] = it->second;
    }
    const VertexGrid  grid(unique, tolerance);
    std::vector<int>  of_a(a.vertices.size());
    for (size_t i = 0; i < a.vertices.size(); ++i)
        if ((of_a[i] = grid.find(a.vertices[i].cast<double>() + shift)) < 0)
            return false;
    auto triangles = [](const indexed_triangle_set &its, const std::vector<int> &vertex) {
        std::vector<std::array<int, 3>> out;
        for (const auto &t : its.indices) {
            const int v0 = vertex[size_t(t[0])], v1 = vertex[size_t(t[1])], v2 = vertex[size_t(t[2])];
            if (v0 != v1 && v1 != v2 && v2 != v0)
                out.push_back(sorted_by_first(v0, v1, v2));
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    return triangles(a, of_a) == triangles(b, of_b);
}

std::vector<Displacement> displacements(const indexed_triangle_set &a, const indexed_triangle_set &b, const std::vector<Vec3d> &guesses, double tolerance)
{
    constexpr double Cell = 0.02; // mm
    std::vector<int> drawn;       // with repetition: that is the weight
    sample_surface(a, 600, [&](size_t face, double u, double) { drawn.push_back(a.indices[face][std::min(int(u * 3.), 2)]); });
    if (drawn.empty() || b.vertices.empty())
        return {};

    std::vector<Vec3d> candidates = guesses;
    {
        std::vector<int> voters = drawn;
        std::sort(voters.begin(), voters.end());
        voters.erase(std::unique(voters.begin(), voters.end()), voters.end());
        // At most about 6 million pairs.
        const size_t step = 1 + voters.size() * b.vertices.size() / 6000000;
        struct Hash
        {
            size_t operator()(const std::array<int, 3> &k) const { return size_t(k[0]) * 73856093u ^ size_t(k[1]) * 19349663u ^ size_t(k[2]) * 83492791u; }
        };
        std::unordered_map<std::array<int, 3>, int, Hash> votes;
        for (size_t i = 0; i < voters.size(); i += step)
            for (const stl_vertex &q : b.vertices) {
                const Vec3d d = (q - a.vertices[size_t(voters[i])]).cast<double>() / Cell;
                ++votes[{ int(std::lround(d.x())), int(std::lround(d.y())), int(std::lround(d.z())) }];
            }
        std::vector<std::pair<int, std::array<int, 3>>> ranked;
        for (const auto &[key, n] : votes)
            ranked.emplace_back(n, key);
        const size_t top = std::min<size_t>(ranked.size(), 24);
        std::partial_sort(ranked.begin(), ranked.begin() + long(top), ranked.end(), std::greater<>());
        for (size_t i = 0; i < top; ++i)
            candidates.push_back(Vec3d(ranked[i].second[0], ranked[i].second[1], ranked[i].second[2]) * Cell);
    }

    const VertexGrid          coarse(b.vertices, Cell), fine(b.vertices, tolerance);
    std::vector<Displacement> out;
    for (Vec3d by : candidates) {
        // The vote is only good to the size of a cell. Take the median of what it stands for.
        std::array<std::vector<double>, 3> offsets;
        for (int v : drawn)
            if (const int hit = coarse.find(a.vertices[size_t(v)].cast<double>() + by); hit >= 0)
                for (int axis = 0; axis < 3; ++axis)
                    offsets[size_t(axis)].push_back(double(b.vertices[size_t(hit)][axis]) - double(a.vertices[size_t(v)][axis]));
        if (offsets[0].empty())
            continue;
        for (int axis = 0; axis < 3; ++axis) {
            auto &list = offsets[size_t(axis)];
            std::nth_element(list.begin(), list.begin() + long(list.size() / 2), list.end());
            by[axis] = list[list.size() / 2];
        }
        if (std::any_of(out.begin(), out.end(), [&by](const Displacement &d) { return (d.by - by).cwiseAbs().maxCoeff() < 1e-3; }))
            continue;
        size_t hits = 0;
        for (int v : drawn)
            hits += fine.find(a.vertices[size_t(v)].cast<double>() + by) >= 0;
        if (hits > 0)
            out.push_back({ by, double(hits) / double(drawn.size()) });
    }
    std::stable_sort(out.begin(), out.end(), [](const Displacement &l, const Displacement &r) { return l.share > r.share; });
    return out;
}

double surface_fit(const indexed_triangle_set &a, const indexed_triangle_set &b, const Vec3d &shift)
{
    if (a.indices.empty() || b.indices.empty())
        return 0.;
    const double limit = 0.02 * std::max(box_of(a).size().norm(), box_of(b).size().norm());
    auto         share = [limit](const indexed_triangle_set &from, const indexed_triangle_set &to, const Vec3d &by) {
        const auto       tree  = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(to.vertices, to.indices);
        constexpr size_t Count = 2000;
        size_t           close = 0;
        sample_surface(from, Count, [&](size_t face, double u, double v) {
            if (u + v > 1.) {
                u = 1. - u;
                v = 1. - v;
            }
            const auto &t = from.indices[face];
            const Vec3d p = from.vertices[t[0]].cast<double>() * (1. - u - v) + from.vertices[t[1]].cast<double>() * u + from.vertices[t[2]].cast<double>() * v + by;
            size_t      hit;
            Vec3f       point;
            const Vec3f q = p.cast<float>();
            close += AABBTreeIndirect::squared_distance_to_indexed_triangle_set(to.vertices, to.indices, tree, q, hit, point) <= float(limit * limit);
        });
        return double(close) / double(Count);
    };
    return std::min(share(a, b, shift), share(b, a, -shift));
}

double stayed_across(const indexed_triangle_set &a, const indexed_triangle_set &b, const Vec3d &shift, const Vec3d &move, double tolerance)
{
    if (a.indices.empty() || b.indices.empty() || move.norm() <= tolerance)
        return 0.;
    const Slic3r::BoundingBoxf3 before = box_of(a), after = box_of(b);
    for (int axis = 0; axis < 3; ++axis)
        if (std::abs(move[axis]) > tolerance && std::abs(before.min[axis] + shift[axis] - after.min[axis]) > tolerance && std::abs(before.max[axis] + shift[axis] - after.max[axis]) > tolerance)
            return 0.;
    const auto normal = [](const indexed_triangle_set &its, size_t face) {
        const auto &t = its.indices[face];
        const Vec3d p = its.vertices[size_t(t[0])].cast<double>();
        return Vec3d((its.vertices[size_t(t[1])].cast<double>() - p).cross(its.vertices[size_t(t[2])].cast<double>() - p).normalized());
    };
    const Vec3d          direction = move.normalized();
    indexed_triangle_set across;
    across.vertices = a.vertices;
    for (size_t face = 0; face < a.indices.size(); ++face)
        if (std::abs(normal(a, face).dot(direction)) > 0.5)
            across.indices.push_back(a.indices[face]);
    if (across.indices.empty())
        return 0.;
    const auto       tree  = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(b.vertices, b.indices);
    constexpr size_t Count = 2000;
    size_t           still = 0;
    sample_surface(across, Count, [&](size_t face, double u, double v) {
        if (u + v > 1.) {
            u = 1. - u;
            v = 1. - v;
        }
        const auto &t = across.indices[face];
        const Vec3d p = across.vertices[size_t(t[0])].cast<double>() * (1. - u - v) + across.vertices[size_t(t[1])].cast<double>() * u + across.vertices[size_t(t[2])].cast<double>() * v + shift;
        size_t      hit;
        Vec3f       point;
        const Vec3f q = p.cast<float>();
        if (AABBTreeIndirect::squared_distance_to_indexed_triangle_set(b.vertices, b.indices, tree, q, hit, point) <= float(tolerance * tolerance))
            still += normal(b, hit).dot(normal(across, face)) > 0.9;
    });
    return double(still) / double(Count);
}

} // namespace Onslicer
