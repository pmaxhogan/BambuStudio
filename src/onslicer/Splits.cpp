#include "Splits.hpp"

#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/onslicer/Recut.hpp"

#include <algorithm>
#include <tuple>
#include <boost/algorithm/string/predicate.hpp>

using namespace Slic3r;

namespace Onslicer {

// "x.stl" of "x.stl_12"
static std::string_view without_number(std::string_view name)
{
    size_t end = name.size();
    while (end > 0 && name[end - 1] >= '0' && name[end - 1] <= '9')
        --end;
    return end == name.size() || end < 2 || name[end - 1] != '_' ? std::string_view() : name.substr(0, end - 1);
}

bool has_source_file(const Part &part)
{
    const Setting *source = part.setting("source_file");
    return source && !source->value.empty() && !boost::algorithm::iends_with(source->value, ".3mf");
}

SplitParents::SplitParents(const Project &project)
{
    for (const Object &object : project.objects())
        for (const Part &part : object.parts) {
            const std::string_view parent = without_number(part.name);
            if (parent.empty() || has_source_file(part))
                continue;
            Names &names = m_brothers.emplace(parent, Names{ part.name }).first->second;
            names.several |= names.first != part.name;
        }
}

std::string SplitParents::of(const Part &part) const
{
    const std::string_view parent = without_number(part.name);
    if (parent.empty() || part.type != "normal_part" || has_source_file(part))
        return {};
    // A split of a split has two numbers.
    std::string_view file = parent;
    for (std::string_view next = without_number(file); !next.empty(); next = without_number(file))
        file = next;
    for (const char *mesh : { ".stl", ".obj", ".amf", ".step", ".stp" })
        if (boost::algorithm::iends_with(file, mesh))
            return std::string(file);
    // Other names need a brother.
    const auto brothers = m_brothers.find(parent);
    return brothers != m_brothers.end() && (brothers->second.several || brothers->second.first != part.name) ? std::string(parent) : std::string();
}

// Where more than two triangles share an edge, bodies_of() looks at each two of them that are wound in different directions.
static size_t pairs_at_edges(const indexed_triangle_set &mesh)
{
    indexed_triangle_set its = mesh;
    its_merge_vertices(its);
    std::vector<std::tuple<int, int, bool>> edges;
    edges.reserve(3 * its.indices.size());
    for (const stl_triangle_vertex_indices &t : its.indices)
        for (int i = 0; i < 3; ++i) {
            const int a = t[i], b = t[(i + 1) % 3];
            edges.emplace_back(std::min(a, b), std::max(a, b), a < b);
        }
    std::sort(edges.begin(), edges.end());
    size_t pairs = 0;
    for (size_t begin = 0, end = 0; begin < edges.size(); begin = end) {
        size_t forward = 0;
        while (end < edges.size() && std::get<0>(edges[end]) == std::get<0>(edges[begin]) && std::get<1>(edges[end]) == std::get<1>(edges[begin]))
            forward += std::get<2>(edges[end++]);
        if (end - begin > 2)
            pairs += forward * (end - begin - forward);
    }
    return pairs;
}

FileParts parts_of_file(const SourceMesh &file, Work &work)
{
    // To tell the bodies apart, the points and three edges for each triangle are put in order.
    work.add(1000 + steps_to_sort(file.its.vertices.size()) + steps_to_sort(3 * file.its.indices.size()));
    // Something is made for each pair, so their number has a limit of its own.
    const size_t pairs = pairs_at_edges(file.its);
    if (double(pairs) > Recut::MaxEdgePairs)
        throw Error(work.text);
    work.add(pairs);
    Recut::FileBodies in_file = Recut::bodies_of(file.its);
    FileParts         out;
    const auto        add = [&file](std::vector<FileParts::Part> &to, indexed_triangle_set its, std::vector<int> bodies) {
        FileParts::Part part;
        part.mesh.its    = std::move(its);
        part.mesh.center = file.center;
        part.bodies      = std::move(bodies);
        to.push_back(std::move(part));
    };
    std::map<int, std::vector<int>> groups;
    for (size_t i = 0; i < in_file.bodies.size(); ++i)
        groups[in_file.touching[i]].push_back(int(i) + 1);
    if (in_file.bodies.size() > 1)
        for (const auto &[first, bodies] : groups)
            if (bodies.size() > 1 && bodies.size() < in_file.bodies.size()) {
                indexed_triangle_set all;
                for (const int body : bodies)
                    its_merge(all, in_file.bodies[size_t(body) - 1]);
                add(out.joined, std::move(all), bodies);
            }
    for (size_t i = 0; i < in_file.bodies.size(); ++i)
        add(out.bodies, std::move(in_file.bodies[i]), { int(i) + 1 });
    return out;
}

} // namespace Onslicer
