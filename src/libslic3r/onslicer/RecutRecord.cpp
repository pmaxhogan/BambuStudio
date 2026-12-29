// Recording a cut, checking the record, and finding its pieces again.
#include "RecutDetail.hpp"
#include "RecutRemember.hpp"
#include "RecutReload.hpp"

#include "../Geometry.hpp"

#include <boost/algorithm/string/predicate.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace Slic3r { namespace Recut {

using boost::algorithm::iequals;
using Geometry::Transformation;
using Geometry::translation_transform;

int root_solid(const Journal &journal, int op, int output)
{
    const Input &input = journal.ops[op].inputs[journal.ops[op].outputs[output].input];
    return input.op < 0 ? input.solid : root_solid(journal, input.op, input.output);
}

std::set<OutputId> used_up(const Journal &journal)
{
    count_used_up();
    std::set<OutputId> out;
    for (const Op &op : journal.ops)
        for (const Input &in : op.inputs)
            if (in.op >= 0)
                out.insert({ in.op, in.output });
    return out;
}

Match resolve(const Journal &journal, const ModelVolume &volume) { return resolve(journal, volume, used_up(journal)); }

Match resolve(const Journal &journal, const ModelVolume &volume, const std::set<OutputId> &used, Shapes *shapes)
{
    count_look();
    if (!is_solid(volume) || journal.ops.empty())
        return {};
    const Fingerprint fp       = shapes ? shapes->fingerprint(volume) : fingerprint(volume.mesh().its);
    auto              shape_of = [&fp](const Output &out) {
        // Newest first: after undo the older generation is the one that fits.
        for (int g = int(out.gens.size()) - 1; g >= 0; --g)
            if (same_shape(out.gens[g].fp, fp))
                return g;
        return -1;
    };

    std::vector<Match> candidates;
    for (int o = 0; o < int(journal.ops.size()); ++o)
        for (int i = 0; i < int(journal.ops[o].outputs.size()); ++i) {
            const Output &out = journal.ops[o].outputs[i];
            const int     gen = shape_of(out);
            if (!volume.part_guid().empty() && volume.part_guid() == out.guid)
                return { gen >= 0 ? Match::How::Guid : Match::How::Stale, o, i, gen };
            if (gen >= 0 && used.count({ o, i }) == 0)
                candidates.push_back({ Match::How::Shape, o, i, gen });
        }
    if (candidates.size() <= 1)
        return candidates.empty() ? Match() : candidates.front();

    auto unique = [&candidates](Match::How how, auto &&predicate) {
        Match found;
        for (const Match &m : candidates)
            if (predicate(m)) {
                if (found.found())
                    return Match();
                found     = m;
                found.how = how;
            }
        return found;
    };
    // A volume without a file name comes back from a 3mf without its shift. Zero must not be mistaken for a real one.
    if (volume.source.mesh_offset != Vec3d::Zero())
        if (Match m = unique(Match::How::MeshOffset, [&](const Match &m) { return close_abs(journal.ops[m.op].outputs[m.output].gens[m.generation].c, volume.source.mesh_offset, 1e-3); }); m.found())
            return m;
    if (const ModelObject *object = volume.get_object())
        if (Match m = unique(Match::How::ObjectName, [&](const Match &m) { return journal.ops[m.op].outputs[m.output].object_name == object->name; }); m.found())
            return m;
    return { Match::How::Ambiguous, candidates.front().op, candidates.front().output, -1 };
}

// ---- Recording -----------------------------------------------------------------------------

