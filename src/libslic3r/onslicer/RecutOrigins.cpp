// Which volume is which recorded piece. A guid tells it, or a note about a copy. The shape alone does not: another part of
// the same shape can be in the project.
#include "Copies.hpp"
#include "RecutDetail.hpp"
#include "RecutRemember.hpp"
#include "RecutReload.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <tuple>

namespace Slic3r { namespace Recut {

using boost::algorithm::iequals;
using boost::algorithm::to_lower_copy;

static Fingerprint shape_of(const ModelVolume &v, Shapes *shapes) { return shapes ? shapes->fingerprint(v) : fingerprint(v.mesh().its); }
// Newest first: after undo the older generation is the one that fits. A piece that only moved in the file has the same shape in
// several, and a part from before that is at the older place. Zero: the place is not known, as in a project from before it was saved.
// When states were left out of the record, a place that is none of it is that of such a state.
static int generation_of(const Output &out, const Fingerprint &fp, const Vec3d &place)
{
    int newest = -1;
    for (int g = int(out.gens.size()) - 1; g >= 0; --g)
        if (same_shape(out.gens[g].fp, fp)) {
            if (place == Vec3d::Zero() || close_abs(out.gens[g].c, place, 1e-3))
                return g;
            newest = std::max(newest, g);
        }
    return out.dropped && place != Vec3d::Zero() ? -1 : newest;
}
struct Known { OutputId id; bool copy; };
// The ids that a record knows, listed once for a look at many parts.
class RecordIds
{
public:
    explicit RecordIds(const Journal &journal) : m_journal(journal)
    {
        count_used_up();
        for (int o = 0; o < int(journal.ops.size()); ++o) {
            for (int i = 0; i < int(journal.ops[o].outputs.size()); ++i) {
                m_own.insert({ journal.ops[o].outputs[i].guid, { o, i } });
                for (const std::string &guid : journal.ops[o].outputs[i].copies)
                    m_copies.insert({ guid, { o, i } });
            }
            for (const Input &in : journal.ops[o].inputs)
                if (in.op >= 0)
                    m_used.insert({ in.op, in.output });
        }
    }
    // Nothing for a whole part of a link, too: it is no piece, whatever it is a copy of.
    std::optional<Known> find(const std::string &guid) const
    {
        std::set<std::string> seen;
        for (std::string id = guid; !id.empty() && seen.insert(id).second; id = original_of(id)) {
            if (const auto own = m_own.find(id); own != m_own.end())
                return Known { own->second, id != guid };
            if (!links_with(m_journal, id).empty())
                return {};
            if (const auto copy = m_copies.find(id); copy != m_copies.end())
                return Known { copy->second, true };
        }
        return {};
    }
    bool is_listed_copy(const std::string &guid) const { return m_copies.count(guid) > 0; }
    // Something later was made from it.
    bool is_used(const OutputId &id) const { return m_used.count(id) > 0; }

private:
    const Journal &                 m_journal;
    std::map<std::string, OutputId> m_own, m_copies;
    std::set<OutputId>              m_used;
};

std::set<std::string> links_with(const Journal &journal, const std::string &guid)
{
    const auto it = guid.empty() ? journal.bound.end() : journal.bound.find(to_lower_copy(guid));
    return it == journal.bound.end() ? std::set<std::string>() : it->second;
}

// A part of a project from before its place was saved, with a shape that the record has at several places. Then the parts of
// its object tell: in which version do most of them stand to it as in the file? The newest one when nothing speaks for another.
// Also for a part with a place that is none of the record. A refresh writes the place into the part, so that is one from before
// the first refresh of a piece that was read off an old cut. When the arrangement tells nothing about it, `unplaced` is set.
// `piece`: which piece another part of the object is.
static int generation_by_arrangement(const Journal &journal, const std::function<std::optional<OutputId>(const ModelVolume &)> &piece, const ModelVolume &volume, const OutputId &id, int newest, Shapes *shapes, bool &unplaced)
{
    unplaced = false;
    if (newest <= 0)
        return newest;
    const Fingerprint              fp    = shape_of(volume, shapes);
    const std::vector<Generation> &gens  = journal.ops[id.first].outputs[id.second].gens;
    const auto                     other = [&](const Generation &g) { return same_shape(g.fp, fp) && !close_abs(g.c, gens[newest].c, 1e-3); };
    const Vec3d                   &place  = volume.source.mesh_offset;
    const bool                     placed = place != Vec3d::Zero();
    if ((placed && std::any_of(gens.begin(), gens.end(), [&](const Generation &g) { return same_shape(g.fp, fp) && close_abs(g.c, place, 1e-3); })) || !volume.get_object() || std::none_of(gens.begin(), gens.begin() + newest, other))
        return newest;
    const auto can_be_repeated = [&journal](OutputId of) { return has_view(journal, of.first, of.second); };
    if (!can_be_repeated(id))
        return newest;
    // Where the file would be, in the frame of the object.
    const auto file_at = [&journal](const ModelVolume &v, const OutputId &of, int g) { return Transform3d(v.get_matrix() * Geometry::translation_transform(-journal.ops[of.first].outputs[of.second].gens[g].c) * to_out(journal, of.first, of.second)); };
    struct Beside { const ModelVolume *v; OutputId id; Fingerprint fp; };
    std::vector<Beside> others;
    const int           root = root_solid(journal, id.first, id.second);
    for (const ModelVolume *v : volume.get_object()->volumes)
        if (const std::optional<OutputId> of = v != &volume && is_solid(*v) ? piece(*v) : std::nullopt; of && *of != id && root_solid(journal, of->first, of->second) == root && can_be_repeated(*of))
            others.push_back({ v, *of, shape_of(*v, shapes) });
    int    best = newest;
    size_t most = 0;
    bool   tie  = false; // as many stand to it as in a version in which it was at another place: the whole part has moved
    for (int g = newest; g >= 0; --g) {
        if (!same_shape(gens[g].fp, fp))
            continue;
        const Transform3d at     = file_at(volume, id, g);
        const auto        agrees = [&](const Beside &b) {
            const std::vector<Generation> &of = journal.ops[b.id.first].outputs[b.id.second].gens;
            int                            h  = int(of.size()) - 1;
            while (h >= 0 && of[h].version > gens[g].version)
                --h;
            if (h < 0 || !same_shape(of[h].fp, b.fp))
                return false;
            const Transform3d is = file_at(*b.v, b.id, h);
            return (is.linear() - at.linear()).cwiseAbs().maxCoeff() < 1e-5 && close_abs(is.translation(), at.translation(), 0.01);
        };
        if (const size_t n = std::count_if(others.begin(), others.end(), agrees); n > most) {
            best = g;
            most = n;
            tie  = false;
        } else if (n == most && n > 0)
            tie |= !close_abs(gens[g].c, gens[best].c, 1e-3);
    }
    if (placed && (most == 0 || tie)) {
        unplaced = true;
        return int(std::find_if(gens.begin(), gens.end(), [&fp](const Generation &g) { return same_shape(g.fp, fp); }) - gens.begin());
    }
    return best;
}

bool is_by_shape(const Journal &journal, int op, int output)
{
    while (op >= 0) {
        const Output &of = journal.ops[op].outputs[output];
        if (of.by_shape)
            return true;
        const Input &in = journal.ops[op].inputs[of.input];
        op              = in.op;
        output          = in.output;
    }
    return false;
}

bool is_named_for(const Journal &journal, int solid, const std::string &link, const std::string &mesh_file)
{
    const Solid &s = journal.solids[solid];
    return s.not_of != link && (s.file == link || iequals(file_name_of(journal, s.file), mesh_file));
}

bool is_not_from(const Journal &journal, const std::string &guid, int solid)
{
    const auto said = guid.empty() ? journal.not_this.end() : journal.not_this.find(to_lower_copy(guid));
    if (said == journal.not_this.end())
        return false;
    for (const std::string &link : said->second) {
        if (const auto it = journal.links.find(link); is_named_for(journal, solid, link, it == journal.links.end() ? std::string() : it->second.file))
            return true;
        for (const Op &op : journal.ops)
            for (const Input &in : op.inputs)
                if (in.op < 0 && in.solid == solid && journal.solids[solid].not_of != link && links_with(journal, in.guid).count(link) > 0)
                    return true;
    }
    return false;
}

static Match piece_of(const Journal &journal, const RecordIds &ids, const ModelVolume &volume, Shapes *shapes)
{
    count_look();
    if (!is_solid(volume) || journal.ops.empty())
        return {};
    const std::optional<Known> known = ids.find(volume.part_guid());
    if (!known || is_not_from(journal, volume.part_guid(), root_solid(journal, known->id.first, known->id.second)))
        return {};
    const auto &[op, output] = known->id;
    const int newest         = generation_of(journal.ops[op].outputs[output], shape_of(volume, shapes), volume.source.mesh_offset);
    const auto piece         = [&ids](const ModelVolume &v) { const auto is = ids.find(v.part_guid()); return is ? std::optional<OutputId>(is->id) : std::nullopt; };
    bool      unplaced       = false;
    const int generation     = generation_by_arrangement(journal, piece, volume, known->id, newest, shapes, unplaced);
    return { generation < 0 ? Match::How::Stale : known->copy ? Match::How::Copy : Match::How::Guid, op, output, generation, generation != newest, unplaced, is_by_shape(journal, op, output), known->copy };
}
Match piece_of(const Journal &journal, const ModelVolume &volume, Shapes *shapes) { return piece_of(journal, RecordIds(journal), volume, shapes); }

static bool knows_a_part(const Model &model, const Journal &journal, const RecordIds &ids)
{
    for (const ModelObject *object : model.objects)
        for (const ModelVolume *v : object->volumes)
            if (is_solid(*v) && (ids.find(v->part_guid()) || !links_with(journal, v->part_guid()).empty()))
                return true;
    return false;
}
bool knows_a_part(const Model &model, const Journal &journal) { return knows_a_part(model, journal, RecordIds(journal)); }

// Does the volume say itself that it comes from another file? `lost`: the name of the file itself says nothing then.
static bool names_another(const Journal &journal, const ModelVolume &v, int op, int output, bool lost)
{
    const std::string file = file_name_of(journal, journal.solids[root_solid(journal, op, output)].file), own = source_name(v.source.input_file);
    return (!own.empty() && !(lost && iequals(own, file))) || is_from_other_file(v, file);
}

std::vector<Match> spoken_for(const Journal &journal, const ModelVolume &v, const std::vector<Match> &all)
{
    auto of     = [&journal](const Match &m) -> const Output & { return journal.ops[m.op].outputs[m.output]; };
    auto object = v.get_object() ? v.get_object()->name : std::string();
    auto half   = [](const std::string &name) { return boost::algorithm::ends_with(name, "_A") ? 1 : boost::algorithm::ends_with(name, "_B") ? 0 : -1; };
    const std::function<bool(const Match &)> signs[] = {
        // A volume from an older project file has no shift, and a zero shift must not be mistaken for a real one.
        [&](const Match &m) { return v.source.mesh_offset != Vec3d::Zero() && close_abs(of(m).gens[m.generation].c, v.source.mesh_offset, 1e-3); },
        [&](const Match &m) { return !object.empty() && of(m).object_name == object; },
        [&](const Match &m) { return half(v.name) >= 0 && half(v.name) == int(of(m).upper) && journal.ops[m.op].mode != Mode::Split; },
    };
    for (const auto &sign : signs) {
        std::vector<Match> fits;
        std::copy_if(all.begin(), all.end(), std::back_inserter(fits), sign);
        if (fits.size() == 1)
            return fits;
    }
    return all;
}

static Origins origins_of(const Model &model, const Journal &journal, const RecordIds &ids, Shapes *shapes)
{
    Origins out;
    if (journal.ops.empty())
        return out;
    out.lost = !knows_a_part(model, journal, ids);
    for (size_t o = 0; o < model.objects.size(); ++o)
        for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i) {
            const ModelVolume &v = *model.objects[o]->volumes[i];
            if (const Match match = piece_of(journal, ids, v, shapes); match.op >= 0) {
                // The pieces that it was copied from are not to wait for it, nor those beside one from before the record was cut short.
                (match.how == Match::How::Stale && (match.copy || journal.ops[match.op].outputs[match.output].dropped) ? out.changed : out.live).push_back({ o, i, &v, match });
                continue;
            }
            if (!links_with(journal, v.part_guid()).empty() || !may_be_piece(journal, v))
                continue;
            const Fingerprint fp = shape_of(v, shapes);
            Alike             alike { o, i, &v, {} };
            for (int op = 0; op < int(journal.ops.size()); ++op)
                for (int output = 0; output < int(journal.ops[op].outputs.size()); ++output)
                    if (const int g = generation_of(journal.ops[op].outputs[output], fp, v.source.mesh_offset); g >= 0 && !(out.lost && ids.is_used({ op, output })) && !names_another(journal, v, op, output, out.lost) &&
                                                                                                                                             !is_not_from(journal, v.part_guid(), root_solid(journal, op, output)))
                        alike.of.push_back({ Match::How::Lost, op, output, g, false, false, true });
            if (!alike.of.empty())
                out.alike.push_back(std::move(alike));
        }
    if (!out.lost)
        return out;

