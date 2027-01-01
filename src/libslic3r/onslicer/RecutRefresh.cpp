// Planning a refresh, and putting it into the model.
#include "PaintLimits.hpp"
#include "RecutDetail.hpp"

#include "../Geometry.hpp"

#include <boost/log/trivial.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <algorithm>
#include <limits>
#include <map>
#include <set>

namespace Slic3r { namespace Recut {

using Geometry::translation_transform;

bool RefreshPlan::has(Reason reason) const
{
    return std::any_of(findings.begin(), findings.end(), [reason](const Finding &f) { return f.reason == reason; });
}

namespace {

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

// Names in a plan are for texts, and one can be there many times. The name of the part or in the record stays as it is.
std::string for_plan(const std::string &name)
{
    constexpr size_t Most = 200; // bytes
    if (name.size() <= Most)
        return name;
    size_t end = Most;
    while (end > Most - 3 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) // not within a character
        --end;
    return name.substr(0, end);
}

struct Planner
{
    const Model &      model;
    const Recipe &     recipe;
    const Options &    options;
    RefreshPlan        plan;
    std::vector<Live>  live;
    std::vector<Alike> alike {};
    std::vector<Live>  staying {};                               // pieces of the copies that stay, see leave_copies(). None of them is in `live`
    std::vector<Live>  changed {};                               // copies of pieces that are none any more
    std::vector<int>   entry_of {};                              // by solid: its entry, or -1. Empty: everything belongs together
    WorkCount          work { plan.work, options };

    // Refuses the solid when that takes more than the options allow, and leaves none of its pieces in the plan.
    template<typename Step> void within_limits_of_work(int solid, Step &&step)
    {
        try {
            step();
        } catch (const TooMuchWork &) {
            const auto of_solid = [&](const auto &p) { return root_solid(recipe.journal, p.op, p.output) == solid; };
            for (const PiecePlan &p : plan.pieces)
                if (of_solid(p))
                    work.let_go(double(p.mesh.indices.size()));
            plan.pieces.erase(std::remove_if(plan.pieces.begin(), plan.pieces.end(), of_solid), plan.pieces.end());
            plan.splits.erase(std::remove_if(plan.splits.begin(), plan.splits.end(), of_solid), plan.splits.end());
            connector_fit.clear();
            find(Reason::TooLarge, solid);
        }
    }

    void find(Reason reason, int solid, int op = -1, int output = -1, double value = 0., double limit = 0., std::optional<Level> policy = {}, int connector = -1)
    {
        if (!found.emplace(reason, solid, op, output, connector).second)
            return;
        Level level = default_level(reason);
        if (const auto it = options.levels.find(reason); it != options.levels.end() && can_override(reason))
            level = it->second;
        level = policy.value_or(level);
        if (reason == Reason::FoundByShape)
            level = Level::Ask; // only confirm_shapes() answers it, and no level that a caller has set for all parts
        Finding f { reason, level, solid, op, output, connector, value, limit, {} };
        if (op >= 0 && output >= 0) {
            const auto [it, first] = names.try_emplace({ op, output });
            if (auto &[object, part] = it->second; first) {
                object = for_plan(recipe.journal.ops[op].outputs[output].object_name);
                const auto l = std::find_if(live.begin(), live.end(), [&](const Live &l) { return l.match.op == op && l.match.output == output; });
                if (l != live.end()) {
                    object = for_plan(model.objects[l->object]->name); // as the user sees it now
                    part   = part_name(*l->v);
                } else if (recipe.journal.ops[op].mode == Mode::Split)
                    part = names_below(op, output);
            }
            std::tie(f.object_name, f.part_name) = it->second;
        }
        plan.level = std::max(plan.level, level);
        plan.findings.push_back(std::move(f));
    }

    // One for each volume and not for each piece, as each copy has paint of its own.
    void refuse_deep_paint()
    {
        std::map<ObjectID, const ModelVolume *> volumes;
        for (const Live &l : live)
            volumes.emplace(l.v->id(), l.v);
        for (const PiecePlan &p : plan.pieces)
            if (const auto v = volumes.find(p.volume_id); v != volumes.end() && !is_paint_within_limits(*v->second)) {
                Finding f { Reason::PaintTooDeep, Level::Refuse, p.solid, p.op, p.output };
                f.object_name = p.object_name;
                f.part_name   = p.part_name;
                plan.level    = Level::Refuse;
                plan.findings.push_back(std::move(f));
            }
    }

    // What the user sees of an output that was cut or split again: "a_A, a_B".
    std::string names_below(int op, int output) const
    {
        std::vector<std::string> names;
        for (const Live &l : live)
            for (int a = l.match.op, b = l.match.output; a >= 0;) {
                if (a == op && b == output) {
                    const std::string part = part_name(*l.v), name = part.empty() ? for_plan(model.objects[l.object]->name) : part;
                    if (std::find(names.begin(), names.end(), name) == names.end())
                        names.push_back(name);
                    break;
                }
                const Input &in = recipe.journal.ops[a].inputs[recipe.journal.ops[a].outputs[b].input];
                a               = in.op;
                b               = in.output;
            }
        std::string out;
        for (size_t i = 0; i < std::min<size_t>(names.size(), 4); ++i)
            out += (i == 0 ? "" : ", ") + names[i];
        return names.size() > 4 ? out + ", ..." : out;
    }

    const indexed_triangle_set *mesh_of(const SolidVersion &version) const
    {
        const auto it = recipe.solids.find(version.id);
        return it == recipe.solids.end() ? nullptr : &it->second;
    }

    // Why this piece cannot be made again, or nothing. Of all cuts that made it.
    std::optional<Reason> not_repeatable(const Live &l) const
    {
        for (int op = l.match.op, output = l.match.output; op >= 0;) {
            const Op & o    = recipe.journal.ops[op];
            const auto note = std::find_if(o.notes.begin(), o.notes.end(), [](Reason r) { return !can_override(r); });
            if (note != o.notes.end())
                return *note;
            if (o.mode == Mode::Unsupported)
                return Reason::SelfCheckFailed;
            if (o.anchor != Anchor::Absolute && o.anchor != Anchor::Ask)
                return Reason::AnchorNotSupported;
            const Input &in = o.inputs[o.outputs[output].input];
            op              = in.op;
            output          = in.output;
        }
        return {};
    }
    // The first cut of the part that this piece comes from, and which part of that cut it was.
    std::pair<int, int> copy_of(const Live &l) const
    {
        int op = l.match.op, input = recipe.journal.ops[op].outputs[l.match.output].input;
        while (recipe.journal.ops[op].inputs[input].op >= 0) {
            const Input &in = recipe.journal.ops[op].inputs[input];
            op              = in.op;
            input           = recipe.journal.ops[op].outputs[in.output].input;
        }
        return { op, input };
    }
    // Was one of the cuts or splits that made this piece not recorded when it was made?
    bool was_inferred(const Live &l) const
    {
        for (int op = l.match.op, output = l.match.output; op >= 0;) {
            const Op &o = recipe.journal.ops[op];
            if (std::any_of(o.notes.begin(), o.notes.end(), [](Reason r) { return r == Reason::InferredCut || r == Reason::InferredSplit; }))
                return true;
            const Input &in = o.inputs[o.outputs[output].input];
            op              = in.op;
            output          = in.output;
        }
        return false;
    }
    void leave_copies(const std::set<int> &solids, const indexed_triangle_set &mesh, bool whole_copy);
    bool has_staying(const RefreshEntry &entry) const
    {
        return std::any_of(staying.begin(), staying.end(), [&](const Live &l) { return entry.solids.count(root_solid(recipe.journal, l.match.op, l.match.output)) > 0; });
    }
    bool is_version(int solid, int version, const indexed_triangle_set &file, const std::string &file_id) const;
    bool has_live(int solid) const
    {
        return std::any_of(live.begin(), live.end(), [&](const Live &l) { return l.match.op >= 0 && root_solid(recipe.journal, l.match.op, l.match.output) == solid; });
    }
    // Do the two come from the same part?
    bool belong_together(int a, int b) const
    {
        return entry_of.empty() ? recipe.journal.solids[a].file == recipe.journal.solids[b].file : entry_of[a] >= 0 && entry_of[a] == entry_of[b];
    }
    void plan_file(const std::vector<int> &solids, const indexed_triangle_set &given);
    bool has_newest(int solid, const indexed_triangle_set &file, const std::string &file_id) const;
    void move_bodies(const SolidPlan &solid, int version, Pieces &old, Pieces &now);
    void plan_pieces(const SolidPlan &solid);
    // Names what only looks like a piece of this solid. `now`: the pieces as they are after the refresh, when that is known.
    void list_left(int solid, Pieces *now);
    void list_changed(int solid);
    // The same for a solid without a piece in the project.
    void list_left(int solid, const indexed_triangle_set &given);
    void plan_splits(const SolidPlan &solid, int version, Pieces &old, Pieces &now);
    // Did a body of a split leave, so that a piece here still shows its last shape? It may be back in the new file, and
    // plan_splits() has to see it then.
    bool waits_for_body(int solid) const
    {
        for (const Live &l : live)
            if (l.match.op >= 0 && root_solid(recipe.journal, l.match.op, l.match.output) == solid)
                for (int op = l.match.op, output = l.match.output; op >= 0;) {
                    const Output &of = recipe.journal.ops[op].outputs[output];
                    if (!of.gens.empty() && of.gens.back().gone)
                        return true;
                    const Input &in = recipe.journal.ops[op].inputs[of.input];
                    op              = in.op;
                    output          = in.output;
                }
        return false;
    }
    // Is there anything whose place a move of the whole part could change? A split alone has no plane.
    bool was_cut(int solid) const
    {
        for (const Live &l : live)
            if (l.match.op >= 0 && root_solid(recipe.journal, l.match.op, l.match.output) == solid)
                for (int op = l.match.op, output = l.match.output; op >= 0;) {
                    if (recipe.journal.ops[op].mode != Mode::Split)
                        return true;
                    const Input &in = recipe.journal.ops[op].inputs[recipe.journal.ops[op].outputs[output].input];
                    op              = in.op;
                    output          = in.output;
                }
        return false;
    }
    // Was the part split before anything else? Then plan_splits() looks at each body of the file.
    bool was_split_first(int solid) const
    {
        for (const Live &l : live)
            if (l.match.op >= 0 && root_solid(recipe.journal, l.match.op, l.match.output) == solid)
                for (int op = l.match.op, output = l.match.output; op >= 0;) {
                    const Input &in = recipe.journal.ops[op].inputs[recipe.journal.ops[op].outputs[output].input];
                    if (in.op < 0 && recipe.journal.ops[op].mode == Mode::Split)
                        return true;
                    op     = in.op;
                    output = in.output;
                }
        return false;
    }
    // Of the surface of the bodies that the pieces of a split hold, the share that was found again.
    double                    bodies_found { 0. };
    // By split output: how far its body moved in the part.
    std::map<OutputId, Vec3d> body_moved;
    // The same for ShellLinks::slid, which only the warning about paint goes by.
    std::set<OutputId>        body_slid;
    std::string part_name(const ModelVolume &volume) const
    {
        const auto here = [&volume](const Live &l) { return l.match.op >= 0 && l.v->get_object() == volume.get_object(); };
        const auto n    = std::count_if(live.begin(), live.end(), here) + std::count_if(staying.begin(), staying.end(), here);
        return n > 1 ? for_plan(volume.name) : std::string();
    }
    void add_readings(int solid, int op, const ModelVolume &volume);
    // Does another piece have the other side of a plane of a later reading, and not of the first one? A piece whose ends
    // are equal fits at both, but the piece next to it may have a hole that tells where the cut was.
    bool speaks_against_first(int op, const ModelVolume &volume) const
    {
        const std::vector<Reading> &readings = recipe.journal.ops[op].readings;
        std::vector<HalfSpace>      known;
        for (const Live &l : live) {
            int at = l.match.op;
            if (l.v == &volume || !l.match.found() || !belong_together(root_solid(recipe.journal, op, 0), root_solid(recipe.journal, l.match.op, l.match.output)) ||
                !has_view(recipe.journal, at, l.match.output))
                continue;
            // Only one that is sure of its own place.
            bool sure = true;
            for (int o = l.match.op, i = l.match.output; o >= 0;) {
                sure &= recipe.journal.ops[o].readings.size() < 2;
                const Input &in = recipe.journal.ops[o].inputs[recipe.journal.ops[o].outputs[i].input];
                o               = in.op;
                i               = in.output;
            }
            const View view = sure ? derive_view(recipe.journal, l.match.op, l.match.output) : View();
            if (sure && view.cells.size() == 1)
                known.insert(known.end(), view.cells.front().begin(), view.cells.front().end());
        }
        auto fitting = [&known](const Reading &r) {
            return std::count_if(r.planes.begin(), r.planes.end(), [&known](const HalfSpace &h) {
                return std::any_of(known.begin(), known.end(), [&h](const HalfSpace &o) { return o.n.dot(h.n) < -0.99999 && std::abs(o.d + h.d) < 0.05; }); // as in one_sided()
            });
        };
        return !known.empty() && std::any_of(readings.begin() + std::min<size_t>(1, readings.size()), readings.end(), [&](const Reading &r) { return fitting(r) > fitting(readings.front()); });
    }
    // An old cut that fits in several ways.
    void ask_reading(int solid, int op, int output, const ModelVolume &volume)
    {
        add_readings(solid, op, volume);
        std::optional<Level> level;
        if (options.levels.count(Reason::InferredAmbiguous) == 0)
            level = has_likely(recipe.journal.ops[op].readings) && !speaks_against_first(op, volume) ? Level::Warn : Level::Ask;
        find(Reason::InferredAmbiguous, solid, op, output, 0., 0., level);
    }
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
    // What of the project lies at a cut. The same for all its connectors.
    struct AtCut
    {
        struct Piece { const Live *live; Transform3d to_plane; }; // from the frame of the object
        int                                               op { -1 };
        std::vector<Piece>                                pieces;
        std::map<const ModelVolume *, std::vector<Vec3d>> points;
    };
    std::vector<DroppedConnector> connector_volumes(int op, int connector, AtCut &at) const;

