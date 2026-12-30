#include "Geometry.hpp"

#include "Files.hpp"

#include "libslic3r/AABBTreeIndirect.hpp"

#include <algorithm>
#include <array>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numeric>
#include <random>
#include <tuple>
#include <unordered_map>

using namespace Slic3r;

namespace Onslicer {

TriangleMesh load_mesh_file(const std::string &path)
{
    if (!boost::filesystem::is_regular_file(path)) {
        check_path(path);
        throw Error("there is no mesh file " + path);
    }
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

indexed_triangle_set load_as_exported(const std::string &content)
{
    const TempFolder folder;
    const std::string path = folder.path() + "/mesh.stl";
    write_file(path, content);
    return load_mesh_file(path).its;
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

// Random points on the surface, the same ones in every run and on every system. So no distributions of the standard library,
// which differ. The engine is the same everywhere.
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
        // In two steps: which argument of a call comes first is up to the compiler.
        const double u = uniform(), v = uniform();
        use(face, u, v);
    }
}

std::array<int, 3> sorted_by_first(int a, int b, int c)
{
    if (a <= b && a <= c)
        return { a, b, c };
    return b <= c ? std::array<int, 3>{ b, c, a } : std::array<int, 3>{ c, a, b };
}

} // namespace

// 16 up to 65535, and one more each time that the number doubles.
static size_t steps_to_find(size_t count)
{
    size_t bits = 0;
    for (; count > 0; count /= 2)
        ++bits;
    return std::max<size_t>(bits, 16);
}

size_t steps_to_sort(size_t count) { return count * steps_to_find(count) / 16; }

VertexGrid::VertexGrid(const std::vector<stl_vertex> &points, double tolerance, Work *work)
    : m_points(points), m_tolerance(tolerance), m_cell(std::max(4. * tolerance, 1e-6)), m_work(work), m_first(points.size())
{
    m_sorted.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        // Without a number for the cell find() does not come here. The bits have an order also when the coordinates have none.
        constexpr double Nowhere = std::numeric_limits<double>::infinity();
        Entry            entry{ { Nowhere, Nowhere, Nowhere }, {}, int(i) };
        for (int axis = 0; axis < 3; ++axis) {
            const float at = points[i][axis] == 0.f ? 0.f : points[i][axis]; // -0 is the same place
            std::memcpy(&entry.place[size_t(axis)], &at, sizeof(at));
        }
        if (const Vec3d p = points[i].cast<double>(); is_finite(p))
            entry.cell = { cell(p.x()), cell(p.y()), cell(p.z()) };
        m_sorted.push_back(entry);
    }
    std::sort(m_sorted.begin(), m_sorted.end(), [](const Entry &l, const Entry &r) { return std::tie(l.cell, l.place, l.index) < std::tie(r.cell, r.place, r.index); });
    // One of each place stays.
    size_t kept = 0;
    for (size_t i = 0; i < m_sorted.size(); ++i) {
        const Entry entry = m_sorted[i];
        if (kept == 0 || m_sorted[kept - 1].place != entry.place)
            m_sorted[kept++] = entry;
        m_first[size_t(entry.index)] = m_sorted[kept - 1].index;
    }
    m_sorted.resize(kept);
    m_search = (steps_to_find(kept) + 15) / 16;
}

bool VertexGrid::is_finite(const Vec3d &p) { return std::isfinite(p.x()) && std::isfinite(p.y()) && std::isfinite(p.z()); }

double VertexGrid::cell(double at) const { return std::floor(at / m_cell); }

int VertexGrid::find(const Vec3d &p) const
{
    if (!is_finite(p))
        return -1;
    int    best  = -1;
    double limit = m_tolerance;
    // A cell is four tolerances wide, so in each direction there are one or two to look at. Two above each other in z are next to
    // each other in the list.
    const Cell low{ cell(p.x() - m_tolerance), cell(p.y() - m_tolerance), cell(p.z() - m_tolerance) }, high{ cell(p.x() + m_tolerance), cell(p.y() + m_tolerance), cell(p.z() + m_tolerance) };
    for (int column = 0; column < 4; ++column) {
        const bool next_x = column & 1, next_y = column & 2;
        if ((next_x && high[0] == low[0]) || (next_y && high[1] == low[1]))
            continue;
        const double x = next_x ? high[0] : low[0], y = next_y ? high[1] : low[1];
        const Cell   first{ x, y, low[2] }, last{ x, y, high[2] };
        if (m_work)
            m_work->add(m_search);
        for (auto it = std::lower_bound(m_sorted.begin(), m_sorted.end(), first, [](const Entry &entry, const Cell &at) { return entry.cell < at; }); it != m_sorted.end() && it->cell <= last; ++it) {
            if (m_work)
                m_work->add(1);
            const double d = (m_points[size_t(it->index)].cast<double>() - p).cwiseAbs().maxCoeff();
            if (d < limit || (d == limit && (best < 0 || it->index < best))) {
                best  = it->index;
                limit = d;
            }
        }
    }
    return best;
}

bool same_mesh(const indexed_triangle_set &a, const indexed_triangle_set &b, const Vec3d &shift, double tolerance, Work *work)
{
    if (work)
        // Also a small one takes a while. The points of b and all triangles are put in order.
        work->add(1000 + a.vertices.size() + steps_to_sort(b.vertices.size()) + steps_to_sort(a.indices.size()) + steps_to_sort(b.indices.size()));
    if (a.indices.empty() || b.indices.empty())
        return false;
    // One vertex of b stands for all that are at the same place.
    const VertexGrid grid(b.vertices, tolerance, work);
    std::vector<int> of_a(a.vertices.size()), of_b(b.vertices.size());
    for (size_t i = 0; i < b.vertices.size(); ++i)
        of_b[i] = grid.first_at(i);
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

std::vector<Displacement> displacements(const indexed_triangle_set &a, const indexed_triangle_set &b, const std::vector<Vec3d> &guesses, double tolerance, Work *work)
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

    const VertexGrid          coarse(b.vertices, Cell, work), fine(b.vertices, tolerance, work);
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

} // namespace Onslicer
