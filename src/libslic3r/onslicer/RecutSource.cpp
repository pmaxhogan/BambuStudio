// Finding what was cut inside a CAD file, and storing the recipe in a project.
#include "RecutDetail.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

namespace Slic3r { namespace Recut {

// ---- Bodies --------------------------------------------------------------------------------

indexed_triangle_set normalized(indexed_triangle_set its)
{
    its_merge_vertices(its);
    return its;
}

namespace {
// A closed outer shell with the voids inside it.
struct Body { indexed_triangle_set mesh; BoundingBoxf3 box; };

std::vector<Body> split_bodies(const indexed_triangle_set &its)
{
    std::vector<Body>                 bodies;
    std::vector<indexed_triangle_set> voids;
    for (indexed_triangle_set &shell : its_split(its))
        if (mesh_volume(shell) < 0.)
            voids.push_back(std::move(shell));
        else
            bodies.push_back({ std::move(shell), {} });
    for (Body &b : bodies)
        b.box = used_bounding_box(b.mesh);
    for (const indexed_triangle_set &v : voids) {
        const BoundingBoxf3 box = used_bounding_box(v);
        Body *              around = nullptr;
        for (Body &b : bodies)
            if (b.box.contains(box) && (around == nullptr || b.box.size().norm() < around->box.size().norm()))
                around = &b;
        if (around)
            its_merge(around->mesh, v);
        else
            bodies.push_back({ v, box }); // inside out; the open edge and volume checks will tell
    }
    return bodies;
}
} // namespace

std::optional<Located> locate_in_file(const indexed_triangle_set &mesh, const indexed_triangle_set &file, const Vec3d &hint, double same)
{
    const BoundingBoxf3 mesh_box = used_bounding_box(mesh), file_box = used_bounding_box(file);
    if (mesh.indices.empty() || mesh.indices.size() > file.indices.size() || ((mesh_box.size() - file_box.size()).array() > same).any())
        return {};
    const std::vector<Vec3d> points = points_of(mesh);
    const PointGrid          file_grid(points_of(file), 0.5);
    auto all_in = [same](const std::vector<Vec3d> &points, const PointGrid &grid, const Vec3d &shift) {
        return std::all_of(points.begin(), points.end(), [&](const Vec3d &p) { return grid.find(p + shift, same) != nullptr; });
    };
    if (mesh.indices.size() == file.indices.size()) {
        const Vec3d shift = file_box.center() - mesh_box.center();
        return all_in(points, file_grid, shift) ? std::optional<Located>({ shift, normalized(file), true }) : std::nullopt;
    }

    // Some bodies of the file. The largest one of the mesh gives the candidates for the shift.
    const std::vector<Body> of_mesh = split_bodies(mesh), of_file = split_bodies(file);
    const Body &            lead    = *std::max_element(of_mesh.begin(), of_mesh.end(), [](const Body &a, const Body &b) { return a.mesh.indices.size() < b.mesh.indices.size(); });
    const PointGrid         mesh_grid(points, 0.5);
    std::vector<Located>    found;
    for (const Body &b : of_file) {
        if (b.mesh.indices.size() != lead.mesh.indices.size() || (b.box.size() - lead.box.size()).cwiseAbs().maxCoeff() > same)
            continue;
        const Vec3d shift = b.box.center() - lead.box.center();
        if (!all_in(points, file_grid, shift))
            continue;
        Located l { shift, {}, false };
        for (const Body &other : of_file)
            if (all_in(points_of(other.mesh), mesh_grid, -shift))
                its_merge(l.solid, other.mesh);
        if (l.solid.indices.size() == mesh.indices.size())
            found.push_back(std::move(l));
    }
    if (found.empty())
        return {};
    auto best = std::min_element(found.begin(), found.end(), [&hint](const Located &a, const Located &b) { return (a.shift - hint).norm() < (b.shift - hint).norm(); });
    // Equal bodies at several places: a guess would put the cut into the wrong one.
    if (found.size() > 1 && (best->shift - hint).norm() > 1e-2)
        return {};
    best->solid = normalized(std::move(best->solid));
    return std::move(*best);
}

Picked pick_bodies(const indexed_triangle_set &old_solid, const indexed_triangle_set &file, bool all, const Options &options)
{
    Picked                  out;
    const std::vector<Body> now = split_bodies(file), old = split_bodies(old_solid);
    if (now.size() == 1 && old.size() == 1) {
        out.solid = normalized(file); // whether it is the same part is a question for source_fit()
        return out;
    }
    const double              loose = options.fit_distance * used_bounding_box(old_solid).size().norm();
    std::vector<char>         ours(now.size(), 0);
    // Bodies next to the old one are within the loose distance of it, too. So that is used only if none lies on it.
    for (double limit : { options.moved_distance, loose }) {
        for (size_t i = 0; i < now.size(); ++i)
            ours[i] = surface_agreement(now[i].mesh, old_solid, limit) >= options.body_min_agreement;
        if (std::any_of(ours.begin(), ours.end(), [](char c) { return c != 0; }))
            break;
    }
    indexed_triangle_set matched;
    for (size_t i = 0; i < now.size(); ++i) {
        if (ours[i])
            its_merge(matched, now[i].mesh);
        else
            ++out.new_bodies;
    }
    for (const Body &b : old)
        out.missing_bodies += matched.indices.empty() || surface_agreement(b.mesh, matched, loose) < options.body_min_agreement;
    out.solid = normalized(all ? file : std::move(matched));
    return out;
}

// ---- Files ---------------------------------------------------------------------------------

const char *const MetadataKey   = "OnslicerRecut";
const char *const SidecarFolder = ".recut";

std::string content_id(const indexed_triangle_set &its)
{
    // FNV-1a, twice with other start values. It tells versions of a part apart; nobody attacks it.
    uint64_t a = 14695981039346656037ull, b = 1099511628211ull * 31 + 7;
    for (const stl_triangle_vertex_indices &f : its.indices)
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k) {
                const float v    = its.vertices[f[i]][k] + 0.f; // -0 becomes 0
                uint32_t    bits = 0;
                std::memcpy(&bits, &v, sizeof(bits));
                for (int byte = 0; byte < 4; ++byte, bits >>= 8) {
                    a = (a ^ (bits & 0xff)) * 1099511628211ull;
                    b = (b ^ (bits & 0xff)) * 1099511628211ull;
                }
            }
    char text[40];
    std::snprintf(text, sizeof(text), "%016llx%016llx", (unsigned long long) a, (unsigned long long) b);
    return text;
}

static_assert(sizeof(float) == 4, "binary STL");

bool write_solid(const std::string &path, const indexed_triangle_set &its)
{
    // To a temporary name first: a half written file must never look like a solid.
    std::string data(80, ' ');
    auto        put = [&data](const void *p, size_t n) { data.append(static_cast<const char *>(p), n); };
    const std::string title = "source solid of a recorded cut, CAD coordinates in mm";
    data.replace(0, title.size(), title);
    const uint32_t count = uint32_t(its.indices.size());
    put(&count, 4);
    for (const stl_triangle_vertex_indices &f : its.indices) {
        const Vec3f normal = its_face_normal(its, f);
        for (int k = 0; k < 3; ++k)
            put(&normal[k], 4);
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k)
                put(&its.vertices[f[i]][k], 4);
        const uint16_t none = 0;
        put(&none, 2);
    }
    const std::string part = path + ".part";
    {
        boost::nowide::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(data.data(), std::streamsize(data.size()));
        out.close();
        if (!out)
            return false;
    }
    boost::system::error_code ec;
    boost::filesystem::rename(part, path, ec);
    if (ec)
        boost::filesystem::remove(part, ec);
    return !ec && boost::filesystem::exists(path);
}

