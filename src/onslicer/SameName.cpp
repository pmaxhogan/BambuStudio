#include "SameName.hpp"

#include "Centers.hpp"
#include "CutRefresh.hpp"

#include "libslic3r/onslicer/RecutDetail.hpp" // is_piece_name()
#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace Onslicer {

using namespace Slic3r;

std::vector<SameName> leave_out_others(const Project &project, LinkData &links, double tolerance)
{
    std::vector<SameName> out;
    if (links.count() == 0)
        return out;
    const CutRecord record = read_cut_record(project);
    std::map<int, std::vector<const Part *>> bound; // link -> the parts in one piece that it knows; empty when there are only pieces
    std::vector<SameName>                    named;
    for (size_t o = 0; o < project.objects().size(); ++o)
        for (size_t p = 0; p < project.objects()[o].parts.size(); ++p) {
            const Object &object = project.objects()[o];
            const Part   &part   = object.parts[p];
            if (part.type != "normal_part")
                continue;
            const auto recorded = record.file_of_guid.find(part.uuid);
            const bool is_piece = recorded != record.file_of_guid.end();
            if (const int link = links.find_bound(part.uuid); link >= 0) {
                std::vector<const Part *> &whole = bound[link];
                if (!is_piece)
                    whole.push_back(&part);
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
    // Those with the mesh of the mesh file come first, because they count for the others.
    std::vector<bool> has_kept_mesh;
    for (SameName &n : named) {
        const SourceMesh *file = kept_of(n.link);
        has_kept_mesh.push_back(file && center_in_file(to_its(project.mesh(part_of(n).mesh)), *file, {}, tolerance));
        if (has_kept_mesh.back())
            bound[n.link];
    }
    // Links that only have a name to go by, and parts with different meshes for it.
    struct First
    {
        const Part                         &part;
        std::optional<indexed_triangle_set> its; // when there is another one
    };
    std::map<int, First> first;
    std::set<int>        differ;
    for (const SameName &n : named) {
        if (bound.count(n.link) || links.has_known_a_part(n.link) || differ.count(n.link))
            continue;
        const Part &part = part_of(n);
        First      &one  = first.emplace(n.link, First{ part, {} }).first->second;
        if (one.part.mesh == part.mesh)
            continue;
        if (!one.its)
            one.its = to_its(project.mesh(one.part.mesh));
        const indexed_triangle_set its = to_its(project.mesh(part.mesh));
        if (!same_mesh(its, *one.its, box_of(*one.its).center() - box_of(its).center(), tolerance))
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
        if (n.bound) {
            const indexed_triangle_set its     = to_its(project.mesh(part.mesh));
            const auto                 is_same = [&](const Part *other) {
                if (other->mesh == part.mesh)
                    return true;
                const indexed_triangle_set of_other = to_its(project.mesh(other->mesh));
                return same_mesh(its, of_other, box_of(of_other).center() - box_of(its).center(), tolerance);
            };
            if (std::any_of(known->second.begin(), known->second.end(), is_same)) {
                keep(n);
                continue;
            }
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
