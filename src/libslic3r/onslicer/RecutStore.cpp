#include "RecutStore.hpp"
#include "Json.hpp"
#include "RecutDetail.hpp"
#include "RecutLinks.hpp"
#include "RecutReload.hpp"
#include "RecutRemember.hpp"

#include "libslic3r/Model.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <set>
#include <vector>

namespace Slic3r { namespace Recut {

using json   = nlohmann::json;
namespace fs = boost::filesystem;

// ---- Files ---------------------------------------------------------------------------------

static fs::path in_project(Model &model, const std::string &name) { return fs::path(model.get_auxiliary_file_temp_path()) / name; }

std::optional<std::string> read_whole(std::istream &from, uintmax_t size)
{
    std::string out(size_t(size), '\0');
    from.read(out.data(), std::streamsize(size));
    if (uintmax_t(from.gcount()) != size || from.peek() != std::istream::traits_type::eof())
        return {};
    return out;
}

std::shared_ptr<const std::string> read_bytes(const std::string &path)
{
    boost::system::error_code  ec;
    const uintmax_t            size = fs::file_size(path, ec);
    boost::nowide::ifstream    file(path, std::ios::binary);
    std::optional<std::string> bytes = ec || !file ? std::nullopt : read_whole(file, size);
    return bytes ? std::make_shared<const std::string>(std::move(*bytes)) : nullptr;
}

bool write_bytes(const std::string &to, const std::string &bytes)
{
    count_write();
    const fs::path            path = to, part = to + ".part";
    boost::system::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    {
        boost::nowide::ofstream file(part.string(), std::ios::binary | std::ios::trunc);
        file.write(bytes.data(), std::streamsize(bytes.size()));
        file.close();
        if (!file) {
            fs::remove(part, ec);
            return false;
        }
    }
    fs::rename(part, path, ec);
    const bool ok = !ec;
    if (!ok)
        fs::remove(part, ec);
    return ok;
}

// Tells whether a file was written again. boost has whole seconds only.
struct Stamp
{
    uintmax_t                       size { 0 };
    std::filesystem::file_time_type time;
    bool operator==(const Stamp &other) const { return size == other.size && time == other.time; }
};
static bool is_there(const fs::path &path)
{
    count_asked();
    boost::system::error_code ec;
    return fs::status(path, ec).type() != fs::file_not_found;
}
static std::optional<Stamp> stamp_of(const fs::path &path)
{
    count_asked();
    std::error_code             ec;
    const std::filesystem::path p(path.native());
    Stamp                       out;
    out.size = std::filesystem::file_size(p, ec);
    if (ec)
        return {};
    out.time = std::filesystem::last_write_time(p, ec);
    return ec ? std::nullopt : std::optional<Stamp>(out);
}

// ---- Names ---------------------------------------------------------------------------------

static std::string solid_file(const std::string &id) { return std::string(SidecarFolder) + "/src-" + id + ".stl"; }

bool is_file_name(const std::string &name) { return name.find_first_of("/\\") == std::string::npos && name != "." && name != ".."; }

std::string stored_mesh(const std::string &src_entry)
{
    static const std::string In = std::string("Auxiliaries/") + LinkSources + "/";
    const std::string        name = src_entry.compare(0, In.size(), In) == 0 ? src_entry.substr(In.size()) : std::string();
    // On Windows a colon makes it a path on another drive.
    return name.empty() || !is_file_name(name) || name.find(':') != std::string::npos ? std::string() : std::string(LinkSources) + "/" + name;
}

// The mesh files that link.json names, by path below Auxiliaries. Nothing when it cannot be understood.
static std::optional<std::set<std::string>> named_by(const std::optional<std::string> &links)
{
    if (!links)
        return std::set<std::string>();
    const json data = parse_json(*links);
    if (!data.is_object() || !data.contains("schema") || data["schema"] != LinkSchema || (data.contains("links") && (!data["links"].is_array() || data["links"].size() > MaxLinks)))
        return {};
    std::set<std::string> out;
    if (data.contains("links"))
        for (const json &link : data["links"]) {
            if (!link.is_object() || !link.contains("applied") || !link["applied"].is_object())
                continue;
            const json applied = link["applied"];
            if (!applied.contains("src_entry") || !applied["src_entry"].is_string())
                continue;
            if (std::string name = stored_mesh(applied["src_entry"].get<std::string>()); !name.empty())
                out.insert(std::move(name));
        }
    return out;
}

static std::vector<std::string> files_in(Model &model, const std::string &folder)
{
    boost::system::error_code ec;
    std::vector<std::string>  out;
    for (fs::directory_iterator it(in_project(model, folder), ec), end; !ec && it != end; it.increment(ec))
        if (boost::system::error_code no; fs::is_regular_file(it->path(), no))
            out.push_back(it->path().filename().string());
    return out;
}

// The names of all that is in the folder of the recorded meshes, in lower case: a disk may not tell the case apart. Nothing when
// the folder cannot be read.
static std::optional<std::set<std::string>> recorded_there(Model &model)
{
    boost::system::error_code ec;
    std::set<std::string>     out;
    fs::directory_iterator    it(in_project(model, SidecarFolder), ec);
    if (ec == boost::system::errc::no_such_file_or_directory)
        return out;
    for (const fs::directory_iterator end; !ec && it != end; it.increment(ec))
        out.insert(boost::algorithm::to_lower_copy(it->path().filename().string()));
    return ec ? std::nullopt : std::optional<std::set<std::string>>(std::move(out));
}

static std::optional<std::string> record_of(const Model &model)
{
    if (model.model_info)
        if (const auto it = model.model_info->metadata_items.find(MetadataKey); it != model.model_info->metadata_items.end())
            return it->second;
    return {};
}

// ---- Undo ----------------------------------------------------------------------------------

std::shared_ptr<const ProjectState> project_state(Model &model)
{
    // Snapshots are frequent and changes are rare. Main thread only, like the undo stack.
    static std::weak_ptr<const ProjectState>          last;
    static std::string                                last_folder;
    static std::map<std::string, std::optional<Stamp>> last_stamps;

    bool                       links_known = true;
    std::optional<std::string> record      = record_of(model), links = read_link_file(model, &links_known);
    const std::vector<std::string> stored = files_in(model, LinkSources); // also those of parts without a link
    if (!record && !links && stored.empty())
        return {};
    const std::string                         folder = model.get_auxiliary_file_temp_path();
    const std::shared_ptr<const ProjectState> before = last_folder == folder ? last.lock() : nullptr;
    std::map<std::string, std::optional<Stamp>> stamps;
    const bool                                same_text = before && before->record == record && before->links == links && before->links_known == links_known;
    if (same_text)
        for (const auto &[name, stamp] : last_stamps)
            stamps[name];
    else {
        if (record)
            if (const std::optional<Journal> journal = from_json(*record))
                for (const Solid &solid : journal->solids)
                    for (const SolidVersion &version : solid.versions)
                        stamps[solid_file(version.id)];
        for (const std::string &name : named_by(links).value_or(std::set<std::string>()))
            stamps[name];
    }
    for (const std::string &name : stored)
        stamps[std::string(LinkSources) + "/" + name];
    // The record names each version that a part ever had, and most of these files are gone.
    static const std::string                   In    = std::string(SidecarFolder) + "/";
    const std::optional<std::set<std::string>> there = recorded_there(model);
    const auto                                 is_gone = [&](const std::string &name) {
        return there && boost::algorithm::starts_with(name, In) && there->count(name.substr(In.size())) == 0;
    };
    for (auto &[name, stamp] : stamps)
        stamp = is_gone(name) ? std::nullopt : stamp_of(in_project(model, name));
    if (same_text && stamps == last_stamps && before->unread.empty())
        return before;

    auto out    = std::make_shared<ProjectState>();
    out->record = std::move(record);
    out->links  = std::move(links);
    out->links_known = links_known;
    for (const auto &[name, stamp] : stamps) {
        if (!stamp) {
            if (!is_gone(name) && is_there(in_project(model, name)))
                out->unread.insert(name);
            continue;
        }
        std::shared_ptr<const std::string> bytes;
        if (const auto old = last_stamps.find(name); before && before->files.count(name) != 0 && old != last_stamps.end() && old->second == stamp)
            bytes = before->files.at(name);
        else
            bytes = read_bytes(in_project(model, name).string());
        if (bytes)
            out->files[name] = std::move(bytes);
        else
            out->unread.insert(name);
    }
    if (!out->unread.empty())
        BOOST_LOG_TRIVIAL(warning) << "onslicer: " << out->unread.size() << " mesh files of the project cannot be read, so undo leaves them alone";
    last        = out;
    last_folder = folder;
    last_stamps = std::move(stamps);
    return out;
}

// `below`: only the files whose name starts with it.
static bool restore_files(Model &model, const ProjectState &to, const std::string &below)
{
    bool ok = true;
    for (const auto &[name, bytes] : to.files) {
        if (!boost::algorithm::starts_with(name, below))
            continue;
        const fs::path                           path = in_project(model, name);
        const std::shared_ptr<const std::string> now  = read_bytes(path.string());
        if (!now || *now != *bytes)
            ok = write_bytes(path.string(), *bytes) && ok;
    }
    for (const std::string &name : named_by(to.links).value_or(std::set<std::string>()))
        if (to.files.count(name) == 0 && to.unread.count(name) == 0 && boost::algorithm::starts_with(name, below)) {
            // It was not there at that time. The file of another version must not pass for it.
            boost::system::error_code ec;
            fs::remove(in_project(model, name), ec);
            if (ec)
                ok = false;
        }
    return ok;
}

bool restore_kept_meshes(Model &model, const ProjectState *state) { return !state || (state->known && restore_files(model, *state, std::string(LinkSources) + "/")); }

bool restore_project_state(Model &model, const ProjectState *state)
{
    static const ProjectState None;
    const ProjectState &      to = state ? *state : None;
    if (!to.known)
        return false;
    // First the meshes, so that nothing names one that is not there.
    bool ok = restore_files(model, to, "");
    ok      = ok && to.links_known && to.unread.empty();
    if (to.record) {
        if (!model.model_info)
            model.model_info = std::make_shared<ModelInfo>();
        model.model_info->metadata_items[MetadataKey] = *to.record;
    } else if (model.model_info)
        model.model_info->metadata_items.erase(MetadataKey);
    if (!to.links_known)
        return false;
    // As for every writer: what cannot be read is not replaced.
    bool                             readable = false;
    const std::optional<std::string> links    = read_link_file(model, &readable);
    if (!readable)
        return false;
    if (links != to.links)
        ok = write_link_file(model, to.links) && ok;
    return ok;
}

// ---- Saving --------------------------------------------------------------------------------

template<class Keep> static size_t remove_others(Model &model, const std::string &folder, Keep keep)
{
    size_t removed = 0;
    for (const std::string &name : files_in(model, folder))
        if (boost::system::error_code ec; !keep(name))
            removed += fs::remove(in_project(model, folder + "/" + name), ec) ? 1 : 0;
    return removed;
}

static bool is_same_volume(const ModelVolume &a, const ModelVolume &b)
{
    // Undo can give back another copy of the same mesh.
    const auto same_mesh = [&] { return a.mesh_ptr() == b.mesh_ptr() || (a.mesh().its.vertices == b.mesh().its.vertices && a.mesh().its.indices == b.mesh().its.indices); };
    // Print takes over the settings and the paint of these only.
    const bool has_settings = a.is_model_part() || a.is_modifier();
    return a.type() == b.type() && a.get_matrix().isApprox(b.get_matrix(), 1e-9) &&
           (!has_settings || (a.config == b.config && a.supported_facets.equals(b.supported_facets) && a.seam_facets.equals(b.seam_facets) &&
                              a.mmu_segmentation_facets.equals(b.mmu_segmentation_facets) && a.fuzzy_skin_facets.equals(b.fuzzy_skin_facets))) && same_mesh();
}
static bool is_same_object(const ModelObject &a, const ModelObject &b)
{
    return a.config == b.config && a.layer_config_ranges == b.layer_config_ranges && a.layer_height_profile.get() == b.layer_height_profile.get() && a.brim_points == b.brim_points &&
           std::equal(a.volumes.begin(), a.volumes.end(), b.volumes.begin(), b.volumes.end(), [](const ModelVolume *v, const ModelVolume *w) { return is_same_volume(*v, *w); });
}

bool is_as_sliced(const Model &sliced, const std::set<ObjectID> &printed, const Model &now, const std::set<std::pair<int, int>> &on_plate, const Vec2d &stride)
{
    if (sliced.objects.empty())
        return true;
    std::set<ObjectID>   objects, copies;
    // What was on this plate and still is, but whole plates further, went with the plate.
    std::optional<Vec3d> went;
    auto                 is_same_place = [&](const ModelInstance &was, const ModelInstance &is) {
        Transform3d back = is.get_matrix();
        Vec3d       by   = back.translation() - was.get_matrix().translation();
        for (int axis = 0; axis < 3; ++axis) {
            const double whole = axis < 2 && stride[axis] > 0. ? std::round(by[axis] / stride[axis]) * stride[axis] : 0.;
            by[axis]           = whole;
        }
        if (went && !close_abs(*went, by, 1e-6))
            return false;
        went = by;
        back.translation() -= by;
        // Less than the G-code can say. The program rounds when it moves a plate.
        return back.linear().isApprox(was.get_matrix().linear(), 1e-9) && (back.translation() - was.get_matrix().translation()).cwiseAbs().maxCoeff() < 5e-4;
    };
    for (const auto &[o, i] : on_plate) {
        if (o < 0 || size_t(o) >= now.objects.size() || i < 0 || size_t(i) >= now.objects[o]->instances.size())
            return false;
        const ModelObject & object   = *now.objects[o];
        const ModelInstance &instance = *object.instances[i];
        const auto was = std::find_if(sliced.objects.begin(), sliced.objects.end(), [&object](const ModelObject *x) { return x->id() == object.id(); });
        if (was == sliced.objects.end())
            return false;
        if (std::none_of((*was)->instances.begin(), (*was)->instances.end(), [&](const ModelInstance *x) { return x->id() == instance.id() && x->printable == instance.printable && is_same_place(*x, instance); }))
            return false;
        if (objects.insert(object.id()).second && !is_same_object(object, **was))
            return false;
        copies.insert(instance.id());
    }
    return std::includes(copies.begin(), copies.end(), printed.begin(), printed.end());
}

// onslicer-cli stores the mesh file of a part without a link too, under its own name.
static std::set<std::string> names_without_link(const Model &model, Journal journal, const std::string &links)
{
    name_links(journal, links);
    std::set<const ModelVolume *> linked;
    for (const LinkedVolume &v : find_all_links(model, journal, links))
        linked.insert(model.objects[v.object]->volumes[v.volume]);
    std::vector<const ModelVolume *> all;
    for (const ModelObject *object : model.objects)
        for (const ModelVolume *volume : object->volumes)
            if (linked.count(volume) == 0)
                all.push_back(volume);
    // A piece of a cut may know neither name. The record of cuts has the file.
    const std::vector<Match> pieces = matches_of(journal, all);
    std::set<std::string>    out;
    for (size_t i = 0; i < all.size(); ++i)
        for (const std::string &name : { all[i]->name, source_name(all[i]->source.input_file), pieces[i].op < 0 ? std::string() : file_name_of(journal.solids[root_solid(journal, pieces[i].op, pieces[i].output)].file) })
            if (!name.empty())
                out.insert(boost::algorithm::to_lower_copy(name));
    return out;
}

size_t remove_unneeded_files(Model &model)
{
    const std::optional<std::string>           record  = record_of(model), links = read_link_file(model);
    std::optional<Journal>                     journal = record ? from_json(*record) : std::optional<Journal>(Journal());
    const std::optional<std::set<std::string>> named   = named_by(links);
    size_t                                     removed = 0;
    // What cannot be read may come from a newer version, which knows what it needs.
    if (journal && named && !files_in(model, LinkSources).empty()) {
        const std::set<std::string> parts = names_without_link(model, *journal, links.value_or(""));
        removed += remove_others(model, LinkSources, [&](const std::string &name) {
            return named->count(std::string(LinkSources) + "/" + name) != 0 || parts.count(boost::algorithm::to_lower_copy(name)) != 0;
        });
    }
    if (!journal)
        return removed;
    name_links(*journal, links.value_or(""));
    // What was copied is only known until the program is closed.
    if (keep_copies(*journal, model) && has_room(*journal))
        model.model_info->metadata_items[MetadataKey] = to_json(*journal);
    std::set<std::string> keep;
    bool                  older = false;
    for (const Solid &solid : journal->solids) {
        keep.insert(fs::path(solid_file(solid.versions.back().id)).filename().string());
        for (const SolidVersion &version : solid.versions)
            older = older || (version.id != solid.versions.back().id && fs::exists(in_project(model, solid_file(version.id))));
    }
    // A piece may still have the shape of an older version. To look at all meshes takes time, so only when it matters.
    if (older) {
        // Also what only looks like a piece: it can be one that lost its id.
        const Origins      all = origins_of(model, *journal);
        std::vector<Match> shown;
        for (const Live &l : all.live)
            shown.push_back(l.match);
        for (const Alike &a : all.alike)
            shown.insert(shown.end(), a.of.begin(), a.of.end());
        for (const Match &m : shown)
            if (m.generation >= 0) {
                const Solid &solid = journal->solids[root_solid(*journal, m.op, m.output)];
                keep.insert(fs::path(solid_file(solid.versions[journal->ops[m.op].outputs[m.output].gens[m.generation].version].id)).filename().string());
                // A body of a split that is gone can come back. The last shape that it had tells which one it is.
                for (int op = m.op, output = m.output; op >= 0;) {
                    const Output &                 of   = journal->ops[op].outputs[output];
                    const auto                     last = std::find_if(of.gens.rbegin(), of.gens.rend(), [](const Generation &g) { return !g.gone; });
                    if (last != of.gens.rend() && last != of.gens.rbegin())
                        keep.insert(fs::path(solid_file(solid.versions[last->version].id)).filename().string());
                    const Input &in = journal->ops[op].inputs[of.input];
                    op              = in.op;
                    output          = in.output;
                }
            }
    }
    return removed + remove_others(model, SidecarFolder, [&keep](const std::string &name) { return keep.count(name) != 0; });
}

// ---- What is ours --------------------------------------------------------------------------

bool is_own_auxiliary(const std::string &path)
{
    std::string name = boost::algorithm::to_lower_copy(path);
    std::replace(name.begin(), name.end(), '\\', '/');
    name.erase(0, name.find_first_not_of('/'));
    if (static const std::string In = "auxiliaries/"; name.compare(0, In.size(), In) == 0)
        name.erase(0, In.size());
    for (const std::string folder : { std::string("Onshape/"), std::string(SidecarFolder) + "/" })
        if (name.compare(0, folder.size(), boost::algorithm::to_lower_copy(folder)) == 0)
            return true;
    return false;
}

bool is_own_metadata(const std::string &key) { return boost::algorithm::istarts_with(key, "Onslicer"); }

RemovedData remove_own_data(Model &model)
{
    RemovedData               out;
    std::vector<fs::path>     folders;
    boost::system::error_code ec;
    const fs::path            root = in_project(model, "");
    for (fs::directory_iterator top(root, ec), end; !ec && top != end; top.increment(ec))
        if (boost::system::error_code no; fs::is_directory(top->path(), no) && is_own_auxiliary(top->path().filename().string() + "/"))
            folders.push_back(top->path());
    for (const fs::path &folder : folders) {
        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
            if (boost::system::error_code no; !fs::is_directory(it->path(), no))
                files.push_back(it->path());
        std::sort(files.begin(), files.end());
        for (const fs::path &file : files) {
            fs::remove(file, ec);
            (ec ? out.failed : out.removed).push_back("Auxiliaries/" + fs::relative(file, root, ec).generic_string());
        }
        fs::remove_all(folder, ec);
    }
    if (model.model_info)
        for (auto it = model.model_info->metadata_items.begin(); it != model.model_info->metadata_items.end();)
            if (is_own_metadata(it->first)) {
                out.removed.push_back(it->first);
                it = model.model_info->metadata_items.erase(it);
            } else
                ++it;
    return out;
}

}} // namespace Slic3r::Recut
