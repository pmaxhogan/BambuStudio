// Parts with a link to a CAD document: link.json, and new meshes for them.
#include "RecutLinks.hpp"
#include "RecutDetail.hpp"
#include "RecutReload.hpp"

#include "../Geometry.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <iterator>

namespace Slic3r { namespace Recut {

using json = nlohmann::json;
using boost::algorithm::iends_with;
using boost::algorithm::iequals;
using Geometry::translation_transform;
namespace fs = boost::filesystem;

// ---- link.json -----------------------------------------------------------------------------

static const char *const LinkSchema = "onslicer.link/1";

static fs::path link_file(Model &model) { return fs::path(model.get_auxiliary_file_temp_path()) / "Onshape" / "link.json"; }

std::optional<std::string> read_link_file(Model &model)
{
    boost::nowide::ifstream file(link_file(model).string(), std::ios::binary);
    if (!file)
        return {};
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

bool write_link_file(Model &model, const std::optional<std::string> &text)
{
    const fs::path            path = link_file(model);
    boost::system::error_code ec;
    if (!text) {
        fs::remove(path, ec);
        return !ec;
    }
    fs::create_directories(path.parent_path(), ec);
    // To another name first: a half written file would lose all links.
    const fs::path part = path.parent_path() / "link.json.part";
    {
        boost::nowide::ofstream file(part.string(), std::ios::binary | std::ios::trunc);
        file.write(text->data(), std::streamsize(text->size()));
        file.close();
        if (!file) {
            fs::remove(part, ec);
            return false;
        }
    }
    fs::rename(part, path, ec);
    if (ec)
        fs::remove(part, ec);
    return fs::exists(path, ec) && !fs::exists(part, ec);
}

static std::string text_at(const json &object, const char *key)
{
    const auto it = object.is_object() ? object.find(key) : object.end();
    return object.is_object() && it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}
static const json &child(const json &object, const char *key)
{
    static const json none;
    return object.is_object() && object.contains(key) ? object.at(key) : none;
}
static json &object_at(json &object, const char *key)
{
    json &out = object[key];
    if (!out.is_object())
        out = json::object();
    return out;
}

// Nothing for a text that is not of this schema.
static std::optional<json> parse_links(const std::string &text)
{
    json data = json::parse(text, nullptr, false);
    if (!data.is_object() || text_at(data, "schema") != LinkSchema || (data.contains("links") && !data["links"].is_array()))
        return {};
    return data;
}
static std::string dump(const json &data) { return data.dump(2, ' ', false, json::error_handler_t::replace) + "\n"; }

static const json *entry_of(const json &data, const std::string &link)
{
    for (const json &entry : child(data, "links"))
        if (!link.empty() && text_at(entry, "id") == link)
            return &entry;
    return nullptr;
}
static bool is_bound(const json &entry, const std::string &guid)
{
    const json &bind = child(entry, "bind");
    for (const json &g : child(bind, "guids"))
        if (g.is_string() && iequals(g.get<std::string>(), guid))
            return true;
    for (const json &p : child(bind, "pieces"))
        if (iequals(text_at(p, "guid"), guid))
            return true;
    return false;
}

// "a.stl_A_B" for "a.stl": the program names the halves of a cut like that.
static bool is_piece_name(const std::string &name, const std::string &whole)
{
    if (whole.empty() || name.size() <= whole.size() || (name.size() - whole.size()) % 2 != 0 || !boost::algorithm::istarts_with(name, whole))
        return false;
    for (size_t i = whole.size(); i < name.size(); i += 2)
        if (name[i] != '_' || (name[i + 1] != 'A' && name[i + 1] != 'B'))
            return false;
    return true;
}
static bool has_name(const ModelVolume &v, const std::string &mesh_file)
{
    return !mesh_file.empty() && (iequals(source_name(v.source.input_file), mesh_file) || iequals(v.name, mesh_file) || is_piece_name(v.name, mesh_file));
}
// For a volume that the record of cuts does not know.
static bool is_cut_elsewhere(const ModelObject &object, const ModelVolume &v, const std::string &mesh_file)
{
    return object.is_cut() || is_piece_name(v.name, mesh_file) || is_piece_name(object.name, v.name) || is_piece_name(object.name, mesh_file);
}

struct Found
{
    std::vector<LinkedVolume> volumes;
    std::set<std::string>     sources;       // names of the pieces' source in the journal
};

static Found find_entry(const Model &model, const Journal &journal, const json &data, const json &entry)
{
    const std::string mesh_file = text_at(entry, "mesh_file");
    Found             out;
    struct Candidate { LinkedVolume at; std::string guid, source; bool bound, named; };
    std::vector<Candidate> all;
    for (size_t o = 0; o < model.objects.size(); ++o)
        for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i) {
            const ModelVolume &v = *model.objects[o]->volumes[i];
            if (!is_solid(v))
                continue;
            Candidate c { { o, i, false }, v.part_guid(), "", false, false };
            // Also a piece that was edited since: it is no part in one piece.
            if (const Match match = resolve(journal, v); match.op >= 0) {
                c.at.piece = true;
                c.source   = journal.solids[root_solid(journal, match.op, match.output)].file;
            }
            c.bound = !c.guid.empty() && is_bound(entry, c.guid);
            bool elsewhere = false;
            for (const json &other : child(data, "links"))
                elsewhere |= !c.guid.empty() && text_at(other, "id") != text_at(entry, "id") && is_bound(other, c.guid);
            c.named = !elsewhere && (c.at.piece ? iequals(file_name_of(c.source), mesh_file) : has_name(v, mesh_file));
            if (c.bound || c.named)
                all.push_back(std::move(c));
        }
    // Two sources can have the same file name, "a.stl" and "a.stl~2". Then the bound pieces tell which one it is.
    std::set<std::string> bound, named;
    for (const Candidate &c : all)
        if (c.at.piece)
            (c.bound ? bound : named).insert(c.source);
    out.sources = !bound.empty() ? bound : named.size() > 1 && named.count(mesh_file) > 0 ? std::set<std::string> { mesh_file } : named;
    for (const Candidate &c : all)
        if (!c.at.piece || out.sources.count(c.source) > 0)
            out.volumes.push_back(c.at);
    return out;
}

std::vector<LinkedVolume> find_link(const Model &model, const Journal &journal, const std::string &link_data, const std::string &link)
{
    const std::optional<json> data  = parse_links(link_data);
    const json *              entry = data ? entry_of(*data, link) : nullptr;
    return entry ? find_entry(model, journal, *data, *entry).volumes : std::vector<LinkedVolume>();
}

// Says in the entry which volumes it is about.
static void bind_entry(json &entry, Model &model, const Journal &journal, const std::vector<LinkedVolume> &volumes)
{
    json guids = json::array(), names = json::array(), pieces = json::array();
    auto add = [](json &list, const json &value) {
        if (std::find(list.begin(), list.end(), value) == list.end())
            list.push_back(value);
    };
    for (const LinkedVolume &at : volumes) {
        ModelVolume &     v    = *model.objects[at.object]->volumes[at.volume];
        const std::string guid = v.ensure_part_guid();
        add(names, v.name);
        if (!at.piece)
            add(guids, guid);
        else if (const Match match = resolve(journal, v); match.op >= 0)
            add(pieces, json { { "guid", guid }, { "journal_op", match.op }, { "output", match.output } });
    }
    json &out           = object_at(entry, "bind");
    out["guids"]        = guids;
    out["pieces"]       = pieces;
    out["object_names"] = names;
}

static std::string utc_now()
{
    char              text[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    return text;
}

// `keep`: the entry already says which revision this is.
static void set_applied(json &entry, const std::optional<Vec3d> &center, bool keep)
{
    json &applied = object_at(entry, "applied");
    if (!keep)
        // Nobody said which revision of the document the new mesh is, and an old fingerprint must not stay beside it.
        for (const char *key : { "sig", "sig16", "mid", "exported_at", "fp", "src_entry", "applied_at", "by" })
            applied[key] = nullptr;
    if (text_at(applied, "applied_at").empty())
        applied["applied_at"] = utc_now();
    if (text_at(applied, "by").empty())
        applied["by"] = "app";
    if (center)
        applied["cad_center"] = { center->x(), center->y(), center->z() };
}

// Keeps the mesh file in the project, byte by byte. onslicer-cli proves with it where the old mesh was. Null when that
// is not possible: an entry must never name the file of another mesh.
static void store_source(json &entry, const std::string &auxiliaries, const std::string &file)
{
    json &applied = object_at(entry, "applied");
    applied["src_entry"] = nullptr;
    boost::nowide::ifstream in(file, std::ios::binary);
    if (auxiliaries.empty() || !in || !iends_with(file, ".stl"))
        return;
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    uint64_t          hash = 14695981039346656037ull; // FNV-1a; it only tells versions of one part apart
    for (char c : data)
        hash = (hash ^ uint64_t((unsigned char) c)) * 1099511628211ull;
    char content[20];
    std::snprintf(content, sizeof(content), "%016llx", (unsigned long long) hash);
    const std::string         name = text_at(entry, "id") + "." + content + ".stl";
    const fs::path            path = fs::path(auxiliaries) / "Onshape" / "src" / name;
    boost::system::error_code ec;
    if (!fs::exists(path, ec) || fs::file_size(path, ec) != data.size()) {
        fs::create_directories(path.parent_path(), ec);
        boost::nowide::ofstream out(path.string(), std::ios::binary | std::ios::trunc);
        out.write(data.data(), std::streamsize(data.size()));
        out.close();
        if (!out) {
            fs::remove(path, ec);
            return;
        }
    }
    applied["src_entry"] = "Auxiliaries/Onshape/src/" + name;
}

static std::optional<json> parse_entry(const std::string &text, std::string &error)
{
    json              entry = json::parse(text, nullptr, false);
    const std::string id    = text_at(entry, "id");
    if (!entry.is_object())
        error = "The entry of the link is not JSON.";
    // The id becomes part of a file name.
    else if (id.empty() || !std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }))
        error = "The entry of the link has no usable id.";
    else if (text_at(entry, "mesh_file").empty())
        error = "The entry of the link does not name its mesh file.";
    else
        return entry;
    return {};
}

bool set_link(Model &model, const Journal &journal, std::string &link_data, const std::string &text, const std::vector<size_t> &objects, const std::string &project_id, std::string &error,
              const std::string &auxiliaries)
{
    std::optional<json> entry = parse_entry(text, error);
    if (!entry)
        return false;
    std::optional<json> data = link_data.empty() ? json { { "schema", LinkSchema }, { "project_id", project_id }, { "links", json::array() } } : parse_links(link_data);
    if (!data) {
        error = "The links of this project were made by another version.";
        return false;
    }
    const std::string id = text_at(*entry, "id"), mesh_file = text_at(*entry, "mesh_file");
    for (const json &other : child(*data, "links"))
        if (text_at(other, "id") != id && iequals(text_at(other, "mesh_file"), mesh_file)) {
            error = "Another link of this project has the mesh file " + mesh_file + ".";
            return false;
        }
    std::vector<LinkedVolume> named, solids;
    for (size_t o : objects) {
        if (o >= model.objects.size()) {
            error = "There is no such object.";
            return false;
        }
        for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i)
            if (const ModelVolume &v = *model.objects[o]->volumes[i]; is_solid(v)) {
                solids.push_back({ o, i, false });
                if (has_name(v, mesh_file))
                    named.push_back(solids.back());
            }
    }
    if (named.empty() && solids.size() == 1)
        named = solids;
    if (named.empty()) {
        error = "None of the new parts comes from " + mesh_file + ".";
        return false;
    }
    bind_entry(*entry, model, journal, named);
    const ModelVolume &first = *model.objects[named.front().object]->volumes[named.front().volume];
    set_applied(*entry, first.source.input_file.empty() ? std::nullopt : std::optional<Vec3d>(first.source.mesh_offset), true);
    store_source(*entry, auxiliaries, first.source.input_file);
    json &links = (*data)["links"];
    if (!links.is_array())
        links = json::array();
    const auto old = std::find_if(links.begin(), links.end(), [&id](const json &l) { return text_at(l, "id") == id; });
    if (old == links.end())
        links.push_back(*entry);
    else
        *old = *entry;
    link_data = dump(*data);
    return true;
}