std::vector<ReplayedPiece> replay(const Op &op, const Transform3d &V, const TriangleMesh &mesh)
{
    Model        model;
    ModelObject *object = model.add_object();
    object->name        = "piece";
    object->add_instance()->set_transformation(Transformation(op.I0));
    object->add_volume(mesh, false)->set_transformation(V);

    const ModelObjectCutAttributes both = ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower;
    Cut                            cut(object, 0, op.C, both);
    const ModelObjectPtrs &        results = op.mode == Mode::Groove ? cut.perform_with_groove(op.groove, op.rotation_m) : cut.perform_with_plane();

    std::vector<ReplayedPiece> pieces;
    for (const ModelObject *result : results)
        for (const ModelVolume *v : result->volumes)
            if (is_solid(*v)) {
                ReplayedPiece piece;
                // An empty half is dropped from the results, so the position in the list says nothing.
                piece.upper = result->name.size() >= 2 && result->name.compare(result->name.size() - 2, 2, "_A") == 0;
                piece.mesh  = v->mesh();
                // Not taken from the volume matrix: deleting the second to last volume of an object
                // (the groove merge does) moves that matrix into the instances.
                piece.c     = v->source.mesh_offset;
                pieces.push_back(std::move(piece));
            }
    return pieces;
}

// cut_mesh() returns doubled or missing caps when a face of the mesh lies next to the plane, but not on it.
static bool caps_are_sound(const indexed_triangle_set &source, double scale, const std::vector<ReplayedPiece> &halves)
{
    if (its_num_open_edges(source) > 0)
        return true; // nothing to compare with
    double volume = 0.;
    for (const ReplayedPiece &half : halves) {
        if (its_num_open_edges(half.mesh.its) > 0)
            return false;
        volume += mesh_volume(half.mesh.its);
    }
    // Open edges are not enough: a doubled cap can be closed and still have the wrong volume.
    return close_rel(volume, std::abs(scale) * std::abs(mesh_volume(source)), 1e-4);
}

// Index of the solid in the journal, which is extended when it is not there yet.
static int add_solid(Recipe &recipe, const std::string &file, bool whole_file, indexed_triangle_set mesh, const std::string &not_of = {})
{
    const std::string id = content_id(mesh);
    for (size_t i = 0; i < recipe.journal.solids.size(); ++i) {
        const Solid &s = recipe.journal.solids[i];
        if (s.file == file && s.not_of == not_of && s.whole_file == whole_file && s.versions.back().id == id && s.versions.back().follow == Vec3d::Zero())
            return int(i);
    }
    recipe.solids.emplace(id, std::move(mesh));
    recipe.journal.solids.push_back({ file, whole_file, { { id, Vec3d::Zero() } }, not_of });
    return int(recipe.journal.solids.size()) - 1;
}

static void add_reason(std::vector<Reason> &reasons, Reason reason)
{
    if (std::find(reasons.begin(), reasons.end(), reason) == reasons.end())
        reasons.push_back(reason);
}

std::string link_that_it_is_not(const Journal &journal, const std::string &guid, const std::string &file)
{
    const auto said = guid.empty() ? journal.not_this.end() : journal.not_this.find(boost::algorithm::to_lower_copy(guid));
    if (said != journal.not_this.end())
        for (const std::string &link : said->second)
            if (const auto it = journal.links.find(link); file == link || (it != journal.links.end() && iequals(file_name_of(journal, file), it->second.file)))
                return link;
    return {};
}

std::string name_beside(const Journal &journal, const std::string &file, const std::string &not_of)
{
    const std::string whole = file_name_of(journal, file);
    for (int n = 2;; ++n) {
        const std::string name = whole + "~" + std::to_string(n);
        if (std::none_of(journal.solids.begin(), journal.solids.end(), [&](const Solid &s) { return s.file == name && s.not_of != not_of; }))
            return name;
    }
}

