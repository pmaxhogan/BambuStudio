// Names of reasons, their default levels, and the journal as text.
#include "Json.hpp"
#include "RecutDetail.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <set>

#include <nlohmann/json.hpp>

namespace Slic3r { namespace Recut {

const char *to_string(Level level) { return level == Level::Silent ? "silent" : level == Level::Warn ? "warn" : level == Level::Ask ? "ask" : "refuse"; }

const char *to_string(Reason reason)
{
    switch (reason) {
    case Reason::SourceNotFound: return "source-not-found";
    case Reason::PlaneNotRigid: return "plane-not-rigid";
    case Reason::NothingToRefresh: return "nothing-to-refresh";
    case Reason::Unchanged: return "unchanged";
    case Reason::PlanOutdated: return "plan-outdated";
    case Reason::PlanRefused: return "plan-refused";
    case Reason::Canceled: return "canceled";
    case Reason::RecordNotStored: return "record-not-stored";
    case Reason::RecordFull: return "record-full";
    case Reason::ContourCut: return "contour-cut";
    case Reason::SelfCheckFailed: return "self-check-failed";
    case Reason::AnchorNotSupported: return "anchor-not-supported";
    case Reason::AnchorUndecided: return "anchor-undecided";
    case Reason::InferredCut: return "inferred-cut";
    case Reason::InferredSplit: return "inferred-split";
    case Reason::InferredAmbiguous: return "inferred-ambiguous";
    case Reason::ReadingChosen: return "reading-chosen";
    case Reason::StockCutBroken: return "stock-cut-broken";
    case Reason::AnotherPart: return "another-part";
    case Reason::LargeChange: return "large-change";
    case Reason::SurfaceChanged: return "surface-changed";
    case Reason::PartMoved: return "part-moved";
    case Reason::PartGrew: return "part-grew";
    case Reason::NewBodies: return "new-bodies";
    case Reason::BodyMissing: return "body-missing";
    case Reason::BodyNotFound: return "body-not-found";
    case Reason::SourceNotClosed: return "source-not-closed";
    case Reason::TooLarge: return "too-large";
    case Reason::OldSourceMissing: return "old-source-missing";
    case Reason::PieceEdited: return "piece-edited";
    case Reason::PieceAmbiguous: return "piece-ambiguous";
    case Reason::PieceMissing: return "piece-missing";
    case Reason::PaintTooDeep: return "paint-too-deep";
    case Reason::OlderPlace: return "older-place";
    case Reason::PartIdsLost: return "part-ids-lost";
    case Reason::FoundByShape: return "found-by-shape";
    case Reason::PieceEmpty: return "piece-empty";
    case Reason::PieceNotClosed: return "piece-not-closed";
    case Reason::SectionOutline: return "section-outline";
    case Reason::SectionChanged: return "section-changed";
    case Reason::ShellCount: return "shell-count";
    case Reason::VolumeChanged: return "volume-changed";
    case Reason::BodyGone: return "body-gone";
    case Reason::BodyDivided: return "body-divided";
    case Reason::BodiesMerged: return "bodies-merged";
    case Reason::BodyAmbiguous: return "body-ambiguous";
    case Reason::BodyMoved: return "body-moved";
    case Reason::BodyAdded: return "body-added";
    case Reason::BodyLeftOut: return "body-left-out";
    case Reason::BodyReplaced: return "body-replaced";
    case Reason::ConnectorSticksOut: return "connector-sticks-out";
    case Reason::ConnectorNearEdge: return "connector-near-edge";
    }
    return "unknown";
}

Level default_level(Reason reason)
{
    switch (reason) {
    case Reason::Unchanged:
    case Reason::PartGrew:
    case Reason::ReadingChosen:
    case Reason::StockCutBroken: return Level::Silent;
    case Reason::AnchorUndecided:
    case Reason::InferredCut:
    case Reason::InferredSplit:
    case Reason::SurfaceChanged:
    case Reason::PartMoved:
    case Reason::NewBodies:
    case Reason::BodyMissing:
    case Reason::SourceNotClosed:
    case Reason::OldSourceMissing:
    case Reason::PieceMissing:
    case Reason::PartIdsLost:
    case Reason::PieceNotClosed:
    case Reason::SectionOutline:
    case Reason::SectionChanged:
    case Reason::ShellCount:
    case Reason::VolumeChanged:
    case Reason::BodyGone:
    case Reason::BodyDivided:
    case Reason::BodyMoved:
    case Reason::BodyAdded:
    case Reason::BodyLeftOut:
    case Reason::ConnectorSticksOut:
    case Reason::ConnectorNearEdge: return Level::Warn;
    case Reason::InferredAmbiguous:
    case Reason::BodyReplaced:
    case Reason::OlderPlace:
    case Reason::FoundByShape:
    case Reason::LargeChange: return Level::Ask;
    default: return Level::Refuse;
    }
}

bool can_override(Reason reason)
{
    // The others leave no mesh to put in, or no known place to put it.
    return default_level(reason) != Level::Refuse || reason == Reason::AnotherPart;
}

bool is_staying_copy(const Finding &f) { return f.level == Level::Warn && !can_override(f.reason); }

// ---- Journal text --------------------------------------------------------------------------

using json = nlohmann::json;

static json to_j(const Vec3d &v) { return json::array({ v.x(), v.y(), v.z() }); }
static json to_j(const Transform3d &t)
{
    json out = json::array();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            out.push_back(t.matrix()(r, c));
    return out;
}
static Vec3d vec_from(const json &j) { return Vec3d(j.at(0).get<double>(), j.at(1).get<double>(), j.at(2).get<double>()); }
static Transform3d trafo_from(const json &j)
{
    if (j.size() != 12)
        throw std::runtime_error("recut: matrix size");
    Transform3d t = Transform3d::Identity();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            t.matrix()(r, c) = j.at(size_t(r * 4 + c)).get<double>();
    if (!t.matrix().allFinite())
        throw std::runtime_error("recut: matrix is not finite");
    return t;
}

static constexpr ModelObjectCutAttribute AllAttributes[] = {
    ModelObjectCutAttribute::KeepUpper,       ModelObjectCutAttribute::KeepLower,       ModelObjectCutAttribute::FlipUpper,
    ModelObjectCutAttribute::FlipLower,       ModelObjectCutAttribute::PlaceOnCutUpper, ModelObjectCutAttribute::PlaceOnCutLower,
    ModelObjectCutAttribute::CreateDowels,    ModelObjectCutAttribute::CutToParts,      ModelObjectCutAttribute::InvalidateCutInfo };

std::string to_json(const Journal &journal)
{
    json ops = json::array();
    for (const Op &op : journal.ops) {
        json attributes = json::array(), inputs = json::array(), outputs = json::array(), connectors = json::array();
        for (ModelObjectCutAttribute a : AllAttributes) {
            ModelObjectCutAttributes set = op.attributes;
            if (set.has(a))
                attributes.push_back(int(a));
        }
        for (const Input &in : op.inputs) {
            inputs.push_back({ { "solid", in.solid }, { "op", in.op }, { "output", in.output }, { "X", to_j(in.X) } });
            if (!in.guid.empty())
                inputs.back()["guid"] = in.guid;
        }
        for (const Output &out : op.outputs) {
            json gens = json::array();
            for (const Generation &g : out.gens) {
                gens.push_back({ { "version", g.version }, { "c", to_j(g.c) }, { "facets", g.fp.facets }, { "volume", g.fp.volume }, { "area", g.fp.area }, { "min", to_j(g.fp.bb_min) },
                                 { "max", to_j(g.fp.bb_max) }, { "centroid", to_j(g.fp.centroid) }, { "moments", to_j(g.fp.second_moments) } });
                if (op.mode != Mode::Split)
                    continue;
                json bodies = json::array();
                for (const BodyMark &b : g.bodies) {
                    bodies.push_back({ { "center", to_j(b.center) }, { "area", b.area } });
                    if (b.form)
                        bodies.back()["form"] = *b.form;
                }
                gens.back()["bodies"] = bodies;
                gens.back()["all"]    = g.all;
                gens.back()["gone"]   = g.gone;
            }
            outputs.push_back({ { "input", out.input }, { "upper", out.upper }, { "guid", out.guid }, { "object_name", out.object_name }, { "gens", gens } });
            if (!out.copies.empty())
                outputs.back()["copies"] = out.copies;
            if (out.dropped)
                outputs.back()["dropped"] = true;
            if (out.by_shape)
                outputs.back()["by_shape"] = true;
        }
        for (const ConnectorDef &c : op.connectors)
            connectors.push_back({ { "type", c.type }, { "style", c.style }, { "shape", c.shape }, { "pos", to_j(c.pos) }, { "radius", c.radius }, { "height", c.height },
                                   { "radius_tolerance", c.radius_tolerance }, { "height_tolerance", c.height_tolerance }, { "snap_space", c.snap_space }, { "snap_bulge", c.snap_bulge } });
        json notes = json::array();
        for (Reason reason : op.notes)
            notes.push_back(to_string(reason));
        json j = { { "mode", op.mode == Mode::Planar ? "planar" : op.mode == Mode::Groove ? "groove" : op.mode == Mode::Split ? "split" : "unsupported" },
                   { "anchor", op.anchor == Anchor::Absolute ? "absolute" : op.anchor == Anchor::Ask ? "ask" : "proportional" }, { "notes", notes }, { "attributes", attributes }, { "I0", to_j(op.I0) }, { "C", to_j(op.C) },
                   { "inputs", inputs }, { "outputs", outputs }, { "connectors", connectors } };
        for (const Reading &r : op.readings) {
            json planes = json::array();
            for (const HalfSpace &h : r.planes)
                planes.push_back({ h.n.x(), h.n.y(), h.n.z(), h.d, h.upper });
            j["readings"].push_back({ { "planes", planes }, { "ways", r.ways }, { "turn", r.turn }, { "matched", r.matched } });
            if (r.M)
                j["readings"].back()["M"] = to_j(*r.M);
        }
        if (op.mode == Mode::Groove) {
            j["rotation"] = to_j(op.rotation_m);
            j["groove"]   = { { "depth", op.groove.depth }, { "width", op.groove.width }, { "flaps_angle", op.groove.flaps_angle }, { "angle", op.groove.angle },
                              { "depth_tolerance", op.groove.depth_tolerance }, { "width_tolerance", op.groove.width_tolerance } };
        }
        ops.push_back(std::move(j));
    }
    json solids = json::array();
    for (const Solid &solid : journal.solids) {
        json versions = json::array();
        for (const SolidVersion &v : solid.versions)
            versions.push_back({ { "id", v.id }, { "follow", to_j(v.follow) } });
        solids.push_back({ { "file", solid.file }, { "whole_file", solid.whole_file }, { "versions", versions } });
        if (!solid.not_of.empty())
            solids.back()["not_of"] = solid.not_of;
    }
    // These three can only occur inside JSON strings, where the \u form means the same.
    std::string out;
    json        root = { { "schema", journal.schema }, { "solids", solids }, { "ops", ops } };
    if (!journal.id.empty())
        root["id"] = journal.id;
    for (char ch : root.dump(-1, ' ', true, json::error_handler_t::replace)) {
        switch (ch) {
        case '&': out += "\\u0026"; break;
        case '<': out += "\\u003c"; break;
        case '>': out += "\\u003e"; break;
        default: out += ch;
        }
    }
    return out;
}

std::string state_of(Journal journal)
{
    journal.id.clear();
    return to_json(journal);
}

bool within_limits(const Journal &journal)
{
    constexpr size_t Most = 10000, MostBytes = 1024;
    size_t           outputs = 0, inputs = 0, connectors = 0, readings = 0;
    for (const Solid &solid : journal.solids)
        if (solid.file.size() > MostBytes || solid.not_of.size() > MostBytes)
            return false;
    for (const Op &op : journal.ops) {
        outputs += op.outputs.size();
        inputs += op.inputs.size();
        connectors += op.connectors.size();
        readings += op.readings.size();
        for (const Output &out : op.outputs)
            if (out.guid.size() > MostBytes)
                return false;
    }
    return std::max({ journal.solids.size(), outputs, inputs, connectors, readings }) <= Most;
}

bool has_room(const Journal &journal) { return within_limits(journal) && is_within_json_limits(to_json(journal)); }

size_t drop_old_states(Journal &journal, const std::vector<ShownState> &shown)
{
    // By solid: the versions that something shows, and those that a body was last seen in. A split has to know its bodies in them.
    std::vector<std::set<int>> versions(journal.solids.size());
    const auto                 with_body = [](const std::vector<Generation> &gens) { return std::find_if(gens.rbegin(), gens.rend(), [](const Generation &g) { return !g.gone; }); };
    for (const ShownState &s : shown)
        versions[root_solid(journal, s.id.first, s.id.second)].insert(journal.ops[s.id.first].outputs[s.id.second].gens[s.generation].version);
    for (int op = 0; op < int(journal.ops.size()); ++op)
        for (int i = 0; i < int(journal.ops[op].outputs.size()); ++i)
            if (const std::vector<Generation> &gens = journal.ops[op].outputs[i].gens; with_body(gens) != gens.rend())
                versions[root_solid(journal, op, i)].insert(with_body(gens)->version);
    size_t out = 0;
    for (int op = 0; op < int(journal.ops.size()); ++op)
        for (int i = 0; i < int(journal.ops[op].outputs.size()); ++i) {
            Output &                 of   = journal.ops[op].outputs[i];
            std::vector<Generation> &gens = of.gens;
            if (gens.size() < 3)
                continue;
            std::set<size_t> keep { 0, gens.size() - 1 };
            if (const auto last = with_body(gens); last != gens.rend())
                keep.insert(size_t(gens.rend() - last) - 1);
            for (const ShownState &s : shown)
                if (s.id == OutputId(op, i))
                    keep.insert(size_t(s.generation));
            for (const int version : versions[root_solid(journal, op, i)]) // as Pieces::chosen() finds it
                if (const auto at = std::find_if(gens.rbegin(), gens.rend(), [version](const Generation &g) { return g.version <= version; }); at != gens.rend())
                    keep.insert(size_t(gens.rend() - at) - 1);
            if (keep.size() == gens.size())
                continue;
            std::vector<Generation> left;
            for (const size_t g : keep)
                left.push_back(std::move(gens[g]));
            out += gens.size() - left.size();
            gens       = std::move(left);
            of.dropped = true;
        }
    return out;
}

static bool can_be_inverted(const Transform3d &t)
{
    // Relative to its size, as a part can be scaled to a thousandth.
    const double det = t.linear().determinant(), scale = t.linear().cwiseAbs().maxCoeff();
    return std::isfinite(det) && t.matrix().cwiseAbs().maxCoeff() < 1e9 && scale > 1e-6 && std::abs(det) > 1e-9 * scale * scale * scale;
}
std::optional<Journal> from_json(const std::string &text)
{
    try {
        const json root = parse_json(text);
        Journal    journal;
        journal.schema = root.at("schema").get<int>();
        journal.id     = root.value("id", "");
        if (journal.schema < 1 || journal.schema > Journal::CurrentSchema)
            return std::nullopt;
        for (const json &j : root.at("solids")) {
            Solid solid { j.at("file").get<std::string>(), j.value("whole_file", true), {} };
            for (const json &v : j.at("versions"))
                solid.versions.push_back({ v.at("id").get<std::string>(), v.contains("follow") ? vec_from(v["follow"]) : Vec3d(Vec3d::Zero()) });
            solid.not_of = j.value("not_of", "");
            // Names and ids become paths, and the text may come from somebody else.
            if (!is_file_name(solid.file))
                return std::nullopt;
            for (const SolidVersion &v : solid.versions)
                if (v.id.empty() || v.id.find_first_not_of("0123456789abcdef") != std::string::npos)
                    return std::nullopt;
            if (solid.versions.empty())
                return std::nullopt;
            journal.solids.push_back(std::move(solid));
        }
        std::vector<Chain> chains;
        for (const json &j : root.at("ops")) {
            Op                op;
            const std::string mode = j.at("mode").get<std::string>(), anchor = j.value("anchor", "absolute");
            // A mode or anchor of a later build has to be refused, not misread.
            op.mode   = mode == "planar" ? Mode::Planar : mode == "groove" ? Mode::Groove : mode == "split" ? Mode::Split : Mode::Unsupported;
            op.anchor = anchor == "absolute" ? Anchor::Absolute : anchor == "ask" ? Anchor::Ask : Anchor::Proportional;
            for (const json &n : j.value("notes", json::array()))
                for (int reason = 0; reason <= int(Reason::ConnectorNearEdge); ++reason)
                    if (n.get<std::string>() == to_string(Reason(reason)) && std::find(op.notes.begin(), op.notes.end(), Reason(reason)) == op.notes.end())
                        op.notes.push_back(Reason(reason));
            for (const json &r : j.value("readings", json::array())) {
                Reading reading { {}, r.at("ways").get<int>(), r.at("turn").get<double>(), r.at("matched").get<double>() };
                if (r.contains("M"))
                    reading.M = trafo_from(r["M"]);
                if (reading.M && !is_rigid(*reading.M))
                    return std::nullopt;
                for (const json &h : r.at("planes"))
                    reading.planes.push_back({ vec_from(h), h.at(3).get<double>(), h.at(4).get<bool>() });
                op.readings.push_back(std::move(reading));
            }
            for (const json &a : j.at("attributes")) {
                const int bit = a.get<int>();
                for (ModelObjectCutAttribute known : AllAttributes)
                    if (int(known) == bit)
                        op.attributes = op.attributes | known;
            }
            op.I0 = trafo_from(j.at("I0"));
            op.C  = trafo_from(j.at("C"));
            if (!is_rigid(op.C))
                return std::nullopt;
            const int op_idx = int(journal.ops.size());
            for (const json &i : j.at("inputs")) {
                Input in { i.at("solid").get<int>(), i.at("op").get<int>(), i.at("output").get<int>(), trafo_from(i.at("X")), i.value("guid", "") };
                // An input may only refer to an output of an earlier op, or to a solid.
                if (in.op < 0 && (in.solid < 0 || in.solid >= int(journal.solids.size())))
                    return std::nullopt;
                if (in.op >= op_idx || (in.op >= 0 && (in.output < 0 || in.output >= int(journal.ops[in.op].outputs.size()))))
                    return std::nullopt;
                op.inputs.push_back(std::move(in));
            }
            for (const json &o : j.at("outputs")) {
                Output out;
                out.input       = o.at("input").get<int>();
                out.upper       = o.at("upper").get<bool>();
                out.guid        = o.at("guid").get<std::string>();
                out.object_name = o.at("object_name").get<std::string>();
                out.copies      = o.value("copies", std::vector<std::string>());
                out.by_shape    = o.value("by_shape", false);
                out.dropped     = o.value("dropped", false);
                if (out.input < 0 || out.input >= int(op.inputs.size()) || o.at("gens").empty())
                    return std::nullopt;
                for (const json &g : o.at("gens")) {
                    Generation gen;
                    gen.version           = g.value("version", 0);
                    gen.c                 = vec_from(g.at("c"));
                    gen.fp.facets         = g.at("facets").get<size_t>();
                    gen.fp.volume         = g.at("volume").get<double>();
                    gen.fp.area           = g.at("area").get<double>();
                    gen.fp.bb_min         = vec_from(g.at("min"));
                    gen.fp.bb_max         = vec_from(g.at("max"));
                    gen.fp.centroid       = vec_from(g.at("centroid"));
                    gen.fp.second_moments = vec_from(g.at("moments"));
                    if (op.mode == Mode::Split) {
                        for (const json &b : g.at("bodies"))
                            gen.bodies.push_back({ vec_from(b.at("center")), b.at("area").get<double>(), b.contains("form") ? std::optional<double>(b["form"].get<double>()) : std::nullopt });
                        gen.all  = g.value("all", false);
                        gen.gone = g.value("gone", false);
                    }
                    out.gens.push_back(gen);
                }
                op.outputs.push_back(std::move(out));
            }
            for (const json &c : j.value("connectors", json::array())) {
                ConnectorDef def;
                def.type             = c.at("type").get<int>();
                def.style            = c.at("style").get<int>();
                def.shape            = c.at("shape").get<int>();
                def.pos              = vec_from(c.at("pos"));
                def.radius           = c.at("radius").get<double>();
                def.height           = c.at("height").get<double>();
                def.radius_tolerance = c.at("radius_tolerance").get<double>();
                def.height_tolerance = c.at("height_tolerance").get<double>();
                def.snap_space       = c.at("snap_space").get<double>();
                def.snap_bulge       = c.at("snap_bulge").get<double>();
                op.connectors.push_back(def);
            }
            if (op.mode == Mode::Groove) {
                op.rotation_m               = trafo_from(j.at("rotation"));
                const json &g               = j.at("groove");
                op.groove.depth             = g.at("depth").get<float>();
                op.groove.width             = g.at("width").get<float>();
                op.groove.flaps_angle       = g.at("flaps_angle").get<float>();
                op.groove.angle             = g.at("angle").get<float>();
                op.groove.depth_tolerance   = g.at("depth_tolerance").get<float>();
                op.groove.width_tolerance   = g.at("width_tolerance").get<float>();
            }
            // The code takes the first one of a list, and turns the matrices around.
            if (op.inputs.empty() || op.outputs.empty() || !can_be_inverted(op.I0) || std::any_of(op.inputs.begin(), op.inputs.end(), [](const Input &in) { return !can_be_inverted(in.X); }))
                return std::nullopt;
            chains.push_back(chain_of(op, chains));
            if (chains.back().cuts > MaxChain || chains.back().dovetails > MaxDovetails)
                return std::nullopt;
            journal.ops.push_back(std::move(op));
        }
        if (!within_limits(journal))
            return std::nullopt;
        for (int o = 0; o < int(journal.ops.size()); ++o)
            for (int i = 0; i < int(journal.ops[o].outputs.size()); ++i) {
                const int solid = root_solid(journal, o, i);
                for (const Generation &g : journal.ops[o].outputs[i].gens)
                    if (g.version < 0 || g.version >= int(journal.solids[solid].versions.size()))
                        return std::nullopt;
            }
        return journal;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

}} // namespace Slic3r::Recut
