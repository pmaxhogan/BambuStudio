// Around the plan: files, selections and texts.
#include "RecutReload.hpp"
#include "Copies.hpp"
#include "OpenedFiles.hpp"
#include "RecutDetail.hpp"

#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cstdio>
#include <set>

namespace Slic3r { namespace Recut {

// ---- Files ---------------------------------------------------------------------------------

std::optional<indexed_triangle_set> solids_of(const std::function<Model()> &read)
{
    try {
        const Model          model = read();
        indexed_triangle_set out;
        for (const ModelObject *object : model.objects)
            for (const ModelVolume *volume : object->volumes)
                if (is_solid(*volume))
                    // Volumes are centered when they are made. This is the way back.
                    its_merge(out, translated(volume->mesh().its, volume->source.mesh_offset));
        if (!out.indices.empty())
            return out;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(warning) << "recut: cannot read a source file: " << e.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(warning) << "recut: cannot read a source file";
    }
    return {};
}

std::optional<indexed_triangle_set> read_source(const std::string &path, const MeshSettings &settings)
{
    if (source_name(path).empty())
        return {};
    // Without AddDefaultInstances nothing is put on the bed.
    return solids_of([&] {
        return boost::iends_with(path, ".step") || boost::iends_with(path, ".stp") ?
                   Model::read_from_step(path, LoadStrategy::LoadModel, nullptr, nullptr, nullptr, settings.linear_deflection, settings.angle_deflection, settings.split_compound) :
                   Model::read_from_file(path, nullptr, nullptr, LoadStrategy::LoadModel);
    });
}

std::string source_name(const std::string &path)
{
    // Both kinds of separator: a project may come from another system.
    const std::string name = path.substr(path.find_last_of("/\\") + 1);
    return boost::iends_with(name, ".3mf") || name.find('.') == std::string::npos ? std::string() : name;
}

std::string file_name_of(const std::string &source)
{
    const size_t at = source.rfind('~');
    if (at == std::string::npos || at + 1 == source.size() || source.find_first_not_of("0123456789", at + 1) != std::string::npos)
        return source;
    return source.substr(0, at);
}

std::string file_name_of(const Journal &journal, const std::string &source)
{
    const auto it = journal.link_files.find(source);
    return it == journal.link_files.end() ? file_name_of(source) : it->second;
}

CutSources sources_at_cut(const ModelObject &before, const std::function<std::string(const std::string &)> &find_file, const std::map<std::string, std::string> &known, const MeshSettings &settings, const Journal *journal, const std::map<std::string, std::string> &named_before)
{
    // The full path that a part names says which file it is, and only without one the file that was found: that can be another
    // one of the same name, beside the project.
    struct Paths { std::string named, path; };
    const auto one_file = [](const Paths &a, const Paths &b) {
        const auto is = [](const std::string &x, const std::string &y) { return !x.empty() && x == y; };
        if (!a.named.empty() && !b.named.empty())
            return a.named == b.named;
        return is(a.named, b.path) || is(b.named, a.path) || (a.named.empty() && b.named.empty() && is(a.path, b.path));
    };
    const auto normal   = [](const std::string &path) { return boost::filesystem::path(path).lexically_normal().string(); };
    // Volumes of the same file belong together, however they spell it.
    struct File : Paths
    {
        std::vector<const ModelVolume *> volumes;
        std::set<std::string>            inputs;      // ModelVolume::source::input_file
    };
    std::map<std::string, File> by_name;
    for (const ModelVolume *v : before.volumes)
        // A file in another unit would have to be scaled at every reload. Not supported.
        if (is_solid(*v) && !v->source.is_converted_from_inches && !v->source.is_converted_from_meters && !source_name(v->source.input_file).empty()) {
            const boost::filesystem::path path(v->source.input_file);
            // The path of a linked part is that of its last update, often a file that was only made for it. Its link says what it is.
            const std::string             named = path.is_absolute() && !(journal && !links_with(*journal, v->part_guid()).empty()) ? path.lexically_normal().string() : std::string();
            File &                        file  = by_name[named.empty() ? v->source.input_file : named];
            if (!named.empty())
                file.named = named;
            file.volumes.push_back(v);
            file.inputs.insert(v->source.input_file);
        }
    std::vector<File> files;
    for (auto &entry : by_name) {
        File &file = entry.second;
        if (find_file)
            file.path = find_file(*file.inputs.begin());
        const Paths of { file.named, normal(file.path) };
        const auto  same = std::find_if(files.begin(), files.end(), [&](const File &f) { return one_file({ f.named, normal(f.path) }, of); });
        if (same == files.end()) {
            files.push_back(std::move(file));
            continue;
        }
        if (same->named.empty())
            same->named = file.named;
        if (same->path.empty() || normal(file.path) == same->named) // the file itself before one that stands in for it
            same->path = file.path;
        same->volumes.insert(same->volumes.end(), file.volumes.begin(), file.volumes.end());
        same->inputs.insert(file.inputs.begin(), file.inputs.end());
    }

    CutSources                         out;
    std::map<std::string, Paths>       used;
    for (const auto &[name, path] : known)
        used[name].path = normal(path);
    for (const auto &[name, path] : named_before)
        used[name].named = path;
    std::set<std::string>              given; // to a file of this object
    for (const File &file : files) {
        const std::string  whole = source_name(*file.inputs.begin());
        const Paths        is { file.named, normal(file.path) };
        std::string        name  = whole;
        for (int n = 2;; ++n) {
            const auto it = used.find(name);
            // Two parts that name two files are two files, also when none of them can be found.
            if (given.count(name) == 0 && (it == used.end() || (is.named.empty() && is.path.empty()) || one_file(it->second, is)))
                break;
            name = whole + "~" + std::to_string(n);
        }
        given.insert(name);
        if (!is.named.empty() || !is.path.empty())
            used[name] = is;
        std::optional<indexed_triangle_set> mesh;
        if (!file.path.empty()) {
            out.paths[name] = file.path;
            mesh            = read_source(file.path, settings);
        }
        if (!file.named.empty())
            out.named[name] = file.named;
        if (mesh && std::any_of(file.volumes.begin(), file.volumes.end(), [&](const ModelVolume *v) { return !locate_in_file(v->mesh().its, *mesh, v->source.mesh_offset, Options().same_vertex); }))
            mesh.reset();
        if (!mesh && !is.named.empty() && is.path != is.named) // it does not hold this part, and the part names another one
            out.paths.erase(name);
        if (!mesh) {
            mesh.emplace();
            for (const ModelVolume *v : file.volumes)
                its_merge(*mesh, translated(v->mesh().its, v->source.mesh_offset));
        }
        out.files[name] = std::move(*mesh);
        for (const std::string &input : file.inputs)
            out.names[input] = name;
    }
    return out;
}

bool is_full_path_of_file(const std::string &path)
{
    boost::system::error_code ec;
    return !path.empty() && boost::filesystem::path(path).is_absolute() && boost::filesystem::is_regular_file(path, ec);
}

bool is_beside(const std::string &project_file, const std::string &path)
{
    if (project_file.empty() || path.empty())
        return false;
    boost::system::error_code ec;
    return boost::filesystem::equivalent(boost::filesystem::path(project_file).parent_path(), boost::filesystem::path(path).parent_path(), ec) && !ec;
}

SourcePath find_source_file(const std::string &project_file, const std::string &source, const std::string &remembered, const Journal &journal)
{
    const std::string file = file_name_of(journal, source), name = is_file_name(source) && is_file_name(file) ? file : std::string();
    const bool        twin = std::any_of(journal.solids.begin(), journal.solids.end(), [&](const Solid &s) { return s.file != source && file_name_of(journal, s.file) == name; });
    if (twin && is_full_path_of_file(remembered))
        return { remembered, is_beside(project_file, remembered) };
    if (!project_file.empty() && !name.empty())
        if (const std::string path = (boost::filesystem::path(project_file).parent_path() / name).string(); is_full_path_of_file(path) && is_beside(project_file, path))
            return { path, true };
    if (is_full_path_of_file(remembered))
        return { remembered, is_beside(project_file, remembered) };
    return {};
}

// Two files can hold the same part, so the name of the file belongs to the key.
static std::string path_key(const Journal &journal, int solid)
{
    const Solid &s = journal.solids[solid];
    return journal.id.empty() || s.versions.empty() ? std::string() : journal.id + "-" + s.versions.front().id + "-" + s.file;
}

// `what`: added to the key. An entry of an older version has no file name, and counts when only one solid can be meant.
static std::string remembered_for(const PathMemory &memory, const Journal &journal, int solid, const std::string &what = {})
{
    const std::string key = path_key(journal, solid);
    if (key.empty())
        return {};
    if (const std::string path = memory.get(key + what); !path.empty())
        return path;
    const std::string &id = journal.solids[solid].versions.front().id;
    return std::count_if(journal.solids.begin(), journal.solids.end(), [&id](const Solid &s) { return !s.versions.empty() && s.versions.front().id == id; }) == 1 ? memory.get(journal.id + "-" + id + what) :
                                                                                                                                                                       std::string();
}

std::string remembered_path(const PathMemory &memory, const Journal &journal, int solid) { return remembered_for(memory, journal, solid); }

void remember_path(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path)
{
    if (is_full_path_of_file(path))
        for (int i : solids)
            if (const std::string key = path_key(journal, i); !key.empty())
                memory.set(key, path);
}

SourcePath find_source_file(const PathMemory &memory, const std::string &project_file, const Journal &journal, const std::string &source, const std::vector<int> &solids)
{
    std::string remembered;
    for (int i : solids)
        if (const std::string path = remembered_for(memory, journal, i); is_full_path_of_file(path))
            remembered = path;
    SourcePath found = find_source_file(project_file, source, remembered, journal);
    found.accepted   = is_accepted(memory, journal, solids, found.path);
    return found;
}

static const std::string Accepted = "-accepted", Named = "-named";

void remember_named(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path)
{
    if (boost::filesystem::path(path).is_absolute())
        for (int i : solids)
            if (const std::string key = path_key(journal, i); !key.empty())
                memory.set(key + Named, path);
}

std::map<std::string, std::string> named_paths(const PathMemory &memory, const Journal &journal)
{
    std::map<std::string, std::string> out;
    for (size_t i = 0; i < journal.solids.size(); ++i)
        if (const std::string named = remembered_for(memory, journal, int(i), Named); !named.empty())
            out.emplace(journal.solids[i].file, named);
    return out;
}

void accept_path(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path)
{
    if (is_full_path_of_file(path))
        for (int i : solids)
            if (const std::string key = path_key(journal, i); !key.empty())
                memory.set(key + Accepted, path);
}

bool is_accepted(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path)
{
    return !path.empty() && !solids.empty() && std::all_of(solids.begin(), solids.end(), [&](int i) { return remembered_for(memory, journal, i, Accepted) == path; });
}

std::map<std::string, std::string> known_paths(const PathMemory &memory, const std::string &project_file, const Journal &journal)
{
    std::map<std::string, std::string> out;
    for (size_t i = 0; i < journal.solids.size(); ++i)
        if (const SourcePath found = find_source_file(memory, project_file, journal, journal.solids[i].file, { int(i) }); !found.path.empty())
            out[journal.solids[i].file] = found.path;
    return out;
}

std::string file_of_part(const std::string &input_file, const std::string &project_file, const std::map<std::string, std::string> &known)
{
    // The order matters: was_opened() first, it does not look at the disk.
    const bool ours = was_opened(input_file) || std::any_of(known.begin(), known.end(), [&input_file](const auto &k) { return k.second == input_file; });
    return ours && is_full_path_of_file(input_file) ? input_file : find_source_file(project_file, source_name(input_file)).path;
}

std::string cannot_reload(const std::string &why) { return "\"Reload from disk\" will not work for these pieces: " + why; }

static bool is_converted(const ModelVolume &volume) { return volume.source.is_converted_from_inches || volume.source.is_converted_from_meters; }

static std::vector<const ModelVolume *> parts_of(const ModelObject &object) { return { object.volumes.begin(), object.volumes.end() }; }

std::string not_recorded(const ModelObject &before, const std::vector<RecordResult> &results) { return not_recorded(parts_of(before), results); }

std::string not_recorded(const std::vector<const ModelVolume *> &from, const std::vector<RecordResult> &results)
{
    const auto any = [&from](auto is) { return std::any_of(from.begin(), from.end(), [&is](const ModelVolume *v) { return is_solid(*v) && is(*v); }); };
    for (const RecordResult &r : results) {
        if (r.can_refresh)
            continue;
        if (r.op < 0 && std::count(r.reasons.begin(), r.reasons.end(), Reason::SourceNotFound) != 0) {
            if (!any([](const ModelVolume &v) { return !v.source.input_file.empty(); }))
                continue;
            if (any(is_converted))
                return cannot_reload("the part was converted from another unit.");
            return "These pieces are not recorded, because the project does not know which file the part comes from. \"Reload from disk\" will ask for that file.";
        }
        if (std::count(r.reasons.begin(), r.reasons.end(), Reason::PieceEdited) != 0)
            return "These pieces are not recorded, because the part was changed after it was cut or split.";
        for (Reason reason : r.reasons)
            if (default_level(reason) == Level::Refuse) {
                Finding f;
                f.reason = reason;
                return cannot_reload(describe(f, {}));
            }
        Finding f;
        f.reason = Reason::SelfCheckFailed;
        return cannot_reload(describe(f, {}));
    }
    return {};
}

// ---- Pieces --------------------------------------------------------------------------------

bool may_be_piece(const Journal &journal, const ModelVolume &volume)
{
    if (!is_solid(volume))
        return false;
    // Its own id, and those that it is a copy of.
    std::vector<std::string> ids;
    for (std::string id = volume.part_guid(); !id.empty() && std::count(ids.begin(), ids.end(), id) == 0; id = original_of(id))
        ids.push_back(id);
    const auto is_known = [&ids](const std::string &id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); };
    for (const Op &op : journal.ops)
        for (const Output &out : op.outputs) {
            if (is_known(out.guid) || std::any_of(out.copies.begin(), out.copies.end(), is_known))
                return true;
            for (const Generation &gen : out.gens)
                if (gen.fp.facets == volume.mesh().its.indices.size())
                    return true;
        }
    return false;
}

PiecesFound find_pieces(const Journal &journal, const std::vector<const ModelVolume *> &volumes)
{
    PiecesFound                      out;
    std::set<int>                    solids;
    std::vector<const ModelVolume *> all;
    std::copy_if(volumes.begin(), volumes.end(), std::back_inserter(all), [&journal](const ModelVolume *v) { return may_be_piece(journal, *v); });
    const std::vector<Match> matches = matches_of(journal, all);
    for (size_t i = 0; i < all.size(); ++i) {
        if (matches[i].op < 0)
            continue;
        out.volumes.push_back(all[i]);
        const int          solid = root_solid(journal, matches[i].op, matches[i].output);
        const std::string &name  = journal.solids[solid].file;
        out.parts[name].push_back(all[i]);
        if (solids.insert(solid).second)
            out.solids[name].push_back(solid);
    }
    return out;
}

bool is_recorded(const Journal &journal, const ModelVolume &volume) { return !find_pieces(journal, { &volume }).volumes.empty(); }

// ---- Pieces without a record ---------------------------------------------------------------

static bool is_from_file(const ModelVolume &volume)
{
    return is_solid(volume) && !volume.source.is_from_builtin_objects && !volume.is_text() && !volume.is_svg() && !volume.source.input_file.empty();
}

bool has_whole_copy(const Journal &journal, const std::vector<const ModelVolume *> &selected, const std::string &path)
{
    namespace fs = boost::filesystem;
    return std::any_of(selected.begin(), selected.end(), [&](const ModelVolume *v) {
        if (!is_from_file(*v) || lacks_file(*v) || is_converted(*v))
            return false;
        std::string file = v->source.input_file;
        if (!is_full_path_of_file(file)) {
            const fs::path beside(v->get_object() ? v->get_object()->input_file : std::string());
            file = (beside.parent_path() / fs::path(file).filename()).string();
        }
        boost::system::error_code ec;
        return is_full_path_of_file(file) && fs::equivalent(file, path, ec) && !ec && !is_recorded(journal, *v);
    });
}

bool lacks_file(const ModelVolume &volume) { return is_from_file(volume) && source_name(volume.source.input_file).empty(); }

void keep_origin(const ModelObject &before, const std::vector<ModelVolume *> &pieces) { keep_origin(parts_of(before), pieces); }

void keep_origin(const std::vector<const ModelVolume *> &from, const std::vector<ModelVolume *> &pieces)
{
    std::vector<const ModelVolume *> parts;
    std::copy_if(from.begin(), from.end(), std::back_inserter(parts), [](const ModelVolume *v) { return is_solid(*v); });
    for (ModelVolume *piece : pieces) {
        if (!is_solid(*piece) || !piece->source.input_file.empty())
            continue;
        // The part that it was made from. When its name does not tell, all of them count.
        std::vector<const ModelVolume *> own;
        for (const ModelVolume *part : parts)
            if (piece->name == part->name || piece->name == part->name + "_A" || piece->name == part->name + "_B")
                own.push_back(part);
        if (own.empty() || parts.size() == 1)
            own = parts;
        if (own.empty() || !std::all_of(own.begin(), own.end(), [](const ModelVolume *v) { return is_from_file(*v) && !is_converted(*v); }))
            continue;
        // Not the name of its own file: a reload would put the whole file in the place of the piece.
        const std::string &file = own.front()->source.input_file, name = source_name(file);
        piece->source.input_file = name.empty() ? file : name + ".3mf";
    }
}

using InferredPieces = std::vector<std::pair<ModelVolume *, const Inferred *>>;

// The cuts of a piece that no other piece has from the other side.
static Cell one_sided(const InferredPieces &pieces, size_t index)
{
    auto other_side = [&](const HalfSpace &h) {
        for (size_t i = 0; i < pieces.size(); ++i)
            if (i != index)
                for (const Reading &r : pieces[i].second->readings)
                    for (const HalfSpace &o : r.planes)
                        if (o.n.dot(h.n) < -0.99999 && std::abs(o.d + h.d) < 0.05) // as in same_planes()
                            return true;
        return false;
    };
    std::optional<Cell> least;
    for (const Reading &r : pieces[index].second->readings) {
        Cell open;
        std::copy_if(r.planes.begin(), r.planes.end(), std::back_inserter(open), [&](const HalfSpace &h) { return !other_side(h); });
        if (!least || open.size() < least->size())
            least = std::move(open);
    }
    return least.value_or(Cell());
}

static std::string name_of(const ModelVolume &volume)
{
    const ModelObject &object = *volume.get_object();
    const bool         alone  = std::count_if(object.volumes.begin(), object.volumes.end(), [](const ModelVolume *v) { return is_solid(*v); }) == 1;
    return alone ? object.name : volume.name;
}

template<class Volumes> static std::string names_of(const Volumes &volumes)
{
    std::string out;
    for (const ModelVolume *volume : volumes)
        out += (out.empty() ? "" : ", ") + name_of(*volume);
    return out;
}

OldPieces adopt_old_pieces(Model &model, Recipe &recipe, const std::vector<const ModelVolume *> &selected, const std::string &path, const indexed_triangle_set &file,
                           const std::map<std::string, std::string> &known, const Options &options, const std::string &link_data)
{
    OldPieces         out;
    const std::string id = content_id(normalized(file));
    out.file             = source_name(path);
    const std::string linked = linked_mesh_file(model, recipe.journal, link_data, selected, file, options), &name = linked.empty() ? out.file : linked;
    const auto refused_link = [&](const std::string &of) {
        for (const ModelVolume *volume : selected)
            if (std::string link = link_that_it_is_not(recipe.journal, volume->part_guid(), of); !link.empty())
                return link;
        return std::string();
    };
    // Another file of the same name gets a number.
    for (int n = 1; ; ++n) {
        out.source       = n == 1 ? name : name + "~" + std::to_string(n);
        const auto at    = known.find(out.source);
        bool       taken = at != known.end(), same = taken && at->second == path;
        // Somebody said that a selected part is none of the link with this file: then not under a name that the link has.
        const std::string not_of = refused_link(out.source);
        for (const Solid &solid : recipe.journal.solids)
            if (solid.file == out.source) {
                taken = true;
                same  = (same || (at == known.end() && solid.versions.back().id == id)) && solid.not_of == not_of;
                if (!same && solid.not_of != not_of)
                    break;
            }
        if (!not_of.empty() && n == 1) {
            taken = true;
            same  = false;
        }
        if (!taken || same)
            break;
    }

    // Copies of a piece have the same mesh.
    std::map<std::string, std::optional<Inferred>> read;
    auto                                           made_from_file = [&](const ModelVolume &volume) -> const Inferred * {
        const auto [it, added] = read.try_emplace(content_id(volume.mesh().its));
        if (added)
            it->second = infer_view(volume.mesh().its, file, options);
        return it->second && it->second->reproduced ? &*it->second : nullptr;
    };
    auto is_selected = [&selected](const ModelVolume *volume) { return std::find(selected.begin(), selected.end(), volume) != selected.end(); };
    const Origins origins = origins_of(model, recipe.journal);
    auto is_old      = [&origins](const ModelVolume &volume) {
        const auto is_it = [&volume](const Live &l) { return l.v == &volume; };
        return lacks_file(volume) && std::none_of(origins.live.begin(), origins.live.end(), is_it) && std::none_of(origins.changed.begin(), origins.changed.end(), is_it);
    };

    auto same_cut    = [](const ModelVolume &volume, const auto &others) {
        const ModelObject &object = *volume.get_object();
        return object.is_cut() && std::any_of(others.begin(), others.end(), [&object](const ModelVolume *v) { return v->get_object()->is_cut() && v->get_object()->cut_id.has_same_id(object.cut_id); });
    };

    // The parts of a split are told from each other all at once. A cut may have turned a piece, so there that proves nothing.
    Recipe                     next = recipe;
    std::vector<ModelVolume *> uncut;
    for (ModelObject *object : model.objects)
        for (ModelVolume *volume : object->volumes)
            if (!object->is_cut() && is_old(*volume))
                uncut.push_back(volume);
    SplitParts split = adopt_split(next, uncut, file, out.source, options);
    out.found        = split.found;
    out.marked       = split.marked;
    out.equal.assign(split.unsure.begin(), split.unsure.end());
    auto is_in = [](const auto &list, const ModelVolume *volume) { return std::find(list.begin(), list.end(), volume) != list.end(); };

    InferredPieces                   pieces;
    std::vector<const ModelVolume *> unknown; // old, but not worked out
    bool                             any = std::any_of(split.found.begin(), split.found.end(), is_selected);
    for (int round = 0; round < 2 && (round == 0 || any); ++round) // the selected ones first: without them there is nothing to do
        for (ModelObject *object : model.objects)
            for (ModelVolume *volume : object->volumes)
                if (is_selected(volume) == (round == 0) && is_old(*volume) && !is_in(split.found, volume) && !is_in(split.unsure, volume)) {
                    if (const Inferred *inferred = made_from_file(*volume); inferred && inferred->equal_bodies > 0)
                        out.equal.push_back(volume);
                    else if (inferred) {
                        pieces.emplace_back(volume, inferred);
                        any = true;
                    } else if (round == 0)
                        out.missing.push_back(volume);
                    else
                        unknown.push_back(volume);
                }
    for (const auto &[volume, inferred] : pieces) {
        const bool had = !volume->part_guid().empty();
        if (adopt_piece(next, *volume, *inferred, out.source).can_refresh)
            out.found.push_back(volume);
        else if (is_selected(volume))
            out.missing.push_back(volume);
        if (!had && !volume->part_guid().empty())
            out.marked.push_back(volume);
    }
    out.full = std::any_of(out.found.begin(), out.found.end(), is_selected) && !has_room(next.journal);
    if (std::any_of(out.found.begin(), out.found.end(), is_selected) && !out.full) {
        const std::string not_of = refused_link(out.source);
        for (size_t i = recipe.journal.solids.size(); i < next.journal.solids.size(); ++i)
            if (next.journal.solids[i].file == out.source)
                next.journal.solids[i].not_of = not_of;
        recipe = std::move(next);
        // The pieces of a part belong together, so the user has to know which ones will not follow.
        for (const ModelVolume *volume : unknown)
            if (same_cut(*volume, selected) || same_cut(*volume, out.found) || is_piece_name(volume->get_object()->name, out.file) || is_piece_name(volume->name, out.file))
                out.missing.push_back(volume);
        for (size_t i = 0; i < pieces.size(); ++i)
            for (const HalfSpace &h : one_sided(pieces, i))
                out.doubt += "- " + name_of(*pieces[i].first) + ": " + describe(Reading { { h }, 1, 0., 1., {} }) + "\n";
        if (!out.doubt.empty()) {
            const bool  one   = out.missing.size() == 1, gone = out.missing.empty();
            const char *other = "the file has changed since the cut. Then choose No: nothing is changed, and you can pick the file as it was when this part was cut.";
            out.doubt         = out.file + " only fits with a cut whose other side was not found in this project:\n" + out.doubt + "\n" +
                        (gone ? "If you deleted the other side, this is right. If you did not, " :
                                (one ? "This piece could not be worked out, so it may be the other side: " : "These pieces could not be worked out, so one of them may be the other side: ") + names_of(out.missing) +
                                    ". If it is, or if you deleted the other side, this is right. If not, ") + other;
            out.question      = gone ? "Did you delete the other side?" : "Is this the file as it was when the part was cut?";
        }
    } else {
        take_back(out);
        out.found.clear();
        out.marked.clear();
    }
    return out;
}

void take_back(const OldPieces &old)
{
    for (ModelVolume *volume : old.marked)
        volume->set_part_guid("");
}

std::string describe(const OldPieces &old)
{
    if (old.full)
        return "The parts could not be reloaded.\n\n" + describe(Finding { Reason::RecordFull }, {});
    const std::string equal = old.equal.empty() ? "" : names_of(old.equal) + (old.equal.size() == 1 ? " is" : " are") + " equal to several parts of " + old.file + ", and nothing tells which. So " + (old.equal.size() == 1 ? "it was" : "they were") +
                                                          " left as before. To use a new version of the file, import it and cut or split it again.";
    if (old.found.empty() && old.missing.empty())
        return equal.empty() ? "The project could not find out how these parts were made, so nothing was changed." : equal;
    if (old.found.empty())
        // The file can be the right one, too: of a plain box cut in half nobody can tell where the half was.
        return "How " + names_of(old.missing) + (old.missing.size() == 1 ? " was" : " were") + " made cannot be worked out from " + old.file + ", most likely because the file no longer has the shape that was cut, so nothing was changed.";
    return "Found in " + old.file + ": " + names_of(old.found) + ". The project now knows how they were made, so \"Reload from disk\" updates them when the file has changed." +
           (old.missing.empty() ? "" : " Not found in it: " + names_of(old.missing) + ".") + (equal.empty() ? "" : " " + equal);
}

// ---- What to tell the user -----------------------------------------------------------------

static std::string about(const Finding &f, const RefreshPlan &plan, const Recipe &recipe)
{
    std::string who = f.part_name.empty() ? f.object_name : f.part_name;
    if (who.empty() && f.solid >= 0)
        who = file_name_of(recipe.journal, recipe.journal.solids[f.solid].file);
    return (who.empty() ? "" : who + ": ") + describe(f, plan);
}

static std::string size_of(const Fingerprint &before, const indexed_triangle_set &now, double volume_now)
{
    const Vec3d a = before.bb_max - before.bb_min, b = used_bounding_box(now).size();
    char        line[200];
    std::snprintf(line, sizeof(line), "%.1f x %.1f x %.1f mm, %.2f cm3 before; %.1f x %.1f x %.1f mm, %.2f cm3 now", a.x(), a.y(), a.z(), std::abs(before.volume) / 1000., b.x(), b.y(), b.z(), volume_now / 1000.);
    return line;
}

// At most `most` lines, then how many more there are.
static std::string list(const std::vector<std::string> &lines, size_t most)
{
    std::string out;
    for (size_t i = 0; i < std::min(most, lines.size()); ++i)
        out += "- " + lines[i] + "\n";
    if (lines.size() > most)
        out += "- and " + std::to_string(lines.size() - most) + " more\n";
    return out;
}

// All findings of one level, each thing once.
static std::vector<std::string> findings_of(const RefreshPlan &plan, const Recipe &recipe, Level level, std::optional<Reason> without = {})
{
    std::vector<std::string> lines;
    std::set<std::string>    known;
    for (const Finding &f : plan.findings) {
        if (f.level != level || (level == Level::Silent && f.reason != Reason::Unchanged) || (without && f.reason == *without))
            continue;
        if (std::string line = about(f, plan, recipe); known.insert(line).second)
            lines.push_back(std::move(line));
    }
    return lines;
}

std::vector<std::string> lines_of(const RefreshPlan &plan, const Recipe &recipe, Level level) { return findings_of(plan, recipe, level); }

static std::string pieces_of(const RefreshPlan &plan)
{
    std::vector<std::string> lines;
    for (const PiecePlan &p : plan.pieces)
        lines.push_back((p.part_name.empty() ? p.object_name : p.part_name) + ": " + size_of(p.current, p.mesh, p.signals.volume_new));
    std::string kept, removed;
    for (const ConnectorPlan &c : plan.connectors) {
        std::string &names = c.dropped ? removed : kept;
        names += (names.empty() ? "" : ", ") + c.name;
    }
    return std::string(plan.connectors.empty() ? "\nPieces:\n" : "\nPieces, without their connectors:\n") + list(lines, 8) +
           (kept.empty() ? "" : "Connectors kept: " + kept + "\n") + (removed.empty() ? "" : "Connectors removed: " + removed + "\n");
}

static std::string from_elsewhere(const Journal &journal, const UsedFiles &files)
{
    std::vector<std::string> lines;
    for (const auto &[name, file] : files)
        if (!file.beside && !file.accepted)
            lines.push_back(file_name_of(journal, name) + " is not in the folder of this project. This file is used: " + file.path);
    return list(lines, 8);
}

static std::string about_replaced(const RefreshPlan &plan)
{
    return plan.replaced.empty() ? "" : "\n\nIf it is the same part after a large change, it gets the new shape. If they are different parts, change nothing here, delete the old one, and do this again.";
}

bool asks_for_place(const RefreshPlan &plan)
{
    return plan.level == Level::Ask && plan.has(Reason::OlderPlace) && std::none_of(plan.findings.begin(), plan.findings.end(), [](const Finding &f) { return f.level == Level::Ask && f.reason != Reason::OlderPlace; });
}

// Names of the parts that stand as in an older version, of their objects, and of the files.
struct OlderParts { std::set<std::string> parts, objects, files; bool unplaced { true }; }; // `unplaced`: all of them
static OlderParts older_parts(const RefreshPlan &plan, const Recipe *recipe)
{
    OlderParts out;
    for (const Finding &f : plan.findings)
        if (f.reason == Reason::OlderPlace) {
            out.parts.insert(f.part_name.empty() ? f.object_name : f.part_name);
            out.objects.insert(f.object_name);
            out.unplaced &= f.unplaced;
            if (recipe && f.solid >= 0)
                out.files.insert(file_name_of(recipe->journal, recipe->journal.solids[f.solid].file));
        }
    return out;
}
static std::string arranged(const OlderParts &older) { return "The parts of " + boost::algorithm::join(older.objects, ", ") + " are arranged as in an older version" + (older.files.empty() ? "" : " of " + boost::algorithm::join(older.files, ", ")) + "."; }

// The names of the parts, each once, and the files that they look like pieces of.
struct ShapeNames { std::set<std::string> parts, files; bool one; };
static ShapeNames shape_names(const RefreshPlan &plan, const Recipe &recipe)
{
    ShapeNames out;
    for (const ShapeOnly &s : plan.by_shape) {
        out.parts.insert(s.name);
        out.files.insert(file_name_of(recipe.journal, recipe.journal.solids[s.solid].file));
    }
    out.one = out.parts.size() == 1 && plan.by_shape.size() == 1;
    return out;
}
std::string shape_question(const RefreshPlan &plan, const Recipe &recipe)
{
    const ShapeNames  n    = shape_names(plan, recipe);
    const std::string file = boost::algorithm::join(n.files, ", "), parts = boost::algorithm::join(n.parts, ", ");
    return n.one ? parts + " has the shape of a piece of " + file + ", but the project does not know it as one. Is it a piece of it? Yes gives it the new shape." :
                   parts + " have the shape of pieces of " + file + ", but the project does not know them as such. Are they pieces of it? Yes gives them the new shape.";
}
std::string shape_no(const RefreshPlan &plan, const Recipe &recipe, bool others)
{
    const ShapeNames  n    = shape_names(plan, recipe);
    const std::string file = boost::algorithm::join(n.files, ", ");
    return (n.one ? "It stays as it is and no longer belongs to " + file + ". You will not be asked about it again." : "They stay as they are and no longer belong to " + file + ". You will not be asked about them again.") +
           (others ? " Other parts of " + file + " are updated. If these are the other half of a cut, the halves may no longer fit." : "");
}
std::string shape_left(const RefreshPlan &plan, const Recipe &recipe, bool others)
{
    const ShapeNames  n    = shape_names(plan, recipe);
    return boost::algorithm::join(n.parts, ", ") + ": left as " + (n.one ? "it is." : "they are.") +
           (others ? " Other parts of " + boost::algorithm::join(n.files, ", ") + " were updated, so " + (n.one ? "this" : "these") + " may no longer fit them." : "");
}

std::string may_be_moved(const RefreshPlan &plan)
{
    const OlderParts older = older_parts(plan, nullptr);
    return (older.unplaced ? "The project does not know which version the place of " + boost::algorithm::join(older.parts, ", ") + " is from." : arranged(older)) + " " + boost::algorithm::join(older.parts, ", ") + " can be moved to " + (older.parts.size() == 1 ? "its place" : "their places") + " in the newest version, or stay.";
}
std::string left_where_it_is(const RefreshPlan &plan, const Recipe &recipe)
{
    const OlderParts older = older_parts(plan, &recipe);
    return boost::algorithm::join(older.parts, ", ") + (older.parts.size() == 1 ? " was left where it is. " : " were left where they are. ") +
           (older.unplaced ? "The project does not know which version " + std::string(older.parts.size() == 1 ? "its place is" : "their places are") + " from." : arranged(older));
}

// What stays as it is: parts that were left, and copies with a cut that cannot be repeated. One line for each.
static std::vector<std::string> all_left(const RefreshPlan &plan, const Recipe &recipe)
{
    std::vector<std::string> out = left_lines(plan, recipe);
    for (const Finding &f : plan.findings)
        if (is_staying_copy(f))
            if (const std::string line = about(f, plan, recipe); std::find(out.begin(), out.end(), line) == out.end())
                out.push_back(line);
    return out;
}

Question question(const RefreshPlan &plan, const Recipe &recipe, const UsedFiles &files)
{
    Question          out;
    const std::string elsewhere = from_elsewhere(recipe.journal, files), lines = elsewhere + list(findings_of(plan, recipe, plan.level), 8);
    const bool        where = std::any_of(plan.findings.begin(), plan.findings.end(), [](const Finding &f) { return f.reason == Reason::PartMoved && f.level == Level::Ask; });
    out.text = lines;
    if (plan.has(Reason::NothingToRefresh) && std::any_of(plan.left.begin(), plan.left.end(), [](const LeftPart &l) { return l.changed; }))
        return { Ask::Refuse, boost::algorithm::join(left_lines(plan, recipe), "\n") };
    if (plan.level == Level::Refuse) {
        const bool insist = std::all_of(plan.findings.begin(), plan.findings.end(), [](const Finding &f) { return f.level != Level::Refuse || can_override(f.reason); });
        // Until the user answers, the plan is the one that stays. What cannot be done then may be possible along with the part.
        out.ask = plan.has(Reason::NothingToRefresh) ? Ask::Nothing : insist ? Ask::Override : where ? Ask::Choose : Ask::Refuse;
    } else if (!plan.by_shape.empty()) {
        // Before all others, which are about pieces of the file.
        out.ask      = Ask::Shape;
        out.text     = elsewhere;
        out.question = shape_question(plan, recipe);
    } else if (!reading_choice(plan, recipe).readings.empty()) {
        // First of all: how far a plane is from an edge, or what moved, depends on the reading.
        out.ask = Ask::Reading;
    } else if (asks_for_place(plan)) {
        const OlderParts older = older_parts(plan, &recipe);
        const std::string more = elsewhere + list(findings_of(plan, recipe, Level::Warn), 5);
        out.ask      = Ask::Arrange;
        out.text     = (older.unplaced ? "The project does not know which version of " + boost::algorithm::join(older.files, ", ") + " the place of " + boost::algorithm::join(older.parts, ", ") + " is from. It may be an older one." : arranged(older)) +
                       (more.empty() ? "" : "\n\n" + more);
        out.question = "Move " + boost::algorithm::join(older.parts, ", ") + " to " + (older.parts.size() == 1 ? "its place" : "their places") + " in the newest version?";
    } else if (plan.level == Level::Ask) {
        const bool same  = std::all_of(plan.findings.begin(), plan.findings.end(), [](const Finding &f) { return f.reason == Reason::BodyReplaced || f.level != Level::Ask; });
        out.ask          = where ? Ask::Choose : same ? Ask::Replace : Ask::Override;
        out.text += list(findings_of(plan, recipe, Level::Warn), 5) + pieces_of(plan);
        out.text += about_replaced(plan);
    }
    else if (const auto old = [](const StayingPiece &s) { return s.old; }; plan.pieces.empty() && !plan.staying.empty() && !plan.has(Reason::BodyGone) &&
             (plan.has(Reason::Unchanged) || std::all_of(plan.findings.begin(), plan.findings.end(), [](const Finding &f) { return f.level < Level::Warn || is_staying_copy(f); }))) {
        // With an old copy the file is another one for it, and for a copy that was never cut, which this plan is not about.
        out.ask  = std::any_of(plan.staying.begin(), plan.staying.end(), old) ? Ask::Stays : Ask::Unchanged;
        out.text = boost::algorithm::join(all_left(plan, recipe), "\n");
    } else if (plan.pieces.empty()) {
        // Nothing can be done, but not without saying why: the body of the last piece can be gone from the file.
        const bool why = plan.level == Level::Warn && !lines.empty() && (plan.has(Reason::BodyGone) || !plan.has(Reason::Unchanged));
        out.ask        = why ? Ask::Refuse : plan.has(Reason::Unchanged) ? Ask::Unchanged : Ask::Nothing;
        if (out.ask == Ask::Unchanged) // there is a message of its own for this, and only the parts that were left are news
            out.text = boost::algorithm::join(all_left(plan, recipe), "\n");
    }
    else if (plan.level == Level::Silent && elsewhere.empty())
        out = { Ask::Apply, "" };
    else
        out = { Ask::Confirm, lines + pieces_of(plan) };
    return out;
}

ReadingChoice reading_choice(const RefreshPlan &plan, const Recipe &recipe)
{
    for (const Finding &f : plan.findings) {
        if (f.reason != Reason::InferredAmbiguous || f.level == Level::Silent) // silent: a reload was confirmed with it
            continue;
        ReadingChoice                          out;
        std::vector<std::pair<size_t, size_t>> order; // place among the readings of the piece, index in the plan
        bool                                   all = true;
        for (size_t i = 0; i < plan.readings.size(); ++i)
            for (const auto &[op, index] : plan.readings[i].places)
                if (op == f.op) {
                    order.emplace_back(index, i);
                    all = all && plan.readings[i].reading.M;
                    break;
                }
        if (!all || order.size() < 2)
            continue;
        std::sort(order.begin(), order.end());
        for (const auto &[index, i] : order)
            out.readings.emplace_back(i, describe(plan.readings[i].reading));
        out.likely = f.level < Level::Ask;
        out.about  = f.solid < 0 ? std::string() : file_name_of(recipe.journal, recipe.journal.solids[f.solid].file) + ": ";
        out.about += "The cut was not recorded, and the pieces fit the file in " + std::to_string(out.readings.size()) + " ways.";
        return out;
    }
    return {};
}

Choice choice(const RefreshPlan &keep, const RefreshPlan &follow, const Recipe &recipe, const UsedFiles &files)
{
    Choice out;
    out.moved = from_elsewhere(recipe.journal, files);
    for (const Finding &f : keep.findings)
        if (f.reason == Reason::PartMoved)
            out.moved += about(f, keep, recipe) + "\n";
    // Everything but the move, worst first: one of them may even be impossible.
    auto text = [&recipe](const RefreshPlan &plan) {
        std::vector<std::string> lines = findings_of(plan, recipe, Level::Refuse, Reason::PartMoved);
        for (std::string &line : lines)
            line = "Not possible: " + line;
        for (Level level : { Level::Ask, Level::Warn })
            for (std::string &line : findings_of(plan, recipe, level, Reason::PartMoved))
                lines.push_back(std::move(line));
        return list(lines, 5) + pieces_of(plan) + about_replaced(plan);
    };
    out.keep   = text(keep);
    out.follow = text(follow);
    auto impossible = [](const RefreshPlan &plan) { return std::any_of(plan.findings.begin(), plan.findings.end(), [](const Finding &f) { return f.level == Level::Refuse && !can_override(f.reason); }); };
    out.possible    = !impossible(keep) || !impossible(follow);
    return out;
}

Options overridden(Options options, const RefreshPlan &plan, Level highest)
{
    for (const Finding &f : plan.findings)
        if (f.level >= Level::Ask && f.level <= highest && f.reason != Reason::PartMoved && f.reason != Reason::FoundByShape && can_override(f.reason))
            options.levels[f.reason] = Level::Warn;
    return options;
}

std::string paint_may_be_missing(const std::vector<std::string> &parts)
{
    std::vector<std::string> names = parts;
    std::replace(names.begin(), names.end(), std::string(), std::string("a part"));
    return names.empty() ? std::string() : "Paint may be missing on " + boost::algorithm::join(names, ", ") + ", as the part seems to have moved in its CAD file. Please check it.";
}
std::vector<std::string> painted_and_moved(const RefreshPlan &plan)
{
    std::vector<std::string> out;
    for (const PiecePlan &p : plan.pieces) {
        const std::string &name = p.part_name.empty() ? p.object_name : p.part_name;
        if (p.paint_moved && std::find(out.begin(), out.end(), name) == out.end())
            out.push_back(name);
    }
    return out;
}

std::vector<std::string> left_lines(const RefreshPlan &plan, const Recipe &recipe)
{
    std::vector<std::string> out;
    for (const LeftPart &l : plan.left) {
        const std::string file = file_name_of(recipe.journal, recipe.journal.solids[l.solid].file);
        const std::string line = l.name + (l.dropped ? " is from a version that the project no longer has a record of, and stays as it is." : l.changed ? " is a changed copy of a piece of " + file + " and stays as it is." : " has the shape of a piece of " + file + ", but the project does not know it as one. It stays as it is.");
        if (std::find(out.begin(), out.end(), line) == out.end())
            out.push_back(line);
    }
    return out;
}

std::string report(const RefreshPlan &plan, const Recipe &recipe, const UsedFiles &used, bool left)
{
    std::set<std::string> files;
    for (const SolidPlan &s : plan.solids)
        files.insert(file_name_of(recipe.journal, recipe.journal.solids[s.solid].file));
    std::string out;
    for (const std::string &file : files)
        out += (out.empty() ? "Reloaded " : ", ") + file;
    const size_t n = plan.pieces.size();
    out += ": " + std::to_string(n) + (n == 1 ? " piece updated." : " pieces updated.");
    std::string added, removed;
    for (const NewBody &b : plan.new_bodies)
        if (!b.next_to.empty())
            added += (added.empty() ? " New parts: " : ", ") + b.name;
    out += added.empty() ? "" : added + ".";
    for (const ConnectorPlan &c : plan.connectors)
        if (c.dropped)
            removed += (removed.empty() ? " Connectors removed: " : ", ") + c.name;
    out += removed.empty() ? "" : removed + ".";
    for (const Finding &f : plan.findings)
        // What nobody was asked about, although it is not small.
        if (f.reason == Reason::PartGrew || (f.reason == Reason::SurfaceChanged && f.level == Level::Silent))
            out += " " + about(f, plan, recipe);
    std::string repaired;
    for (const Finding &f : plan.findings)
        if (f.reason == Reason::StockCutBroken && std::none_of(plan.findings.begin(), plan.findings.end(), [&f](const Finding &g) { return g.reason == Reason::PieceNotClosed && g.op == f.op && g.output == f.output; }))
            repaired += (repaired.empty() ? " Repaired, as the cut had left it damaged: " : ", ") + (f.part_name.empty() ? f.object_name : f.part_name);
    out += repaired.empty() ? "" : repaired + ".";
    if (left) {
        for (const std::string &line : all_left(plan, recipe))
            out += " " + line;
        if (const std::string paint = paint_may_be_missing(painted_and_moved(plan)); !paint.empty())
            out += " " + paint;
    }
    // At the end, so that nothing follows a path.
    std::string paths;
    for (const auto &[name, file] : used)
        if (!file.beside && !file.path.empty())
            paths += (paths.empty() ? " File: " : ", ") + file.path;
    return out + paths;
}

}} // namespace Slic3r::Recut
