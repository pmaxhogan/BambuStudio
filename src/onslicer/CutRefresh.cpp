#include "CutRefresh.hpp"

#include "Files.hpp"
#include "LinkData.hpp"
#include "Paint.hpp"
#include "Verify.hpp"

#include "libslic3r/onslicer/RecutDetail.hpp" // derive_view()
#include "libslic3r/onslicer/RecutLinks.hpp"  // write_link_file()
#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()
#include "libslic3r/onslicer/RecutStore.hpp"

#include <boost/filesystem.hpp>

using namespace Slic3r;

namespace Onslicer {

static const char *const RecordName = "OnslicerRecut"; // the key that Recut::save_recipe() uses

static std::string file_of(const Recut::Journal &journal, int op, int output)
{
    const int solid = Recut::root_solid(journal, op, output);
    return solid < 0 ? std::string() : journal.solids.at(size_t(solid)).file;
}

CutRecord read_cut_record(const Project &project) { return parse_cut_record(project.metadata(RecordName)); }

// In real projects a cut has up to 6. Each one can give a finding, with the names of its part and its objects.
constexpr size_t MaxConnectors = 10000;

static void check_record(const Recut::Journal &journal)
{
    for (const Recut::Solid &solid : journal.solids)
        check_name(solid.file, "the name of a mesh file in the record of the cuts"); // each piece gets a copy of it
    size_t connectors = 0;
    for (const Recut::Op &op : journal.ops) {
        connectors += op.connectors.size();
        for (const Recut::Output &output : op.outputs) {
            check_name(output.object_name, "the name of an object in the record of the cuts"); // each finding about a connector has it
            check_name(output.guid, "the uuid of a part in the record of the cuts");           // a piece gets it
        }
    }
    if (connectors > MaxConnectors)
        throw Error("the record of the cuts has too many connectors (" + std::to_string(connectors) + ", the limit is " + std::to_string(MaxConnectors) + ")");
}

// The findings of the re-cut code take the names from here. Project has looked at the first row with a name only.
static void check_names(const Model &model)
{
    for (const ModelObject *object : model.objects) {
        check_name(object->name, "the name of an object");
        for (const ModelVolume *volume : object->volumes) {
            check_name(volume->name, "the name of a part");
            check_name(volume->part_guid(), "the uuid of a part");
        }
    }
}

CutRecord parse_cut_record(const std::string &text)
{
    CutRecord out;
    if (text.empty())
        return out;
    out.present                                 = true;
    const std::optional<Recut::Journal> journal = Recut::from_json(text);
    if (!journal)
        return out;
    out.readable = true;
    check_record(*journal);
    for (size_t solid = 0; solid < journal->solids.size(); ++solid)
        if (const std::string &file = journal->solids[solid].file; !file.empty())
            out.key_of_solid.emplace(int(solid), file);
    for (size_t op = 0; op < journal->ops.size(); ++op)
        for (size_t i = 0; i < journal->ops[op].outputs.size(); ++i) {
            const Recut::Output &output = journal->ops[op].outputs[i];
            const auto           add    = [&](const std::string &guid) {
                if (!guid.empty())
                    out.pieces.push_back({ guid, file_of(*journal, int(op), int(i)), int(op), int(i), Recut::root_solid(*journal, int(op), int(i)) });
            };
            add(output.guid);
            for (const std::string &copy : output.copies)
                add(copy);
        }
    out.use_keys();
    return out;
}

void CutRecord::use_keys()
{
    files.clear();
    file_of_guid.clear();
    for (const auto &[solid, key] : key_of_solid)
        files.insert(key);
    for (RecordedPiece &piece : pieces) {
        if (const auto key = key_of_solid.find(piece.solid); key != key_of_solid.end())
            piece.file = key->second;
        file_of_guid[piece.guid] = piece.file;
    }
}

std::vector<std::string> CutRecord::keys_of(const std::string &name) const
{
    std::vector<std::string> out;
    for (const std::string &key : files)
        if (name_of(key) == name)
            out.push_back(key);
    return out;
}

// The solids by their keys. One that the update has added to the record has the name of its file.
class Keys
{
public:
    Keys(const CutRecord &record, const Recut::Journal &journal) : m_record(record), m_journal(journal) {}
    std::string of(int solid) const
    {
        const auto known = m_record.key_of_solid.find(solid);
        return known != m_record.key_of_solid.end() ? known->second : m_journal.solids.at(size_t(solid)).file;
    }
    // `meshes`: of these files, by their keys. The record can have copies of one linked part under several keys.
    std::vector<Recut::RefreshEntry> entries(const Recut::SourceFiles &meshes, const std::vector<CutFile> &files) const
    {
        std::map<std::string, const CutFile *>     by_key;
        std::map<std::pair<int, std::string>, int> parts; // by link and file
        for (const CutFile &file : files)
            by_key[file.name] = &file;
        std::vector<Recut::RefreshEntry> out;
        for (const auto &[key, mesh] : meshes) {
            out.push_back({ mesh, {} });
            for (int solid = 0; solid < int(m_journal.solids.size()); ++solid)
                if (!key.empty() && of(solid) == key)
                    out.back().solids.insert(solid);
            const CutFile &file   = *by_key.at(key);
            out.back().whole_copy = file.whole_copy;
            if (file.link >= 0)
                out.back().part = parts.emplace(std::make_pair(file.link, file.path), int(parts.size())).first->second;
        }
        return out;
    }

private:
    const CutRecord      &m_record;
    const Recut::Journal &m_journal;
};

// See Policy::unsure.
static constexpr Recut::Reason Doubts[] = { Recut::Reason::LargeChange, Recut::Reason::InferredAmbiguous, Recut::Reason::BodyReplaced, Recut::Reason::OlderPlace, Recut::Reason::FoundByShape };

static bool is_doubt(const Recut::Finding &f) { return f.level >= Recut::Level::Warn && std::find(std::begin(Doubts), std::end(Doubts), f.reason) != std::end(Doubts); }

Recut::Options options_of(const Policy &policy)
{
    Recut::Options out;
    out.min_fit                 = policy.min_fit;
    out.max_volume_change       = policy.volume_change;
    out.min_section_iou         = policy.cut_section_overlap;
    out.max_surface_change      = policy.cut_surface_change;
    out.surface_distance        = policy.cut_surface_distance;
    out.min_connector_clearance = policy.cut_connector_clearance;
    out.moved_max_stayed        = policy.grown_share;
    out.clear_stretch           = policy.clear_change;
    out.moved_part              = policy.moved == "follow" ? Recut::MovedPart::FollowPart : policy.moved == "stay" ? Recut::MovedPart::KeepPlane : Recut::MovedPart::Ask;
    out.new_bodies              = policy.cut_new_bodies == "keep" ? Recut::NewBodyPolicy::Keep : policy.cut_new_bodies == "drop" ? Recut::NewBodyPolicy::Drop : Recut::NewBodyPolicy::Auto;
    // The re-cut code decides how bad something is. Here are only the answers to its questions, and what the caller sets.
    out.levels[Recut::Reason::PartMoved] = Recut::Level::Silent; // the question is asked in refresh_cuts()
    out.pair_bodies             = policy.cut_pair_bodies;
    out.keeps_paint             = false; // refresh_cuts() refuses paint that is too deep, or drops it
    // Without an answer every doubt is a question, also when one answer is likely.
    for (const Recut::Reason reason : Doubts)
        out.levels[reason] = policy.unsure == "apply" ? Recut::Level::Warn : Recut::Level::Ask;
    out.levels[Recut::Reason::BodyReplaced] = Recut::Level::Warn; // this question, too, is asked in refresh_cuts()
    for (const Recut::Reason reason : cut_reasons())
        if (const auto set = policy.levels.find(cut_code(reason)); set != policy.levels.end())
            out.levels[reason] = set->second == "info" ? Recut::Level::Silent : set->second == "warn" ? Recut::Level::Warn : Recut::Level::Refuse;
    return out;
}

static Recut::SourceFiles read_files(const std::vector<CutFile> &files)
{
    Recut::SourceFiles out;
    for (const CutFile &file : files)
        out[file.name] = load_mesh_file(file.path).its;
    return out;
}

// The connectors of a cut that was read off its pieces are only known when they stand on its face. Nobody looks whether
// the other ones still fit.
static void report_unchecked_connectors(const Model &model, const Project &project, const Recut::Journal &journal, const Recut::RefreshPlan &plan, Findings &findings)
{
    for (size_t o = 0; o < model.objects.size(); ++o) {
        const ModelObject &object = *model.objects[o];
        std::set<int>      cuts; // all that made the pieces in this object
        for (const Recut::PiecePlan &piece : plan.pieces)
            if (piece.object_id == object.id())
                for (int op = piece.op, output = piece.output; op >= 0;) {
                    cuts.insert(op);
                    const Recut::Op    &cut   = journal.ops.at(size_t(op));
                    const Recut::Input &input = cut.inputs.at(size_t(cut.outputs.at(size_t(output)).input));
                    op                        = input.op;
                    output                    = input.output;
                }
        const bool inferred = std::any_of(cuts.begin(), cuts.end(), [&journal](int op) {
            const std::vector<Recut::Reason> &notes = journal.ops[size_t(op)].notes;
            return std::find(notes.begin(), notes.end(), Recut::Reason::InferredCut) != notes.end();
        });
        const auto present = std::count_if(object.volumes.begin(), object.volumes.end(), [](const ModelVolume *v) { return v->cut_info.is_connector; });
        auto       checked = decltype(present)(0);
        for (const int op : cuts)
            checked += decltype(present)(journal.ops[size_t(op)].connectors.size());
        if (inferred && present > checked)
            findings.add("connectors-unchecked", "nobody checked whether the connectors of this piece still fit, and they stay as they are; look at the cut face",
                         Json{ { "object_id", project.objects()[o].id }, { "name", project.objects()[o].name }, { "count", present - checked } });
    }
}

// Then there is no new shape, and what else the plan says about its size means nothing.
static bool is_lost(const Recut::RefreshPlan &plan, int solid)
{
    return std::any_of(plan.findings.begin(), plan.findings.end(), [solid](const Recut::Finding &f) { return f.solid == solid && f.reason == Recut::Reason::BodyNotFound; });
}

// Whether one reading of an old cut is clearly the right one, for all pieces of the solid.
static bool has_likely_reading(const Recut::Journal &journal, const Recut::RefreshPlan &plan, int solid)
{
    return std::all_of(plan.readings.begin(), plan.readings.end(), [&](const Recut::PlanReading &r) {
        return r.solid != solid || std::all_of(r.places.begin(), r.places.end(), [&journal](const auto &place) { return Recut::has_likely(journal.ops.at(size_t(place.first)).readings); });
    });
}

// Whether the new body of every part that is gone in this solid is likely the same part.
static bool has_likely_bodies(const Recut::Journal &journal, const Recut::RefreshPlan &plan, int solid)
{
    return std::all_of(plan.replaced.begin(), plan.replaced.end(), [&](const Recut::ReplacedBody &r) { return r.likely || Recut::root_solid(journal, r.op, r.output) != solid; });
}

static Json replaced_json(const Recut::ReplacedBody &r) { return Json{ { "size_before", to_json(r.size_old) }, { "size_after", to_json(r.size_new) }, { "likely", r.likely } }; }

// One id for each file with such parts. It is another one when the project, the mesh or a pair is another one. The same mesh
// can come in a file with other bytes.
static std::map<std::string, std::string> replaced_ids(const Recut::Journal &journal, const Keys &keys, const Recut::RefreshPlan &plan, const Recut::SourceFiles &meshes, const std::string &project)
{
    std::map<std::string, std::string> out;
    for (const Recut::ReplacedBody &r : plan.replaced) {
        const std::string file = keys.of(Recut::root_solid(journal, r.op, r.output));
        char              sizes[160];
        std::snprintf(sizes, sizeof(sizes), " %d %.2f %.2f %.2f %.2f %.2f %.2f", r.output, r.size_old.x(), r.size_old.y(), r.size_old.z(), r.size_new.x(), r.size_new.y(), r.size_new.z());
        if (std::string &id = out[file]; id.empty())
            id = project + " " + triangle_set_hash(meshes.at(file)) + sizes;
        else
            id += sizes;
    }
    for (auto &[file, id] : out)
        id = sha256(id).substr(0, 16);
    return out;
}

static std::vector<CutSummary> summarize(const Model &model, const Recut::Recipe &recipe, const Keys &keys, const Recut::RefreshPlan &plan)
{
    const auto is_answered = [&plan](const Recut::Finding &f) { return f.reason == Recut::Reason::BodyReplaced && plan.level == Recut::Level::Ask && f.level < Recut::Level::Ask; };
    std::vector<CutSummary> out;
    const auto              range = [](const indexed_triangle_set &its, const Vec3d &n) -> Json {
        if (its.vertices.empty())
            return {};
        double low = std::numeric_limits<double>::max(), high = std::numeric_limits<double>::lowest();
        for (const stl_vertex &v : its.vertices) {
            low  = std::min(low, v.cast<double>().dot(n));
            high = std::max(high, v.cast<double>().dot(n));
        }
        return Json::array({ low, high });
    };
    for (const Recut::SolidPlan &solid : plan.solids) {
        const Recut::Solid &record = recipe.journal.solids.at(size_t(solid.solid));
        CutSummary          summary;
        summary.file = keys.of(solid.solid);
        const Recut::SolidVersion *version = nullptr;
        for (const Recut::PiecePlan &piece : plan.pieces)
            if (piece.solid == solid.solid) {
                version = &record.versions.at(size_t(recipe.journal.ops.at(size_t(piece.op)).outputs.at(size_t(piece.output)).gens.at(size_t(piece.generation)).version));
                for (size_t o = 0; o < model.objects.size(); ++o)
                    for (size_t v = 0; v < model.objects[o]->volumes.size(); ++v)
                        if (model.objects[o]->volumes[v]->id() == piece.volume_id)
                            summary.pieces.emplace_back(o, v);
            }
        for (const Recut::ShapeOnly &part : plan.by_shape)
            if (part.solid == solid.solid)
                for (size_t o = 0; o < model.objects.size(); ++o)
                    for (size_t v = 0; v < model.objects[o]->volumes.size(); ++v)
                        if (model.objects[o]->volumes[v]->id() == part.volume_id)
                            summary.by_shape.emplace(o, v);
        const auto                  stored = version ? recipe.solids.find(version->id) : recipe.solids.end();
        const indexed_triangle_set *before = stored == recipe.solids.end() ? nullptr : &stored->second;

        Json planes = Json::array();
        for (const Recut::PiecePlan &piece : plan.pieces)
            if (piece.solid == solid.solid)
                for (const Recut::Cell &cell : Recut::derive_view(recipe.journal, piece.op, piece.output).cells)
                    for (const Recut::HalfSpace &half : cell) {
                        const double old_offset = half.d + half.n.dot(version->follow), new_offset = half.d + half.n.dot(solid.follow);
                        const bool   known = std::any_of(planes.begin(), planes.end(), [&](const Json &p) {
                            const Vec3d n(p["normal"][0], p["normal"][1], p["normal"][2]);
                            return (n - half.n).norm() < 1e-6 && std::abs(p["offset_before"].get<double>() - old_offset) < 1e-4;
                        });
                        if (!known)
                            planes.push_back(Json{ { "normal", to_json(half.n) },
                                                   { "offset_before", old_offset },
                                                   { "offset_after", new_offset },
                                                   { "range_before", before ? range(*before, half.n) : Json() },
                                                   { "range_after", range(solid.mesh, half.n) } });
                    }
        // The ways to read a cut that nobody recorded, when there are several.
        Json       readings = Json::array();
        const bool likely   = has_likely_reading(recipe.journal, plan, solid.solid);
        for (const Recut::PlanReading &r : plan.readings)
            if (r.solid == solid.solid) {
                Json cut_at = Json::array();
                for (const Recut::HalfSpace &half : r.reading.planes)
                    cut_at.push_back(Json{ { "normal", to_json(half.n) }, { "offset", half.d } });
                readings.push_back(Json{ { "n", readings.size() + 1 }, { "text", Recut::describe(r.reading) }, { "used", r.used && likely }, { "selectable", r.reading.M.has_value() }, { "planes", cut_at }, { "turn", r.reading.turn }, { "ways", r.reading.ways }, { "matched", r.reading.matched }, { "pieces", r.pieces } });
            }
        Json replaced = Json::array(); // parts whose body is gone, with the new body that may be the same one
        for (const Recut::Finding &f : plan.findings)
            for (const Recut::ReplacedBody &r : plan.replaced)
                if (f.reason == Recut::Reason::BodyReplaced && f.solid == solid.solid && f.op == r.op && f.output == r.output) {
                    replaced.push_back(Json{ { "part", f.part_name.empty() ? f.object_name : f.part_name }, { "guid", recipe.journal.ops.at(size_t(r.op)).outputs.at(size_t(r.output)).guid } });
                    replaced.back().update(replaced_json(r));
                }
        summary.details = Json{ { "size_before", before ? to_json(box_of(*before).size()) : Json() },
                                { "size_after", solid.mesh.vertices.empty() ? Json() : to_json(box_of(solid.mesh).size()) },
                                { "fit", solid.fit },
                                { "stayed", before ? Json(1. - solid.changed) : Json() },
                                { "planes", planes },
                                { "readings", readings },
                                { "replaced", replaced },
                                { "replaced_id", Json() } };

        for (const Recut::Finding &f : plan.findings)
            if (f.solid == solid.solid && is_doubt(f) && !is_lost(plan, f.solid) && !is_answered(f) && std::count(summary.doubts.begin(), summary.doubts.end(), cut_code(f.reason)) == 0)
                summary.doubts.push_back(cut_code(f.reason));
        out.push_back(std::move(summary));
    }
    return out;
}

// For a question about one part, or, with `all`, for all parts of a file that stay as they are.
static std::string by_shape_text(const std::vector<std::string> &names, const std::string &file, bool all)
{
    std::string text;
    for (const std::string &name : names)
        text += (text.empty() ? "" : ", ") + name;
    return text + (names.size() == 1 ? " has the shape of a piece of " + file + ", but the project does not know it as one, so " : " have the shape of pieces of " + file + ", but the project does not know them as such, so ") +
           (all ? "nothing from this file was changed." : "it was not updated.");
}

// The recipe keeps the choice, so it is in the record of the written project and nobody is asked again.
static void choose_reading(Recut::Recipe &recipe, const Keys &keys, const Recut::RefreshPlan &plan, const ChosenReading &choice)
{
    const std::string name = CutRecord::name_of(choice.file);
    int               n    = 0;
    for (size_t i = 0; i < plan.readings.size(); ++i)
        if (keys.of(plan.readings[i].solid) == choice.file && ++n == choice.n) {
            if (!Recut::use_reading(recipe, plan, i))
                throw Error("reading " + std::to_string(n) + " of " + name + " cannot be chosen");
            return;
        }
    throw Error(n == 0 ? "there are no readings to choose from for " + name : name + " has only " + std::to_string(n) + " readings, there is no number " + std::to_string(choice.n));
}

static Json report_of(const Recut::PieceSignals &s)
{
    return Json{ { "volume_before", s.volume_old },     { "volume_after", s.volume_new },   { "section_overlap", s.section_iou }, { "outlines_before", s.outlines_old },
                 { "outlines_after", s.outlines_new },  { "holes_before", s.holes_old },    { "holes_after", s.holes_new },       { "bodies_before", s.shells_old },
                 { "bodies_after", s.shells_new },      { "open_edges", s.open_edges_new } };
}

// The rest relies on both readers having the same parts in the same order, and on names that are not too long.
std::unique_ptr<LoadedProject> load_checked(const std::string &path, const Project &project)
{
    auto         out   = std::make_unique<LoadedProject>(path);
    const Model &model = out->model;
    bool same = model.objects.size() == project.objects().size();
    for (size_t o = 0; same && o < model.objects.size(); ++o)
        same = model.objects[o]->volumes.size() == project.objects()[o].parts.size();
    if (!same)
        throw Error("the loader of the app finds other parts in this project");
    check_names(model);
    return out;
}

static Recut::SplitParts adopt(Recut::Recipe &recipe, Model &model, const UnrecordedSplit &split, const Policy &policy)
{
    std::vector<ModelVolume *> volumes;
    for (const auto &[o, p] : split.parts)
        volumes.push_back(model.objects.at(o)->volumes.at(p));
    return Recut::adopt_split(recipe, volumes, *split.old_mesh, split.file, options_of(policy));
}

SplitSearch find_split(Model &model, const UnrecordedSplit &split, const Policy &policy)
{
    Recut::Recipe           recipe; // only to look
    const Recut::SplitParts is = adopt(recipe, model, split, policy);
    for (ModelVolume *volume : is.marked)
        volume->set_part_guid({});
    SplitSearch out;
    for (const auto &[o, p] : split.parts) {
        const ModelVolume *volume = model.objects[o]->volumes[p];
        if (const auto at = std::find(is.found.begin(), is.found.end(), volume); at != is.found.end()) {
            out.found.insert({ o, p });
            const Recut::MatchedBy by = is.by.at(size_t(at - is.found.begin()));
            if (by == Recut::MatchedBy::Place || by == Recut::MatchedBy::Number || by == Recut::MatchedBy::ObjectPlace)
                out.matched_by[{ o, p }] = by == Recut::MatchedBy::Place ? "place" : by == Recut::MatchedBy::Number ? "number" : "object-place";
        } else if (std::find(is.unsure.begin(), is.unsure.end(), volume) != is.unsure.end())
            out.unsure.insert({ o, p });
    }
    return out;
}

PartsByShape find_by_shape(LoadedProject &project, const CutRecord &record)
{
    PartsByShape  out;
    Recut::Recipe recipe;
    if (Recut::load_recipe(project.model, recipe) == Recut::LoadStatus::Unreadable)
        return out;
    const Recut::Origins origins = Recut::origins_of(project.model, recipe.journal);
    const auto           add     = [&](size_t object, size_t volume, const Recut::Match &match, bool in_plan) {
        const int solid = Recut::root_solid(recipe.journal, match.op, match.output);
        if (const std::string file = solid < 0 ? std::string() : Keys(record, recipe.journal).of(solid); !file.empty())
            out.emplace(std::pair(object, volume), ByShape{ file, in_plan });
    };
    for (const Recut::Live &live : origins.live)
        if (live.match.how == Recut::Match::How::Ambiguous || (live.match.found() && live.match.by_shape))
            add(live.object, live.volume, live.match, true);
    for (const Recut::Alike &alike : origins.alike)
        if (!alike.of.empty())
            add(alike.object, alike.volume, alike.of.front(), false);
    return out;
}

CutRefresh refresh_cuts(const std::string &path, const Project &project, const CutRecord &record, const std::string &link_data, const std::vector<CutFile> &files, const std::vector<UnrecordedSplit> &splits, const std::vector<UnrecordedPiece> &unrecorded,
                        const CutAnswers &answers, const Policy &policy, Findings &findings)
{
    CutRefresh                           out;
    const std::unique_ptr<LoadedProject> loaded = load_checked(path, project);
    Model                               &model  = loaded->model;
    if (!link_data.empty() && !Recut::write_link_file(model, link_data)) // the plan leaves out what somebody has said No about
        throw Error("cannot write a temporary file with the data of the links");

    Recut::Recipe recipe;
    const Keys    keys(record, recipe.journal);
    if (Recut::load_recipe(model, recipe) == Recut::LoadStatus::Unreadable) {
        findings.add("cut-record-unreadable", "the record of the cuts is damaged or was written by a newer version");
        out.refused = true;
        return out;
    }
    check_record(recipe.journal);
    Recut::Options options = options_of(policy);
    options.same_part      = std::all_of(files.begin(), files.end(), [](const CutFile &file) { return file.certain; });
    const auto refuse = [&](const std::string &file, const Recut::TooMuchWork &why) {
        findings.add(cut_code(Recut::Reason::TooLarge), why.what(), Json{ { "file", file } }, "refuse");
        out.refused = true;
        return out;
    };
    // It could not be read again with more in it. What was planned until then does not count.
    const auto is_full = [&] {
        findings.add(cut_code(Recut::Reason::RecordFull), Recut::describe(Recut::Finding{ Recut::Reason::RecordFull }, {}), Json::object(), "refuse");
        out         = {};
        out.refused = true;
    };
    for (const UnrecordedSplit &split : splits) {
        std::vector<ModelVolume *> found;
        try {
            found = adopt(recipe, model, split, policy).found;
        } catch (const Recut::TooMuchWork &e) {
            return refuse(split.file, e);
        }
        for (const auto &[o, p] : split.parts)
            if (std::find(found.begin(), found.end(), model.objects[o]->volumes[p]) == found.end())
                out.not_reproduced.insert({ o, p });
    }
    for (const UnrecordedPiece &piece : unrecorded) {
        ModelVolume                   &volume = *model.objects[piece.object]->volumes[piece.part];
        std::optional<Recut::Inferred> inferred;
        try {
            inferred = Recut::infer_view(volume.mesh().its, *piece.old_mesh, options);
        } catch (const Recut::TooMuchWork &e) {
            return refuse(piece.file, e);
        }
        if (inferred && inferred->reproduced && inferred->equal_bodies > 0) {
            out.equal_bodies.insert({ piece.object, piece.part });
            continue;
        }
        const Recut::RecordResult            adopted  = inferred && inferred->reproduced ? Recut::adopt_piece(recipe, volume, *inferred, piece.file) : Recut::RecordResult();
        if (std::count(adopted.reasons.begin(), adopted.reasons.end(), Recut::Reason::RecordFull) > 0) {
            is_full();
            return out;
        }
        if (!adopted)
            out.not_reproduced.insert({ piece.object, piece.part });
    }

    Recut::SourceFiles  given = read_files(files); // by the key
    const auto          shown         = [&recipe](const std::string &file) { return Recut::file_name_of(recipe.journal, CutRecord::name_of(file)); }; // not the id of a link
    const auto          file_of_solid = [&keys](const Recut::Finding &f) { return keys.of(f.solid); };
    // The answers are for one file each, and the levels of the re-cut code for all. So the question about new bodies is asked here.
    // Without a person only likely ones are paired, whatever the policy says.
    const bool only_likely = policy.unsure == "apply" || policy.levels.count(cut_code(Recut::Reason::BodyReplaced)) > 0;
    std::map<std::string, std::string> ids; // of that question, for each file that has one
    const auto answer_for = [&](const std::string &file) -> const SamePart * {
        const auto it = answers.same_parts.find(file);
        return it == answers.same_parts.end() ? nullptr : &it->second;
    };
    const auto is_outdated = [&](const SamePart *answer, const std::string &file) { return answer && answer->same && answer->id != ids[file]; };
    const auto make_plan   = [&] {
        Recut::RefreshPlan now = Recut::plan_refresh(model, recipe, keys.entries(given, files), options);
        out.outdated.clear();
        ids                    = replaced_ids(recipe.journal, keys, now, given, answers.project);
        for (Recut::Finding &f : now.findings) {
            if (f.reason != Recut::Reason::BodyReplaced || f.level == Recut::Level::Refuse)
                continue;
            const std::string file   = file_of_solid(f);
            const SamePart   *answer = answer_for(file);
            if (is_outdated(answer, file))
                out.outdated.insert(answer->option);
            else if (only_likely || answer)
                continue;
            f.level   = Recut::Level::Ask;
            now.level = std::max(now.level, f.level);
        }
        return now;
    };
    const auto names_by_shape = [](const Recut::RefreshPlan &plan, const Recut::Finding &f) { // of all parts from this file
        std::vector<std::string> names;
        for (const Recut::ShapeOnly &part : plan.by_shape)
            if (part.solid == f.solid)
                names.push_back(part.name);
        return names;
    };
    const auto summaries = [&](const Recut::RefreshPlan &plan) {
        std::vector<CutSummary> all = summarize(model, recipe, keys, plan);
        for (CutSummary &solid : all)
            if (const auto id = ids.find(solid.file); id != ids.end())
                solid.details["replaced_id"] = id->second;
        return all;
    };
    Recut::RefreshPlan plan = make_plan();
    for (const ChosenReading &choice : answers.readings) {
        choose_reading(recipe, keys, plan, choice);
        plan = make_plan();
    }
    for (const auto &[file, answer] : answers.same_parts)
        if (std::none_of(plan.findings.begin(), plan.findings.end(), [&, &file = file](const Recut::Finding &f) { return f.reason == Recut::Reason::BodyReplaced && file_of_solid(f) == file; }))
            throw Error("there is no question whether a new body is the same part for " + CutRecord::name_of(file));
    out.solids = summaries(plan);
    {
        for (const Recut::Finding &f : plan.findings) {
            // Also with "apply" nobody guesses where a cut was.
            const bool unclear = policy.unsure != "ask" && f.reason == Recut::Reason::InferredAmbiguous && f.level >= Recut::Level::Warn && !has_likely_reading(recipe.journal, plan, f.solid);
            // Nor whether two bodies that are not at the same place are the same part.
            const bool replaced = f.reason == Recut::Reason::BodyReplaced;
            const SamePart *answer = replaced ? answer_for(file_of_solid(f)) : nullptr;
            const bool outdated = replaced && is_outdated(answer, file_of_solid(f)); // then it is asked again in any case
            const bool answered = answer && !outdated;
            const bool other    = replaced && !outdated && (answered ? !answer->same : only_likely && !has_likely_bodies(recipe.journal, plan, f.solid));
            const bool skip     = policy.unsure == "skip" && !outdated && is_doubt(f) && f.level == Recut::Level::Ask;
            // Nor whether a part is a piece that it only looks like.
            const bool is_by_shape = policy.unsure != "ask" && f.reason == Recut::Reason::FoundByShape;
            if (!skip && !is_by_shape && !(unclear && policy.unsure == "apply") && !other)
                continue;
            const std::string file = keys.of(f.solid);
            SkippedCut         skipped{ unclear ? "cut-reading-undecided" : cut_code(is_lost(plan, f.solid) ? Recut::Reason::BodyNotFound : f.reason) };
            for (const CutSummary &solid : out.solids)
                if (solid.file == file && unclear)
                    skipped.readings = solid.details["readings"];
                else if (solid.file == file && other)
                    skipped.replaced = solid.details["replaced"];
            if (!out.skipped.emplace(file, skipped).second)
                continue;
            given.erase(file);
            findings.add("cut-skipped", is_by_shape ? by_shape_text(names_by_shape(plan, f), shown(file), true) :
                                        unclear ? "the old cut can be read in several ways, and nothing says which one is right, so this part stays as it is" :
                                        answered ? "a body of the split is gone and another one is new, and somebody has said that they are different parts, so nothing from this file is changed" :
                                        replaced ? "a part changed so much that nobody knows whether it is still the same one, so nothing from this file is changed" : "the cut could end up in the wrong place, so this part stays as it is",
                         Json{ { "file", CutRecord::name_of(file) }, { "reason", skipped.reason } });
        }
        if (!out.skipped.empty()) {
            if (given.empty()) {
                out.solids.clear();
                return out;
            }
            plan       = make_plan();
            out.solids = summaries(plan);
        }
    }
    out.unchanged        = plan.has(Recut::Reason::Unchanged);
    // Without a cut there is no plane, and the parts stay on the plate. Then the level is lower.
    const auto is_question = [&policy](const Recut::Finding &f) { return policy.moved == "ask" && f.reason == Recut::Reason::PartMoved && f.level == Recut::Level::Ask; };
    const bool ask_moved   = std::any_of(plan.findings.begin(), plan.findings.end(), is_question);
    out.asks             = ask_moved || plan.level == Recut::Level::Ask;
    // While the project knows other parts, nobody asks about one that only looks like a piece. It stays as it is. The plan lists it when
    // no piece of its solid is known, and else it only says that a piece is missing.
    if (!out.asks) {
        std::set<ObjectID> named;
        const auto         name_part = [&](size_t o, const ModelVolume &volume, int solid) {
            if (!named.insert(volume.id()).second)
                return;
            const ModelObject &object = *model.objects[o];
            const std::string  file   = keys.of(solid), name = object.volumes.size() > 1 ? volume.name : object.name;
            out.only_shape.insert(file);
            Json details{ { "file", CutRecord::name_of(file) }, { "piece", object.name } };
            if (object.volumes.size() > 1)
                details["part"] = name;
            findings.add(cut_code(Recut::Reason::FoundByShape), name + " has the shape of a piece of " + shown(file) + ", but the project does not know it as one. It stays as it is.", details, "warn");
        };
        for (const Recut::LeftPart &part : plan.left)
            if (!part.changed && !part.dropped && part.solid >= 0)
                for (size_t o = 0; o < model.objects.size(); ++o)
                    for (const ModelVolume *volume : model.objects[o]->volumes)
                        if (volume->id() == part.volume_id)
                            name_part(o, *volume, part.solid);
        for (const Recut::Alike &alike : Recut::origins_of(model, recipe.journal).alike) {
            const int  solid     = alike.of.empty() ? -1 : Recut::root_solid(recipe.journal, alike.of.front().op, alike.of.front().output);
            const bool is_asked  = solid >= 0 && given.count(keys.of(solid)) > 0;
            const bool is_newest = std::any_of(alike.of.begin(), alike.of.end(), [&](const Recut::Match &m) { return m.generation + 1 == int(recipe.journal.ops[size_t(m.op)].outputs[size_t(m.output)].gens.size()); });
            // With the same file again it has the shape already.
            if (is_asked && !(is_newest && std::any_of(plan.findings.begin(), plan.findings.end(), [solid](const Recut::Finding &f) { return f.reason == Recut::Reason::Unchanged && f.solid == solid; })))
                name_part(alike.object, *alike.v, solid);
        }
    }
    for (const Recut::Finding &f : plan.findings) {
        // Only what the question is about. When the plan is refused, there is none.
        if (ask_moved ? !is_question(f) : out.asks && f.level != Recut::Level::Ask)
            continue;
        if (f.reason == Recut::Reason::Unchanged || f.reason == Recut::Reason::NothingToRefresh)
            continue; // the caller sees that from the pieces
        if (f.reason == Recut::Reason::LargeChange && is_lost(plan, f.solid))
            continue;
        Json details = Json::object();
        if (f.solid >= 0)
            details["file"] = recipe.journal.solids[size_t(f.solid)].file;
        if (!f.object_name.empty())
            details["piece"] = f.object_name;
        if (!f.part_name.empty())
            details["part"] = f.part_name;
        if (f.value != 0. || f.limit != 0.)
            details.update(Json{ { "value", f.value }, { "limit", f.limit } });
        if (f.connector >= 0)
            details["connector"] = f.connector + 1;
        for (const Recut::ReplacedBody &r : plan.replaced)
            if (f.reason == Recut::Reason::BodyReplaced && f.op == r.op && f.output == r.output) {
                details.update(replaced_json(r));
                details["answered"] = answer_for(file_of_solid(f)) != nullptr && f.level != Recut::Level::Ask;
            }
        if (f.reason == Recut::Reason::OlderPlace)
            details.update(Json{ { "from", to_json(f.from) }, { "to", to_json(f.to) } });
        const bool moved = f.reason == Recut::Reason::PartMoved;
        for (const Recut::SolidPlan &solid : plan.solids)
            if (moved && solid.solid == f.solid && solid.moved) {
                details["by"] = to_json(*solid.moved);
                if (!is_question(f))
                    continue;
                out.moved.push_back({ keys.of(f.solid), *solid.moved, {} });
                for (const Recut::PiecePlan &piece : plan.pieces)
                    if (piece.solid == f.solid)
                        for (size_t o = 0; o < model.objects.size(); ++o)
                            for (size_t v = 0; v < model.objects[o]->volumes.size(); ++v)
                                if (model.objects[o]->volumes[v]->id() == piece.volume_id)
                                    out.moved.back().pieces.emplace_back(o, v);
            }
        std::string words = f.reason == Recut::Reason::BodyNotFound ? "the changed part could not be matched to the cut part: it cannot be told which body of the new file it is" : Recut::describe(f, plan);
        if (f.reason == Recut::Reason::FoundByShape) { // one for each part, as the plan has one for all copies of a piece
            for (const Recut::ShapeOnly &part : plan.by_shape)
                if (part.solid == f.solid && part.op == f.op && part.output == f.output) {
                    for (const ModelObject *object : model.objects)
                        if (object->id() == part.object_id) {
                            details["piece"] = object->name;
                            details.erase("part"); // the plan has the one of the first copy
                            if (object->volumes.size() > 1)
                                details["part"] = part.name;
                        }
                    findings.add(cut_code(f.reason), by_shape_text({ part.name }, shown(details["file"].get<std::string>()), false), details, "ask");
                }
            continue;
        }
        if (f.reason == Recut::Reason::BodyReplaced && details["answered"] == true)
            words += " Somebody has said that it is the same part.";
        // The one that was taken, by its number in `readings`.
        if (f.reason == Recut::Reason::InferredAmbiguous && !out.asks)
            for (const CutSummary &solid : out.solids)
                if (solid.file == keys.of(f.solid))
                    for (const Json &reading : solid.details["readings"])
                        if (reading["used"] == true) {
                            details["reading"] = reading["n"];
                            words += " It was taken as: " + reading["text"].get<std::string>() + ".";
                        }
        if (f.reason == Recut::Reason::BodyAdded) {
            std::string names;
            for (const ModelObject *object : model.objects)
                for (const Recut::NewBody &body : plan.new_bodies)
                    if (body.op == f.op && std::any_of(body.next_to.begin(), body.next_to.end(), [object](const auto &part) { return part.first == object->id(); })) {
                        names += (names.empty() ? "" : ", ") + object->name;
                        break;
                    }
            words += " In the object: " + names + ".";
        }
        // A pair that no person has confirmed is never only an info.
        const bool guessed = f.reason == Recut::Reason::BodyReplaced && f.level < Recut::Level::Warn && details.value("answered", false) == false;
        findings.add(cut_code(f.reason), words, details, f.level == Recut::Level::Ask ? out.asks ? "ask" : "warn" : f.level == Recut::Level::Refuse ? "refuse" : f.level == Recut::Level::Warn || guessed ? "warn" : "info");
    }
    if (out.asks)
        return out;
    report_unchecked_connectors(model, project, recipe.journal, plan, findings);
    out.refused = plan.level == Recut::Level::Refuse && !plan.has(Recut::Reason::NothingToRefresh);
    for (size_t o = 0; o < model.objects.size(); ++o)
        for (size_t v = 0; v < model.objects[o]->volumes.size(); ++v) {
            const Recut::Match match = Recut::resolve(recipe.journal, *model.objects[o]->volumes[v]);
            if (std::any_of(plan.kept.begin(), plan.kept.end(), [&match](const auto &k) { return match.found() && k[0] == match.op && k[1] == match.output; }))
                out.kept.insert({ o, v });
        }
    if (plan.pieces.empty() && !out.kept.empty() && !out.unchanged) {
        findings.add(cut_code(Recut::Reason::BodyNotFound), "none of the parts in this project has its body in the new mesh file any more, so there is nothing to update");
        out.refused = true;
    }
    for (const Recut::StayingPiece &piece : plan.staying)
        for (size_t o = 0; o < model.objects.size(); ++o)
            for (size_t v = 0; v < model.objects[o]->volumes.size(); ++v)
                if (model.objects[o]->volumes[v]->id() == piece.volume_id)
                    out.kept.insert({ o, v });
    if (!plan.can_apply())
        return out;

    for (const Recut::DroppedConnector &d : plan.dropped) {
        const Recut::Finding &f = plan.findings.at(d.finding);
        out.dropped.push_back({ d.object, d.volume, f.connector + 1, -f.value });
    }
    // The paint of a piece is put on its new mesh in any case, also when it is dropped later.
    for (const Recut::PiecePlan &piece : plan.pieces)
        for (ModelObject *object : model.objects)
            for (ModelVolume *volume : object->volumes)
                if (object->id() == piece.object_id && volume->id() == piece.volume_id && is_paint_too_deep(*volume)) {
                    if (policy.paint == "keep")
                        refuse_deep_paint(volume->name);
                    for (FacetsAnnotation *layer : { &volume->supported_facets, &volume->seam_facets, &volume->mmu_segmentation_facets, &volume->fuzzy_skin_facets })
                        layer->reset();
                }
    // Connectors go away, so what is at a position now can be somewhere else afterwards.
    std::vector<std::vector<std::pair<const ModelVolume *, Transform3d>>> before;
    for (const ModelObject *object : model.objects) {
        before.emplace_back();
        for (const ModelVolume *volume : object->volumes)
            before.back().emplace_back(volume, volume->get_matrix());
    }
    // In the order in which apply_refresh() adds them.
    for (const Recut::NewBody &body : plan.new_bodies) {
        check_name(body.name, "the name of a part"); // or the next call would refuse the project
        for (const auto &[object_id, volume_id] : body.next_to)
            for (size_t o = 0; o < model.objects.size(); ++o)
                for (size_t v = 0; model.objects[o]->id() == object_id && v < model.objects[o]->volumes.size(); ++v)
                    if (model.objects[o]->volumes[v]->id() == volume_id) {
                        out.added.emplace_back();
                        out.added.back().object  = o;
                        out.added.back().next_to = v;
                        out.added.back().name    = body.name;
                    }
    }
    std::set<size_t> extended;
    for (const AddedBody &added : out.added)
        extended.insert(added.object);
    for (const CutFile &file : files)
        if (!file.record_as.empty())
            for (const Recut::SolidPlan &solid : plan.solids)
                if (keys.of(solid.solid) == file.name)
                    plan.files[solid.solid] = file.record_as;
    const Recut::ApplyResult applied = Recut::apply_refresh(model, recipe, plan, options);
    if (!applied.ok || applied.changed.size() != plan.pieces.size() || applied.extended != extended)
        throw Error(std::string("cannot cut again: ") + (applied.error ? Recut::to_string(*applied.error) : "unexpected result"));
    for (const size_t o : extended) {
        const ModelVolumePtrs &volumes = model.objects[o]->volumes;
        size_t                 at      = volumes.size() - size_t(std::count_if(out.added.begin(), out.added.end(), [o](const AddedBody &added) { return added.object == o; }));
        for (AddedBody &added : out.added) {
            if (added.object != o)
                continue;
            const ModelVolume &volume = *volumes.at(at++);
            if (volume.name != added.name)
                throw Error("cannot cut again: the new parts have another order");
            added.guid            = volume.part_guid();
            added.mesh.name       = volume.name;
            added.mesh.its        = volume.mesh().its;
            added.mesh.center     = volume.source.mesh_offset;
            added.mesh.volume     = std::abs(fingerprint(added.mesh.its).volume);
            added.mesh.open_edges = its_num_open_edges(added.mesh.its);
            added.relative        = before[o][added.next_to].second.inverse() * volume.get_matrix();
        }
    }
    const Recut::SaveResult saved = Recut::save_recipe(model, recipe);
    if (saved.full) {
        is_full();
        return out;
    }
    if (!saved.ok)
        throw Error("cannot write the record of the cuts");
    out.metadata[saved.metadata_key] = model.model_info->metadata_items.at(saved.metadata_key);
    const boost::filesystem::path folder(model.get_auxiliary_file_temp_path());
    // Older versions that no piece has any more, also of a cut that got its record just now. The mesh files of links are up
    // to remove_old_sources().
    Recut::remove_unneeded_files(model);
    for (const std::string &file : saved.files)
        if (boost::filesystem::exists(folder / file))
            out.auxiliaries[file] = read_file((folder / file).string());
    const std::string prefix = std::string("Auxiliaries/") + Recut::SidecarFolder + "/";
    for (const std::string &entry : project.zip().names())
        if (entry.size() > prefix.size() && entry.compare(0, prefix.size(), prefix) == 0 && entry.back() != '/' && !boost::filesystem::exists(folder / entry.substr(12)))
            out.removed.push_back(entry);

    for (size_t i = 0; i < applied.changed.size(); ++i) {
        const auto        [o, v] = applied.changed[i];
        const ModelVolume &volume = *before[o][v].first;
        CutPiece          piece;
        piece.object          = o;
        piece.part            = v;
        piece.mesh.name       = recipe.journal.solids.at(size_t(plan.pieces[i].solid)).file;
        piece.mesh.its        = volume.mesh().its;
        piece.mesh.center     = volume.source.mesh_offset;
        piece.mesh.volume     = std::abs(fingerprint(piece.mesh.its).volume);
        piece.mesh.open_edges = its_num_open_edges(piece.mesh.its);
        piece.xml             = mesh_to_xml_with_paint(volume, policy.paint == "keep");
        piece.shift           = (before[o][v].second.inverse() * volume.get_matrix()).translation();
        piece.guid            = volume.part_guid();
        piece.report          = report_of(plan.pieces[i].signals);
        out.pieces.push_back(std::move(piece));
    }
    return out;
}

void verify_cuts(const std::string &path, const CutRecord &record, const std::vector<CutFile> &files, const Policy &policy)
{
    LoadedProject loaded(path);
    Recut::Recipe recipe;
    if (Recut::load_recipe(loaded.model, recipe) != Recut::LoadStatus::Loaded)
        throw Error("the written project has no complete record of its cuts");
    const Recut::RefreshPlan plan = Recut::plan_refresh(loaded.model, recipe, Keys(record, recipe.journal).entries(read_files(files), files), options_of(policy));
    if (!plan.has(Recut::Reason::Unchanged) || !plan.pieces.empty())
        throw Error("the pieces in the written project are not the ones that were planned");
}

} // namespace Onslicer