std::optional<indexed_triangle_set> read_solid(const std::string &path)
{
    boost::nowide::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    uint32_t          count = 0;
    if (data.size() < 84)
        return {};
    std::memcpy(&count, data.data() + 80, 4);
    if (count == 0 || data.size() != 84 + size_t(count) * 50)
        return {};
    indexed_triangle_set its;
    its.vertices.resize(size_t(count) * 3);
    its.indices.reserve(count);
    for (size_t f = 0; f < count; ++f) {
        for (size_t i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k)
                std::memcpy(&its.vertices[f * 3 + i][k], data.data() + 84 + f * 50 + 12 + i * 12 + size_t(k) * 4, 4);
        its.indices.emplace_back(int(f * 3), int(f * 3 + 1), int(f * 3 + 2));
    }
    return normalized(std::move(its));
}

static boost::filesystem::path sidecar(Model &model) { return boost::filesystem::path(model.get_auxiliary_file_temp_path()) / SidecarFolder; }

SaveResult save_recipe(Model &model, const Recipe &recipe)
{
    SaveResult result;
    result.metadata_key = MetadataKey;
    try {
        const boost::filesystem::path folder = sidecar(model);
        for (const Solid &solid : recipe.journal.solids)
            for (const SolidVersion &version : solid.versions) {
                const auto it = recipe.solids.find(version.id);
                // An empty mesh gives no file: the project reader drops empty ones anyway.
                if (it == recipe.solids.end() || it->second.indices.empty())
                    continue;
                const std::string name = "src-" + version.id + ".stl";
                if (boost::filesystem::exists(folder / name))
                    continue;
                boost::filesystem::create_directories(folder);
                if (!write_solid((folder / name).string(), it->second))
                    return result;
                result.files.push_back(std::string(SidecarFolder) + "/" + name);
            }
        if (!model.model_info)
            model.model_info = std::make_shared<ModelInfo>();
        // Last, so that the journal never names a file that could not be written.
        model.model_info->metadata_items[MetadataKey] = to_json(recipe.journal);
        result.ok = true;
    } catch (const std::exception &) {
        result.ok = false;
    }
    return result;
}

LoadStatus load_recipe(Model &model, Recipe &out)
{
    out = Recipe();
    if (!model.model_info)
        return LoadStatus::NoRecipe;
    const auto it = model.model_info->metadata_items.find(MetadataKey);
    if (it == model.model_info->metadata_items.end() || it->second.empty())
        return LoadStatus::NoRecipe;
    std::optional<Journal> journal = from_json(it->second);
    if (!journal)
        return LoadStatus::Unreadable;
    out.journal = std::move(*journal);
    bool missing = false;
    const boost::filesystem::path folder = sidecar(model);
    for (const Solid &solid : out.journal.solids)
        for (const SolidVersion &version : solid.versions) {
            if (out.solids.count(version.id) > 0)
                continue;
            auto mesh = read_solid((folder / ("src-" + version.id + ".stl")).string());
            if (mesh && content_id(*mesh) == version.id)
                out.solids.emplace(version.id, std::move(*mesh));
            else
                missing = true;
        }
    return missing ? LoadStatus::SolidsMissing : LoadStatus::Loaded;
}

}} // namespace Slic3r::Recut
