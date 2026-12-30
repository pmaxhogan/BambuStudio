#include "MeshLooks.hpp"

#include "Centers.hpp"

#include <algorithm>

using namespace Slic3r;

namespace Onslicer {

const indexed_triangle_set &MeshLooks::read(const MeshKey &mesh)
{
    const auto known = m_meshes.find(mesh);
    if (known != m_meshes.end())
        return known->second;
    ++m_reads;
    return m_meshes.emplace(mesh, to_its(m_project.mesh(mesh))).first->second;
}

MeshLooks::Look MeshLooks::look_at(const indexed_triangle_set &its)
{
    m_work.limit += WorkForEachRow * (its.vertices.size() + its.indices.size());
    Look          out;
    BoundingBoxf3 box;
    for (const auto &t : its.indices) {
        const stl_vertex &a = its.vertices[size_t(t[0])], &b = its.vertices[size_t(t[1])], &c = its.vertices[size_t(t[2])];
        if (a == b || b == c || c == a)
            continue;
        ++out.real;
        for (const stl_vertex *v : { &a, &b, &c })
            box.merge(v->cast<double>());
    }
    if (out.real > 0)
        out.real_size = box.size();
    out.triangles = its.indices.size();
    if (!its.vertices.empty()) {
        const BoundingBoxf3 all = box_of(its);
        out.size                = all.size();
        out.center              = all.center();
    }
    return out;
}

const MeshLooks::Look &MeshLooks::look_of(const MeshKey &mesh)
{
    const auto known = m_looks.find(mesh);
    return known != m_looks.end() ? known->second : m_looks.emplace(mesh, look_at(read(mesh))).first->second;
}

const MeshLooks::Look &MeshLooks::look_of(const MeshKey &mesh, const indexed_triangle_set &its)
{
    const auto known = m_looks.find(mesh);
    return known != m_looks.end() ? known->second : m_looks.emplace(mesh, look_at(its)).first->second;
}

const MeshLooks::Look &MeshLooks::look_of(const SourceMesh &file)
{
    const auto known = m_file_looks.find(&file);
    return known != m_file_looks.end() ? known->second : m_file_looks.emplace(&file, look_at(file.its)).first->second;
}

Vec3d MeshLooks::size_of(const MeshKey &mesh) { return look_of(mesh).size; }
Vec3d MeshLooks::size_of(const SourceMesh &file) { return look_of(file).size; }

// same_mesh() needs a vertex of b within the tolerance of each vertex of a. The real triangles of b are then those of a, and a
// real triangle of a can only be lost when its corners come to one place in b. Without any triangle nothing is the same.
bool MeshLooks::can_be_same(const Look &a, const Look &b) const
{
    const double play   = 2. * m_tolerance + 1e-6;
    const auto   within = [play](const Vec3d &small, const Vec3d &large) { return (small - large).maxCoeff() <= play; };
    return a.triangles > 0 && b.triangles > 0 && b.real <= a.real && within(a.size, b.size) && within(b.real_size, a.size);
}

bool MeshLooks::is_in_file(const MeshKey &mesh, const SourceMesh &file, const char *too_much)
{
    const auto known = m_in_file.find({ mesh, &file });
    if (known != m_in_file.end())
        return known->second.has_value();
    m_work.text = too_much;
    return in_file(mesh, read(mesh), file).has_value();
}

const std::optional<Vec3d> &MeshLooks::in_file(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file)
{
    const auto known = m_in_file.find({ mesh, &file });
    if (known != m_in_file.end())
        return known->second;
    const Look           &look = look_of(mesh, its);
    std::optional<Vec3d>  out;
    if (can_be_same(look, look_of(file))) {
        ++m_comparisons;
        out = center_in_file(its, file, {}, m_tolerance, &m_work);
    }
    return m_in_file.emplace(std::pair(mesh, &file), out).first->second;
}

std::optional<Vec3d> MeshLooks::center_of(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file, const std::optional<Vec3d> &hint)
{
    m_work.text = TooMuchForAll;
    const std::optional<Vec3d> &out = in_file(mesh, its, file);
    if (out || !hint)
        return out;
    return is_at(mesh, its, file, *hint - file.center) ? hint : std::nullopt;
}

bool MeshLooks::is_at(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file, const Vec3d &by)
{
    const auto known = m_at.find({ mesh, &file });
    if (known != m_at.end() && known->second.first == by)
        return known->second.second;
    const Look &look = look_of(mesh, its);
    if (!can_be_same(look, look_of(file)))
        return false;
    m_work.text = TooMuchForAll;
    ++m_comparisons;
    const bool out = same_mesh(its, file.its, by, m_tolerance, &m_work);
    m_at.insert_or_assign(std::pair(mesh, &file), std::pair(by, out));
    return out;
}

const SplitBodies &MeshLooks::bodies_in(const MeshKey &mesh, const indexed_triangle_set &its, const SourceMesh &file)
{
    const auto known = m_bodies.find({ mesh, &file });
    if (known != m_bodies.end())
        return known->second;
    m_work.text   = TooMuchForAll;
    auto parts    = m_parts.find(&file);
    if (parts == m_parts.end())
        parts = m_parts.emplace(&file, parts_of_file(file, m_work)).first;
    const Look &look = look_of(mesh, its);
    SplitBodies out;
    out.count        = int(parts->second.bodies.size());
    size_t found     = 0;
    for (const std::vector<FileParts::Part> *list : { &parts->second.bodies, &parts->second.joined }) {
        if (found > 0 || out.count < 2)
            break;
        for (const FileParts::Part &part : *list) {
            m_work.add(1);
            if (part.mesh.its.indices.size() != its.indices.size() || !can_be_same(look, look_of(part.mesh)))
                continue;
            ++m_comparisons;
            if (const std::optional<Vec3d> center = center_in_file(its, part.mesh, {}, m_tolerance, &m_work)) {
                out.bodies.insert(out.bodies.end(), part.bodies.begin(), part.bodies.end());
                if (++found == 1)
                    out.center = center;
            }
        }
    }
    if (found > 1)
        out.center.reset(); // it could be any of them
    return m_bodies.emplace(std::pair(mesh, &file), std::move(out)).first->second;
}

Work &MeshLooks::count_change(const indexed_triangle_set &its, const SourceMesh &file)
{
    const auto   rows  = [](const indexed_triangle_set &mesh) { return mesh.vertices.size() + mesh.indices.size(); };
    const size_t place = 2 * steps_to_sort(file.its.vertices.size()) + std::min<size_t>(600 * file.its.vertices.size(), 6000000);
    const size_t more  = ChangeForEachRow * (rows(its) > rows(file.its) ? rows(its) - rows(file.its) : 0);
    m_work.text        = TooMuchForAll;
    m_work.add(m_changes.insert(&file).second ? more : place + ChangeForEachRow * (rows(its) + rows(file.its)));
    return m_work;
}

bool MeshLooks::is_same_shape(const SourceMesh &a, const SourceMesh &b)
{
    const auto known = m_same_shape.find({ &a, &b });
    if (known != m_same_shape.end())
        return known->second;
    m_work.text = TooMuch;
    const Look &of_a = look_of(a), &of_b = look_of(b);
    bool        out  = can_be_same(of_a, of_b);
    if (out) {
        ++m_comparisons;
        out = same_mesh(a.its, b.its, of_b.center - of_a.center, m_tolerance, &m_work);
    }
    m_same_shape.emplace(std::pair(&a, &b), out);
    return out;
}

bool MeshLooks::is_like_one_of(int link, const MeshKey &mesh, const std::set<MeshKey> &others)
{
    if (others.count(mesh))
        return true;
    const auto known = m_like_others.find({ link, mesh });
    if (known != m_like_others.end())
        return known->second;
    m_work.text = TooMuch;
    // To find a look by the name of its entry takes longer than to compare two of them.
    const Look                &look = look_of(mesh);
    std::vector<const Look *> &looks = m_looks_of_others[link];
    looks.resize(others.size());
    bool   out = false;
    size_t at  = 0;
    for (const MeshKey &other : others) {
        const Look *&other_look = looks[at++];
        if (!other_look)
            other_look = &look_of(other);
        m_work.add(1);
        if (!can_be_same(look, *other_look))
            continue;
        ++m_comparisons;
        const indexed_triangle_set &a = read(mesh), &b = read(other);
        if ((out = same_mesh(a, b, other_look->center - look.center, m_tolerance, &m_work)))
            break;
    }
    m_like_others.emplace(std::pair(link, mesh), out);
    return out;
}

MeshLooks::Counts MeshLooks::counts() const
{
    return { m_reads, m_comparisons, m_in_file.size() + m_bodies.size() + m_same_shape.size() + m_like_others.size(), m_work.done, m_work.limit, m_project.mesh_reads() };
}

} // namespace Onslicer
