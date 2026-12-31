// Parts that were split into their bodies: which body is which, and recording a split.
#include "Random.hpp"
#include "RecutDetail.hpp"
#include "RecutRemember.hpp"

#include "../Geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <tuple>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>

namespace Slic3r { namespace Recut {

using Geometry::translation_transform;

// One number for the shape: a sum over the surface with weights that favour no axis and no direction, so that turning or
// mirroring a body changes it. In mm, as the center.
static double form_of(const indexed_triangle_set &shell, const Vec3d &center)
{
    const Vec3d along(0.4142, 0.7321, 0.2361), squares(0.6458, 0.3166, 0.8730), products(0.5826, 0.2915, 0.7446);
    const double size = std::max(used_bounding_box(shell).size().norm(), 1e-9);
    double       sum = 0., area = 0.;
    for (const stl_triangle_vertex_indices &f : shell.indices) {
        const Vec3d  p = shell.vertices[f[0]].cast<double>() - center, q = shell.vertices[f[1]].cast<double>() - center, r = shell.vertices[f[2]].cast<double>() - center;
        const double a = face_area(shell, f);
        // The middles of the edges give the exact integral of a square over a triangle.
        for (const Vec3d &m : { Vec3d(0.5 * (p + q)), Vec3d(0.5 * (q + r)), Vec3d(0.5 * (r + p)) })
            sum += a / 3. * (along.dot(m) + (squares.dot(m.cwiseProduct(m)) + products.dot(m.cwiseProduct(Vec3d(m.y(), m.z(), m.x())))) / size);
        area += a;
    }
    return area > 0. ? sum / area : 0.;
}
static constexpr double SameForm = 0.001; // mm; rounding gives 0.00001 in 500 real bodies

BodyMark mark_of(const indexed_triangle_set &shell)
{
    const Vec3d center = used_bounding_box(shell).center();
    return { center, mesh_volume(shell) < 0. ? -mesh_area(shell) : mesh_area(shell), form_of(shell, center) };
}

bool same_mark(const BodyMark &a, const BodyMark &b)
{
    return close_abs(a.center, b.center, 1e-3) && close_rel(a.area, b.area, 1e-4) && (!a.form || !b.form || std::abs(*a.form - *b.form) < SameForm);
}

// ---- Pieces --------------------------------------------------------------------------------

const std::vector<indexed_triangle_set> &Pieces::shells(int split)
{
    const auto it = m_shells.find(split);
    if (it != m_shells.end())
        return it->second;
    const Input &                     in     = m_journal.ops[split].inputs.front();
    const indexed_triangle_set *      parent = in.op < 0 ? &m_placed : mesh({ in.op, in.output });
    std::vector<indexed_triangle_set> out;
    if (parent) {
        if (m_work)
            m_work->split(parent->indices.size());
        keep(parent->indices.size());
        count_taken_apart();
        indexed_triangle_set in_out = *parent;
        if (const Transform3d t = m_journal.ops[split].I0 * in.X; t.matrix() != Transform3d::Identity().matrix()) {
            its_transform(in_out, t);
            if (t.linear().determinant() < 0.)
                its_flip_triangles(in_out);
        }
        out = split_shells(normalized(std::move(in_out)));
    }
    return m_shells[split] = std::move(out);
}

const std::vector<BodyMark> &Pieces::marks(int split)
{
    if (const auto it = m_marks.find(split); it != m_marks.end())
        return it->second;
    std::vector<BodyMark> out;
    for (const indexed_triangle_set &shell : shells(split))
        out.push_back(mark_of(shell));
    count_marks(out.size());
    return m_marks[split] = std::move(out);
}

const std::vector<int> &Pieces::chosen(OutputId id)
{
    const auto it = m_chosen.find(id);
    if (it != m_chosen.end())
        return it->second;
    const std::vector<indexed_triangle_set> &all = shells(id.first);
    const std::vector<Generation> &          gens = m_journal.ops[id.first].outputs[id.second].gens;
    std::vector<int>                         out;
    // The newest one that is not younger than this version. Later ones know nothing about it.
    const auto gen = std::find_if(gens.rbegin(), gens.rend(), [this](const Generation &g) { return g.version <= m_version; });
    if (gen != gens.rend() && gen->all)
        for (size_t i = 0; i < all.size(); ++i)
            out.push_back(int(i));
    else if (gen != gens.rend() && !gen->gone) {
        for (const BodyMark &m : gen->bodies) {
            struct Fit { int shell; double center, form; };
            std::vector<Fit> fits;
            for (size_t i = 0; i < all.size(); ++i) {
                const BodyMark &n = marks(id.first)[i];
                // The same mesh gives the same bodies, apart from rounding.
                if (const double d = (n.center - m.center).norm(); d < 0.02 && (n.area < 0.) == (m.area < 0.) && close_rel(n.area, m.area, 1e-3) && std::find(out.begin(), out.end(), int(i)) == out.end())
                    fits.push_back({ int(i), d, m.form ? std::abs(*n.form - *m.form) : 0. });
            }
            if (fits.size() > 1 && !m.form && gen->bodies.size() == 1) {
                // A record of an older build. The fingerprint of the part itself tells more.
                for (Fit &f : fits) {
                    const Fingerprint is = fingerprint(translated(all[size_t(f.shell)], -gen->c));
                    f.form = (is.bb_max - gen->fp.bb_max).norm() + (is.centroid - gen->fp.centroid).norm() + (is.second_moments - gen->fp.second_moments).norm() / std::max(gen->fp.volume * gen->fp.bb_max.norm(), 1e-9);
                }
            }
            std::sort(fits.begin(), fits.end(), [](const Fit &a, const Fit &b) { return std::tie(a.form, a.center, a.shell) < std::tie(b.form, b.center, b.shell); });
            // Half a piece would be worse than none, and so would the body of another part. Two that are the same in all of
            // this are the same body twice, or nothing is left that could tell them apart.
            if (fits.empty() || (m.form && fits.front().form > SameForm) ||
                (fits.size() > 1 && fits[1].form - fits.front().form < SameForm && !compare(all[size_t(fits[0].shell)], all[size_t(fits[1].shell)]).within(2e-3, 2.)))
                return m_chosen[id] = {};
            out.push_back(fits.front().shell);
        }
    }
    std::sort(out.begin(), out.end());
    return m_chosen[id] = std::move(out);
}

const indexed_triangle_set *Pieces::mesh(OutputId id)
{
    if (const auto it = m_meshes.find(id); it != m_meshes.end())
        return it->second ? &*it->second : nullptr;
    std::optional<indexed_triangle_set> out;
    if (m_journal.ops[id.first].mode == Mode::Split) {
        for (int i : chosen(id)) {
            if (!out)
                out.emplace();
            its_merge(*out, shells(id.first)[size_t(i)]);
        }
        // A void that became a part of its own is turned inside out, as TriangleMesh::split() does.
        if (out && mesh_volume(*out) < 0.)
            its_flip_triangles(*out);
    } else {
        // The bodies of the last split, and the cuts after it.
        OutputId from { -1, -1 };
        for (const Input *in = &m_journal.ops[id.first].inputs[m_journal.ops[id.first].outputs[id.second].input]; in->op >= 0;
             in = &m_journal.ops[in->op].inputs[m_journal.ops[in->op].outputs[in->output].input])
            if (m_journal.ops[in->op].mode == Mode::Split) {
                from = { in->op, in->output };
                break;
            }
        if (const indexed_triangle_set *base = from.first < 0 ? &m_placed : mesh(from))
            out = apply_view(derive_view(m_journal, id.first, id.second, from), *base, m_snap, m_work);
    }
    if (out)
        keep(out->indices.size());
    const auto &stored = m_meshes[id] = std::move(out);
    return stored ? &*stored : nullptr;
}

// ---- Which body is which -------------------------------------------------------------------

static Vec3d normal(const indexed_triangle_set &its, size_t f)
{
    const Vec3d p = its.vertices[its.indices[f][0]].cast<double>(), q = its.vertices[its.indices[f][1]].cast<double>(), r = its.vertices[its.indices[f][2]].cast<double>();
    return Vec3d((q - p).cross(r - p).normalized());
}

// Across a flat body: its top and bottom are at least half of its surface.
static std::optional<Vec3d> flat_direction(const indexed_triangle_set &its)
{
    // Around holes the top consists of many small triangles, so the sum by direction counts.
    std::map<std::array<long, 3>, double> by_direction;
    double                                most = 0., total = 0., along = 0.;
    Vec3d                                 up   = Vec3d::Zero();
    for (size_t f = 0; f < its.indices.size(); ++f) {
        const Vec3d  n    = normal(its, f);
        const double area = face_area(its, its.indices[f]);
        if (!n.allFinite())
            continue;
        total += area;
        std::array<long, 3> key { std::lround(n.x() * 100.), std::lround(n.y() * 100.), std::lround(n.z() * 100.) };
        if (key < std::array<long, 3> { 0, 0, 0 })
            key = { -key[0], -key[1], -key[2] };
        if (const double sum = by_direction[key] += area; sum > most) {
            most = sum;
            up   = n;
        }
    }
    if (total <= 0.)
        return {};
    for (size_t f = 0; f < its.indices.size(); ++f)
        if (std::abs(normal(its, f).dot(up)) > 0.99)
            along += face_area(its, its.indices[f]);
    return along >= 0.5 * total ? std::optional<Vec3d>(up) : std::nullopt;
}

// Share of the surface of `a` that lies on `b` and looks the same way. The common face of two touching bodies looks
// the other way in each. With `flat`, only the faces around a flat body count.
static double shared_surface(const indexed_triangle_set &a, const indexed_triangle_set &b, const Tree &tree, double limit, const std::optional<Vec3d> &flat = {})
{
    std::vector<double> prefix;
    double              total = 0.;
    for (size_t f = 0; f < a.indices.size(); ++f)
        prefix.push_back(total += flat && std::abs(normal(a, f).dot(*flat)) > 0.99 ? 0. : face_area(a, a.indices[f]));
    if (total <= 0.)
        return 0.;
    constexpr size_t N = 1000;
    Random           rng(1);
    size_t           hits = 0;
    for (size_t i = 0; i < N; ++i) {
        const size_t f = std::min(size_t(std::upper_bound(prefix.begin(), prefix.end(), (double(i) + rng.unit()) / double(N) * total) - prefix.begin()), prefix.size() - 1);
        double       u = rng.unit();
        double       v = rng.unit();
        if (u + v > 1.) { u = 1. - u; v = 1. - v; }
        const Vec3d  p0 = a.vertices[a.indices[f][0]].cast<double>(), p1 = a.vertices[a.indices[f][1]].cast<double>(), p2 = a.vertices[a.indices[f][2]].cast<double>();
        size_t       hit = 0;
        Vec3d        point;
        const double d2 = AABBTreeIndirect::squared_distance_to_indexed_triangle_set(b.vertices, b.indices, tree, Vec3d(p0 + u * (p1 - p0) + v * (p2 - p0)), hit, point);
        hits += d2 >= 0. && d2 <= limit * limit && normal(b, hit).dot(normal(a, f)) > 0.9;
    }
    return double(hits) / double(N);
}

double box_overlap(const BoundingBoxf3 &a, const BoundingBoxf3 &b)
{
    const double common = (a.max.cwiseMin(b.max) - a.min.cwiseMax(b.min)).cwiseMax(0.).prod();
    return common / std::max(a.size().prod() + b.size().prod() - common, 1e-9);
}

ShellLinks link_shells(const std::vector<indexed_triangle_set> &old_shells, const std::vector<indexed_triangle_set> &new_shells)
{
    constexpr double On    = 0.05; // mm
    constexpr double Alike = 0.9;  // the same shape in another size; of a sleeve on a solid pin it is 0.73
    struct Shell { BoundingBoxf3 box; Fingerprint fp; Tree tree; bool is_void; };
    auto measure = [](const std::vector<indexed_triangle_set> &all) {
        std::vector<Shell> out;
        for (const indexed_triangle_set &s : all)
            out.push_back({ used_bounding_box(s), fingerprint(s), build_tree(s), mesh_volume(s) < 0. });
        return out;
    };
    const std::vector<Shell> old = measure(old_shells), now = measure(new_shells);
    ShellLinks               out;
    out.now.resize(old.size());
    out.moved.assign(old.size(), Vec3d::Zero());
    out.ambiguous.assign(old.size(), 0);
    out.sure.assign(old.size(), 0);
    out.guess.assign(old.size(), 0);
    std::vector<char> taken(now.size(), 0);
    auto              link = [&](size_t i, size_t j) { out.now[i].push_back(int(j)); taken[j] = 1; };
    auto              near_box = [&](const BoundingBoxf3 &a, const BoundingBoxf3 &b) {
        return ((a.min.array() - On) <= b.max.array()).all() && ((b.min.array() - On) <= a.max.array()).all();
    };

    // The same body at the same place.
    for (size_t i = 0; i < old.size(); ++i)
        for (size_t j = 0; j < now.size() && out.now[i].empty(); ++j)
            if (!taken[j] && old[i].is_void == now[j].is_void && old[i].fp.facets == now[j].fp.facets && close_rel(old[i].fp.volume, now[j].fp.volume, 1e-5) &&
                close_abs(old[i].box.min, now[j].box.min, 1e-3) && close_abs(old[i].box.max, now[j].box.max, 1e-3) && close_abs(old[i].fp.centroid, now[j].fp.centroid, 1e-3))
                link(i, j);
    auto same = [&](size_t i, size_t j) {
        return old[i].is_void == now[j].is_void && close_abs(old[i].box.size(), now[j].box.size(), 0.02) && close_rel(old[i].fp.volume, now[j].fp.volume, 1e-3) &&
               close_rel(old[i].fp.area, now[j].fp.area, 1e-3) &&
               close_abs(old[i].fp.centroid - old[i].box.center(), now[j].fp.centroid - now[j].box.center(), 0.02);
    };
    // Half of its surface is where it was, or half of the new surface is old. One can become several and the reverse.
    std::vector<std::vector<char>> on(old.size(), std::vector<char>(now.size(), 0)), twin = on;
    for (size_t i = 0; i < old.size(); ++i)
        for (size_t j = 0; j < now.size() && out.now[i].empty(); ++j)
            if (!taken[j] && old[i].is_void == now[j].is_void) {
                twin[i][j] = same(i, j);
                on[i][j]   = near_box(old[i].box, now[j].box) && (shared_surface(old_shells[i], new_shells[j], now[j].tree, On) >= 0.5 || shared_surface(new_shells[j], old_shells[i], old[i].tree, On) >= 0.5);
            }
    // Flat bodies in one layer have more than half of their surface on whatever is there now, and nobody would hear of it.
    // Two things tell more. First: an old shape that is there unchanged at another place has moved there. But a post can
    // also get the old size of its neighbour, which grew as well. So whatever is where the old one was has to have moved there, too.
    std::vector<char> left(old.size(), 0); // is at another place
    // Counted by new body, and kept up to date: a file can have thousands of equal bodies.
    std::vector<std::vector<size_t>> on_it(now.size()); // the old bodies that are where this one is
    std::vector<size_t>              twins_of(now.size(), 0), twins_left(now.size(), 0);
    for (size_t i = 0; i < old.size(); ++i)
        for (size_t j = 0; j < now.size(); ++j) {
            twins_of[j] += size_t(twin[i][j] != 0);
            if (on[i][j])
                on_it[j].push_back(i);
        }
    auto              arrived = [&](size_t j) { return twins_of[j] > 0 && twins_left[j] == twins_of[j]; };
    for (size_t i = 0; i < old.size(); ++i) {
        const auto j = std::find(twin[i].begin(), twin[i].end(), 1);
        left[i]      = j != twin[i].end() && size_t(std::count(twin[i].begin(), twin[i].end(), 1)) == twins_of[size_t(j - twin[i].begin())];
        for (size_t k = 0; k < now.size() && left[i]; ++k)
            twins_left[k] += size_t(twin[i][k] != 0);
    }
    // Two that changed places and one was edited: the other one lies on the edited one, too, but does not look like it.
    auto swapped = [&](size_t i, size_t j) {
        if (twin[i][j])
            return false;
        for (size_t t = 0; t < now.size(); ++t)
            for (size_t n = 0; n < on_it[t].size() && twin[i][t]; ++n)
                if (const size_t k = on_it[t][n]; k != i && !twin[k][t] && stretched_fit(old_shells[k], new_shells[t], Options().fit_distance) < Alike)
                    return stretched_fit(old_shells[i], new_shells[j], Options().fit_distance) < Alike;
        return false;
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = 0; i < old.size(); ++i)
            for (size_t j = 0; j < now.size() && left[i]; ++j) {
                bool stays = (on[i][j] || twin[i][j]) && !arrived(j) && !swapped(i, j);
                // The body that was there can have got this size, and then it is this one that is gone.
                for (size_t n = 0; n < on_it[j].size() && twin[i][j] && !stays; ++n)
                    stays = !left[on_it[j][n]] && stretched_fit(old_shells[on_it[j][n]], new_shells[j], Options().fit_distance) >= Alike;
                if (stays) {
                    left[i] = 0;
                    changed = true;
                    for (size_t k = 0; k < now.size(); ++k)
                        twins_left[k] -= size_t(twin[i][k] != 0);
                }
            }
    }
    // Second: an edit leaves some of the outline where it was. In real parts it was 0.75 and more.
    auto outline_stayed = [&](size_t i, size_t j) {
        // One flat body is enough: slots can make the other one less flat.
        std::optional<Vec3d> flat = flat_direction(old_shells[i]);
        if (!flat)
            flat = flat_direction(new_shells[j]);
        return !flat || shared_surface(old_shells[i], new_shells[j], now[j].tree, On, flat) >= 0.25 || shared_surface(new_shells[j], old_shells[i], old[i].tree, On, flat) >= 0.25;
    };
    for (size_t i = 0; i < old.size(); ++i)
        for (size_t j = 0; j < now.size(); ++j)
            if (on[i][j] && (twin[i][j] || (!left[i] && !arrived(j) && outline_stayed(i, j))))
                link(i, j);
    // One that became one with its neighbour has no outline left. It lies in the box of the new one.
    std::vector<std::pair<size_t, size_t>> merged;
    for (size_t i = 0; i < old.size(); ++i)
        for (size_t j = 0; j < now.size() && out.now[i].empty() && !left[i]; ++j)
            if (on[i][j] && taken[j] && !arrived(j) && (now[j].box.min.array() - On <= old[i].box.min.array()).all() && (now[j].box.max.array() + On >= old[i].box.max.array()).all())
                merged.emplace_back(i, j);
    for (const auto &[i, j] : merged)
        link(i, j);
    // The same shape at another place.
    std::vector<std::vector<size_t>> twins(old.size());
    std::vector<int>                 wanted(now.size(), 0);
    for (size_t i = 0; i < old.size(); ++i)
        if (out.now[i].empty())
            for (size_t j = 0; j < now.size(); ++j)
                if (!taken[j] && same(i, j)) {
                    twins[i].push_back(j);
                    ++wanted[j];
                }
    for (size_t i = 0; i < old.size(); ++i) {
        if (twins[i].size() == 1 && wanted[twins[i].front()] == 1) {
            link(i, twins[i].front());
            out.moved[i] = now[twins[i].front()].box.center() - old[i].box.center();
        } else if (!twins[i].empty())
            out.ambiguous[i] = 1;
    }
    for (size_t i = 0; i < old.size(); ++i)
        out.sure[i] = !out.now[i].empty();
    // It changed all over, but it is still there: the best overlap, both ways. First the bodies that only have another
    // size: a sleeve around a pin overlaps the thicker pin more than the old pin does. Another shape is always a guess:
    // different bodies of one real file share up to 0.70 of their boxes, and versions of one body as little as 0.36.
    struct Edge { size_t i, j; double overlap; bool alike; };
    std::vector<Edge> edges;
    for (size_t i = 0; i < old.size(); ++i)
        if (out.now[i].empty() && !out.ambiguous[i])
            for (size_t j = 0; j < now.size(); ++j)
                if (!taken[j] && old[i].is_void == now[j].is_void)
                    if (const double o = box_overlap(old[i].box, now[j].box); o > 0.2)
                        edges.push_back({ i, j, o, stretched_fit(old_shells[i], new_shells[j], Options().fit_distance) >= Alike });
    std::stable_sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) { return a.overlap > b.overlap; });
    for (bool alike : { true, false }) {
        std::vector<Edge> open;
        std::copy_if(edges.begin(), edges.end(), std::back_inserter(open), [&](const Edge &e) { return out.now[e.i].empty() && !taken[e.j]; });
        for (const Edge &e : open)
            if (e.alike == alike && out.now[e.i].empty() && !taken[e.j]) {
                // Every other new body is a rival. Another old body is none when it has another shape, as that sleeve.
                const bool rival = std::any_of(open.begin(), open.end(), [&e](const Edge &o) { return (o.i == e.i && o.j != e.j) || (o.i != e.i && o.j == e.j && o.alike == e.alike); });
                out.guess[e.i]   = !old[e.i].is_void && (rival || !alike);
                link(e.i, e.j);
            }
    }
    out.slid.assign(old.size(), 0);
    for (size_t i = 0; i < old.size(); ++i)
        if (out.now[i].size() == 1 && out.moved[i] == Vec3d::Zero())
            if (const size_t j = size_t(out.now[i].front()); same(i, j))
                out.slid[i] = !close_abs(old[i].box.center(), now[j].box.center(), Options().moved_distance);
    return out;
}

