#include "SameName.hpp"

#include "Centers.hpp"
#include "CutRefresh.hpp"

#include "libslic3r/onslicer/RecutDetail.hpp" // is_piece_name()
#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()

#include <algorithm>
#include <map>
#include <set>

namespace Onslicer {

using namespace Slic3r;

std::vector<SameName> leave_out_others(const Project &project, LinkData &links, double tolerance)
{
    std::vector<SameName> out;
    if (links.count() == 0)
        return out;
    const CutRecord record = read_cut_record(project);
    std::map<int, std::set<MeshKey>> bound; // link -> the meshes of the parts in one piece that it knows; empty when there are only pieces
    std::vector<SameName>            named;
    for (size_t o = 0; o < project.objects().size(); ++o)
        for (size_t p = 0; p < project.objects()[o].parts.size(); ++p) {
            const Object &object = project.objects()[o];
            const Part   &part   = object.parts[p];
            if (part.type != "normal_part")
                continue;
            const auto recorded = record.file_of_guid.find(part.uuid);
            const bool is_piece = recorded != record.file_of_guid.end();
            if (const int link = links.find_bound(part.uuid); link >= 0) {
                std::set<MeshKey> &whole = bound[link];
                if (!is_piece)
                    whole.insert(part.mesh);
                continue;
            }
            if (is_piece) {
                // A cut in the app gives new guids.
                if (const int link = links.find_key(Recut::file_name_of(recorded->second)); link >= 0)
                    bound[link];
                continue;
            }
            const Setting *source = part.setting("source_file"); // also of a part that was renamed
            int            link   = links.find_file(part.name);
            if (link < 0 && source)
                link = links.find_file(source->value);
            if (link < 0)
                continue;
            const std::string file = links.mesh_file(link);
            if (!object.is_cut() && !Recut::is_piece_name(object.name, part.name) && !Recut::is_piece_name(object.name, file))
                named.push_back({ o, p, link, false, true, false });
        }
    const auto part_of = [&project](const SameName &n) -> const Part & { return project.objects()[n.object].parts[n.part]; };
    const auto kept_of = [&](int link) { // the mesh file of the link, if the project has it
        const std::string entry = links.source_entry(link);
        return entry.empty() || !project.zip().has(entry) ? nullptr : &project.kept_mesh(entry);
    };
    // Many parts and links can have the same mesh: it is read once, and compared once with each other one.
    std::map<MeshKey, indexed_triangle_set> meshes;
    const auto                              mesh_of = [&](const MeshKey &key) -> const indexed_triangle_set & {
        const auto known = meshes.find(key);
        return known != meshes.end() ? known->second : meshes.emplace(key, to_its(project.mesh(key))).first->second;
    };
    std::map<std::pair<MeshKey, MeshKey>, bool> compared;
    const auto                                  are_same = [&](const MeshKey &a, const MeshKey &b) {
        if (a == b)
            return true;
        const auto [known, is_new] = compared.emplace(std::pair(a, b), false);
        if (is_new) {
            const indexed_triangle_set &its = mesh_of(a), &other = mesh_of(b);
            known->second = same_mesh(its, other, box_of(other).center() - box_of(its).center(), tolerance);
        }
        return known->second;
    };
    std::map<std::pair<const SourceMesh *, MeshKey>, bool> in_file; // a mesh file is loaded once, too, see kept_mesh()
    const auto                                             is_in_file = [&](const SourceMesh *file, const MeshKey &key) {
        const auto [known, is_new] = in_file.emplace(std::pair(file, key), false);
        if (is_new)
            known->second = center_in_file(mesh_of(key), *file, {}, tolerance).has_value();
        return known->second;
    };
    // Those with the mesh of the mesh file come first, because they count for the others.
    std::vector<bool> has_kept_mesh;
    for (SameName &n : named) {
        const SourceMesh *file = kept_of(n.link);
        has_kept_mesh.push_back(file && is_in_file(file, part_of(n).mesh));
        if (has_kept_mesh.back())
            bound[n.link];
    }
    // Links that only have a name to go by, and parts with different meshes for it.
    std::map<int, MeshKey> first;
    std::set<int>          differ;
    for (const SameName &n : named) {
        if (bound.count(n.link) || links.has_known_a_part(n.link) || differ.count(n.link))
            continue;
        const MeshKey &mesh = part_of(n).mesh;
        if (!are_same(mesh, first.emplace(n.link, mesh).first->second))
            differ.insert(n.link);
    }
    // find() goes by the name of a part only, and a renamed one is known by its source file.
    const auto keep = [&](const SameName &n) { links.assign(part_of(n), n.link); };
    for (size_t i = 0; i < named.size(); ++i) {
        SameName  &n     = named[i];
        const Part &part = part_of(n);
        const auto known = bound.find(n.link);
        n.bound          = known != bound.end();
        if (has_kept_mesh[i] || (!n.bound && !links.has_known_a_part(n.link) && !differ.count(n.link))) {
            keep(n);
            continue;
        }
        if (n.bound && std::any_of(known->second.begin(), known->second.end(), [&](const MeshKey &other) { return are_same(part.mesh, other); })) {
            keep(n);
            continue;
        }
        n.undecided = !n.bound || part.uuid.empty();
        n.compared  = kept_of(n.link) || (n.bound && !known->second.empty());
        out.push_back(n);
    }
    for (const SameName &n : out)
        links.leave_out(part_of(n));
    return out;
}

} // namespace Onslicer