// ---- Updates -------------------------------------------------------------------------------

static std::string mm(const Vec3d &size)
{
    char text[100];
    std::snprintf(text, sizeof(text), "%.1f x %.1f x %.1f mm", size.x(), size.y(), size.z());
    return text;
}
static std::vector<double> list_of(const Vec3d &v) { return { v.x(), v.y(), v.z() }; }

// The point of the old mesh file that the mesh of a volume is centered around.
static Vec3d old_center(const ModelVolume &v, const json &entry, const indexed_triangle_set &file, const std::string &auxiliaries, const Options &options, bool &guessed)
{
    const indexed_triangle_set &mesh = v.mesh().its;
    std::vector<Vec3d>          known;
    if (!v.source.input_file.empty() || v.source.mesh_offset != Vec3d::Zero())
        known.push_back(v.source.mesh_offset);
    const json &applied = child(entry, "applied");
    if (const json &c = child(applied, "cad_center"); c.is_array() && c.size() == 3 && std::all_of(c.begin(), c.end(), [](const json &x) { return x.is_number(); }))
        known.emplace_back(c[0].get<double>(), c[1].get<double>(), c[2].get<double>());

    // The mesh file that it was made from proves it.
    static const std::string In = "Auxiliaries/";
    if (const std::string old = text_at(applied, "src_entry"); !auxiliaries.empty() && old.compare(0, In.size(), In) == 0 && old.find("..") == std::string::npos)
        if (const std::optional<indexed_triangle_set> source = read_source((fs::path(auxiliaries) / old.substr(In.size())).string()))
            if (const std::optional<Located> at = locate_in_file(mesh, *source, known.empty() ? Vec3d(Vec3d::Zero()) : known.front(), options.same_vertex))
                return at->shift;

    // The program leaves the point of the old mesh behind when it reloads a part. The new mesh tells which one is right.
    std::optional<Vec3d> best;
    double               most = -1.;
    for (const Vec3d &c : known)
        if (const double on = surface_agreement(translated(mesh, c), file, options.surface_distance); on > most) {
            best = c;
            most = on;
        }
    if (best)
        return *best;
    // Nothing is known: where most of it is on the new mesh. A move in the file cannot be seen then.
    // Whether it looks like growth or like a move does not matter here.
    guessed = true;
    const Vec3d                center = used_bounding_box(file).center();
    std::optional<Vec3d>       grew;
    const std::optional<Vec3d> by = frame_shift(translated(mesh, center), file, options, &grew);
    return center + (by ? *by : grew.value_or(Vec3d::Zero()));
}

