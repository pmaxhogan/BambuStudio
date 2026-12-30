// Finding what was cut inside a CAD file, and storing the recipe in a project.
#include "Json.hpp"
#include "RecutDetail.hpp"
#include "RecutLinks.hpp"
#include "RecutReload.hpp"

#include <numeric>
#include <tuple>
#include <unordered_map>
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
// Faces that belong together. A set is named by its first face.
struct FaceSets
{
    std::vector<int> parent;
    explicit FaceSets(int faces) : parent(size_t(faces)) { std::iota(parent.begin(), parent.end(), 0); }
    int root(int f)
    {
        while (parent[f] != f)
            f = parent[f] = parent[parent[f]];
        return f;
    }
    void join(int f, int g)
    {
        const int l = root(f), r = root(g);
        parent[std::max(l, r)] = std::min(l, r);
    }
};
}

std::vector<indexed_triangle_set> split_shells(const indexed_triangle_set &its, std::vector<int> *touching)
{
    struct Edge { int a, b, face, corner; bool forward; };
    const int         faces = int(its.indices.size());
    std::vector<Edge> edges;
    edges.reserve(size_t(faces) * 3);
    for (int f = 0; f < faces; ++f)
        for (int c = 0; c < 3; ++c) {
            const int a = its.indices[f][c], b = its.indices[f][(c + 1) % 3];
            edges.push_back({ std::min(a, b), std::max(a, b), f, c, a < b });
        }
    std::sort(edges.begin(), edges.end(), [](const Edge &l, const Edge &r) { return std::tie(l.a, l.b, l.face, l.corner) < std::tie(r.a, r.b, r.face, r.corner); });

    // Counted before any of them is written down.
    double pairs_in_all = 0.;
    for (size_t begin = 0, end = 0; begin < edges.size(); begin = end) {
        double forward = 0.;
        for (; end < edges.size() && edges[end].a == edges[begin].a && edges[end].b == edges[begin].b; ++end)
            forward += edges[end].forward;
        if (end - begin > 2 && (pairs_in_all += forward * (double(end - begin) - forward)) > MaxEdgePairs)
            throw TooManyAtOneEdge();
    }

    FaceSets sets(faces), groups(touching ? faces : 0); // the shells, and those that share edges
    for (size_t begin = 0, end = 0; begin < edges.size(); begin = end) {
        while (end < edges.size() && edges[end].a == edges[begin].a && edges[end].b == edges[begin].b)
            ++end;
        for (size_t e = begin + 1; touching && e < end; ++e)
            groups.join(edges[begin].face, edges[e].face);
        if (end - begin == 2)
            sets.join(edges[begin].face, edges[begin + 1].face);
        if (end - begin <= 2)
            continue;
        // Several bodies meet here. A face belongs with the first one that is met when turning around the edge through
        // the material behind it. A face at the same angle is the other side of a contact, so it comes last.
        const Vec3d p = its.vertices[edges[begin].a].cast<double>(), axis = (its.vertices[edges[begin].b].cast<double>() - p).normalized();
        const Vec3d x = axis.unitOrthogonal(), y = axis.cross(x);
        auto        angle = [&](const Edge &e) {
            const Vec3d w = its.vertices[its.indices[e.face][(e.corner + 2) % 3]].cast<double>() - p;
            return std::atan2(w.dot(y), w.dot(x));
        };
        struct Pair { double turn; size_t f, g; };
        std::vector<Pair> pairs;
        const size_t      forward = size_t(std::count_if(edges.begin() + long(begin), edges.begin() + long(end), [](const Edge &e) { return e.forward; }));
        pairs.reserve(forward * (end - begin - forward)); // growing would take twice as much
        for (size_t f = begin; f < end; ++f)
            for (size_t g = begin; g < end; ++g)
                if (edges[f].forward && !edges[g].forward) {
                    double turn = std::fmod(angle(edges[f]) - angle(edges[g]) + 4. * PI, 2. * PI);
                    if (turn < 0.01) // rounding turns the small triangles of a contact by up to 0.001
                        turn += 2. * PI;
                    pairs.push_back({ turn, f, g });
                }
        std::sort(pairs.begin(), pairs.end(), [](const Pair &l, const Pair &r) { return std::tie(l.turn, l.f, l.g) < std::tie(r.turn, r.f, r.g); });
        std::vector<char> used(end - begin, 0);
        for (const Pair &pair : pairs)
            if (!used[pair.f - begin] && !used[pair.g - begin]) {
                used[pair.f - begin] = used[pair.g - begin] = 1;
                sets.join(edges[pair.f].face, edges[pair.g].face);
            }
    }

    std::vector<int>                  shell_of(faces, -1);
    std::vector<indexed_triangle_set>        shells;
    std::vector<std::unordered_map<int, int>> vertices;
    for (int f = 0; f < faces; ++f) {
        const int r = sets.root(f);
        if (shell_of[r] < 0) {
            shell_of[r] = int(shells.size());
            if (touching) // the first face of the group has its shell already
                touching->push_back(shell_of[sets.root(groups.root(f))]);
            shells.emplace_back();
            vertices.emplace_back();
        }
        indexed_triangle_set &shell = shells[shell_of[r]];
        Vec3i                 face;
        for (int c = 0; c < 3; ++c) {
            const auto [it, added] = vertices[shell_of[r]].emplace(its.indices[f][c], int(shell.vertices.size()));
            if (added)
                shell.vertices.push_back(its.vertices[its.indices[f][c]]);
            face[c] = it->second;
        }
        shell.indices.push_back(face);
    }
    return shells;
}