CutInput input_of(Recipe &recipe, const ModelVolume &volume, const CutSources &sources, const Options &options)
{
    const Journal &             journal = recipe.journal;
    const indexed_triangle_set &mesh    = volume.mesh().its;
    CutInput                    out;
    auto                        done    = [&](const Vec3d &shift) {
        out.shift      = shift;
        out.input.guid = volume.part_guid();
        out.input.X    = volume.get_matrix() * translation_transform(-shift);
        return out;
    };
    auto                        refuse  = [&](Reason reason) {
        out.refused = reason;
        return out;
    };
    // `name`: empty for something that comes from no file.
    auto                        is_from = [&](const std::string &name, const indexed_triangle_set *file) {
        const std::optional<Located> at = file ? locate_in_file(mesh, *file, volume.source.mesh_offset, options.same_vertex) : Located { Vec3d::Zero(), normalized(mesh), true };
        if (!at)
            return false;
        const std::string not_of = name.empty() ? std::string() : link_that_it_is_not(journal, volume.part_guid(), name);
        out.input.solid = add_solid(recipe, not_of.empty() ? name : name_beside(journal, name, not_of), at->whole_file, at->solid, not_of);
        out.version     = int(recipe.journal.solids[out.input.solid].versions.size()) - 1;
        out.known       = !name.empty();
        done(at->shift);
        return true;
    };
    auto                        listed  = [&](const std::string &name) {
        const auto it = sources.files.find(name);
        return it == sources.files.end() ? nullptr : &it->second;
    };

    // The file that it names itself, and what the recipe calls that one.
    const std::string file = source_name(volume.source.input_file);
    std::string       name = file.empty() ? volume.name : volume.source.input_file;
    if (const auto it = sources.names.find(name); it != sources.names.end())
        name = it->second;
    else if (!listed(name))
        name = source_name(name);

    std::set<std::string> links = links_with(journal, volume.part_guid());
    if (const Match match = piece_of(journal, volume); match.op >= 0) {
        if (!match.found())
            return refuse(Reason::PieceEdited);
        // Its id says that it is a piece. Whose piece says the link, when the two do not agree.
        auto               is_link  = [&](const std::string &id) { return is_named_for(journal, root_solid(journal, match.op, match.output), id, journal.links.at(id).file); };
        if (links.size() != 1 || is_link(*links.begin())) {
            const Generation &gen = journal.ops[match.op].outputs[match.output].gens[match.generation];
            out.input.op          = match.op;
            out.input.output      = match.output;
            out.version           = gen.version;
            out.known             = true;
            return done(gen.c);
        }
        if (std::none_of(journal.links.begin(), journal.links.end(), [&is_link](const auto &link) { return is_link(link.first); }))
            return refuse(Reason::SourceNotFound);
    }
    if (volume.source.is_converted_from_inches || volume.source.is_converted_from_meters)
        // Its file would have to be scaled at every reload.
        return file.empty() && links.empty() ? (is_from("", nullptr), out) : refuse(Reason::SourceNotFound);
    if (links.size() > 1) {
        for (auto it = links.begin(); it != links.end();)
            it = !file.empty() && iequals(file, journal.links.at(*it).file) ? std::next(it) : links.erase(it);
        if (links.size() != 1)
            return refuse(Reason::SourceNotFound);
    }
    if (!links.empty()) {
        const Journal::Link &link = journal.links.at(*links.begin());
        const bool           same = iequals(file_name_of(name), link.file);
        // It was made from the mesh that the project keeps. The file on the disk can be another one by now.
        const std::optional<indexed_triangle_set> kept = link.kept.empty() ? std::nullopt : read_source(link.kept);
        return (kept && is_from(same ? name : link.file, &*kept)) || (listed(same ? name : link.file) && is_from(same ? name : link.file, listed(same ? name : link.file))) ? out : refuse(Reason::SourceNotFound);
    }
    if (!name.empty() && listed(name) && is_from(name, listed(name)))
        return out;
    is_from("", nullptr);
    return out;
}

static double scale_of(const View &view) { return std::max(1., view.M.linear().colwise().norm().maxCoeff()); }

bool same_piece(const indexed_triangle_set &is, const indexed_triangle_set &want, const View &view)
{
    const double    scale = scale_of(view);
    const Deviation dev   = compare(is, want);
    // Snapping a corner of a shallow face to the plane moves the outline along the plane.
    return dev.within(1.5e-3 * scale, 1e-4) || (dev.within(0.05 * scale, 1e-4) && deviation_off_planes(is, want, faces_in_out(view), AtPlane * scale) < 1.5e-3 * scale);
}