    // What find() told already, and its names by cut and output.
    std::set<std::tuple<Reason, int, int, int, int>>        found;
    std::map<OutputId, std::pair<std::string, std::string>> names;
    // Smallest value of both sides, by cut and connector.
    struct Fit { double was, is; int output; };
    std::map<std::pair<int, int>, Fit> connector_fit;
};

// Is this version of the solid what the new file holds?
bool Planner::is_version(int solid, int version, const indexed_triangle_set &file, const std::string &file_id) const
{
    const Solid &       record = recipe.journal.solids[solid];
    const SolidVersion &is     = record.versions[version];
    if (is.id == file_id)
        return true;
    const indexed_triangle_set *mesh = record.whole_file ? nullptr : mesh_of(is);
    return mesh && content_id(pick_bodies(*mesh, file, false, options).solid) == is.id;
}

// All pieces of one part that went into its first cut belong together, as their halves have to fit. When one of them comes from a cut
// that cannot be repeated, all of them stay as they are and are named, and the other copies of the part are updated. Without another
// copy, cut or whole, nothing changes here, and the plan is refused. So it is, too, when a cut or split of any of them was read off its
// pieces: each piece got a record of its own then, and nothing says which of them are of one copy. The same goes for parts that hold only some
// bodies of the file: they went into their cuts one by one.
void Planner::leave_copies(const std::set<int> &solids, const indexed_triangle_set &mesh, bool whole_copy)
{
    const Journal &journal = recipe.journal;
    const auto     is_mine = [&](const Live &l) { return l.match.op >= 0 && solids.count(root_solid(journal, l.match.op, l.match.output)) > 0; };
    struct Stays { Reason reason; OutputId at; std::vector<const Live *> pieces; };
    std::map<std::pair<int, int>, Stays> copies;
    for (const Live &l : live)
        if (is_mine(l)) {
            if (l.match.how == Match::How::Ambiguous)
                return; // nobody can say which copy it is of
            if (was_inferred(l) || !journal.solids[root_solid(journal, l.match.op, l.match.output)].whole_file)
                return;
            if (const std::optional<Reason> why = not_repeatable(l))
                copies.try_emplace(copy_of(l), Stays { *why, { l.match.op, l.match.output }, {} });
        }
    const auto stays = [&](const Live &l) { return is_mine(l) && copies.count(copy_of(l)) > 0; };
    if (copies.empty() || (!whole_copy && std::none_of(live.begin(), live.end(), [&](const Live &l) { return is_mine(l) && !stays(l); })))
        return;
    const auto first = std::stable_partition(live.begin(), live.end(), [&](const Live &l) { return !stays(l); });
    staying.insert(staying.end(), first, live.end());
    live.erase(first, live.end());

    const indexed_triangle_set file    = normalized(mesh);
    const std::string          file_id = content_id(file);
    for (const Live &l : staying)
        if (is_mine(l))
            copies.at(copy_of(l)).pieces.push_back(&l);
    // Does a piece have the shape of the new file already? By solid and version.
    std::map<std::pair<int, int>, bool> known;
    const auto                          shows = [&](const Live &l) {
        if (!l.match.found())
            return false;
        const std::pair<int, int> at { root_solid(journal, l.match.op, l.match.output), journal.ops[l.match.op].outputs[l.match.output].gens[l.match.generation].version };
        const auto                it = known.find(at);
        return it != known.end() ? it->second : known[at] = is_version(at.first, at.second, file, file_id);
    };
    for (const auto &[copy, why] : copies) {
        bool                     old    = false;
        const ModelObject *      object = nullptr;
        std::string              names; // all of them, as they have to be deleted
        std::set<std::string>    known_names;
        for (const Live *l : why.pieces) {
            const bool is_old = !shows(*l);
            plan.staying.push_back({ l->v->id(), why.reason, is_old });
            old |= is_old;
            object                 = object ? object : model.objects[l->object];
            const std::string part = part_name(*l->v), name = part.empty() ? for_plan(model.objects[l->object]->name) : part;
            if (known_names.insert(name).second)
                names += (names.empty() ? "" : ", ") + name;
        }
        if (!old)
            continue; // it has the shape of this file, so there is nothing to say
        Finding f { why.reason, Level::Warn, root_solid(journal, why.at.first, why.at.second), why.at.first, why.at.second };
        f.object_name = for_plan(object->name);
        f.part_name   = names;
        if (f.part_name == f.object_name)
            f.part_name.clear();
        plan.level = std::max(plan.level, f.level);
        plan.findings.push_back(std::move(f));
    }
}

// Is `file` the newest version, does a piece show it, and is there an older one? A piece that has the same shape in both
// says nothing: all of them may have been undone by a program that knows nothing about the record.
bool Planner::has_newest(int solid, const indexed_triangle_set &file, const std::string &file_id) const
{
    const Journal &journal = recipe.journal;
    const Solid &  record  = journal.solids[solid];
    const int      newest  = int(record.versions.size()) - 1;
    if (!is_version(solid, newest, file, file_id))
        return false;
    bool shown = false, older = false;
    for (const Live &l : live) {
        if (!l.match.found() || root_solid(journal, l.match.op, l.match.output) != solid)
            continue;
        const std::vector<Generation> &gens = journal.ops[l.match.op].outputs[l.match.output].gens;
        const int                      gen  = l.match.generation;
        if (gens[gen].version == newest) {
            shown |= gen == 0 || !same_shape(gens[gen].fp, gens[gen - 1].fp);
            continue;
        }
        older = true;
        // The bodies of a split have to be known in this version.
        for (int op = l.match.op, output = l.match.output; op >= 0;) {
            const Output &of = journal.ops[op].outputs[output];
            if (journal.ops[op].mode == Mode::Split && (of.gens.back().version != newest || of.gens.back().gone))
                return false;
            const Input &in = journal.ops[op].inputs[of.input];
            op              = in.op;
            output          = in.output;
        }
    }
    return shown && older;
}

// `solids`: with a piece in the project.
void Planner::plan_file(const std::vector<int> &solids, const indexed_triangle_set &given)
{
    const Journal &            journal = recipe.journal;
    const indexed_triangle_set file    = normalized(given);

    // Each solid has its own way to the new file: the same file can have been imported twice, before and after a move. Some
    // bodies of a file say little about the whole, so they go with a solid that they lie on, or else together.
    struct Group { indexed_triangle_set old; std::vector<int> solids; bool there { false }, whole { true }, stayed { false }, cut { false }; std::optional<Vec3d> moved, grew; MoveCertainty certain; };
    std::vector<Group> groups;
    const std::string  file_id = content_id(file);
    auto               add     = [&](std::vector<Group>::iterator to, int i, const indexed_triangle_set *old) {
        if (old)
            its_merge(to->old, *old);
        to->solids.push_back(i);
        to->cut |= was_cut(i);
        to->there |= journal.solids[i].versions[current_version(i)].id == file_id;
    };
    auto stored = [&](int i) { return mesh_of(journal.solids[i].versions[current_version(i)]); };
    for (int i : solids)
        if (journal.solids[i].whole_file && stored(i))
            add(groups.insert(groups.end(), Group()), i, stored(i));
    const size_t     by_whole = groups.size();
    std::vector<int> some;
    for (int i : solids)
        if (!journal.solids[i].whole_file && stored(i)) {
            const auto on = std::find_if(groups.begin(), groups.begin() + by_whole, [&](const Group &g) { return surface_agreement(*stored(i), g.old, options.stayed_distance) > 0.999; });
            if (on != groups.begin() + by_whole)
                add(on, i, nullptr);
            else
                some.push_back(i);
        }
    // The same body twice, one a little beside the other: from before a move and from after it. Then those that are where
    // the new file has them go together, and the others.
    auto twice = [&](int a, int b) {
        const indexed_triangle_set &x = *stored(a), &y = *stored(b);
        const Fingerprint           p = fingerprint(x), q = fingerprint(y);
        const BoundingBoxf3         u = used_bounding_box(x), v = used_bounding_box(y);
        return close_abs(u.size(), v.size(), 0.02) && close_rel(p.volume, q.volume, 1e-3) && close_rel(p.area, q.area, 1e-3) && !close_abs(u.center(), v.center(), options.moved_distance) && box_overlap(u, v) > 0.;
    };
    bool mixed = false;
    for (size_t a = 0; a < some.size(); ++a)
        for (size_t b = 0; b < a; ++b)
            mixed |= twice(some[a], some[b]);
    for (int i : some) {
        const bool stayed = mixed && surface_agreement(*stored(i), file, options.moved_distance) >= 1.;
        auto       to     = std::find_if(groups.begin() + by_whole, groups.end(), [&](const Group &g) {
            return g.stayed == stayed && std::none_of(g.solids.begin(), g.solids.end(), [&](int other) { return twice(i, other); });
        });
        if (to == groups.end()) {
            to         = groups.insert(groups.end(), Group());
            to->whole  = false;
            to->stayed = stayed;
        }
        add(to, i, stored(i));
    }
    if (groups.size() > by_whole)
        work.split(file.indices.size());
    const std::vector<indexed_triangle_set> bodies = groups.size() > by_whole ? split_solid(file) : std::vector<indexed_triangle_set>();
    for (Group &g : groups)
        if (!g.there)
            g.moved = frame_shift(g.old, file, options, &g.grew, g.whole ? nullptr : &bodies, &g.certain);

    for (int i : solids) {
        const Solid &       solid = journal.solids[i];
        if (has_newest(i, file, file_id)) {
            SolidPlan next;
            next.solid    = i;
            next.mesh     = solid.versions.back().id == file_id ? file : *mesh_of(solid.versions.back());
            next.follow   = solid.versions.back().follow;
            next.catch_up = true;
            next.size_old = next.size_new = used_bounding_box(next.mesh).size();
            within_limits_of_work(i, [&] { plan_pieces(next); });
            plan.solids.push_back(std::move(next));
            continue;
        }
        const int           at    = current_version(i);
        const SolidVersion &last  = solid.versions[at];
        const auto          group = std::find_if(groups.begin(), groups.end(), [i](const Group &g) { return std::count(g.solids.begin(), g.solids.end(), i) > 0; });
        const bool           cut = was_cut(i);
        std::optional<Vec3d> moved, grew;
        if (group != groups.end()) {
            moved = group->moved;
            grew  = group->grew;
            // Nobody is asked about a part that was only split. It goes with a cut one of its file, or when enough speaks for it.
            if (moved && !cut && !group->certain.enough && !(group->cut && options.moved_part == MovedPart::FollowPart))
                std::swap(moved, grew);
        }
        SolidPlan           next;
        next.solid  = i;
        next.moved  = moved;
        next.follow = last.follow;
        if (moved && (options.moved_part == MovedPart::FollowPart || !cut))
            next.follow += *moved;

        if (const indexed_triangle_set *stored = mesh_of(last)) {
            const indexed_triangle_set old = translated(*stored, moved.value_or(Vec3d::Zero()));
            if (content_id(file) == last.id)
                next.mesh = file;
            else {
                const bool all    = solid.whole_file && options.new_bodies != NewBodyPolicy::Drop;
                work.split(old.indices.size() + file.indices.size());
                Picked     picked = pick_bodies(old, file, all, options);
                next.fit          = source_fit(old, picked.solid, options.fit_distance);
                // Of a part that was only split, plan_splits() looks at each body. Also when a body is gone: a new one may be
                // the same, and that is a question.
                const bool may_pair = options.pair_bodies && picked.missing_bodies > 0 && was_split_first(i);
                if (cut && all && !may_pair && !waits_for_body(i) && options.new_bodies == NewBodyPolicy::Auto && picked.new_bodies > 0 && next.fit < options.min_fit) {
                    work.split(old.indices.size() + file.indices.size());
                    Picked       without = pick_bodies(old, file, false, options);
                    const double fit     = source_fit(old, without.solid, options.fit_distance);
                    if (fit >= options.min_fit) {
                        picked   = std::move(without);
                        next.fit = fit;
                    }
                }
                next.mesh     = std::move(picked.solid);
                next.changed  = 1. - surface_agreement(old, next.mesh, options.surface_distance);
                // While only the user knows whether it moved or grew, it is as much the same part as the better one says.
                if (moved && !(cut ? group->certain.sure : group->certain.enough)) {
                    next.fit     = std::max(next.fit, source_fit(*stored, next.mesh, options.fit_distance));
                    next.changed = std::min(next.changed, 1. - surface_agreement(*stored, next.mesh, options.surface_distance));
                }
                next.size_old = used_bounding_box(old).size();
                next.size_new = used_bounding_box(next.mesh).size();
                // A split tells about each body.
                if (cut && solid.whole_file && picked.new_bodies > 0 && !waits_for_body(i))
                    find(Reason::NewBodies, i, -1, -1, picked.new_bodies);
                if (next.mesh.indices.empty())
                    find(Reason::BodyNotFound, i);
                else if ((cut || !solid.whole_file) && picked.missing_bodies > 0)
                    find(Reason::BodyMissing, i, -1, -1, picked.missing_bodies);
            }
            const bool same = content_id(next.mesh) == last.id && next.follow == last.follow &&
                              std::all_of(live.begin(), live.end(), [&](const Live &l) {
                                  return !l.match.found() || root_solid(journal, l.match.op, l.match.output) != i ||
                                         journal.ops[l.match.op].outputs[l.match.output].gens[l.match.generation].version == at;
                              });
            if (same) {
                find(Reason::Unchanged, i);
                if (!alike.empty())
                    within_limits_of_work(i, [&] {
                        Pieces now(journal, translated(*stored, -last.follow), at, options.plane_snap, &work);
                        list_left(i, &now);
                    });
                continue;
            }
            if (moved)
                find(Reason::PartMoved, i, -1, -1, moved->norm(), 0., !cut ? std::optional<Level>(Level::Silent) : options.moved_part == MovedPart::Ask ? std::optional<Level>(Level::Ask) : std::nullopt);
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
        bodies_found = 0.;
        within_limits_of_work(i, [&] { plan_pieces(next); });
        // Bodies come and go in a file with several. With some of them in place it is no other part.
        const bool by_body = bodies_found >= 0.3;
        if (by_body)
            next.fit = std::max(next.fit, options.min_fit);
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
        // One body of a file that is not where it was: it can be another one that was there before, too.
        const bool elsewhere = !solid.whole_file && mesh_of(last) && !next.mesh.indices.empty() &&
                               box_overlap(used_bounding_box(translated(*mesh_of(last), moved.value_or(Vec3d::Zero()))), used_bounding_box(next.mesh)) <= 0.2;
        const bool clear     = options.same_part && !by_body && !elsewhere && mesh_of(last) && (next.fit < options.min_fit || next.changed > options.max_surface_change) &&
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
        if (const std::string name = for_plan(volume.get_object()->name); std::count(it->pieces.begin(), it->pieces.end(), name) == 0)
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
    // By version; the live pieces may show several.
    std::map<int, Pieces> olds;
    auto                  old_pieces = [&](int version) -> Pieces * {
        const SolidVersion &v = record.versions[version];
        if (!mesh_of(v))
            return nullptr;
        return &olds.try_emplace(version, journal, translated(*mesh_of(v), -v.follow), version, options.plane_snap, &work).first->second;
    };
    const int newest = int(record.versions.size()) - 1;
    Pieces    now(journal, placed, solid.catch_up ? newest : newest + 1, options.plane_snap, &work);
    if (solid.catch_up)
        ;
    else if (Pieces *old = old_pieces(current_version(solid.solid)))
        plan_splits(solid, current_version(solid.solid), *old, now);
    else
        for (const Live &l : live)
            for (int op = l.match.op, output = l.match.output; op >= 0 && root_solid(journal, l.match.op, l.match.output) == solid.solid;) {
                if (journal.ops[op].mode == Mode::Split && !journal.ops[op].outputs[output].gens.back().all)
                    find(Reason::BodyAmbiguous, solid.solid, op, output); // nothing left to compare with
                const Input &in = journal.ops[op].inputs[journal.ops[op].outputs[output].input];
                op              = in.op;
                output          = in.output;
            }

    // plan_splits() has looked at the oldest version that a piece shows.
    const int                                     base      = current_version(solid.solid);
    const std::map<OutputId, Vec3d>               from_base = body_moved;
    const std::set<OutputId>                      slid_from_base = body_slid;
    std::set<OutputId>                            seen;
    std::map<std::pair<OutputId, int>, PiecePlan> computed; // copies of a piece share the mesh. By the version that they show
    // Did the part move in its file since this version? SolidPlan::moved tells that of the oldest one only, and nothing when the
    // project has the new version already. With the same rule as in plan_file().
    std::map<int, bool> moves;
    const auto          moved_since = [&](int version) {
        const SolidVersion &        v   = record.versions[version];
        const indexed_triangle_set *was = mesh_of(v);
        if (solid.moved || !was)
            return true; // without the mesh nobody can say that it did not
        if (version == base && !solid.catch_up)
            return false;
        const auto [it, first] = moves.try_emplace(version, v.follow != solid.follow);
        if (first && !it->second) {
            const double  triangles = double(was->indices.size() + solid.mesh.indices.size());
            MoveCertainty certain;
            if (plan.work.moves >= MaxMovesCompared || plan.work.moves_triangles + triangles > MaxMovesComparedTriangles)
                return it->second = true; // nobody looks, so nobody can say that it did not
            ++plan.work.moves;
            plan.work.moves_triangles += triangles;
            it->second = frame_shift(*was, solid.mesh, options, nullptr, nullptr, &certain) && (certain.enough || was_cut(solid.solid));
        }
        return it->second;
    };

    // The older pieces that are brought to the newest version have to be all of their copy, or none: see leave_copies(), which left these.
    std::map<std::pair<int, int>, Reason> old_copies;
    if (solid.catch_up)
        for (const Live &l : live)
            if (l.match.found() && root_solid(journal, l.match.op, l.match.output) == solid.solid && journal.ops[l.match.op].outputs[l.match.output].gens[l.match.generation].version != newest)
                if (const std::optional<Reason> why = not_repeatable(l))
                    old_copies.emplace(copy_of(l), *why);

    for (const Live &l : live) {
        if (l.match.op < 0 || root_solid(journal, l.match.op, l.match.output) != solid.solid)
            continue;
        const OutputId id { l.match.op, l.match.output };
        seen.insert(id);
        // The version that it shows. Another piece can show another one, and how far its body moved goes by that.
        const int older = l.match.found() ? journal.ops[id.first].outputs[id.second].gens[l.match.generation].version : newest;
        if (solid.catch_up && older == newest)
            continue; // as when nothing changed
        const auto stays = old_copies.find(copy_of(l));
        if (!old_copies.empty() && (stays != old_copies.end() || was_inferred(l) || !record.whole_file)) {
            const Reason why = stays != old_copies.end() ? stays->second : old_copies.begin()->second;
            plan.staying.push_back({ l.v->id(), why, true });
            find(why, solid.solid, id.first, id.second, 0., 0., Level::Warn);
            continue;
        }

        // What the recorded cuts say about themselves.
        bool damaged = false;
        for (int op = solid.catch_up ? -1 : l.match.op, output = l.match.output; op >= 0;) {
            const Op &o = journal.ops[op];
            // That a cut was inferred matters once. After the first refresh the user has seen the result.
            const bool seen_before = o.outputs[output].gens.size() > 1;
            for (Reason note : o.notes) {
                if (note == Reason::StockCutBroken) {
                    damaged = damaged || l.match.generation == 0;
                    continue; // of the whole cut; which piece it is comes below
                }
                std::optional<Level> level;
                if (seen_before && (note == Reason::InferredCut || note == Reason::InferredSplit || note == Reason::InferredAmbiguous))
                    level = Level::Silent;
                else if (note == Reason::InferredAmbiguous) {
                    ask_reading(solid.solid, op, output, *l.v);
                    continue;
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
        if (l.match.by_shape) {
            find(Reason::FoundByShape, solid.solid, id.first, id.second);
            const std::string part = part_name(*l.v);
            plan.by_shape.push_back({ model.objects[l.object]->id(), l.v->id(), part.empty() ? for_plan(model.objects[l.object]->name) : part, solid.solid, id.first, id.second });
        }
        if (l.match.by_arrangement) {
            const size_t known = plan.findings.size(); // once for all copies of a part: their place in the file is the same
            find(Reason::OlderPlace, solid.solid, id.first, id.second);
            if (plan.findings.size() > known) {
                const std::vector<Generation> &gens  = journal.ops[id.first].outputs[id.second].gens;
                const Transform3d              back  = to_out(journal, id.first, id.second).inverse();
                const auto                     place = [&](const Generation &g) { return Vec3d(back * g.c + journal.solids[solid.solid].versions[g.version].follow); };
                plan.findings.back().unplaced = l.match.unplaced;
                // Copies of a piece have one name otherwise, that of the first.
                plan.findings.back().object_name = for_plan(model.objects[l.object]->name);
                plan.findings.back().part_name   = part_name(*l.v);
                plan.findings.back().from = place(gens[l.match.generation]);
                plan.findings.back().to   = place(gens.back());
            }
        }
        int at = id.first;
        if (!has_view(journal, at, id.second) || solid.mesh.indices.empty())
            continue;

        auto it = computed.find({ id, older });
        if (it == computed.end()) {
            if (Pieces *old = solid.catch_up || older != base ? old_pieces(older) : nullptr)
                move_bodies(solid, older, *old, now);
            else if (!solid.catch_up) {
                body_moved = from_base;
                body_slid  = slid_from_base;
            }
            PiecePlan  p;
            const View view = derive_view(journal, id.first, id.second);
            p.solid         = solid.solid;
            p.op            = id.first;
            p.output        = id.second;
            const indexed_triangle_set *mesh = now.mesh(id);
            if (!mesh) {
                // plan_splits() has told. The piece shows its last body from now on.
                plan.kept.push_back({ id.first, id.second, l.match.generation });
                continue;
            }
            p.mesh = *mesh;
            const Generation &          gen  = journal.ops[p.op].outputs[p.output].gens[l.match.generation];
            Pieces *                    old  = old_pieces(gen.version);
            const indexed_triangle_set *was  = old ? old->mesh(id) : nullptr;
            // The body of a split that this piece comes from, seen from here.
            for (OutputId from = id; from.first >= 0;) {
                p.paint_moved |= body_slid.count(from) > 0;
                if (const auto by = body_moved.find(from); by != body_moved.end())
                    p.body_moved = view.M.linear() * derive_view(journal, from.first, from.second).M.linear().inverse() * by->second;
                const Input &in = journal.ops[from.first].inputs[journal.ops[from.first].outputs[from.second].input];
                from            = { in.op, in.output };
            }
            if (damaged && (!was || !same_piece(translated(l.v->mesh().its, gen.c), *was, view)))
                find(Reason::StockCutBroken, solid.solid, p.op, p.output);
            p.signals = piece_signals(was ? *was : translated(l.v->mesh().its, gen.c), p.mesh, journal.ops[p.op], journal.ops[p.op].outputs[p.output].upper, faces_in_out(view), &work);
            judge(p.signals, solid.solid, p.op, p.output, true);
            it = computed.emplace(std::make_pair(id, older), std::move(p)).first;

            // The faces and connectors of earlier cuts of the same piece.
            const Input *in = &journal.ops[p.op].inputs[journal.ops[p.op].outputs[p.output].input];
            while (in->op >= 0) {
                const OutputId parent { in->op, in->output };
                const Op &     o = journal.ops[parent.first];
                if (seen.insert(parent).second && old && o.mode != Mode::Split && old->mesh(parent) && now.mesh(parent))
                    judge(piece_signals(*old->mesh(parent), *now.mesh(parent), o, o.outputs[parent.second].upper, faces_in_out(derive_view(journal, parent.first, parent.second)), &work), solid.solid, parent.first, parent.second, false);
                in = &journal.ops[in->op].inputs[journal.ops[in->op].outputs[in->output].input];
            }
        }
        if (it->second.mesh.indices.empty())
            continue; // judge() has refused it
        work.keep(it->second.mesh.indices.size());
        PiecePlan p   = it->second;
        p.object_id   = model.objects[l.object]->id();
        p.volume_id   = l.v->id();
        p.object_name = for_plan(model.objects[l.object]->name);
        p.part_name   = part_name(*l.v);
        p.generation  = l.match.generation;
        // The paint of a body that moved goes with it, but not that on the faces of a cut that stayed.
        p.paint_moved = options.keeps_paint && is_painted(*l.v) && (p.paint_moved || moved_since(older) || (p.body_moved != Vec3d::Zero() && !faces_in_out(derive_view(journal, p.op, p.output)).empty()));
        p.current     = fingerprint(l.v->mesh().its);
        // Parts of one object move with their bodies. An object of its own stays where the user put it.
        const auto beside = [&](const Live &o) {
            return o.object == l.object && o.volume != l.volume && o.match.op >= 0 && root_solid(journal, o.match.op, o.match.output) == solid.solid;
        };
        p.stay        = p.body_moved != Vec3d::Zero() && std::none_of(live.begin(), live.end(), beside) && std::none_of(staying.begin(), staying.end(), beside);
        plan.pieces.push_back(std::move(p));
    }
    judge_connectors(solid.solid);
    list_left(solid.solid, &now);
    if (solid.catch_up)
        return;

    // Undo removes a cut from the project, but not from the journal. So only a cut that something is left of can
    // miss a piece. A piece that was cut again is there as long as one of its own pieces is.
    std::set<OutputId> there;
    for (const std::vector<Live> *pieces : { &live, &staying })
        for (const Live &l : *pieces)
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
            // Without an id it is one of which somebody said that the part is not this piece.
            if (any && !left(i) && !journal.ops[o].outputs[i].guid.empty() && journal.ops[o].mode != Mode::Unsupported && root_solid(journal, o, i) == solid.solid)
                // After a split it is usual to delete what is not needed.
                find(Reason::PieceMissing, solid.solid, o, i, 0., 0., journal.ops[o].mode == Mode::Split ? std::optional<Level>(Level::Silent) : std::nullopt);
    }
}

void Planner::list_left(int solid, Pieces *now)
{
    const Journal &journal = recipe.journal;
    for (const Alike &a : alike) {
        std::vector<Match> of;
        std::copy_if(a.of.begin(), a.of.end(), std::back_inserter(of), [&](const Match &m) { return root_solid(journal, m.op, m.output) == solid; });
        if (of.empty())
            continue;
        const Fingerprint                                       is = fingerprint(a.v->mesh().its);
        std::vector<std::optional<std::pair<Fingerprint, Vec3d>>> next; // shape and place
        for (const Match &m : of = spoken_for(journal, *a.v, of)) {
            int                         op   = m.op;
            const indexed_triangle_set *mesh = now && has_view(journal, op, m.output) ? now->mesh({ m.op, m.output }) : nullptr;
            next.push_back(mesh && !mesh->indices.empty() ? std::make_optional(std::make_pair(fingerprint(translated(*mesh, -used_bounding_box(*mesh).center())), used_bounding_box(*mesh).center())) : std::nullopt);
        }
        if (std::any_of(next.begin(), next.end(), [&is](const auto &n) { return n && same_shape(n->first, is); }))
            continue;
        LeftPart   left { model.objects[a.object]->id(), a.v->id(), part_name(*a.v), solid };
        const bool clear = !now ? of.size() == 1 : next.front() && std::all_of(next.begin(), next.end(), [&next](const auto &n) { return n && same_shape(n->first, next.front()->first) && close_abs(n->second, next.front()->second, 1e-3); });
        if (left.name.empty())
            left.name = model.objects[a.object]->name;
        if (clear) {
            left.op     = of.front().op;
            left.output = of.front().output;
        }
        plan.left.push_back(std::move(left));
    }
}

void Planner::list_changed(int solid)
{
    for (const Live &l : changed)
        if (root_solid(recipe.journal, l.match.op, l.match.output) == solid) {
            const std::string part = part_name(*l.v);
            plan.left.push_back({ model.objects[l.object]->id(), l.v->id(), part.empty() ? for_plan(model.objects[l.object]->name) : part, solid, l.match.op, l.match.output, true, recipe.journal.ops[l.match.op].outputs[l.match.output].dropped });
        }
}

void Planner::list_left(int solid, const indexed_triangle_set &given)
{
    if (alike.empty())
        return;
    const Journal &            journal = recipe.journal;
    const SolidVersion &       last    = journal.solids[solid].versions.back();
    const indexed_triangle_set file    = normalized(given);
    if (content_id(file) != last.id)
        return list_left(solid, nullptr);
    within_limits_of_work(solid, [&] {
        Pieces now(journal, translated(file, -last.follow), int(journal.solids[solid].versions.size()) - 1, options.plane_snap, &work);
        list_left(solid, &now);
    });
}

// How far the bodies of splits moved from an older version to the newest one, as plan_splits() finds it.
void Planner::move_bodies(const SolidPlan &solid, int version, Pieces &old, Pieces &now)
{
    const Journal &journal = recipe.journal;
    body_moved.clear();
    body_slid.clear();
    for (int s = 0; s < int(journal.ops.size()); ++s) {
        if (journal.ops[s].mode != Mode::Split || journal.ops[s].outputs.empty() || root_solid(journal, s, 0) != solid.solid)
            continue;
        work.match(old.shells(s).size(), now.shells(s).size());
        const ShellLinks links = link_shells(old.shells(s), now.shells(s));
        for (int o = 0; o < int(journal.ops[s].outputs.size()); ++o) {
            const std::vector<int> &before = old.chosen({ s, o });
            if (!before.empty() && std::all_of(before.begin(), before.end(), [&links](int i) { return links.moved[size_t(i)] != Vec3d::Zero(); }))
                body_moved[{ s, o }] = links.moved[size_t(before.front())];
            if (std::any_of(before.begin(), before.end(), [&links](int i) { return links.slid[size_t(i)] != 0; }))
                body_slid.insert({ s, o });
        }
    }
}

void Planner::plan_splits(const SolidPlan &solid, int version, Pieces &old, Pieces &now)
{
    const Journal &journal = recipe.journal;
    std::set<int>  used; // splits that something in the project comes from
    for (const Live &l : live)
        for (int op = l.match.op, output = l.match.output; op >= 0 && root_solid(journal, l.match.op, l.match.output) == solid.solid;) {
            if (journal.ops[op].mode == Mode::Split)
                used.insert(op);
            const Input &in = journal.ops[op].inputs[journal.ops[op].outputs[output].input];
            op              = in.op;
            output          = in.output;
        }
    for (int s : used) { // an earlier split may feed a later one
        const Op &                               op  = journal.ops[s];
        const std::vector<indexed_triangle_set> &was = old.shells(s), &is = now.shells(s);
        const int                                n   = int(op.outputs.size());
        std::vector<std::vector<int>>            mine(static_cast<size_t>(n));
        std::vector<int>                         owner(was.size(), -1);
        std::vector<char>                        taken(is.size(), 0);
        auto gen_at = [&](int o) {
            const std::vector<Generation> &gens = op.outputs[size_t(o)].gens;
            const auto                     it   = std::find_if(gens.rbegin(), gens.rend(), [version](const Generation &g) { return g.version <= version; });
            return it == gens.rend() ? gens.front() : *it;
        };
        // Copies of a part that have their own guid: the first one stands for all.
        std::vector<int> first(static_cast<size_t>(n));
        for (int o = 0; o < n; ++o) {
            auto shown_by = [&](int output) -> const Generation & {
                const std::vector<Generation> &gens = op.outputs[size_t(output)].gens;
                const auto                     last = std::find_if(gens.rbegin(), gens.rend(), [version](const Generation &g) { return g.version <= version && !g.gone; });
                return last == gens.rend() ? gens.front() : *last;
            };
            auto same = [&](int other) {
                const Generation &a = shown_by(o), &b = shown_by(other);
                if (a.bodies.empty() || a.bodies.size() != b.bodies.size() || !std::equal(a.bodies.begin(), a.bodies.end(), b.bodies.begin(), same_mark))
                    return false;
                // In a record of an older build the marks alone cannot tell every two bodies apart.
                return std::all_of(a.bodies.begin(), a.bodies.end(), [](const BodyMark &m) { return m.form.has_value(); }) || same_shape(a.fp, b.fp);
            };
            first[size_t(o)] = o;
            for (int other = 0; other < o && first[size_t(o)] == o; ++other)
                if (same(other))
                    first[size_t(o)] = other;
        }
        for (int o = 0; o < n; ++o)
            for (int i : old.chosen({ s, o }))
                owner[size_t(i)] = first[size_t(o)];
        work.match(was.size(), is.size());
        const ShellLinks links = link_shells(was, is);
        double           area = 0., found = 0.;
        for (size_t i = 0; i < was.size(); ++i)
            if (owner[i] >= 0) {
                area += mesh_area(was[i]);
                found += links.sure[i] ? mesh_area(was[i]) : 0.;
            }
        if (area > 0.)
            bodies_found = std::max(bodies_found, found / area);
        // A part that nothing else is left of gets no other body without a question. That comes below: one is gone, one is new.
        // A cavity goes with the body around it and says nothing about it.
        std::vector<char> is_void;
        for (const indexed_triangle_set &its : was)
            is_void.push_back(mesh_volume(its) < 0.);
        auto only_guessed = [&](size_t i) {
            bool guess = links.guess[i];
            for (size_t k = 0; k < was.size(); ++k)
                if (owner[k] == owner[i] && !is_void[k]) {
                    if (!links.now[k].empty() && !links.guess[k])
                        return false;
                    guess = true; // also when only the cavity is left
                }
            return guess;
        };
        for (size_t i = 0; i < was.size(); ++i) {
            const int o = owner[i];
            if (o >= 0 && links.ambiguous[i])
                find(Reason::BodyAmbiguous, solid.solid, s, o);
            if (o >= 0 && only_guessed(i))
                continue;
            if (o >= 0)
                for (int j : links.now[i]) {
                    for (int other = 0; other < n; ++other)
                        if (other != o && std::find(mine[size_t(other)].begin(), mine[size_t(other)].end(), j) != mine[size_t(other)].end())
                            find(Reason::BodiesMerged, solid.solid, s, o);
                    if (std::find(mine[size_t(o)].begin(), mine[size_t(o)].end(), j) == mine[size_t(o)].end())
                        mine[size_t(o)].push_back(j);
                    taken[size_t(j)] = 1;
                }
            else
                for (int j : links.now[i]) // left out before, so nobody asks again
                    taken[size_t(j)] = 1;
        }
        // Bodies that were gone for a while and are back. All at once, as one of them can suit several parts.
        std::vector<indexed_triangle_set> lost, fresh;
        std::vector<int>                  lost_of, index;
        std::map<int, std::vector<int>>   gone_since; // by the last version that had them
        for (int o = 0; o < n; ++o)
            if (gen_at(o).gone && first[size_t(o)] == o) {
                const std::vector<Generation> &gens = op.outputs[size_t(o)].gens;
                const auto                     last = std::find_if(gens.rbegin(), gens.rend(), [](const Generation &g) { return !g.gone; });
                if (last == gens.rend() || !mesh_of(journal.solids[solid.solid].versions[last->version]))
                    continue;
                gone_since[last->version].push_back(o);
            }
        std::map<int, std::vector<indexed_triangle_set>> lost_by; // by output
        for (const auto &[since, outputs] : gone_since) {
            const SolidVersion &v = journal.solids[solid.solid].versions[since];
            Pieces              past(journal, translated(*mesh_of(v), -v.follow), since, options.plane_snap, &work);
            for (int o : outputs)
                for (int i : past.chosen({ s, o }))
                    lost_by[o].push_back(past.shells(s)[size_t(i)]);
        }
        for (auto &[o, bodies] : lost_by)
            for (indexed_triangle_set &body : bodies) {
                lost.push_back(std::move(body));
                lost_of.push_back(o);
            }
        for (size_t j = 0; j < is.size() && !lost.empty(); ++j)
            if (!taken[j]) {
                fresh.push_back(is[j]);
                index.push_back(int(j));
            }
        if (!fresh.empty()) {
            work.match(lost.size(), fresh.size());
            const ShellLinks  back = link_shells(lost, fresh);
            std::vector<char> is_back(size_t(n), 0);
            // First the bodies, then the cavities of those that are back.
            for (bool cavity : { false, true })
                for (size_t i = 0; i < lost.size(); ++i) {
                    const int o = lost_of[i];
                    if ((mesh_volume(lost[i]) < 0.) != cavity)
                        continue;
                    const bool alone = cavity && std::none_of(lost.begin(), lost.end(), [&](const indexed_triangle_set &l) { return lost_of[size_t(&l - lost.data())] == o && mesh_volume(l) > 0.; });
                    if (back.guess[i] || (cavity && !alone && !is_back[size_t(o)]))
                        continue;
                    auto of_another = [&](int j) {
                        for (size_t k = 0; k < lost.size(); ++k)
                            if (lost_of[k] != o && std::find(back.now[k].begin(), back.now[k].end(), j) != back.now[k].end())
                                return true;
                        return false;
                    };
                    if (std::any_of(back.now[i].begin(), back.now[i].end(), of_another))
                        continue;
                    for (int j : back.now[i])
                        if (const int at = index[size_t(j)]; !taken[size_t(at)]) {
                            taken[size_t(at)] = 1;
                            is_back[size_t(o)] = 1;
                            mine[size_t(o)].push_back(at);
                        }
                }
        }
        std::vector<int> added, voids;
        for (size_t j = 0; j < is.size(); ++j)
            if (const double volume = taken[j] ? 0. : mesh_volume(is[j]); volume < 0.)
                voids.push_back(int(j));
            else if (volume >= 0.01) // the program drops smaller ones
                added.push_back(int(j));

        // Only what is still in the project is worth a word.
        auto shown = [&](int o) {
            return std::any_of(live.begin(), live.end(), [&](const Live &l) {
                for (int a = l.match.op, b = l.match.output; a >= 0;) {
                    if (a == s && b == o)
                        return true;
                    const Input &in = journal.ops[a].inputs[journal.ops[a].outputs[b].input];
                    a               = in.op;
                    b               = in.output;
                }
                return false;
            });
        };
        if (options.pair_bodies && options.new_bodies != NewBodyPolicy::Drop && !plan.has(Reason::BodyAmbiguous)) {
            std::vector<int> gone;
            for (int o = 0; o < n; ++o) {
                bool in_use = false;
                for (int copy = o; copy < n; ++copy)
                    in_use |= first[size_t(copy)] == o && shown(copy);
                if (in_use && first[size_t(o)] == o && mine[size_t(o)].empty() && !gen_at(o).gone && !gen_at(o).all && !old.chosen({ s, o }).empty())
                    gone.push_back(o);
            }
            auto box_of = [&](int o) {
                BoundingBoxf3 out;
                for (int i : old.chosen({ s, o }))
                    out.merge(used_bounding_box(was[size_t(i)]));
                return out;
            };
            auto pair = [&](size_t g, size_t a, bool likely) {
                const int o = gone[g], j = added[a];
                mine[size_t(o)].push_back(j);
                plan.replaced.push_back({ s, o, box_of(o).size(), used_bounding_box(is[size_t(j)]).size(), likely });
                gone.erase(gone.begin() + g);
                added.erase(added.begin() + a);
            };
            while (!gone.empty() && !added.empty()) {
                double best = 0.;
                size_t g    = 0, a = 0;
                for (size_t i = 0; i < gone.size(); ++i)
                    for (size_t k = 0; k < added.size(); ++k)
                        if (const double v = box_overlap(box_of(gone[i]), used_bounding_box(is[size_t(added[k])])); v > best) {
                            best = v;
                            g    = i;
                            a    = k;
                        }
                if (best <= 0. && (gone.size() > 1 || added.size() > 1))
                    break;
                const BoundingBoxf3 before = box_of(gone[g]), after = used_bounding_box(is[size_t(added[a])]);
                auto       overlaps = [&](size_t i, size_t k) { return box_overlap(box_of(gone[i]), used_bounding_box(is[size_t(added[k])])) > 0.2; };
                bool       rival    = false;
                for (size_t i = 0; i < gone.size(); ++i)
                    rival |= i != g && overlaps(i, a);
                for (size_t k = 0; k < added.size(); ++k)
                    rival |= k != a && overlaps(g, k);
                pair(g, a, !rival && after.contains(before.center()) && before.contains(after.center()));
            }
            std::sort(plan.replaced.begin(), plan.replaced.end(), [](const ReplacedBody &a, const ReplacedBody &b) { return std::tie(a.op, a.output) < std::tie(b.op, b.output); });
            for (const ReplacedBody &r : plan.replaced)
                if (r.op == s)
                    find(Reason::BodyReplaced, solid.solid, s, r.output);
        }

        // A new cavity belongs to the body around it, which can be a new one.
        std::map<int, std::vector<int>> voids_of; // of a new body
        for (int j : voids) {
            const BoundingBoxf3 box    = used_bounding_box(is[size_t(j)]);
            std::vector<int> *  around = nullptr;
            double              size   = std::numeric_limits<double>::infinity();
            auto                look   = [&](int k, std::vector<int> &to) {
                if (const BoundingBoxf3 b = used_bounding_box(is[size_t(k)]); mesh_volume(is[size_t(k)]) > 0. && b.contains(box) && b.size().norm() < size) {
                    around = &to;
                    size   = b.size().norm();
                }
            };
            for (int o = 0; o < n; ++o)
                for (int k : mine[size_t(o)])
                    look(k, mine[size_t(o)]);
            for (int k : added)
                look(k, voids_of[k]);
            if (around)
                around->push_back(j);
        }

        auto solids_in = [](const std::vector<indexed_triangle_set> &shells, const std::vector<int> &of) {
            return std::count_if(of.begin(), of.end(), [&shells](int i) { return mesh_volume(shells[size_t(i)]) > 0.; });
        };
        for (int o = 0; o < n; ++o)
            if (first[size_t(o)] != o)
                mine[size_t(o)] = mine[size_t(first[size_t(o)])];
        for (int o = 0; o < n; ++o) {
            std::vector<int> &m   = mine[size_t(o)];
            const Generation  gen = gen_at(o);
            if (gen.all) {
                m.clear();
                for (size_t j = 0; j < is.size(); ++j)
                    m.push_back(int(j));
                added.clear();
            }
            std::sort(m.begin(), m.end());
            now.choose({ s, o }, m);
            SplitPlan p { s, o, {} };
            p.gen.all  = gen.all;
            p.gen.gone = m.empty();
            for (int j : m)
                p.gen.bodies.push_back(now.marks(s)[size_t(j)]);
            if (const indexed_triangle_set *mesh = now.mesh({ s, o })) {
                p.gen.c  = used_bounding_box(*mesh).center();
                p.gen.fp = fingerprint(translated(*mesh, -p.gen.c));
            }
            plan.splits.push_back(std::move(p));
            if (!shown(o) || gen.all)
                continue;
            const std::vector<int> &before = old.chosen({ s, o });
            if (m.empty()) {
                if (!gen.gone && !plan.has(Reason::BodyAmbiguous))
                    find(Reason::BodyGone, solid.solid, s, o);
                continue;
            }
            if (!before.empty() && solids_in(is, m) > solids_in(was, before))
                find(Reason::BodyDivided, solid.solid, s, o, double(solids_in(is, m)));
            if (!before.empty() && std::all_of(before.begin(), before.end(), [&](int i) { return links.moved[size_t(i)] != Vec3d::Zero(); })) {
                body_moved[{ s, o }] = links.moved[size_t(before.front())];
                find(Reason::BodyMoved, solid.solid, s, o, links.moved[size_t(before.front())].norm());
            }
            if (std::any_of(before.begin(), before.end(), [&links](int i) { return links.slid[size_t(i)] != 0; }))
                body_slid.insert({ s, o });
        }
        if (added.empty() || options.new_bodies == NewBodyPolicy::Drop)
            continue;

        // Next to a part of the same split, in every copy of the object. Two of them in one object: these are parts.
        std::map<OutputId, std::vector<const Live *>> next_to;
        for (const Live &l : live)
            if (l.match.op == s && l.match.found() && !gen_at(l.match.output).gone &&
                std::any_of(live.begin(), live.end(), [&](const Live &o) { return o.object == l.object && o.volume != l.volume && o.match.op == s; }))
                next_to[{ first[size_t(l.match.output)], l.match.generation }].push_back(&l);
        const auto most = std::max_element(next_to.begin(), next_to.end(), [](const auto &a, const auto &b) { return a.second.size() < b.second.size(); });
        std::string base;
        int         number = 0;
        if (most != next_to.end()) {
            // "part.stl_2" -> "part.stl_4" when there are three.
            const ModelObject &object = *model.objects[most->second.front()->object];
            base                      = most->second.front()->v->name;
            if (const size_t end = base.find_last_not_of("0123456789"); end != std::string::npos && end + 1 < base.size() && base[end] == '_')
                base.resize(end);
            for (const ModelVolume *v : object.volumes)
                if (v->name.size() > base.size() + 1 && v->name.compare(0, base.size() + 1, base + "_") == 0)
                    number = std::max(number, std::atoi(v->name.c_str() + base.size() + 1));
            base = for_plan(base);
        }
        for (int j : added) {
            NewBody b;
            b.op     = s;
            b.mesh   = is[size_t(j)];
            b.bodies = { now.marks(s)[size_t(j)] };
            for (int k : voids_of[j]) {
                b.bodies.push_back(now.marks(s)[size_t(k)]);
                its_merge(b.mesh, is[size_t(k)]);
            }
            if (most != next_to.end()) {
                b.name       = base + "_" + std::to_string(++number);
                b.output     = most->first.first;
                b.generation = most->first.second;
                for (const Live *l : most->second)
                    b.next_to.emplace_back(model.objects[l->object]->id(), l->v->id());
            }
            plan.new_bodies.push_back(std::move(b));
        }
        find(most != next_to.end() ? Reason::BodyAdded : Reason::BodyLeftOut, solid.solid, s, -1, double(added.size()));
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
        if (s.shells_old != s.shells_new && recipe.journal.ops[op].mode != Mode::Split)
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
    std::vector<Found>              all;
    AtCut                           at_cut;
    std::map<OutputId, Transform3d> to_cads;
    for (const auto &[key, fit] : connector_fit) {
        const auto [op, connector] = key;
        // It may be gone already: deleted by the user, or by an earlier refresh.
        std::vector<DroppedConnector> volumes = connector_volumes(op, connector, at_cut);
        int                           at      = op;
        if (volumes.empty() || !has_view(recipe.journal, at, fit.output))
            continue;
        const auto [known, first] = to_cads.try_emplace({ op, fit.output });
        if (first)
            known->second = derive_view(recipe.journal, op, fit.output).M.inverse();
        const Transform3d to_cad = known->second;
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
        plan.connectors.push_back({ f.op, f.connector, for_plan(name), f.drop });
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
std::vector<DroppedConnector> Planner::connector_volumes(int op_idx, int connector, AtCut &at_cut) const
{
    const Journal &               journal = recipe.journal;
    const Op &                    op      = journal.ops[op_idx];
    const ConnectorDef &          def     = op.connectors[connector];
    const Vec3d                   center  = op.C.inverse() * def.pos;
    const double                  radius = def.radius + def.radius_tolerance, height = def.height + def.height_tolerance;
    if (at_cut.op != op_idx)
        at_cut.pieces.clear();
    for (const Live &l : live) {
        if (at_cut.op == op_idx)
            break; // known from the connector before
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
        at_cut.pieces.push_back({ &l, op.C.inverse() * derive_view(journal, o, i).M * derive_view(journal, l.match.op, l.match.output).M.inverse() * translation_transform(gen.c) * l.v->get_matrix().inverse() });
    }
    at_cut.op = op_idx;
    std::vector<DroppedConnector> out;
    for (const AtCut::Piece &piece : at_cut.pieces) {
        const Live &       l      = *piece.live;
        const ModelObject &object = *model.objects[l.object];
        for (size_t v = 0; v < object.volumes.size(); ++v) {
            const ModelVolume &volume = *object.volumes[v];
            // A blocker or a modifier at the same place was made by the user.
            if (is_solid(volume) || volume.mesh().empty() || !(volume.is_negative_volume() || volume.is_model_part()))
                continue;
            const auto [points, first] = at_cut.points.try_emplace(&volume);
            if (first)
                points->second = points_of(volume.mesh().its);
            const Transform3d t        = piece.to_plane * volume.get_matrix();
            double            farthest = 0., depth = 0.;
            // The bulge of a snap reaches a bit beyond the radius.
            const auto        fits     = [&] { return farthest < 1.35 * radius + 0.15 && depth < 2. * height + 0.5; };
            for (const Vec3d &p : points->second) {
                const Vec3d q = t * p - center;
                farthest      = std::max(farthest, q.head<2>().norm());
                depth         = std::max(depth, std::abs(q.z()));
                if (!fits())
                    break;
            }
            if (farthest > 0.7 * def.radius && fits())
                out.push_back({ object.id(), volume.id(), l.object, v, 0 });
        }
    }
    // The program marks those of a cut, and the mark is in the project file. Only without any mark the place alone decides.
    auto marked = [this](const DroppedConnector &d) { return model.objects[d.object]->volumes[d.volume]->cut_info.is_connector; };
    if (std::any_of(out.begin(), out.end(), marked))
        out.erase(std::remove_if(out.begin(), out.end(), [&marked](const DroppedConnector &d) { return !marked(d); }), out.end());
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
    MoveCertainty certain;
    out.moved                      = frame_shift(was, is, options, &out.grew, nullptr, &certain);
    if (out.moved && !certain.enough) // as in Planner::plan_file()
        std::swap(out.moved, out.grew);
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
    std::vector<RefreshEntry> entries;
    for (const auto &[name, mesh] : files) {
        RefreshEntry entry { mesh, {} };
        for (int i = 0; i < int(recipe.journal.solids.size()); ++i)
            if (!name.empty() && recipe.journal.solids[i].file == name)
                entry.solids.insert(i);
        entries.push_back(std::move(entry));
    }
    return plan_refresh(model, recipe, entries, options);
}

RefreshPlan plan_refresh(const Model &model, const Recipe &recipe, const std::vector<RefreshEntry> &entries, const Options &options)
{
    Planner planner { model, recipe, options, {}, {} };
    planner.plan.journal = state_of(recipe.journal);
    planner.entry_of.assign(recipe.journal.solids.size(), -1);
    for (size_t e = 0; e < entries.size(); ++e)
        for (int solid : entries[e].solids) {
            if (solid < 0 || solid >= int(planner.entry_of.size()) || planner.entry_of[solid] >= 0) {
                planner.find(Reason::PlanRefused, -1, -1, -1, 0., 0., Level::Refuse);
                return std::move(planner.plan);
            }
            planner.entry_of[solid] = int(e);
        }
    Origins origins = origins_of(model, recipe.journal);
    planner.live    = std::move(origins.live);
    planner.alike   = std::move(origins.alike);
    planner.changed = std::move(origins.changed);
    struct Part { std::set<int> solids; const indexed_triangle_set *mesh; bool whole_copy; };
    std::map<std::pair<int, size_t>, Part> parts; // the second number only tells those without a first one apart
    for (size_t e = 0; e < entries.size(); ++e) {
        Part &part = parts.try_emplace({ entries[e].part, entries[e].part < 0 ? e : 0 }, Part { {}, &entries[e].mesh, false }).first->second;
        part.solids.insert(entries[e].solids.begin(), entries[e].solids.end());
        part.whole_copy |= entries[e].whole_copy;
    }
    for (const auto &[of, part] : parts)
        planner.leave_copies(part.solids, *part.mesh, part.whole_copy);
    for (size_t e = 0; e < entries.size(); ++e) {
        std::vector<int> solids;
        std::copy_if(entries[e].solids.begin(), entries[e].solids.end(), std::back_inserter(solids), [&planner](int solid) { return planner.has_live(solid); });
        if (solids.empty() && !planner.has_staying(entries[e]))
            planner.plan.without_piece.push_back(e);
        for (int solid : entries[e].solids)
            if (!planner.has_live(solid))
                planner.list_left(solid, entries[e].mesh);
        if (!solids.empty())
            try {
                planner.plan_file(solids, entries[e].mesh);
            } catch (const TooMuchWork &) { // outside of one solid: taking the file apart
                for (int solid : solids)
                    planner.within_limits_of_work(solid, [] { throw TooMuchWork(); });
            }
        for (int solid : entries[e].solids)
            planner.list_changed(solid);
    }
    if (options.keeps_paint)
        planner.refuse_deep_paint();
    if (planner.plan.solids.empty() && planner.plan.findings.empty() && planner.plan.staying.empty())
        planner.find(Reason::NothingToRefresh, -1);
    return std::move(planner.plan);
}

RefreshPlan open_readings(const Model &model, const Recipe &recipe, const Options &options)
{
    Planner        planner { model, recipe, options, {}, {} };
    const Journal &journal = recipe.journal;
    planner.plan.journal   = state_of(journal);
    planner.live           = find_live(model, journal);
    for (const Live &l : planner.live)
        for (int op = l.match.op, output = l.match.output; op >= 0;) {
            const Op &o = journal.ops[op];
            // After the first refresh the user has seen the result.
            if (o.outputs[output].gens.size() == 1 && std::count(o.notes.begin(), o.notes.end(), Reason::InferredAmbiguous) != 0)
                planner.ask_reading(root_solid(journal, op, output), op, output, *l.v);
            const Input &in = o.inputs[o.outputs[output].input];
            op              = in.op;
            output          = in.output;
        }
    return std::move(planner.plan);
}

void shift_volume(ModelVolume &volume, const Vec3d &by)
{
    if (volume.is_assemble_initialized())
        volume.set_assemble_from_transform(volume.get_assemble_transformation().get_matrix() * translation_transform(by));
    volume.set_transformation(volume.get_matrix() * translation_transform(by));
}

void set_new_mesh(NewMesh &to, const indexed_triangle_set &its)
{
    to.mesh = std::make_shared<const TriangleMesh>(its);
    to.hull = std::make_shared<const TriangleMesh>(to.mesh->convex_hull_3d());
}

void put_mesh(ModelVolume &volume, NewMesh &from, const Vec3d &by, const Vec3d &center)
{
    // As commit_mesh_keep_paint() does it, which asks for memory.
    volume.set_mesh(from.mesh);
    volume.supported_facets.assign(std::move(from.paint.supported));
    volume.seam_facets.assign(std::move(from.paint.seam));
    volume.mmu_segmentation_facets.assign(std::move(from.paint.mmu));
    volume.fuzzy_skin_facets.assign(std::move(from.paint.fuzzy));
    // Upstream leaves the rest to the caller. center_geometry_after_creation() cannot do it: it adds the
    // shift to the volume offset without applying the rotation and scale of the volume.
    shift_volume(volume, by);
    volume.source.mesh_offset = center;
    volume.set_convex_hull_shared_ptr(from.hull);
    volume.invalidate_convex_hull_2d();
    volume.set_new_unique_id();
    volume.get_object()->invalidate_bounding_box();
}

// New parts, finished but not in their object yet, so that they can be put there without asking for memory.
class NewVolumes
{
public:
    explicit NewVolumes(size_t count) : m_count(count) { m_made.reserve(count); }
    NewVolumes(const NewVolumes &) = delete;
    ~NewVolumes()
    {
        for (const auto &[object, volume] : m_made)
            delete volume;
    }
    // A copy of `next_to` with another mesh.
    ModelVolume &make(ModelObject &object, const ModelVolume &next_to, TriangleMesh &&mesh)
    {
        // Without instances the program stores no backup of the object, which would have the part already.
        struct Hidden {
            ModelObject &     object;
            ModelInstancePtrs instances;
            explicit Hidden(ModelObject &o) : object(o) { instances.swap(object.instances); }
            ~Hidden() { instances.swap(object.instances); }
        } hidden(object);
        const size_t before = object.volumes.size();
        object.volumes.reserve(before + m_count);
        // Also when add_volume() stops after it put the part there.
        const auto take_out = [&] {
            if (object.volumes.size() > before) {
                m_made.emplace_back(&object, object.volumes.back());
                object.volumes.pop_back();
                object.invalidate_bounding_box();
            }
        };
        try {
            object.add_volume(next_to, std::move(mesh));
        } catch (...) {
            take_out();
            throw;
        }
        take_out();
        return *m_made.back().second;
    }
    void place()
    {
        for (const auto &[object, volume] : m_made) {
            object->volumes.push_back(volume);
            object->invalidate_bounding_box();
        }
        m_made.clear();
    }

private:
    size_t                                              m_count;
    std::vector<std::pair<ModelObject *, ModelVolume *>> m_made;
};

// As ModelObject::delete_volume(), but the last volume and the copies of the object keep their matrix, and there is no backup,
// which could fail.
static void remove_volume(ModelObject &object, const ObjectID &id)
{
    const auto it  = std::find_if(object.volumes.begin(), object.volumes.end(), [&id](const ModelVolume *v) { return v->id() == id; });
    const int  idx = int(it - object.volumes.begin());
    delete *it;
    object.volumes.erase(it);
    BrimPoints &brim = object.brim_points;
    brim.erase(std::remove_if(brim.begin(), brim.end(), [idx](const BrimPoint &p) { return p.volume_idx == idx; }), brim.end());
    for (BrimPoint &p : brim)
        if (p.volume_idx > idx)
            --p.volume_idx;
    object.invalidate_bounding_box();
}

static void apply(Model &model, Recipe &recipe, const RefreshPlan &plan, const Options &options, const std::function<bool(const Recipe &next)> &store, ApplyResult &result)
{
    const auto fail = [&result](Reason reason) { result.error = reason; };
    if (plan.level >= Level::Ask)
        return fail(Reason::PlanRefused);
    if (plan.pieces.empty())
        return fail(plan.has(Reason::Unchanged) ? Reason::Unchanged : Reason::NothingToRefresh);
    if (state_of(recipe.journal) != plan.journal)
        return fail(Reason::PlanOutdated);

    // Everything that can fail or needs memory comes first and works on copies. After `store` nothing may do that any more:
    // the record is ahead of the parts then, and one that moved but kept its shape would pass for one that is up to date.
    struct Ready { ModelVolume *volume; NewMesh is; Vec3d c_old, c_new, by; };
    std::vector<Ready> ready;
    Recipe             next = recipe;
    for (const SolidPlan &s : plan.solids) {
        const std::string id = content_id(s.mesh);
        next.solids.emplace(id, s.mesh);
        if (!s.catch_up)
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

        if (!is_paint_within_limits(*object.volumes[vi]))
            return fail(Reason::PaintTooDeep);

        Output &out = next.journal.ops[p.op].outputs[p.output];
        Ready   r;
        r.volume = object.volumes[vi];
        r.c_old  = out.gens[p.generation].c;
        r.c_new  = used_bounding_box(p.mesh).center();
        r.by     = r.c_new - r.c_old - (p.stay ? p.body_moved : Vec3d(Vec3d::Zero()));
        // Paint is carried over by position, so it needs the new mesh in the frame of the old one.
        if (!r.volume->reproject_paint_keep(TriangleMesh(translated(p.mesh, -r.c_old - p.body_moved)), r.is.paint, nullptr, options.cancel))
            return fail(Reason::Canceled);
        set_new_mesh(r.is, translated(p.mesh, -r.c_new));
        // A copy that comes later can have it already.
        if (const int version = int(next.journal.solids[root_solid(next.journal, p.op, p.output)].versions.size()) - 1; grown.insert({ p.op, p.output }).second && out.gens.back().version < version)
            out.gens.push_back({ version, r.c_new, fingerprint(r.is.mesh->its) });
        result.changed.emplace_back(oi, vi);
        ready.push_back(std::move(r));
    }

    auto newest = [&next](int op, int output) { return int(next.journal.solids[root_solid(next.journal, op, output)].versions.size()) - 1; };
    // Every piece of a split has to know its bodies in this version, for the next refresh and for the cuts after it.
    for (const SplitPlan &s : plan.splits) {
        Output &   out = next.journal.ops[s.op].outputs[s.output];
        Generation gen = s.gen;
        gen.version    = newest(s.op, s.output);
        if (gen.gone || grown.count({ s.op, s.output }) > 0) {
            gen.c  = out.gens.back().c;
            gen.fp = out.gens.back().fp;
        }
        if (grown.insert({ s.op, s.output }).second)
            out.gens.push_back(std::move(gen));
        else
            out.gens.back() = std::move(gen);
    }
    for (const std::array<int, 3> &k : plan.kept)
        if (Output &out = next.journal.ops[k[0]].outputs[k[1]]; true) {
            Generation gen = out.gens[k[2]];
            if (grown.insert({ k[0], k[1] }).second) {
                gen.version = newest(k[0], k[1]);
                out.gens.push_back(std::move(gen));
            } else if (next.journal.ops[k[0]].mode == Mode::Split) {
                out.gens.back().c  = gen.c; // what the volume shows, which need not be the last one
                out.gens.back().fp = gen.fp;
            }
        }
    struct Addition { ModelObject *object; ModelVolume *next_to; const NewBody *body; std::string guid; Vec3d c_old, c_new; };
    std::vector<Addition> additions;
    for (const NewBody &b : plan.new_bodies) {
        if (b.next_to.empty())
            continue;
        Op &       op = next.journal.ops[b.op];
        Generation gen;
        gen.version = newest(b.op, 0);
        gen.c       = used_bounding_box(b.mesh).center();
        gen.fp      = fingerprint(translated(b.mesh, -gen.c));
        gen.bodies  = b.bodies;
        // One id for all copies.
        Addition a { nullptr, nullptr, &b, boost::uuids::to_string(boost::uuids::random_generator()()), recipe.journal.ops[b.op].outputs[b.output].gens[b.generation].c, gen.c };
        for (const auto &[object_id, volume_id] : b.next_to)
            for (ModelObject *object : model.objects)
                if (object->id() == object_id)
                    for (ModelVolume *v : object->volumes)
                        if (v->id() == volume_id) {
                            a.object  = object;
                            a.next_to = v;
                            additions.push_back(a);
                        }
        if (a.object == nullptr)
            return fail(Reason::PlanOutdated);
        op.outputs.push_back({ op.outputs[b.output].input, true, a.guid, op.outputs[b.output].object_name, { gen } });
    }

    // Before the matrix of the part next to it changes.
    NewVolumes new_volumes(additions.size());
    for (const Addition &a : additions) {
        ModelVolume &v       = new_volumes.make(*a.object, *a.next_to, TriangleMesh(translated(a.body->mesh, -a.c_new)));
        v.name               = a.body->name;
        v.source             = ModelVolume::Source();
        v.source.mesh_offset = a.c_new;
        v.cut_info           = ModelVolume::CutInfo();
        v.set_transformation(a.next_to->get_matrix());
        shift_volume(v, a.c_new - a.c_old);
        v.calculate_convex_hull();
        v.set_part_guid(a.guid);
        result.extended.insert(size_t(std::find(model.objects.begin(), model.objects.end(), a.object) - model.objects.begin()));
    }

    struct Drop { ModelObject *object; ObjectID volume; ModelVolume *last; DynamicPrintConfig settings; };
    std::vector<Drop> drop;
    for (const DroppedConnector &d : plan.dropped) {
        const auto object = std::find_if(model.objects.begin(), model.objects.end(), [&d](const ModelObject *o) { return o->id() == d.object_id; });
        if (object == model.objects.end() || std::none_of((*object)->volumes.begin(), (*object)->volumes.end(), [&d](const ModelVolume *v) { return v->id() == d.volume_id; }))
            return fail(Reason::PlanOutdated);
        drop.push_back({ *object, d.volume_id, nullptr, {} });
    }
    // The settings of a single part belong to its object. A project file keeps them nowhere else.
    for (size_t i = 0; i < drop.size(); ++i) {
        ModelObject *const                 object = drop[i].object;
        const auto                         here   = [object](const auto &x) { return x.object == object; };
        const std::vector<ModelVolume *> & all    = object->volumes;
        if (std::any_of(drop.begin() + long(i) + 1, drop.end(), here) || std::any_of(additions.begin(), additions.end(), here))
            continue; // the last one of an object does it
        const auto stays = [&](const ModelVolume *v) { return std::none_of(drop.begin(), drop.end(), [v](const Drop &d) { return d.volume == v->id(); }); };
        if (std::count_if(all.begin(), all.end(), stays) != 1)
            continue;
        drop[i].last     = *std::find_if(all.begin(), all.end(), stays);
        drop[i].settings = object->config.get();
        drop[i].settings.apply(drop[i].last->config.get());
    }
    // All pieces of the project, also those that stay as they are.
    // A string keeps its room, so the id of a part that has none goes in later without asking for more.
    std::vector<std::pair<ModelVolume *, std::string>> ids;
    for (const LostId &l : lost_ids(model, recipe.journal)) {
        std::string guid = l.volume->part_guid();
        if (guid.empty()) {
            guid = boost::uuids::to_string(boost::uuids::random_generator()());
            l.volume->set_part_guid(guid);
            l.volume->set_part_guid("");
            ids.emplace_back(l.volume, guid);
        }
        take_over_id(next.journal, l.id, guid);
        const ModelObject *object = l.volume->get_object();
        result.followed.emplace_back(size_t(std::find(model.objects.begin(), model.objects.end(), object) - model.objects.begin()),
                                     size_t(std::find(object->volumes.begin(), object->volumes.end(), l.volume) - object->volumes.begin()), guid);
    }
    for (const auto &[solid, file] : plan.files)
        next.journal.solids[solid].file = file;
    for (const auto &[solid, link] : plan.not_of)
        next.journal.solids[solid].not_of = link;
    keep_copies(next.journal, model);
    // For a record that has no room. Looked at only when it could not be stored, as nothing here may take long or fail for nothing.
    const auto cut_short = [&] {
        if (has_room(next.journal))
            return false;
        const Origins           now = origins_of(model, recipe.journal);
        std::vector<ShownState> shown; // after this refresh
        for (const Live &l : now.live)
            if (l.match.generation >= 0 && std::none_of(ready.begin(), ready.end(), [&l](const Ready &r) { return r.volume == l.v; }))
                shown.push_back({ { l.match.op, l.match.output }, l.match.generation });
        for (const Alike &a : now.alike)
            for (const Match &m : a.of)
                shown.push_back({ { m.op, m.output }, m.generation });
        const size_t n = drop_old_states(next.journal, shown);
        if (n > 0)
            BOOST_LOG_TRIVIAL(info) << "onslicer: the record is nearly full, " << n << " old states of pieces were dropped";
        return n > 0;
    };
    if (store && !store(next) && !(cut_short() && store(next)))
        return fail(Reason::RecordNotStored);
    for (const auto &[volume, guid] : ids)
        volume->set_part_guid(guid);
    for (Ready &r : ready)
        put_mesh(*r.volume, r.is, r.by, r.c_new);
    new_volumes.place();
    for (Drop &d : drop) {
        remove_volume(*d.object, d.volume);
        if (d.last) {
            d.object->config.assign_config(std::move(d.settings));
            d.last->config.reset();
        }
    }
    recipe    = std::move(next);
    result.ok = true;
}

ApplyResult apply_refresh(Model &model, Recipe &recipe, const RefreshPlan &plan, const Options &options, const std::function<bool(const Recipe &next)> &store)
{
    ApplyResult result; // not moved at the end: some standard libraries ask for memory when they move a set
    apply(model, recipe, plan, options, store, result);
    return result;
}

}} // namespace Slic3r::Recut