namespace {
struct Doubt { bool moved { false }, unsure { false }; };
}

static void plan_link(LinkPlan &plan, const Model &model, const Recipe &recipe, const json &data, const UpdateAnswers &answers, const std::string &auxiliaries, Doubt &doubt)
{
    LinkResult &r     = plan.result;
    const auto  end   = [&r](LinkStatus status, std::string message, std::string code = {}) {
        r.status  = status;
        r.message = std::move(message);
        r.code    = std::move(code);
    };
    const json *entry = entry_of(data, plan.update.link);
    if (!entry)
        return end(LinkStatus::NotFound, "This project has no such link.");
    const std::string mesh_file = text_at(*entry, "mesh_file");
    if (!iequals(fs::path(plan.update.file).filename().string(), mesh_file))
        return end(LinkStatus::Failed, "The new file must have the name " + mesh_file + ".");
    if (!plan.update.entry.empty()) {
        std::string               error;
        const std::optional<json> fresh = parse_entry(plan.update.entry, error);
        if (!fresh)
            return end(LinkStatus::Failed, error);
        if (text_at(*fresh, "id") != plan.update.link || !iequals(text_at(*fresh, "mesh_file"), mesh_file))
            return end(LinkStatus::Failed, "The new entry is about another link or another mesh file.");
    }
    const Found found = find_entry(model, recipe.journal, data, *entry);
    if (found.volumes.empty())
        return end(LinkStatus::NotFound, "No part of this project comes from " + mesh_file + ".");
    const Options &options = plan.options;

    std::string text;
    double      moved = 0.;
    // Parts in one piece.
    for (const LinkedVolume &at : found.volumes) {
        if (at.piece)
            continue;
        const ModelObject &object = *model.objects[at.object];
        const ModelVolume &v      = *object.volumes[at.volume];
        if (is_cut_elsewhere(object, v, mesh_file))
            return end(LinkStatus::Refused, object.name + ": This cut was made outside Onslicer. Save and close the project, and update it from the Projects tab.", CutNotRecorded);
        if (v.source.is_converted_from_inches || v.source.is_converted_from_meters)
            return end(LinkStatus::Refused, object.name + " was converted from another unit, so its mesh cannot be replaced.", "converted-unit");
        bool     guessed = false;
        PartSwap swap { object.id(), v.id(), old_center(v, *entry, plan.mesh, auxiliaries, options, guessed) };
        if (const std::optional<Located> same = locate_in_file(v.mesh().its, plan.mesh, swap.c_old, options.same_vertex);
            same && same->whole_file && (same->shift - swap.c_old).cwiseAbs().maxCoeff() < 1e-3)
            continue;
        const SourceChange change = compare_source(translated(v.mesh().its, swap.c_old), plan.mesh, options);
        if (change.moved) {
            moved = change.moved->norm();
            if (answers.moved == WhenMoved::Ask)
                doubt.moved = true;
            else if (answers.moved == WhenMoved::Stay)
                swap.c_old += *change.moved;
        }
        if (guessed)
            r.warnings.push_back(object.name + ": The project does not say where the old mesh was in its file. Please check where the part is on the plate.");
        if (change.reason && change.level == Level::Warn)
            r.warnings.push_back(object.name + ": The part changed a lot: " + mm(change.size_old) + " before, " + mm(change.size_new) + " now.");
        plan.swaps.push_back(swap);
        ++r.parts;
    }
    if (doubt.moved) {
        r.stay   = "The part stays where it is on the plate.";
        r.follow = "The part moves on the plate as it did in its CAD file.";
    }

    // Pieces of recorded cuts.
    for (const std::string &source : found.sources)
        plan.files[source] = plan.mesh;
    if (!plan.files.empty()) {
        plan.options.moved_part = answers.moved == WhenMoved::Stay ? MovedPart::KeepPlane : answers.moved == WhenMoved::Follow ? MovedPart::FollowPart : MovedPart::Ask;
        plan.refresh            = plan_refresh(model, recipe, plan.files, plan.options);
        if (answers.unsure == WhenUnsure::Apply && plan.refresh.level == Level::Ask) {
            plan.options = overridden(plan.options, plan.refresh, Level::Ask);
            plan.refresh = plan_refresh(model, recipe, plan.files, plan.options);
        }
        std::string reasons;
        for (const std::string &line : lines_of(plan.refresh, recipe, plan.refresh.level))
            reasons += (reasons.empty() ? "" : " ") + line;
        if (plan.refresh.level == Level::Refuse)
            for (const Finding &f : plan.refresh.findings)
                if (f.level == Level::Refuse)
                    return end(LinkStatus::Refused, reasons, to_string(f.reason));
        if (plan.refresh.level == Level::Ask) {
            r.cut = true;
            for (const Finding &f : plan.refresh.findings)
                if (f.level == Level::Ask) {
                    if (f.reason == Reason::PartMoved) {
                        doubt.moved = true;
                        moved       = f.value;
                        r.stay      = "The cut stays where it was in CAD.";
                        r.follow    = "The cut moves along with the part.";
                    } else
                        doubt.unsure = true;
                }
            if (doubt.unsure && !plan.refresh.solids.empty()) {
                const SolidPlan &s = plan.refresh.solids.front();
                r.size_before      = list_of(s.size_old);
                if (!s.mesh.indices.empty())
                    r.size_after = list_of(s.size_new);
                r.stayed = std::clamp(1. - s.changed, 0., 1.);
            }
            text = reasons;
        }
        plan.has_refresh = !plan.refresh.pieces.empty();
        r.pieces         = int(plan.refresh.pieces.size());
        for (const std::string &line : lines_of(plan.refresh, recipe, Level::Warn))
            r.warnings.push_back(line);
    }

    if (doubt.moved) {
        char by[100];
        std::snprintf(by, sizeof(by), "The part moved by %.2f mm in its CAD file.", moved);
        r.decision = "moved";
        return end(LinkStatus::NeedsDecision, text.empty() ? by : text);
    }
    if (doubt.unsure) {
        if (answers.unsure == WhenUnsure::Skip) {
            doubt.unsure = false;
            plan.swaps.clear();
            plan.has_refresh = false;
            r.parts = r.pieces = 0;
            r.warnings.clear();
            return end(LinkStatus::Declined, "The part was left as it is. " + text);
        }
        r.decision = "unsure";
        return end(LinkStatus::NeedsDecision, text);
    }
    if (plan.swaps.empty() && !plan.has_refresh)
        return end(LinkStatus::Unchanged, "The part is up to date.");
    if (plan.has_refresh)
        text = report(plan.refresh, recipe);
    else
        text = "Updated " + mesh_file + ".";
    end(LinkStatus::Updated, text);
}