// The shells that a volume is made of when its mesh is moved by c.
static std::vector<int> claim_shells(const std::vector<indexed_triangle_set> &shells, const std::vector<BodyMark> &marks, const std::vector<char> &taken, const std::vector<indexed_triangle_set> &parts, const Vec3d &c)
{
    std::vector<int> out;
    for (const indexed_triangle_set &part : parts) {
        const BodyMark m    = mark_of(part);
        int            best = -1;
        for (size_t i = 0; i < shells.size() && best < 0; ++i)
            if (!taken[i] && std::find(out.begin(), out.end(), int(i)) == out.end() && close_rel(std::abs(marks[i].area), std::abs(m.area), 1e-4) && close_abs(marks[i].center, m.center + c, 5e-3) &&
                compare(translated(part, c), shells[i]).within(2e-3, 2.)) // the volume may have the other sign
                best = int(i);
        if (best < 0)
            return {};
        out.push_back(best);
    }
    std::sort(out.begin(), out.end());
    return out;
}
// The exact shift, free of the rounding in the volume matrices.
static Vec3d shift_of(const std::vector<BodyMark> &marks, const std::vector<int> &mine, const std::vector<indexed_triangle_set> &parts)
{
    Vec3d out = Vec3d::Zero();
    for (int i : mine)
        out += marks[size_t(i)].center / double(mine.size());
    for (const indexed_triangle_set &p : parts)
        out -= mark_of(p).center / double(parts.size());
    return out;
}