RecordResult record_cut(Recipe &recipe, const ModelObject &before, const CutCall &call, const ModelObjectPtrs &pieces, const CutSources &sources, const Options &options)
{
    if (!is_rigid(call.C))
        return { -1, false, { Reason::PlaneNotRigid } };
    // Worked on a copy: a cut that cannot be recorded leaves nothing behind.
    Recipe   next    = recipe;
    Journal &journal = next.journal;
    Op       op;
    op.mode       = call.groove ? Mode::Groove : Mode::Planar;
    op.anchor     = call.anchor;
    op.attributes = call.attributes;
    op.I0         = before.instances[call.instance]->get_transformation().get_matrix_no_offset();
    op.C          = call.C;
    op.rotation_m = call.rotation_m;
    if (call.groove)
        op.groove = *call.groove;
    op.connectors = call.connectors;

    struct Live { const ModelObject *object; ModelVolume *volume; Fingerprint fp; bool claimed; int input; };
    std::vector<Live> live;
    for (ModelObject *object : pieces)
        for (ModelVolume *v : object->volumes)
            if (is_solid(*v))
                live.push_back({ object, v, fingerprint(v->mesh().its), false, 0 });

    // What went in: pieces of earlier cuts, bodies of a file, or something made in the program.
    std::vector<const ModelVolume *> solids;
    std::vector<int>                 versions; // that they show
    bool                             known = false;
    for (const ModelVolume *v : before.volumes) {
        if (!is_solid(*v))
            continue;
        const CutInput in = input_of(next, *v, sources, options);
        if (in.refused)
            return { -1, false, { *in.refused } };
        known |= in.known;
        op.inputs.push_back(in.input);
        versions.push_back(in.version);
        solids.push_back(v);
    }
    if (!known || live.empty())
        return { -1, false, { Reason::SourceNotFound } };
    const Chain chain = chain_of(op, journal);
    if (chain.cuts > MaxChain)
        return { -1, false, { Reason::SelfCheckFailed } };

    // Which piece is which: repeat the cut and look for the same meshes.
    bool broken = false;
    for (size_t i = 0; i < solids.size(); ++i) {
        const std::vector<ReplayedPiece> replayed = replay(op, solids[i]->get_matrix(), solids[i]->mesh());
        const double                     scale    = (op.I0 * solids[i]->get_matrix()).linear().determinant();
        broken |= op.mode == Mode::Planar && !caps_are_sound(solids[i]->mesh().its, scale, replayed);
        for (const ReplayedPiece &piece : replayed) {
            const Fingerprint fp = fingerprint(piece.mesh.its);
            const auto it = std::find_if(live.begin(), live.end(), [&](const Live &l) { return !l.claimed && close_abs(l.volume->source.mesh_offset, piece.c, 1e-3) && same_shape(l.fp, fp); });
            if (it == live.end())
                continue;
            it->claimed = true;
            it->input   = int(i);
            op.outputs.push_back({ int(i), piece.upper, "", it->object->name, { { versions[i], piece.c, fp } } });
            it->fp.facets = op.outputs.size() - 1; // from here on the index of the output
        }
    }
    // The part that most of a piece lies on. The frame is the one of replay(): mesh + shift.
    auto come_from = [&](const ModelVolume &piece) {
        int    best = 0;
        double most = -1.;
        for (size_t i = 0; i < solids.size() && solids.size() > 1; ++i) {
            indexed_triangle_set whole = solids[i]->mesh().its;
            its_transform(whole, op.I0 * solids[i]->get_matrix());
            if (const double on = surface_agreement(translated(piece.mesh().its, piece.source.mesh_offset), whole, options.surface_distance); on > most) {
                best = int(i);
                most = on;
            }
        }
        return best;
    };
    auto unsupported = [&](Reason reason) {
        op.mode = Mode::Unsupported;
        add_reason(op.notes, reason);
        op.outputs.clear();
        for (Live &l : live) {
            l.fp.facets = op.outputs.size();
            if (!l.claimed)
                l.input = come_from(*l.volume);
            op.outputs.push_back({ l.input, true, "", l.object->name, { { versions[l.input], l.volume->source.mesh_offset, fingerprint(l.volume->mesh().its) } } });
        }
    };
    if (std::any_of(live.begin(), live.end(), [](const Live &l) { return !l.claimed; }))
        unsupported(call.by_contour ? Reason::ContourCut : Reason::SelfCheckFailed);
    else if (chain.dovetails > MaxDovetails)
        unsupported(Reason::SelfCheckFailed);

    // The view has to give the same pieces. This is what every later refresh relies on.
    journal.ops.push_back(op);
    const int index = int(journal.ops.size()) - 1;
    for (const Live &l : live) {
        if (op.mode == Mode::Unsupported)
            break;
        const int output = int(l.fp.facets);
        int       at     = index;
        if (!has_view(journal, at, output)) {
            unsupported(journal.ops[at].notes.empty() ? Reason::SelfCheckFailed : journal.ops[at].notes.front());
            break;
        }
        const Generation &        gen     = op.outputs[output].gens.front();
        const View                view    = derive_view(journal, index, output);
        const SolidVersion &      version = journal.solids[view.solid].versions[gen.version];
        const auto                source  = next.solids.find(version.id);
        if (source == next.solids.end()) {
            add_reason(op.notes, Reason::OldSourceMissing); // cannot be checked
            continue;
        }
        Pieces                     pieces_now(journal, translated(source->second, -version.follow), gen.version, options.plane_snap);
        const indexed_triangle_set *mesh = pieces_now.mesh({ index, output });
        const indexed_triangle_set is = translated(l.volume->mesh().its, gen.c), want = mesh ? *mesh : indexed_triangle_set();
        const double               scale = scale_of(view);
        if (same_piece(is, want, view))
            continue;
        if (broken && deviation_off_planes(is, want, faces_in_out(view), AtPlane * scale) < 2.5e-3 * scale)
            add_reason(op.notes, Reason::StockCutBroken);
        else {
            unsupported(Reason::SelfCheckFailed);
            break;
        }
    }

    // Two pieces, or a piece and what it was cut from, must not share a guid.
    std::set<std::string> guids;
    for (const Op &o : recipe.journal.ops)
        for (const Output &out : o.outputs)
            guids.insert(out.guid);
    for (const Live &l : live) {
        if (guids.count(l.volume->ensure_part_guid()) > 0)
            l.volume->ensure_part_guid(true);
        guids.insert(l.volume->part_guid());
        op.outputs[l.fp.facets].guid = l.volume->part_guid();
    }
    journal.ops.back() = op;
    if (!has_room(journal))
        return { -1, false, { Reason::RecordFull } };
    recipe             = std::move(next);
    return { index, op.mode != Mode::Unsupported, op.notes };
}