std::vector<LinkPlan> plan_links(const Model &model, const Recipe &recipe, const std::string &link_data, const std::vector<LinkUpdate> &updates, const UpdateAnswers &answers, const MeshReader &read,
                                 const std::string &auxiliaries, const Options &options)
{
    const std::optional<json> data = parse_links(link_data);
    std::vector<LinkPlan>     out;
    std::set<std::string>     seen;
    bool                      moved = false, unsure = false;
    for (const LinkUpdate &update : updates) {
        LinkPlan plan;
        plan.update            = update;
        plan.result.link       = update.link;
        plan.options           = options;
        plan.options.same_part = true;
        Doubt doubt;
        if (!data) {
            plan.result.status  = LinkStatus::NotFound;
            plan.result.message = "This project has no links that this version can read.";
        } else if (!seen.insert(update.link).second)
            plan.result.message = "The link is in the list twice.";
        else if (std::optional<indexed_triangle_set> mesh = read(update.file); !mesh || mesh->indices.empty())
            plan.result.message = "The new file cannot be read: " + update.file;
        else {
            plan.mesh = std::move(*mesh);
            plan_link(plan, model, recipe, *data, answers, auxiliaries, doubt);
        }
        moved |= plan.result.decision == "moved";
        unsure |= plan.result.decision == "unsure";
        out.push_back(std::move(plan));
    }
    // All or nothing until the last question is answered, and one question at a time.
    if (moved || unsure)
        for (LinkPlan &plan : out) {
            LinkResult &r = plan.result;
            if (r.status == LinkStatus::NeedsDecision && (r.decision == "moved") == moved) {
                r.parts = r.pieces = 0;
                r.warnings.clear();
            } else if (r.status == LinkStatus::NeedsDecision || r.status == LinkStatus::Updated || r.status == LinkStatus::Unchanged || r.status == LinkStatus::Declined) {
                LinkResult waiting;
                waiting.link    = r.link;
                waiting.status  = LinkStatus::Waiting;
                waiting.message = "Nothing was done yet, because another part needs an answer first.";
                r               = std::move(waiting);
            }
            plan.swaps.clear();
            plan.has_refresh = false;
        }
    return out;
}