// ---- Parts of a split without a record -----------------------------------------------------

static constexpr const char *MeshEndings[] = { ".stl", ".step", ".stp", ".obj", ".3mf", ".amf" };
// "a.stl" and "a" for "a.stl".
static bool is_name_of(const std::string &name, const std::string &file)
{
    return !file.empty() && (boost::algorithm::iequals(name, file) || boost::algorithm::iequals(name, file.substr(0, file.find_last_of('.'))));
}
static bool is_mesh_name(const std::string &name)
{
    return std::any_of(std::begin(MeshEndings), std::end(MeshEndings), [&name](const char *end) { return boost::algorithm::iends_with(name, end); });
}
namespace {
struct NameParts { std::string stem; int number { 0 }; };
}
// "a.stl" and 2 for "a.stl_2". No number for "a.stl_1_2": that part was split again, and the number is about that.
static NameParts name_parts(const ModelVolume &v, const std::string &file)
{
    auto cut_number = [](std::string &name) {
        const size_t end = name.find_last_not_of("0123456789");
        if (end == std::string::npos || end + 1 >= name.size() || name.size() - end > 7 || end == 0 || name[end] != '_')
            return 0;
        const int out = std::atoi(name.c_str() + end + 1);
        name.resize(end);
        return out;
    };
    auto parts_of = [&](std::string name) {
        const int number = is_name_of(name, file) ? 0 : cut_number(name);
        const bool once  = number > 0 && (is_name_of(name, file) || cut_number(name) == 0);
        return NameParts { name, once ? number : 0 };
    };
    const ModelObject *object = v.get_object();
    const NameParts    own    = parts_of(v.name);
    if (own.number > 0 || !object || object->volumes.size() != 1)
        return own;
    // Before 1.10 the program gave the number only to the object.
    const NameParts of_object = parts_of(object->name);
    return of_object.number > 0 ? of_object : own;
}