// The connectors that stand on a cut face of an old piece, in the frame of its mesh. `C` has the plane at z = 0.
static std::map<const ModelVolume *, std::pair<double, ConnectorDef>> connectors_at(const ModelVolume &piece, const Transform3d &C, bool upper)
{
    std::map<const ModelVolume *, std::pair<double, ConnectorDef>> out;
    if (!piece.get_object())
        return out;
    for (const ModelVolume *w : piece.get_object()->volumes) {
        if (w == &piece || !w->cut_info.is_connector || w->mesh().empty())
            continue;
        const ModelVolume::CutInfo &info   = w->cut_info;
        const Transform3d           t      = C.inverse() * piece.get_matrix().inverse() * w->get_matrix();
        const Vec3d                 center = t * w->mesh().bounding_box().center();
        double lo = std::numeric_limits<double>::infinity(), hi = -lo, radius = 0.;
        for (const Vec3d &p : points_of(w->mesh().its)) {
            const Vec3d q = t * p;
            lo     = std::min(lo, q.z());
            hi     = std::max(hi, q.z());
            radius = std::max(radius, (q - center).head<2>().norm());
        }
        // One end is on the plane. A hole goes into the piece, a plug stands out of it.
        const bool   into   = std::abs(upper ? lo : hi) < std::abs(upper ? hi : lo);
        const double off    = std::min(std::abs(lo), std::abs(hi));
        if (off > 0.3 || into == w->is_model_part())
            continue;
        ConnectorDef def;
        def.type             = int(info.connector_type);
        def.pos              = C * Vec3d(center.x(), center.y(), 0.);
        def.radius_tolerance = into ? double(info.radius_tolerance) : 0.;
        def.height_tolerance = into ? double(info.height_tolerance) : 0.;
        def.radius           = std::max(radius - def.radius_tolerance, 0.);
        def.height           = std::max(std::max(std::abs(lo), std::abs(hi)) - def.height_tolerance, 0.);
        out[w]               = { off, def };
    }
    return out;
}