bool changes_model(const std::vector<LinkPlan> &plans)
{
    return std::any_of(plans.begin(), plans.end(), [](const LinkPlan &p) { return p.result.status == LinkStatus::Updated; });
}

static ModelVolume *find_volume(Model &model, const PartSwap &swap)
{
    for (ModelObject *object : model.objects)
        if (object->id() == swap.object)
            for (ModelVolume *v : object->volumes)
                if (v->id() == swap.volume)
                    return v;
    return nullptr;
}

// As apply_refresh() does it for a piece.
static bool swap_mesh(ModelVolume &v, const indexed_triangle_set &file, const Vec3d &c_old, const std::string &path)
{
    const Vec3d       c_new = used_bounding_box(file).center();
    PaintKeepPrepared prepared;
    if (!v.reproject_paint_keep(TriangleMesh(translated(file, -c_old)), prepared, nullptr, {}))
        return false;
    prepared.mesh = TriangleMesh(translated(file, -c_new));
    v.commit_mesh_keep_paint(std::move(prepared));
    v.set_transformation(v.get_matrix() * translation_transform(c_new - c_old));
    v.source.mesh_offset = c_new;
    v.source.input_file  = path; // for a later cut, or "Reload from disk"
    v.calculate_convex_hull();
    v.invalidate_convex_hull_2d();
    v.set_new_unique_id();
    v.get_object()->invalidate_bounding_box();
    return true;
}

