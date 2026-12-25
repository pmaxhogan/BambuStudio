// Planning a refresh, and putting it into the model.
#include "RecutDetail.hpp"

#include "../Geometry.hpp"

#include <algorithm>
#include <set>

namespace Slic3r { namespace Recut {

using Geometry::translation_transform;

bool RefreshPlan::has(Reason reason) const
{
    return std::any_of(findings.begin(), findings.end(), [reason](const Finding &f) { return f.reason == reason; });
}

namespace {

struct Live { size_t object, volume; const ModelVolume *v; Match match; };

// Every volume that is, or may be, a recorded piece.
std::vector<Live> find_live(const Model &model, const Journal &journal)
{
    std::vector<Live>  out;
    std::set<OutputId> taken;
    // By guid first. What is found that way can not be meant by a volume that only looks alike.
    for (bool by_guid : { true, false })
        for (size_t o = 0; o < model.objects.size(); ++o)
            for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i) {
                const ModelVolume *v = model.objects[o]->volumes[i];
                if (std::any_of(out.begin(), out.end(), [v](const Live &l) { return l.v == v; }))
                    continue;
                const Match match = resolve(journal, *v, taken);
                const bool  guid  = match.how == Match::How::Guid || match.how == Match::How::Stale;
                if (match.how == Match::How::None || guid != by_guid)
                    continue;
                if (by_guid)
                    taken.insert({ match.op, match.output });
                out.push_back({ o, i, v, match });
            }
    std::sort(out.begin(), out.end(), [](const Live &a, const Live &b) { return std::tie(a.object, a.volume) < std::tie(b.object, b.volume); });
    return out;
}

// What to say about the size of a change. Without a finding it is a small one.
static std::optional<Finding> judge_change(double fit, double changed, bool clear, const Options &options)
{
    Finding out { Reason::SurfaceChanged };
    if (fit < options.min_fit && !clear)
        out = { options.same_part ? Reason::LargeChange : Reason::AnotherPart, Level::Silent, -1, -1, -1, -1, fit, options.min_fit, {} };
    else if (changed > options.max_surface_change)
        out = { Reason::SurfaceChanged, Level::Silent, -1, -1, -1, -1, changed, options.max_surface_change, {} };
    else
        return {};
    const auto it = options.levels.find(out.reason);
    out.level     = it != options.levels.end() ? it->second : out.reason == Reason::SurfaceChanged && clear ? Level::Silent : default_level(out.reason);
    return out;
}

struct Planner
{
    const Model &      model;
    const Recipe &     recipe;
    const Options &    options;
    RefreshPlan        plan;
    std::vector<Live>  live;

    void find(Reason reason, int solid, int op = -1, int output = -1, double value = 0., double limit = 0., std::optional<Level> policy = {}, int connector = -1)
    {
        for (const Finding &f : plan.findings)
            if (f.reason == reason && f.solid == solid && f.op == op && f.output == output && f.connector == connector)
                return;
        Level level = default_level(reason);
        if (const auto it = options.levels.find(reason); it != options.levels.end() && can_override(reason))
            level = it->second;
        level = policy.value_or(level);
        Finding f { reason, level, solid, op, output, connector, value, limit, {} };
        if (op >= 0 && output >= 0)
            f.object_name = recipe.journal.ops[op].outputs[output].object_name;
        plan.level = std::max(plan.level, level);
        plan.findings.push_back(std::move(f));
    }

    const indexed_triangle_set *mesh_of(const SolidVersion &version) const
    {
        const auto it = recipe.solids.find(version.id);
        return it == recipe.solids.end() ? nullptr : &it->second;
    }