bool is_from_other_file(const ModelVolume &v, const std::string &file)
{
    const NameParts n = name_parts(v, file);
    return !is_name_of(n.stem, file) && is_mesh_name(n.stem);
}

std::vector<BodyMatch> match_bodies(const std::vector<const ModelVolume *> &volumes, const indexed_triangle_set &file, const std::string &name)
{
    const FileBodies                         in_file = bodies_of(file);
    const std::vector<indexed_triangle_set> &shells  = in_file.bodies;
    std::vector<BodyMark>                    marks;
    for (const indexed_triangle_set &s : shells)
        marks.push_back(mark_of(s));
    // The bodies by their number, from 1, without the smallest ones. None when two bodies share an edge: a number does not count
    // then.
    std::vector<int> counted;
    for (size_t i = 0; i < shells.size() && !in_file.any_touch(); ++i)
        if (std::abs(mesh_volume(shells[i])) >= 0.01)
            counted.push_back(int(i));

    struct Way { std::vector<int> bodies; Vec3d shift; };
    struct Part { const ModelVolume *v; std::vector<Way> ways; int number; int way; MatchedBy by; };
    std::vector<Part>       parts;
    const std::vector<char> none(shells.size(), 0);
    // A number is about the file that the name begins with. When none has the name of this file, the user may have picked it
    // under another name, so then the one name that all have will do.
    std::set<std::string> stems;
    bool                  known = false;
    for (const ModelVolume *v : volumes) {
        const NameParts n = name_parts(*v, name);
        known |= is_name_of(n.stem, name);
        if (n.number > 0)
            stems.insert(boost::algorithm::to_lower_copy(n.stem));
    }
    for (const ModelVolume *v : volumes) {
        const NameParts n    = name_parts(*v, name);
        const bool      mine = is_name_of(n.stem, name);
        Part            part { v, {}, mine || (!known && stems.size() == 1) ? n.number : 0, -1, MatchedBy::Shape };
        if (known && !mine && is_mesh_name(n.stem)) { // from another file, whatever its shape
            parts.push_back(std::move(part));
            continue;
        }
        const std::vector<indexed_triangle_set> own = split_shells(normalized(v->mesh().its));
        const BodyMark                          lead = own.empty() ? BodyMark() : mark_of(own.front());
        for (size_t i = 0; i < shells.size() && !own.empty() && own.size() <= shells.size(); ++i)
            if (close_rel(std::abs(marks[i].area), std::abs(lead.area), 1e-4))
                if (std::vector<int> mine = claim_shells(shells, marks, none, own, marks[i].center - lead.center);
                    !mine.empty() && std::none_of(part.ways.begin(), part.ways.end(), [&mine](const Way &w) { return w.bodies == mine; })) {
                    const Vec3d shift = shift_of(marks, mine, own);
                    part.ways.push_back({ std::move(mine), shift });
                }
        if (part.ways.size() == 1)
            part.way = 0;
        parts.push_back(std::move(part));
    }
    auto counted_as = [&](const Part &p) {
        if (p.number > 0 && p.number <= int(counted.size()))
            for (size_t w = 0; w < p.ways.size(); ++w)
                if (p.ways[w].bodies == std::vector<int> { counted[size_t(p.number - 1)] })
                    return int(w);
        return -1;
    };
    // The numbers are of another file or were changed when one is too high, or wrong where the shape tells.
    const bool numbers = std::none_of(parts.begin(), parts.end(), [&](const Part &p) { return p.number > int(counted.size()) || (p.way == 0 && p.number > 0 && counted_as(p) != 0); });

    // Where the file would be. For parts that nobody moved since the split it is the same place.
    auto by_place = [&](bool world) {
        auto file_at = [world](const Part &p, const Way &w) {
            const ModelObject *object = p.v->get_object();
            return Transform3d((world && object && !object->instances.empty() ? object->instances.front()->get_matrix() : Transform3d(Transform3d::Identity())) * p.v->get_matrix() * translation_transform(-w.shift));
        };
        std::vector<int> found(parts.size(), -1);
        for (size_t i = 0; i < parts.size(); ++i) {
            if (parts[i].way >= 0 || parts[i].ways.empty())
                continue;
            size_t most  = 0;
            bool   twice = false;
            for (size_t w = 0; w < parts[i].ways.size(); ++w) {
                const Transform3d at = file_at(parts[i], parts[i].ways[w]);
                size_t            n  = 0;
                for (size_t k = 0; k < parts.size(); ++k) {
                    const bool together = parts[k].v->get_object() == parts[i].v->get_object();
                    if (k == i || together == world)
                        continue;
                    for (size_t x = 0; x < parts[k].ways.size(); ++x)
                        if (parts[k].way < 0 || parts[k].way == int(x)) {
                            const Transform3d other = file_at(parts[k], parts[k].ways[x]);
                            // Another body: a copy at the same place says nothing.
                            if (parts[k].ways[x].bodies != parts[i].ways[w].bodies && (other.linear() - at.linear()).cwiseAbs().maxCoeff() < 1e-5 && close_abs(other.translation(), at.translation(), 0.01)) {
                                ++n;
                                break;
                            }
                        }
                }
                if (n > most) {
                    most     = n;
                    found[i] = int(w);
                    twice    = false;
                } else if (n == most && n > 0)
                    twice = true;
            }
            if (twice)
                found[i] = -1;
        }
        for (size_t i = 0; i < parts.size(); ++i)
            if (found[i] >= 0) {
                parts[i].way = found[i];
                parts[i].by  = world ? MatchedBy::ObjectPlace : MatchedBy::Place;
            }
    };
    by_place(false);
    for (Part &p : parts)
        if (p.way < 0 && numbers) {
            p.way = counted_as(p);
            p.by  = MatchedBy::Number;
        }
    by_place(true); // the last, as the user moves objects

    std::vector<BodyMatch> out;
    for (const Part &p : parts) {
        BodyMatch m;
        m.unsure = p.way < 0 && !p.ways.empty();
        if (p.way >= 0) {
            const Way &w = p.ways[size_t(p.way)];
            for (int i : w.bodies)
                m.bodies.push_back(marks[size_t(i)]);
            m.shift = w.shift;
            m.by    = p.by;
            m.whole = w.bodies.size() == shells.size();
        }
        out.push_back(std::move(m));
    }
    return out;
}