RecordResult adopt_piece(Recipe &recipe, ModelVolume &volume, const Inferred &inferred, const std::string &file)
{
    if (!is_solid(volume) || !inferred.reproduced || inferred.view.cells.size() != 1 || !is_rigid(inferred.view.M))
        return { -1, false, { Reason::SelfCheckFailed } };
    if (const Match match = piece_of(recipe.journal, volume); match.how != Match::How::None)
        return { match.op, match.found(), {} };
    // Taking the first one would give the piece the shape of another part one day.
    if (inferred.equal_bodies > 0)
        return { -1, false, { Reason::BodyAmbiguous } };
    // A cut may have turned it, so there the way without a turn proves nothing.
    if (inferred.shift && !(volume.get_object() && volume.get_object()->is_cut())) {
        // As if the split had been recorded: one split of the file for all of its parts.
        const int  solid = add_solid(recipe, file, true, inferred.file);
        Journal &  j     = recipe.journal;
        const auto found = std::find_if(j.ops.begin(), j.ops.end(), [solid, &inferred](const Op &o) {
            return o.mode == Mode::Split && o.inputs.front().solid == solid && std::count(o.notes.begin(), o.notes.end(), Reason::InferredSplit) > 0 && !inferred.whole_file &&
                   !o.outputs.front().gens.front().all;
        });
        const int  index = int(found - j.ops.begin());
        if (found == j.ops.end()) {
            Op op;
            op.mode = Mode::Split;
            op.inputs.push_back({ solid, -1, -1, Transform3d::Identity() });
            op.notes.push_back(Reason::InferredSplit);
            j.ops.push_back(std::move(op));
        }
        Generation gen;
        gen.version = int(j.solids[solid].versions.size()) - 1;
        gen.c       = *inferred.shift;
        gen.fp      = fingerprint(volume.mesh().its);
        gen.all     = inferred.whole_file;
        for (const indexed_triangle_set &shell : split_shells(inferred.solid))
            gen.bodies.push_back(mark_of(shell));
        j.ops[index].outputs.push_back({ 0, true, volume.ensure_part_guid(), volume.get_object() ? volume.get_object()->name : "", { gen } });
        return { index, true, j.ops[index].notes };
    }
    // One planar cut per plane. The frame of the mesh serves as OUT, so the centering shift is zero.
    const int first = add_solid(recipe, file, inferred.whole_file, normalized(inferred.solid));
    int       parent = -1;
    if (inferred.view.cells.front().empty()) {
        // Not cut at all: one body of the file, or the whole of it, that the program split off.
        Op op;
        op.mode = Mode::Split;
        op.inputs.push_back({ first, -1, -1, inferred.view.M });
        op.outputs.push_back({ 0, true, "", "", { Generation() } });
        op.outputs.front().gens.front().all = true;
        recipe.journal.ops.push_back(std::move(op));
        parent = int(recipe.journal.ops.size()) - 1;
    }
    // Which connector stands on which face: where it starts closest to the plane.
    std::vector<std::map<const ModelVolume *, std::pair<double, ConnectorDef>>> faces;
    for (const HalfSpace &h : inferred.view.cells.front())
        faces.push_back(connectors_at(volume, inferred.view.M * plane_frame(h).inverse(), h.upper));
    size_t face = 0;
    for (HalfSpace h : inferred.view.cells.front()) {
        Op   op;
        bool plug = false;
        for (const ModelVolume *w : volume.get_object() ? volume.get_object()->volumes : ModelVolumePtrs()) { // the order of a map of pointers is chance
            const auto found = faces[face].find(w);
            if (found == faces[face].end())
                continue;
            const bool best = std::none_of(faces.begin(), faces.end(), [w, off = found->second.first](const auto &other) { const auto it = other.find(w); return it != other.end() && it->second.first < off; });
            if (!best)
                continue;
            op.connectors.push_back(found->second.second);
            plug |= w->is_model_part();
        }
        ++face;
        // Plugs stand on the lower piece and reach into the upper one, see check_connector().
        if (!op.connectors.empty() && h.upper == plug)
            h = { -h.n, -h.d, !h.upper };
        // z = 0 is the plane, mapped from CAD to OUT.
        op.C = inferred.view.M * plane_frame(h).inverse();
        op.inputs.push_back({ parent < 0 ? first : -1, parent, parent < 0 ? -1 : 0, parent < 0 ? inferred.view.M : Transform3d(Transform3d::Identity()) });
        op.outputs.push_back({ 0, h.upper, "", "", { Generation() } });
        recipe.journal.ops.push_back(std::move(op));
        parent = int(recipe.journal.ops.size()) - 1;
    }
    Op &last = recipe.journal.ops.back();
    last.notes.push_back(Reason::InferredCut);
    if (inferred.poses > 1) {
        last.notes.push_back(Reason::InferredAmbiguous);
        last.readings = inferred.readings;
    }
    Output &out = last.outputs.front();
    out.guid    = volume.ensure_part_guid();
    if (volume.get_object())
        out.object_name = volume.get_object()->name;
    out.gens.front().fp = fingerprint(volume.mesh().its);
    return { parent, true, last.notes };
}