    // No part of the project has an id that somebody knows, as after an older version saved it. One piece for one part.
    for (Alike &a : out.alike)
        a.of = spoken_for(journal, *a.v, a.of);
    std::vector<Alike> left;
    for (const Alike &a : out.alike) {
        const auto same = [&a](const Match &m) { return m.op == a.of.front().op && m.output == a.of.front().output; };
        if (a.of.size() > 1)
            out.live.push_back({ a.object, a.volume, a.v, { Match::How::Ambiguous, a.of.front().op, a.of.front().output, -1 } });
        else if (std::count_if(out.alike.begin(), out.alike.end(), [&](const Alike &b) { return std::any_of(b.of.begin(), b.of.end(), same); }) > 1)
            left.push_back(a);
        else
            out.live.push_back({ a.object, a.volume, a.v, a.of.front() });
    }
    out.alike = std::move(left);
    std::map<const ModelVolume *, OutputId> found;
    for (const Live &l : out.live)
        if (l.match.found())
            found.insert({ l.v, { l.match.op, l.match.output } });
    const auto piece = [&found](const ModelVolume &v) { const auto it = found.find(&v); return it == found.end() ? std::nullopt : std::optional<OutputId>(it->second); };
    for (Live &l : out.live)
        if (l.match.found()) {
            const int newest       = l.match.generation;
            l.match.generation     = generation_by_arrangement(journal, piece, *l.v, { l.match.op, l.match.output }, newest, shapes, l.match.unplaced);
            l.match.by_arrangement = l.match.generation != newest;
        }
    std::sort(out.live.begin(), out.live.end(), [](const Live &a, const Live &b) { return std::tie(a.object, a.volume) < std::tie(b.object, b.volume); });
    return out;
}

Origins origins_of(const Model &model, const Journal &journal, Shapes *shapes) { return origins_of(model, journal, RecordIds(journal), shapes); }

std::vector<Live> find_live(const Model &model, const Journal &journal, Shapes *shapes) { return origins_of(model, journal, shapes).live; }

std::vector<Match> matches_of(const Journal &journal, const std::vector<const ModelVolume *> &volumes)
{
    const RecordIds    ids(journal);
    Shapes             shapes;
    std::vector<Match> out;
    std::map<const Model *, std::map<const ModelVolume *, Match>> lost; // what the shapes say in a project without ids
    for (const ModelVolume *v : volumes) {
        out.push_back(piece_of(journal, ids, *v, &shapes));
        const Model *model = v->get_object() ? v->get_object()->get_model() : nullptr;
        if (out.back().op >= 0 || !model || !may_be_piece(journal, *v))
            continue;
        const auto [known, fresh] = lost.insert({ model, {} });
        if (fresh && !knows_a_part(*model, journal, ids))
            for (const Live &l : origins_of(*model, journal, ids, &shapes).live)
                known->second[l.v] = l.match;
        if (const auto match = known->second.find(v); match != known->second.end())
            out.back() = match->second;
    }
    return out;
}
Match match_of(const Journal &journal, const ModelVolume &volume) { return matches_of(journal, { &volume }).front(); }

std::vector<LostId> lost_ids(Model &model, const Journal &journal)
{
    std::vector<LostId> out;
    for (const Live &l : origins_of(model, journal).live)
        if (l.match.how == Match::How::Lost && !journal.ops[l.match.op].outputs[l.match.output].guid.empty())
            out.push_back({ model.objects[l.object]->volumes[l.volume], { l.match.op, l.match.output } });
    return out;
}
void take_over_id(Journal &journal, const OutputId &id, const std::string &guid)
{
    Output &of = journal.ops[id.first].outputs[id.second];
    if (guid.empty() || of.guid == guid)
        return;
    of.copies.erase(std::remove(of.copies.begin(), of.copies.end(), guid), of.copies.end());
    // A link can still have the old one in its list of pieces, and a part can come back with it.
    if (!of.guid.empty() && std::count(of.copies.begin(), of.copies.end(), of.guid) == 0)
        of.copies.push_back(of.guid);
    of.guid     = guid;
    of.by_shape = true;
}
bool follow_ids(Model &model, Journal &journal)
{
    const std::vector<LostId> lost = lost_ids(model, journal);
    for (const LostId &l : lost)
        take_over_id(journal, l.id, l.volume->ensure_part_guid());
    return !lost.empty();
}

void confirm_shapes(Model &model, Journal &journal, const RefreshPlan &plan)
{
    follow_ids(model, journal);
    for (const ShapeOnly &s : plan.by_shape) {
        // After a No for another part the piece has no id, and nothing follows then.
        for (ModelObject *object : model.objects)
            for (ModelVolume *v : object->volumes)
                if (object->id() == s.object_id && v->id() == s.volume_id) {
                    Output &of = journal.ops[s.op].outputs[s.output];
                    if (of.guid.empty())
                        take_over_id(journal, { s.op, s.output }, v->ensure_part_guid());
                    else if (const std::string &guid = v->ensure_part_guid(); !iequals(of.guid, guid) && std::none_of(of.copies.begin(), of.copies.end(), [&guid](const std::string &c) { return iequals(c, guid); }))
                        of.copies.push_back(guid);
                }
        for (int op = s.op, output = s.output; op >= 0;) {
            Output &of      = journal.ops[op].outputs[output];
            of.by_shape     = false;
            const Input &in = journal.ops[op].inputs[of.input];
            op              = in.op;
            output          = in.output;
        }
    }
}

bool follow_ids(Model &model, ModelObject &before, const std::vector<ModelVolume *> &pieces, Journal &journal)
{
    if (journal.ops.empty())
        return false;
    const RecordIds ids(journal);
    const auto      known = [&](const ModelVolume *v) { return ids.find(v->part_guid()) || !links_with(journal, v->part_guid()).empty(); };
    if (knows_a_part(model, journal, ids) || std::any_of(before.volumes.begin(), before.volumes.end(), known))
        return false;
    // The project as it was.
    std::vector<ModelObject *> objects { &before };
    for (ModelObject *o : model.objects)
        if (o != &before && std::none_of(pieces.begin(), pieces.end(), [o](const ModelVolume *v) { return v->get_object() == o; }))
            objects.push_back(o);
    Model was;
    for (const ModelObject *o : objects)
        was.add_object(*o);
    const std::vector<LostId> lost = lost_ids(was, journal);
    for (const LostId &l : lost) {
        const size_t o  = size_t(std::find(was.objects.begin(), was.objects.end(), l.volume->get_object()) - was.objects.begin());
        const auto & in = l.volume->get_object()->volumes;
        ModelVolume &v  = *objects[o]->volumes[size_t(std::find(in.begin(), in.end(), l.volume) - in.begin())];
        const bool   none = v.part_guid().empty();
        take_over_id(journal, l.id, v.ensure_part_guid());
        if (!none || o != 0)
            continue;
        // A part that only went along has no id either, in the object of the pieces or as an object of its own.
        const Fingerprint       fp = fingerprint(v.mesh().its);
        std::set<ModelObject *> made;
        for (const ModelVolume *piece : pieces)
            made.insert(const_cast<ModelObject *>(piece->get_object()));
        for (ModelObject *object : made)
            for (ModelVolume *w : object->volumes)
                if (object != &before && w->part_guid().empty() && is_solid(*w) && w->name == v.name && same_shape(fingerprint(w->mesh().its), fp))
                    w->set_part_guid(v.part_guid());
    }
    return !lost.empty();
}

bool keep_copies(Journal &journal, const Model &model)
{
    const RecordIds       ids(journal);
    std::set<std::string> added;
    for (const ModelObject *object : model.objects)
        for (const ModelVolume *v : object->volumes) {
            const std::string &guid  = v->part_guid();
            const auto         known = is_solid(*v) ? ids.find(guid) : std::optional<Known>();
            if (known && known->copy && !ids.is_listed_copy(guid) && added.insert(guid).second)
                journal.ops[known->id.first].outputs[known->id.second].copies.push_back(guid);
        }
    return !added.empty();
}

}} // namespace Slic3r::Recut