// ---- Recording -----------------------------------------------------------------------------

RecordResult record_split(Recipe &recipe, const ModelVolume &before, const std::vector<ModelVolume *> &pieces, const CutSources &sources, const Options &options)
{
    if (!is_solid(before) || pieces.empty())
        return { -1, false, { Reason::SourceNotFound } };
    Recipe         next = recipe;
    Op             op;
    const CutInput from = input_of(next, before, sources, options);
    if (from.refused || !from.known)
        return { -1, false, { from.refused.value_or(Reason::SourceNotFound) } };
    const Vec3d    shift   = from.shift; // OUT = mesh of `before` + shift
    const int      version = from.version;
    Input          in      = from.input;
    in.X    = Transform3d::Identity();
    op.mode = Mode::Split;
    if (Op with = op; true) {
        with.inputs.push_back(in);
        if (chain_of(with, next.journal).cuts > MaxChain)
            return { -1, false, { Reason::SelfCheckFailed } };
    }
    op.inputs.push_back(in);

    // The bodies as a refresh will see them.
    Journal &   journal = next.journal;
    const int   index   = int(journal.ops.size());
    journal.ops.push_back(op);
    int               at = index;
    Reason            why = Reason::SelfCheckFailed;
    const bool        usable = in.op < 0 || has_view(journal, at = in.op, in.output);
    if (!usable && !journal.ops[at].notes.empty())
        why = journal.ops[at].notes.front();
    const int         root   = in.op < 0 ? in.solid : root_solid(journal, in.op, in.output);
    const auto        source = next.solids.find(journal.solids[root].versions[version].id);
    std::vector<indexed_triangle_set> shells;
    if (usable && source != next.solids.end())
        shells = Pieces(journal, translated(source->second, -journal.solids[root].versions[version].follow), version, options.plane_snap).shells(index);

    std::vector<Fingerprint> of_shell;
    std::vector<BodyMark>    marks;
    for (const indexed_triangle_set &s : shells) {
        of_shell.push_back(fingerprint(s));
        marks.push_back(mark_of(s));
    }
    std::vector<char> taken(shells.size(), 0);
    bool ok = !shells.empty();
    for (const ModelVolume *v : pieces) {
        const std::vector<indexed_triangle_set> parts = split_shells(normalized(v->mesh().its));
        Generation                              gen;
        gen.version = version;
        gen.fp      = fingerprint(v->mesh().its);
        std::vector<int> mine;
        if (ok && !parts.empty()) {
            // The program moves the volume by as much as it centers the mesh. That tells equal bodies apart.
            std::vector<Vec3d> tries { shift + v->get_offset() - before.get_offset(), shift };
            const BodyMark     lead = mark_of(parts.front());
            for (size_t i = 0; i < shells.size(); ++i)
                if (!taken[i] && close_rel(std::abs(marks[i].area), std::abs(lead.area), 1e-4))
                    tries.push_back(marks[i].center - lead.center);
            for (const Vec3d &c : tries)
                if (mine = claim_shells(shells, marks, taken, parts, c); !mine.empty()) {
                    gen.c = shift_of(marks, mine, parts);
                    break;
                }
        }
        ok &= !mine.empty();
        for (int i : mine) {
            taken[size_t(i)] = 1;
            gen.bodies.push_back(marks[size_t(i)]);
        }
        // An object that was split into its parts, not a part into its bodies: the piece is all of it.
        gen.all = pieces.size() == 1 && mine.size() == shells.size();
        op.outputs.push_back({ 0, true, "", v->get_object() ? v->get_object()->name : "", { gen } });
    }
    if (!ok) {
        op.mode = Mode::Unsupported;
        op.notes.push_back(why);
    }

    // Upstream gives one piece a new guid and the others none. A part that became an object keeps the one it had.
    std::set<std::string> guids;
    for (const Op &o : recipe.journal.ops)
        for (const Output &out : o.outputs)
            guids.insert(out.guid);
    for (size_t i = 0; i < pieces.size(); ++i) {
        if (guids.count(pieces[i]->ensure_part_guid()) > 0)
            pieces[i]->ensure_part_guid(true);
        guids.insert(pieces[i]->part_guid());
        op.outputs[i].guid = pieces[i]->part_guid();
    }
    journal.ops.back() = op;
    if (!has_room(journal))
        return { -1, false, { Reason::RecordFull } };
    // Upstream leaves this empty for the parts of a split. A cut and a refresh write it.
    for (size_t i = 0; i < pieces.size() && op.mode == Mode::Split; ++i)
        pieces[i]->source.mesh_offset = op.outputs[i].gens.front().c;
    recipe             = std::move(next);
    return { index, op.mode != Mode::Unsupported, op.notes };
}

}} // namespace Slic3r::Recut