FileBodies bodies_of(const indexed_triangle_set &mesh)
{
    FileBodies out;
    out.bodies = split_shells(normalized(mesh), &out.touching);
    return out;
}
bool FileBodies::any_touch() const
{
    for (size_t i = 0; i < touching.size(); ++i)
        if (touching[i] != int(i))
            return true;
    return false;
}

namespace {
// A closed outer shell with the voids inside it.
struct Body { indexed_triangle_set mesh; BoundingBoxf3 box; };

std::vector<Body> split_bodies(const indexed_triangle_set &its)
{
    std::vector<Body>                 bodies;
    std::vector<indexed_triangle_set> voids;
    for (indexed_triangle_set &shell : split_shells(its))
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

std::vector<indexed_triangle_set> split_solid(const indexed_triangle_set &its)
{
    std::vector<indexed_triangle_set> out;
    for (Body &b : split_bodies(its))
        out.push_back(std::move(b.mesh));
    return out;
}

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
    // Nothing is where it was. The caller says that it is the part all the same, so the only body is it, or else the only
    // one with the same shape. That it changed a lot is another question.
    if (options.same_part && !all && std::none_of(ours.begin(), ours.end(), [](char c) { return c != 0; })) {
        std::vector<size_t> alike;
        for (size_t i = 0; i < now.size(); ++i)
            if (now.size() == 1 || stretched_fit(old_solid, now[i].mesh, options.fit_distance) >= options.min_fit)
                alike.push_back(i);
        if (alike.size() == 1) {
            out.solid      = normalized(now[alike.front()].mesh);
            out.new_bodies = int(now.size()) - 1;
            return out;
        }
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
// The only place that names the folder.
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

SaveResult save_recipe(Model &model, const Recipe &recipe, const std::function<void()> &ready)
{
    SaveResult result;
    result.metadata_key = MetadataKey;
    std::map<std::string, std::string> record; // as an entry of its own, it can be moved without asking for memory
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
        record[MetadataKey] = to_json(recipe.journal);
        if (!within_limits(recipe.journal) || !is_within_json_limits(record.begin()->second)) {
            result.full = true;
            return result;
        }
        if (!model.model_info)
            model.model_info = std::make_shared<ModelInfo>();
    } catch (const std::exception &) {
        return result;
    }
    if (ready)
        ready();
    // Last, so that the journal never names a file that could not be written.
    std::map<std::string, std::string> &items = model.model_info->metadata_items;
    if (const auto it = items.find(MetadataKey); it != items.end())
        it->second.swap(record.begin()->second);
    else
        items.insert(record.extract(record.begin()));
    result.ok = true;
    return result;
}

bool is_stored(const Model &model, const Journal &journal)
{
    if (!model.model_info)
        return false;
    const auto it = model.model_info->metadata_items.find(MetadataKey);
    return it != model.model_info->metadata_items.end() && it->second == to_json(journal);
}

bool has_newer_record(const std::string &record)
{
    const nlohmann::json root   = parse_json(record);
    const auto           schema = root.is_object() ? root.find("schema") : root.end();
    return schema != root.end() && schema->is_number_integer() && *schema > Journal::CurrentSchema;
}
bool has_newer_record(const Model &model)
{
    if (!model.model_info)
        return false;
    const auto it = model.model_info->metadata_items.find(MetadataKey);
    return it != model.model_info->metadata_items.end() && has_newer_record(it->second);
}

bool is_of_another_project(const Model &model, const Journal &journal)
{
    if (journal.solids.empty() || journal.ops.empty())
        return false;
    const boost::filesystem::path folder = sidecar(const_cast<Model &>(model)); // only asks for the path
    boost::system::error_code     ec;
    for (const Solid &solid : journal.solids)
        for (const SolidVersion &version : solid.versions)
            if (boost::filesystem::exists(folder / ("src-" + version.id + ".stl"), ec))
                return false;
    return !knows_a_part(model, journal);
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
    name_links(out.journal, read_link_file(model).value_or(""), model.get_auxiliary_file_temp_path());
    if (is_of_another_project(model, out.journal)) {
        out = Recipe();
        return LoadStatus::NoRecipe;
    }
    bool missing = false;
    const boost::filesystem::path folder = sidecar(model);
    for (const Solid &solid : out.journal.solids)
        for (const SolidVersion &version : solid.versions) {
            if (out.solids.count(version.id) > 0)
                continue;
            auto mesh = read_solid((folder / ("src-" + version.id + ".stl")).string());
            if (mesh && content_id(*mesh) == version.id)
                out.solids.emplace(version.id, std::move(*mesh));
            // Older versions are left out of a saved project when no piece has their shape any more.
            else if (version.id == solid.versions.back().id || boost::filesystem::exists(folder / ("src-" + version.id + ".stl")))
                missing = true;
        }
    return missing ? LoadStatus::SolidsMissing : LoadStatus::Loaded;
}

}} // namespace Slic3r::Recut