SplitParts adopt_split(Recipe &recipe, const std::vector<ModelVolume *> &volumes, const indexed_triangle_set &file, const std::string &name, const Options &)
{
    SplitParts                 out;
    std::vector<ModelVolume *> todo;
    for (ModelVolume *v : volumes)
        if (is_solid(*v)) {
            (piece_of(recipe.journal, *v).found() ? out.found : todo).push_back(v);
        } else
            out.other.push_back(v);
    out.by.assign(out.found.size(), MatchedBy::Recorded);
    const std::vector<BodyMatch> matches = match_bodies({ todo.begin(), todo.end() }, file, file_name_of(name));
    if (std::none_of(matches.begin(), matches.end(), [](const BodyMatch &m) { return !m.bodies.empty() && !m.whole; })) {
        for (size_t i = 0; i < todo.size(); ++i)
            (matches[i].unsure ? out.unsure : out.other).push_back(todo[i]);
        return out;
    }
    // As if the split had been recorded: one split of the file for all of its parts.
    const int solid = add_solid(recipe, name, true, normalized(file));
    Journal & j     = recipe.journal;
    auto      found = std::find_if(j.ops.begin(), j.ops.end(), [solid](const Op &o) {
        return o.mode == Mode::Split && o.inputs.front().solid == solid && std::count(o.notes.begin(), o.notes.end(), Reason::InferredSplit) > 0 && !o.outputs.front().gens.front().all;
    });
    if (found == j.ops.end()) {
        Op op;
        op.mode = Mode::Split;
        op.inputs.push_back({ solid, -1, -1, Transform3d::Identity() });
        op.notes.push_back(Reason::InferredSplit);
        j.ops.push_back(std::move(op));
        found = std::prev(j.ops.end());
    }
    for (size_t i = 0; i < todo.size(); ++i) {
        ModelVolume &v = *todo[i];
        if (matches[i].bodies.empty() || matches[i].whole) {
            (matches[i].unsure ? out.unsure : out.other).push_back(&v);
            continue;
        }
        out.found.push_back(&v);
        out.by.push_back(matches[i].by);
        // A copy that shares the guid shares the entry.
        if (!v.part_guid().empty() && std::any_of(found->outputs.begin(), found->outputs.end(), [&v](const Output &o) { return o.guid == v.part_guid(); }))
            continue;
        if (v.part_guid().empty())
            out.marked.push_back(&v);
        Generation gen;
        gen.version = int(j.solids[solid].versions.size()) - 1;
        gen.c       = matches[i].shift;
        gen.fp      = fingerprint(v.mesh().its);
        gen.bodies  = matches[i].bodies;
        found->outputs.push_back({ 0, true, v.ensure_part_guid(), v.get_object() ? v.get_object()->name : "", { gen } });
    }
    return out;
}

