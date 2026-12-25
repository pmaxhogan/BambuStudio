#include "SameName.hpp"

#include "Centers.hpp"
#include "CutRefresh.hpp"

#include <algorithm>

namespace Onslicer {

using namespace Slic3r;

std::vector<SameName> leave_out_others(const Project &project, LinkData &links, double tolerance)
{
    std::vector<SameName> out;
    if (links.count() == 0)
        return out;
    const CutRecord record = read_cut_record(project);
    std::map<int, std::vector<const Part *>> bound; // link -> the whole parts that it knows; empty when there are only pieces
    std::vector<SameName>                    named;
    for (size_t o = 0; o < project.objects().size(); ++o)
        for (size_t p = 0; p < project.objects()[o].parts.size(); ++p) {
            const Object &object = project.objects()[o];
            const Part   &part   = object.parts[p];
            if (part.type != "normal_part" || part.uuid.empty())
                continue;
            const bool is_piece = object.is_cut() || is_named_as_piece(object, part) || record.file_of_guid.count(part.uuid) > 0;
            if (const int link = links.find_bound(part.uuid); link >= 0) {
                std::vector<const Part *> &whole = bound[link];
                if (!is_piece)
                    whole.push_back(&part);
            } else if (const int by_name = links.find_file(part.name); by_name >= 0 && !is_piece)
                named.push_back({ o, p, by_name });
        }
    for (const SameName &n : named) {
        const auto known = bound.find(n.link);
        if (known == bound.end())
            continue;
        const Part                &part    = project.objects()[n.object].parts[n.part];
        const indexed_triangle_set its     = to_its(project.mesh(part.mesh));
        const auto                 is_same = [&](const Part *other) {
            if (other->mesh == part.mesh)
                return true;
            const indexed_triangle_set of_other = to_its(project.mesh(other->mesh));
            return same_mesh(its, of_other, box_of(of_other).center() - box_of(its).center(), tolerance);
        };
        if (std::any_of(known->second.begin(), known->second.end(), is_same))
            continue;
        if (const std::string entry = links.source_entry(n.link); !entry.empty() && project.zip().has(entry))
            if (center_in_file(its, load_source(links.mesh_file(n.link), project.zip().read(entry)), {}, tolerance))
                continue;
        out.push_back(n);
    }
    for (const SameName &n : out)
        links.leave_out(project.objects()[n.object].parts[n.part].uuid);
    return out;
}

} // namespace Onslicer