std::vector<LinkResult> apply_links(Model &model, Recipe &recipe, std::string &link_data, std::vector<LinkPlan> plans, std::set<ObjectID> &changed, const std::string &auxiliaries)
{
    std::vector<LinkResult> out;
    std::optional<json>     data = parse_links(link_data);
    for (LinkPlan &plan : plans) {
        LinkResult &r = plan.result;
        if (r.status == LinkStatus::Updated) {
            bool ok = true;
            // The pieces first: only they can still fail, and then the link stays as it is.
            if (plan.has_refresh) {
                if (to_json(recipe.journal) != plan.refresh.journal) // another link of this call was updated
                    plan.refresh = plan_refresh(model, recipe, plan.files, plan.options);
                const ApplyResult done = apply_refresh(model, recipe, plan.refresh, plan.options);
                if ((ok = done.ok))
                    for (const auto &[object, volume] : done.changed)
                        changed.insert(model.objects[object]->id());
            }
            for (const PartSwap &swap : plan.swaps)
                if (ModelVolume *v = ok ? find_volume(model, swap) : nullptr; v && swap_mesh(*v, plan.mesh, swap.c_old, plan.update.file))
                    changed.insert(swap.object);
                else
                    ok = false;
            if (!ok) {
                LinkResult failed;
                failed.link    = r.link;
                failed.message = "The part could not be updated.";
                r              = std::move(failed);
            }
        }
        if (data && (r.status == LinkStatus::Updated || (r.status == LinkStatus::Unchanged && !plan.update.entry.empty())))
            for (json &entry : (*data)["links"])
                if (text_at(entry, "id") == plan.update.link) {
                    const std::vector<LinkedVolume> volumes = find_entry(model, recipe.journal, *data, entry).volumes;
                    const bool                      fresh   = !plan.update.entry.empty();
                    if (fresh)
                        entry = json::parse(plan.update.entry);
                    set_applied(entry, used_bounding_box(plan.mesh).center(), fresh);
                    store_source(entry, auxiliaries, plan.update.file);
                    bind_entry(entry, model, recipe.journal, volumes);
                    link_data = dump(*data);
                    break;
                }
        out.push_back(r);
    }
    return out;
}

// ---- Undo ----------------------------------------------------------------------------------

// "1 0 123\n": is there a record, is there a link.json, and how long is the record.
std::string pack_for_undo(const std::optional<std::string> &record, const std::optional<std::string> &link_data)
{
    if (!record && !link_data)
        return {};
    return std::string(record ? "1 " : "0 ") + (link_data ? "1 " : "0 ") + std::to_string(record ? record->size() : 0) + "\n" + record.value_or("") + link_data.value_or("");
}

void unpack_from_undo(const std::string &text, std::optional<std::string> &record, std::optional<std::string> &link_data)
{
    record.reset();
    link_data.reset();
    int                has_record = 0, has_link = 0;
    unsigned long long length = 0;
    const size_t       start  = text.find('\n');
    if (start == std::string::npos || std::sscanf(text.c_str(), "%d %d %llu", &has_record, &has_link, &length) != 3 || length > text.size() - start - 1)
        return;
    if (has_record)
        record = text.substr(start + 1, size_t(length));
    if (has_link)
        link_data = text.substr(start + 1 + size_t(length));
}

}} // namespace Slic3r::Recut
