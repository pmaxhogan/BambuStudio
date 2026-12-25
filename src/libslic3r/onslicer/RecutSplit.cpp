// Parts that were split into their bodies: which body is which, and recording a split.
#include "RecutDetail.hpp"

#include "../Geometry.hpp"

#include <algorithm>
#include <cmath>
#include <random>

namespace Slic3r { namespace Recut {

using Geometry::translation_transform;

BodyMark mark_of(const indexed_triangle_set &shell)
{
    return { used_bounding_box(shell).center(), mesh_volume(shell) < 0. ? -mesh_area(shell) : mesh_area(shell) };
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
            int    best = -1;
            double at   = 0.02; // mm; the same mesh gives the same bodies, apart from rounding
            for (size_t i = 0; i < all.size(); ++i) {
                const BodyMark n = mark_of(all[i]);
                const double   d = (n.center - m.center).norm();
                if (d < at && (n.area < 0.) == (m.area < 0.) && close_rel(n.area, m.area, 1e-3) && std::find(out.begin(), out.end(), int(i)) == out.end()) {
                    best = int(i);
                    at   = d;
                }
            }
            if (best < 0)
                return m_chosen[id] = {}; // half a piece would be worse than none
            out.push_back(best);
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
            out = apply_view(derive_view(m_journal, id.first, id.second, from), *base, m_snap);
    }
    const auto &stored = m_meshes[id] = std::move(out);
    return stored ? &*stored : nullptr;
}

// ---- Which body is which -------------------------------------------------------------------

// Share of the surface of `a` that lies on `b` and looks the same way. The common face of two touching bodies looks
// the other way in each.
static double shared_surface(const indexed_triangle_set &a, const indexed_triangle_set &b, const Tree &tree, double limit)
{
    auto normal = [](const indexed_triangle_set &its, size_t f) {
        const Vec3d p = its.vertices[its.indices[f][0]].cast<double>(), q = its.vertices[its.indices[f][1]].cast<double>(), r = its.vertices[its.indices[f][2]].cast<double>();
        return Vec3d((q - p).cross(r - p).normalized());
    };
    std::vector<double> prefix;
    double              total = 0.;
    for (const stl_triangle_vertex_indices &f : a.indices)
        prefix.push_back(total += face_area(a, f));
    if (total <= 0.)
        return 0.;
    constexpr size_t                       N = 1000;
    std::mt19937                           rng(1);
    std::uniform_real_distribution<double> uniform(0., 1.);
    size_t                                 hits = 0;
    for (size_t i = 0; i < N; ++i) {
        const size_t f = std::min(size_t(std::upper_bound(prefix.begin(), prefix.end(), (double(i) + uniform(rng)) / double(N) * total) - prefix.begin()), prefix.size() - 1);
        double       u = uniform(rng), v = uniform(rng);
        if (u + v > 1.) { u = 1. - u; v = 1. - v; }
        const Vec3d  p0 = a.vertices[a.indices[f][0]].cast<double>(), p1 = a.vertices[a.indices[f][1]].cast<double>(), p2 = a.vertices[a.indices[f][2]].cast<double>();
        size_t       hit = 0;
        Vec3d        point;
        const double d2 = AABBTreeIndirect::squared_distance_to_indexed_triangle_set(b.vertices, b.indices, tree, Vec3d(p0 + u * (p1 - p0) + v * (p2 - p0)), hit, point);
        hits += d2 >= 0. && d2 <= limit * limit && normal(b, hit).dot(normal(a, f)) > 0.9;
    }
    return double(hits) / double(N);
}

ShellLinks link_shells(const std::vector<indexed_triangle_set> &old_shells, const std::vector<indexed_triangle_set> &new_shells)
{
    constexpr double On = 0.05; // mm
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
    // Half of its surface is where it was, or half of the new surface is old. One can become several and the reverse.
    const std::vector<char> settled = taken;
    for (size_t i = 0; i < old.size(); ++i) {
        if (!out.now[i].empty())
            continue;
        for (size_t j = 0; j < now.size(); ++j)
            if (!settled[j] && old[i].is_void == now[j].is_void && near_box(old[i].box, now[j].box) &&
                (shared_surface(old_shells[i], new_shells[j], now[j].tree, On) >= 0.5 || shared_surface(new_shells[j], old_shells[i], old[i].tree, On) >= 0.5))
                link(i, j);
    }
    // The same shape at another place.
    auto same = [&](size_t i, size_t j) {
        return old[i].is_void == now[j].is_void && close_abs(old[i].box.size(), now[j].box.size(), 0.02) && close_rel(old[i].fp.volume, now[j].fp.volume, 1e-3) &&
               close_rel(old[i].fp.area, now[j].fp.area, 1e-3) &&
               close_abs(old[i].fp.centroid - old[i].box.center(), now[j].fp.centroid - now[j].box.center(), 0.02);
    };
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
    // It changed all over, but it is still there: the best overlap, both ways.
    auto overlap = [&](size_t i, size_t j) {
        const Vec3d  common = (old[i].box.max.cwiseMin(now[j].box.max) - old[i].box.min.cwiseMax(now[j].box.min)).cwiseMax(0.);
        const double v      = common.prod();
        return v / std::max(old[i].box.size().prod() + now[j].box.size().prod() - v, 1e-9);
    };
    for (;;) {
        double best = 0.2;
        size_t bi = old.size(), bj = 0;
        for (size_t i = 0; i < old.size(); ++i)
            if (out.now[i].empty() && !out.ambiguous[i])
                for (size_t j = 0; j < now.size(); ++j)
                    if (!taken[j] && old[i].is_void == now[j].is_void)
                        if (const double o = overlap(i, j); o > best) {
                            best = o;
                            bi   = i;
                            bj   = j;
                        }
        if (bi == old.size())
            break;
        link(bi, bj);
    }
    return out;
}

// ---- Recording -----------------------------------------------------------------------------

RecordResult record_split(Recipe &recipe, const ModelVolume &before, const std::vector<ModelVolume *> &pieces, const SourceFiles &files, const Options &options)
{
    if (!is_solid(before) || pieces.empty())
        return { -1, false, { Reason::SourceNotFound } };
    Recipe next  = recipe;
    Vec3d  shift = Vec3d::Zero(); // OUT = mesh of `before` + shift
    bool   known = false;
    Op     op;
    op.mode    = Mode::Split;
    Input in   = input_of(next, before, files, options, known, &shift);
    in.X       = Transform3d::Identity();
    if (!known)
        return { -1, false, { Reason::SourceNotFound } };
    op.inputs.push_back(in);

    // The bodies as a refresh will see them.
    Journal &   journal = next.journal;
    const int   index   = int(journal.ops.size());
    int         version = 0;
    if (in.op >= 0) {
        const Match match = resolve(journal, before);
        version           = journal.ops[in.op].outputs[in.output].gens[match.generation].version;
    } else
        version = int(journal.solids[in.solid].versions.size()) - 1;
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
    // The shells that a volume is made of when its mesh is moved by c.
    auto claim = [&](const std::vector<indexed_triangle_set> &parts, const Vec3d &c) {
        std::vector<int> out;
        for (const indexed_triangle_set &part : parts) {
            const BodyMark m    = mark_of(part);
            int            best = -1;
            for (size_t i = 0; i < shells.size() && best < 0; ++i)
                if (!taken[i] && std::find(out.begin(), out.end(), int(i)) == out.end() && close_rel(std::abs(marks[i].area), std::abs(m.area), 1e-4) && close_abs(marks[i].center, m.center + c, 5e-3) &&
                    compare(translated(part, c), shells[i]).within(2e-3, 2.)) // the volume may have the other sign
                    best = int(i);
            if (best < 0)
                return std::vector<int>();
            out.push_back(best);
        }
        std::sort(out.begin(), out.end());
        return out;
    };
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
                if (mine = claim(parts, c); !mine.empty()) {
                    // The exact shift, free of the rounding in the volume matrices.
                    gen.c = Vec3d::Zero();
                    for (int i : mine)
                        gen.c += marks[size_t(i)].center / double(mine.size());
                    for (const indexed_triangle_set &p : parts)
                        gen.c -= mark_of(p).center / double(parts.size());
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
    recipe             = std::move(next);
    return { index, op.mode != Mode::Unsupported, op.notes };
}

}} // namespace Slic3r::Recut