    void plan_file(const std::string &name, const indexed_triangle_set &given);
    void plan_pieces(const SolidPlan &solid);
    void add_readings(int solid, int op, const ModelVolume &volume);
    // The version that the pieces were made from. The record is ahead of them when a refresh was undone by a program
    // that knows nothing about it. A piece that a refresh did not change passes for the newer version, so the oldest
    // of all pieces counts.
    int current_version(int solid) const
    {
        int version = int(recipe.journal.solids[solid].versions.size()) - 1;
        for (const Live &l : live)
            if (l.match.found() && root_solid(recipe.journal, l.match.op, l.match.output) == solid)
                version = std::min(version, recipe.journal.ops[l.match.op].outputs[l.match.output].gens[l.match.generation].version);
        return version;
    }
    void judge(const PieceSignals &s, int solid, int op, int output, bool is_live);
    void judge_connectors(int solid);
    std::vector<DroppedConnector> connector_volumes(int op, int connector) const;

    // Smallest value of both sides, by cut and connector.
    struct Fit { double was, is; int output; };
    std::map<std::pair<int, int>, Fit> connector_fit;
};

void Planner::plan_file(const std::string &name, const indexed_triangle_set &given)
{
    const Journal &   journal = recipe.journal;
    std::vector<int>  solids;
    for (int i = 0; i < int(journal.solids.size()); ++i)
        if (journal.solids[i].file == name && std::any_of(live.begin(), live.end(), [&](const Live &l) { return l.match.op >= 0 && root_solid(journal, l.match.op, l.match.output) == i; }))
            solids.push_back(i);
    if (solids.empty())
        return;
    const indexed_triangle_set file = normalized(given);

    std::optional<Vec3d>  moved, grew;
    std::set<std::string> ids;
    indexed_triangle_set  all_old;
    for (int i : solids)
        if (const SolidVersion &v = journal.solids[i].versions[current_version(i)]; mesh_of(v) && ids.insert(v.id).second)
            its_merge(all_old, *mesh_of(v));
    if (ids.count(content_id(file)) == 0)
        moved = frame_shift(all_old, file, options, &grew);

    for (int i : solids) {
        const Solid &       solid = journal.solids[i];
        const int           at    = current_version(i);
        const SolidVersion &last  = solid.versions[at];
        SolidPlan           next;
        next.solid  = i;
        next.moved  = moved;
        next.follow = last.follow;
        if (moved && options.moved_part == MovedPart::FollowPart)
            next.follow += *moved;

        if (const indexed_triangle_set *stored = mesh_of(last)) {
            const indexed_triangle_set old = translated(*stored, moved.value_or(Vec3d::Zero()));
            if (content_id(file) == last.id)
                next.mesh = file;
            else {
                const bool all    = solid.whole_file && options.new_bodies != NewBodyPolicy::Drop;
                Picked     picked = pick_bodies(old, file, all, options);
                next.fit          = source_fit(old, picked.solid, options.fit_distance);
                if (all && options.new_bodies == NewBodyPolicy::Auto && picked.new_bodies > 0 && next.fit < options.min_fit) {
                    Picked       without = pick_bodies(old, file, false, options);
                    const double fit     = source_fit(old, without.solid, options.fit_distance);
                    if (fit >= options.min_fit) {
                        picked   = std::move(without);
                        next.fit = fit;
                    }
                }
                next.mesh     = std::move(picked.solid);
                next.changed  = 1. - surface_agreement(old, next.mesh, options.surface_distance);
                next.size_old = used_bounding_box(old).size();
                next.size_new = used_bounding_box(next.mesh).size();
                if (solid.whole_file && picked.new_bodies > 0)
                    find(Reason::NewBodies, i, -1, -1, picked.new_bodies);
                if (next.mesh.indices.empty())
                    find(Reason::BodyNotFound, i);
                else if (picked.missing_bodies > 0)
                    find(Reason::BodyMissing, i, -1, -1, picked.missing_bodies);
            }
            const bool same = content_id(next.mesh) == last.id && next.follow == last.follow &&
                              std::all_of(live.begin(), live.end(), [&](const Live &l) {
                                  return !l.match.found() || root_solid(journal, l.match.op, l.match.output) != i ||
                                         journal.ops[l.match.op].outputs[l.match.output].gens[l.match.generation].version == at;
                              });
            if (same) {
                find(Reason::Unchanged, i);
                continue;
            }
            if (moved)
                find(Reason::PartMoved, i, -1, -1, moved->norm(), 0., options.moved_part == MovedPart::Ask ? std::optional<Level>(Level::Ask) : std::nullopt);
            if (grew)
                find(Reason::PartGrew, i, -1, -1, grew->norm());
            if (its_num_open_edges(next.mesh) > 0 && its_num_open_edges(*stored) == 0)
                find(Reason::SourceNotClosed, i, -1, -1, double(its_num_open_edges(next.mesh)));
        } else {
            find(Reason::OldSourceMissing, i);
            // Without the old solid nobody can say which bodies of the file it was.
            if (solid.whole_file)
                next.mesh = file;
            else
                next.fit = 0.;
        }
        plan_pieces(next);
        // After the pieces, which stand in for a missing old solid.
        if (mesh_of(last) == nullptr && solid.whole_file) {
            for (const PiecePlan &p : plan.pieces)
                if (root_solid(journal, p.op, p.output) == i) {
                    const Generation &         gen  = journal.ops[p.op].outputs[p.output].gens[p.generation];
                    const auto                 it   = std::find_if(live.begin(), live.end(), [&](const Live &l) { return l.v->id() == p.volume_id; });
                    const indexed_triangle_set old  = translated(it->v->mesh().its, gen.c);
                    const Cell                 cut  = faces_in_out(derive_view(journal, p.op, p.output));
                    const double               fit_range = options.fit_distance * used_bounding_box(old).size().norm();
                    next.fit = std::min({ next.fit, surface_agreement(old, p.mesh, fit_range, cut), surface_agreement(p.mesh, old, fit_range, cut) });
                }
        }
        const bool clear = options.same_part && mesh_of(last) && (next.fit < options.min_fit || next.changed > options.max_surface_change) &&
                           is_clear_change(translated(*mesh_of(last), moved.value_or(Vec3d::Zero())), next.mesh, options);
        if (const std::optional<Finding> f = judge_change(next.fit, next.changed, clear, options))
            find(f->reason, i, -1, -1, f->value, f->limit, f->level);
        plan.solids.push_back(std::move(next));
    }
}

void Planner::add_readings(int solid, int op, const ModelVolume &volume)
{
    const std::vector<Reading> &readings = recipe.journal.ops[op].readings;
    for (const Reading &r : readings) {
        auto it = std::find_if(plan.readings.begin(), plan.readings.end(), [&](const PlanReading &p) { return p.solid == solid && same_planes(p.reading.planes, r.planes); });
        if (it == plan.readings.end())
            it = plan.readings.insert(it, { solid, r, false, {}, {}, {} });
        it->used |= &r == &readings.front();
        it->reading.turn = std::min(it->reading.turn, r.turn);
        it->reading.ways = std::max(it->reading.ways, r.ways);
        it->volumes.push_back(volume.id());
        it->places.emplace_back(op, size_t(&r - readings.data()));
        if (const std::string &name = volume.get_object()->name; std::count(it->pieces.begin(), it->pieces.end(), name) == 0)
            it->pieces.push_back(name);
    }
    std::stable_sort(plan.readings.begin(), plan.readings.end(), [](const PlanReading &a, const PlanReading &b) {
        return std::make_tuple(a.solid, !a.used, -int(a.volumes.size()), a.reading.turn) < std::make_tuple(b.solid, !b.used, -int(b.volumes.size()), b.reading.turn);
    });
}

void Planner::plan_pieces(const SolidPlan &solid)
{
    const Journal &            journal = recipe.journal;
    const Solid &              record  = journal.solids[solid.solid];
    const indexed_triangle_set placed  = translated(solid.mesh, -solid.follow);
    auto old_solid = [&](int version) {
        const SolidVersion &v = record.versions[version];
        return mesh_of(v) ? std::optional<indexed_triangle_set>(translated(*mesh_of(v), -v.follow)) : std::nullopt;
    };

    std::set<OutputId>            seen;
    std::map<OutputId, PiecePlan> computed; // copies of a piece share the mesh

    for (const Live &l : live) {
        if (l.match.op < 0 || root_solid(journal, l.match.op, l.match.output) != solid.solid)
            continue;
        const OutputId id { l.match.op, l.match.output };
        seen.insert(id);

        // What the recorded cuts say about themselves.
        bool damaged = false;
        for (int op = l.match.op, output = l.match.output; op >= 0;) {
            const Op &o = journal.ops[op];
            // That a cut was inferred matters once. After the first refresh the user has seen the result.
            const bool seen_before = o.outputs[output].gens.size() > 1;
            for (Reason note : o.notes) {
                if (note == Reason::StockCutBroken) {
                    damaged = damaged || l.match.generation == 0;
                    continue; // of the whole cut; which piece it is comes below
                }
                std::optional<Level> level;
                if (seen_before && (note == Reason::InferredCut || note == Reason::InferredAmbiguous))
                    level = Level::Silent;
                else if (note == Reason::InferredAmbiguous) {
                    add_readings(solid.solid, op, *l.v);
                    if (options.levels.count(note) == 0)
                        level = has_likely(o.readings) ? Level::Warn : Level::Ask;
                }
                find(note, solid.solid, op, output, 0., 0., level);
            }
            if (o.mode == Mode::Unsupported && o.notes.empty())
                find(Reason::SelfCheckFailed, solid.solid, op, output);
            if (o.anchor == Anchor::Ask)
                find(Reason::AnchorUndecided, solid.solid, op, output);
            else if (o.anchor != Anchor::Absolute)
                find(Reason::AnchorNotSupported, solid.solid, op, output);
            const Input &in = o.inputs[o.outputs[output].input];
            op              = in.op;
            output          = in.output;
        }
        if (!l.match.found()) {
            find(l.match.how == Match::How::Stale ? Reason::PieceEdited : Reason::PieceAmbiguous, solid.solid, id.first, id.second);
            continue;
        }
        int at = id.first;
        if (!has_view(journal, at, id.second) || solid.mesh.indices.empty())
            continue;

        auto it = computed.find(id);
        if (it == computed.end()) {
            PiecePlan  p;
            const View view = derive_view(journal, id.first, id.second);
            p.solid         = solid.solid;
            p.op            = id.first;
            p.output        = id.second;
            p.mesh          = apply_view(view, placed, options.plane_snap);
            const Generation &gen = journal.ops[p.op].outputs[p.output].gens[l.match.generation];
            const auto        old = old_solid(gen.version);
            if (damaged && (!old || !same_piece(translated(l.v->mesh().its, gen.c), apply_view(view, *old, options.plane_snap), view)))
                find(Reason::StockCutBroken, solid.solid, p.op, p.output);
            p.signals = piece_signals(old ? apply_view(view, *old, options.plane_snap) : translated(l.v->mesh().its, gen.c), p.mesh, journal.ops[p.op], journal.ops[p.op].outputs[p.output].upper, faces_in_out(view));
            judge(p.signals, solid.solid, p.op, p.output, true);
            it = computed.emplace(id, std::move(p)).first;

            // The faces and connectors of earlier cuts of the same piece.
            const Input *in = &journal.ops[p.op].inputs[journal.ops[p.op].outputs[p.output].input];
            while (in->op >= 0) {
                const OutputId parent { in->op, in->output };
                if (seen.insert(parent).second && old) {
                    const View   v = derive_view(journal, parent.first, parent.second);
                    const Op &   o = journal.ops[parent.first];
                    judge(piece_signals(apply_view(v, *old, options.plane_snap), apply_view(v, placed, options.plane_snap), o, o.outputs[parent.second].upper, faces_in_out(v)), solid.solid, parent.first, parent.second, false);
                }
                in = &journal.ops[in->op].inputs[journal.ops[in->op].outputs[in->output].input];
            }
        }
        if (it->second.mesh.indices.empty())
            continue; // judge() has refused it
        PiecePlan p   = it->second;
        p.object_id   = model.objects[l.object]->id();
        p.volume_id   = l.v->id();
        p.object_name = model.objects[l.object]->name;
        p.generation  = l.match.generation;
        p.current     = fingerprint(l.v->mesh().its);
        plan.pieces.push_back(std::move(p));
    }
    judge_connectors(solid.solid);

    // Undo removes a cut from the project, but not from the journal. So only a cut that something is left of can
    // miss a piece. A piece that was cut again is there as long as one of its own pieces is.
    std::set<OutputId> there;
    for (const Live &l : live)
        for (int op = l.match.op, output = l.match.output; op >= 0 && there.insert({ op, output }).second;) {
            const Input &in = journal.ops[op].inputs[journal.ops[op].outputs[output].input];
            op              = in.op;
            output          = in.output;
        }
    for (int o = 0; o < int(journal.ops.size()); ++o) {
        const int  n    = int(journal.ops[o].outputs.size());
        const auto left = [&](int i) { return there.count({ o, i }) > 0; };
        bool       any  = false;
        for (int i = 0; i < n; ++i)
            any |= left(i);
        for (int i = 0; i < n; ++i)
            if (any && !left(i) && journal.ops[o].mode != Mode::Unsupported && root_solid(journal, o, i) == solid.solid)
                find(Reason::PieceMissing, solid.solid, o, i);
    }
}

void Planner::judge(const PieceSignals &s, int solid, int op, int output, bool is_live)
{
    if (s.empty) {
        if (is_live)
            find(Reason::PieceEmpty, solid, op, output);
        return;
    }
    if (s.outlines_old != s.outlines_new)
        find(Reason::SectionOutline, solid, op, output, s.outlines_new, s.outlines_old);
    else if (s.holes_old != s.holes_new)
        find(Reason::SectionOutline, solid, op, output, s.holes_new, s.holes_old);
    if (s.section_iou < options.min_section_iou)
        find(Reason::SectionChanged, solid, op, output, s.section_iou, options.min_section_iou);
    if (is_live) {
        if (s.shells_old != s.shells_new)
            find(Reason::ShellCount, solid, op, output, s.shells_new, s.shells_old);
        if (s.volume_change > options.max_volume_change)
            find(Reason::VolumeChanged, solid, op, output, s.volume_change, options.max_volume_change);
        if (s.open_edges_new > 0 && s.open_edges_old == 0 && !plan.has(Reason::SourceNotClosed))
            find(Reason::PieceNotClosed, solid, op, output, double(s.open_edges_new));
    }
    // The side where a connector fits worse decides, unless it did not fit there before either.
    for (size_t i = 0; i < s.connectors_new.size(); ++i) {
        const Fit  fit { s.connectors_old[i].along_depth, s.connectors_new[i].along_depth, output };
        const auto [it, first] = connector_fit.insert({ { op, int(i) }, fit });
        const bool was_bad = it->second.was < 0., is_bad = fit.was < 0.;
        if (!first && (was_bad != is_bad ? was_bad : fit.is < it->second.is))
            it->second = fit;
    }
}

void Planner::judge_connectors(int solid)
{
    // The two sides of an old cut were inferred one by one, so each has the connector in a cut of its own.
    struct Found { int op, connector; Fit fit; Vec3d pos, axis; bool drop; std::vector<DroppedConnector> volumes; };
    std::vector<Found> all;
    for (const auto &[key, fit] : connector_fit) {
        const auto [op, connector] = key;
        // It may be gone already: deleted by the user, or by an earlier refresh.
        std::vector<DroppedConnector> volumes = connector_volumes(op, connector);
        int                           at      = op;
        if (volumes.empty() || !has_view(recipe.journal, at, fit.output))
            continue;
        const Transform3d to_cad = derive_view(recipe.journal, op, fit.output).M.inverse();
        const Op &        o      = recipe.journal.ops[op];
        Found             found { op, connector, fit, to_cad * o.connectors[connector].pos, (to_cad.linear() * o.C.linear() * Vec3d::UnitZ()).normalized(), fit.is < 0. && fit.was >= 0., std::move(volumes) };
        const auto        twin = std::find_if(all.begin(), all.end(), [&found](const Found &f) { return (f.pos - found.pos).norm() < 0.1 && std::abs(f.axis.dot(found.axis)) > 0.9999; });
        if (twin == all.end()) {
            all.push_back(std::move(found));
            continue;
        }
        if (found.drop > twin->drop || (found.drop == twin->drop && found.fit.is < twin->fit.is))
            std::swap(found, *twin);
        twin->volumes.insert(twin->volumes.end(), found.volumes.begin(), found.volumes.end());
    }
    connector_fit.clear();
    for (Found &f : all) {
        std::string name = model.objects[f.volumes.front().object]->volumes[f.volumes.front().volume]->name;
        if (name.size() > 2 && recipe.journal.ops[f.op].connectors[f.connector].type == int(CutConnectorType::Dowel))
            if (const std::string end = name.substr(name.size() - 2); end == "_A" || end == "_B") // halves of the hole
                name.resize(name.size() - 2);
        plan.connectors.push_back({ f.op, f.connector, name, f.drop });
        if (!f.drop) {
            if (f.fit.is < options.min_connector_clearance && f.fit.is < f.fit.was - 0.05)
                find(Reason::ConnectorNearEdge, solid, f.op, f.fit.output, f.fit.is, options.min_connector_clearance, {}, f.connector);
            continue;
        }
        find(Reason::ConnectorSticksOut, solid, f.op, f.fit.output, f.fit.is, 0., {}, f.connector);
        for (DroppedConnector &d : f.volumes) {
            d.finding = plan.findings.size() - 1;
            if (std::none_of(plan.dropped.begin(), plan.dropped.end(), [&d](const DroppedConnector &o) { return o.volume_id == d.volume_id; }))
                plan.dropped.push_back(d);
        }
    }
}

// The live volumes of a connector, found by their place on the cut face: their names can be changed.
std::vector<DroppedConnector> Planner::connector_volumes(int op_idx, int connector) const
{
    const Journal &               journal = recipe.journal;
    const Op &                    op      = journal.ops[op_idx];
    const ConnectorDef &          def     = op.connectors[connector];
    const Vec3d                   center  = op.C.inverse() * def.pos;
    const double                  radius = def.radius + def.radius_tolerance, height = def.height + def.height_tolerance;
    std::vector<DroppedConnector> out;
    for (const Live &l : live) {
        if (!l.match.found())
            continue;
        // The piece itself, or one that was cut from it.
        int o = l.match.op, i = l.match.output;
        while (o >= 0 && o != op_idx) {
            const Input &in = journal.ops[o].inputs[journal.ops[o].outputs[i].input];
            o               = in.op;
            i               = in.output;
        }
        int at = l.match.op;
        if (o < 0 || !has_view(journal, at, l.match.output))
            continue;
        const Generation &gen = journal.ops[l.match.op].outputs[l.match.output].gens[l.match.generation];
        // Object frame -> OUT of the piece -> CAD -> OUT of the cut -> cut plane
        const Transform3d to_plane = op.C.inverse() * derive_view(journal, o, i).M * derive_view(journal, l.match.op, l.match.output).M.inverse() * translation_transform(gen.c) * l.v->get_matrix().inverse();
        const ModelObject &object  = *model.objects[l.object];
        for (size_t v = 0; v < object.volumes.size(); ++v) {
            const ModelVolume &volume = *object.volumes[v];
            if (is_solid(volume) || volume.mesh().empty())
                continue;
            const Transform3d t        = to_plane * volume.get_matrix();
            double            farthest = 0., depth = 0.;
            for (const Vec3d &p : points_of(volume.mesh().its)) {
                const Vec3d q = t * p - center;
                farthest      = std::max(farthest, q.head<2>().norm());
                depth         = std::max(depth, std::abs(q.z()));
            }
            // The bulge of a snap reaches a bit beyond the radius.
            if (farthest > 0.7 * def.radius && farthest < 1.35 * radius + 0.15 && depth < 2. * height + 0.5)
                out.push_back({ object.id(), volume.id(), l.object, v, 0 });
        }
    }
    return out;
}

} // namespace

SourceChange compare_source(const indexed_triangle_set &old_file, const indexed_triangle_set &new_file, const Options &options)
{
    SourceChange               out;
    const indexed_triangle_set was = normalized(old_file), is = normalized(new_file);
    out.size_old = used_bounding_box(was).size();
    out.size_new = used_bounding_box(is).size();
    if (content_id(was) == content_id(is)) {
        out.fit       = 1.;
        out.unchanged = true;
        return out;
    }
    out.moved                      = frame_shift(was, is, options, &out.grew);
    const indexed_triangle_set old = translated(was, out.moved.value_or(Vec3d::Zero()));
    out.fit                        = source_fit(old, is, options.fit_distance);
    out.changed                    = 1. - surface_agreement(old, is, options.surface_distance);
    if (const std::optional<Finding> f = judge_change(out.fit, out.changed, options.same_part && is_clear_change(old, is, options), options)) {
        out.reason = f->reason;
        // Nothing depends on the old shape of an uncut part, so there is nothing to decide.
        out.level  = f->reason == Reason::LargeChange ? std::min(f->level, Level::Warn) : f->level;
        if (f->reason == Reason::SurfaceChanged && options.same_part)
            out.level = Level::Silent; // that is about cuts
    }
    return out;
}

RefreshPlan plan_refresh(const Model &model, const Recipe &recipe, const SourceFiles &files, const Options &options)
{
    Planner planner { model, recipe, options, {}, {} };
    planner.plan.journal = to_json(recipe.journal);
    planner.live         = find_live(model, recipe.journal);
    for (const auto &[name, mesh] : files)
        if (!name.empty())
            planner.plan_file(name, mesh);
    if (planner.plan.solids.empty() && planner.plan.findings.empty())
        planner.find(Reason::NothingToRefresh, -1);
    return std::move(planner.plan);
}

ApplyResult apply_refresh(Model &model, Recipe &recipe, const RefreshPlan &plan, const Options &options)
{
    ApplyResult result;
    auto        fail = [&result](Reason reason) { result.error = reason; return result; };
    if (plan.level >= Level::Ask)
        return fail(Reason::PlanRefused);
    if (plan.pieces.empty())
        return fail(plan.has(Reason::Unchanged) ? Reason::Unchanged : Reason::NothingToRefresh);
    if (to_json(recipe.journal) != plan.journal)
        return fail(Reason::PlanOutdated);

    // Everything that can fail comes first and works on copies.
    struct Ready { ModelVolume *volume; PaintKeepPrepared prepared; Vec3d c_old, c_new; };
    std::vector<Ready> ready;
    Recipe             next = recipe;
    for (const SolidPlan &s : plan.solids) {
        const std::string id = content_id(s.mesh);
        next.solids.emplace(id, s.mesh);
        next.journal.solids[s.solid].versions.push_back({ id, s.follow });
    }
    std::set<OutputId> grown;
    for (const PiecePlan &p : plan.pieces) {
        size_t oi = 0, vi = 0;
        while (oi < model.objects.size() && model.objects[oi]->id() != p.object_id)
            ++oi;
        if (oi == model.objects.size())
            return fail(Reason::PlanOutdated);
        const ModelObject &object = *model.objects[oi];
        while (vi < object.volumes.size() && object.volumes[vi]->id() != p.volume_id)
            ++vi;
        if (vi == object.volumes.size() || !same_shape(fingerprint(object.volumes[vi]->mesh().its), p.current))
            return fail(Reason::PlanOutdated);
        if (options.cancel && options.cancel())
            return fail(Reason::Canceled);

        Output &out = next.journal.ops[p.op].outputs[p.output];
        Ready   r;
        r.volume = object.volumes[vi];
        r.c_old  = out.gens[p.generation].c;
        r.c_new  = used_bounding_box(p.mesh).center();
        // Paint is carried over by position, so it needs the new mesh in the frame of the old one.
        if (!r.volume->reproject_paint_keep(TriangleMesh(translated(p.mesh, -r.c_old)), r.prepared, nullptr, options.cancel))
            return fail(Reason::Canceled);
        r.prepared.mesh = TriangleMesh(translated(p.mesh, -r.c_new));
        if (grown.insert({ p.op, p.output }).second)
            out.gens.push_back({ int(next.journal.solids[root_solid(next.journal, p.op, p.output)].versions.size()) - 1, r.c_new, fingerprint(r.prepared.mesh.its) });
        result.changed.emplace_back(oi, vi);
        ready.push_back(std::move(r));
    }

    std::vector<std::pair<ModelObject *, ObjectID>> drop;
    for (const DroppedConnector &d : plan.dropped) {
        const auto object = std::find_if(model.objects.begin(), model.objects.end(), [&d](const ModelObject *o) { return o->id() == d.object_id; });
        if (object == model.objects.end() || std::none_of((*object)->volumes.begin(), (*object)->volumes.end(), [&d](const ModelVolume *v) { return v->id() == d.volume_id; }))
            return fail(Reason::PlanOutdated);
        drop.emplace_back(*object, d.volume_id);
    }

    for (size_t i = 0; i < ready.size(); ++i) {
        ModelVolume &volume = *ready[i].volume;
        volume.commit_mesh_keep_paint(std::move(ready[i].prepared));
        // Upstream leaves the rest to the caller. center_geometry_after_creation() cannot do it: it adds the
        // shift to the volume offset without applying the rotation and scale of the volume.
        volume.set_transformation(volume.get_matrix() * translation_transform(ready[i].c_new - ready[i].c_old));
        volume.source.mesh_offset = ready[i].c_new;
        volume.set_part_guid(next.journal.ops[plan.pieces[i].op].outputs[plan.pieces[i].output].guid);
        volume.calculate_convex_hull();
        volume.invalidate_convex_hull_2d();
        volume.set_new_unique_id();
        volume.get_object()->invalidate_bounding_box();
    }
    for (const auto &[object, id] : drop) {
        const auto it = std::find_if(object->volumes.begin(), object->volumes.end(), [id = id](const ModelVolume *v) { return v->id() == id; });
        // When one volume is left, upstream moves its matrix into the instances. The piece shall keep both.
        std::vector<Transform3d> instances;
        for (const ModelInstance *instance : object->instances)
            instances.push_back(instance->get_matrix());
        ModelVolume *     other = object->volumes.size() == 2 ? object->volumes[it == object->volumes.begin() ? 1 : 0] : nullptr;
        const Transform3d matrix = other ? other->get_matrix() : Transform3d::Identity();
        object->delete_volume(size_t(it - object->volumes.begin()));
        if (other) {
            // The settings of a single part belong to its object. A project file keeps them nowhere else.
            object->config.apply(other->config);
            other->config.reset();
            other->set_transformation(matrix);
            for (size_t i = 0; i < instances.size(); ++i)
                object->instances[i]->set_transformation(Geometry::Transformation(instances[i]));
        }
    }
    recipe    = std::move(next);
    result.ok = true;
    return result;
}

}} // namespace Slic3r::Recut