bool use_reading(Recipe &recipe, const RefreshPlan &plan, size_t reading)
{
    if (reading >= plan.readings.size() || plan.journal != state_of(recipe.journal))
        return false;
    Journal next = recipe.journal;
    for (const auto &[at, index] : std::set<std::pair<int, size_t>>(plan.readings[reading].places.begin(), plan.readings[reading].places.end())) {
        Op &          op     = next.ops[at];
        const Reading chosen = op.readings[index];
        if (!chosen.M)
            return false;
        // The planes stay where they are on the piece, with their connectors. The part moves behind them.
        int first = at;
        while (next.ops[first].inputs.front().op >= 0)
            first = next.ops[first].inputs.front().op;
        next.ops[first].inputs.front().X = *chosen.M;
        int seen = at;
        if (!has_view(next, seen, 0) || !same_planes(derive_view(next, at, 0).cells.front(), chosen.planes))
            return false;
        std::replace(op.notes.begin(), op.notes.end(), Reason::InferredAmbiguous, Reason::ReadingChosen);
        op.readings.clear();
    }
    recipe.journal = std::move(next);
    return true;
}

// ---- Connectors ----------------------------------------------------------------------------

std::vector<ConnectorDef> connector_defs(const ModelObject &object)
{
    std::vector<ConnectorDef> out;
    for (const CutConnector &c : object.cut_connectors)
        out.push_back({ int(c.attribs.type), int(c.attribs.style), int(c.attribs.shape), c.pos, c.radius, c.height, c.radius_tolerance, c.height_tolerance,
                        c.paras.snap_space_proportion, c.paras.snap_bulge_proportion });
    return out;
}

int add_connector_volumes(ModelObject &object, const std::vector<ConnectorDef> &defs, const Transform3d &C, const std::string &name)
{
    // Keep in step with GLGizmoAdvancedCut::apply_connectors_in_model().
    Transform3d rotation   = C;
    rotation.translation() = Vec3d::Zero();
    int dowels             = 0;
    object.cut_connectors.clear();
    for (const ConnectorDef &d : defs) {
        CutConnector c(d.pos, rotation, float(d.radius), float(d.height), float(d.radius_tolerance), float(d.height_tolerance),
                       CutConnectorAttributes(CutConnectorType(d.type), CutConnectorStyle(d.style), CutConnectorShape(d.shape)));
        if (c.attribs.type == CutConnectorType::Dowel) {
            if (c.attribs.style == CutConnectorStyle::Prizm)
                c.height *= 2;
            ++dowels;
        } else
            c.pos += rotation.linear() * Vec3d::UnitZ() * 0.5 * double(c.height);
        object.cut_connectors.push_back(c);
        // The copy constructor of CutConnector drops the snap parameters.
        object.cut_connectors.back().paras = { float(d.snap_space), float(d.snap_bulge) };
    }
    object.apply_cut_connectors(name);
    return dowels;
}

}} // namespace Slic3r::Recut
