#include "SameName.hpp"

#include "Centers.hpp"
#include "CutRefresh.hpp"

#include "libslic3r/onslicer/RecutDetail.hpp" // is_piece_name()
#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()

#include <algorithm>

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
            if (part.type != "normal_part" || part.uuid.empty())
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
                named.push_back({ o, p, link, true });
        }
    for (SameName &n : named) {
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
        const std::string entry = links.source_entry(n.link);
        const bool        kept  = !entry.empty() && project.zip().has(entry);
        if (kept && center_in_file(its, load_source(links.mesh_file(n.link), project.zip().read(entry)), {}, tolerance))
            continue;
        n.compared = kept || !known->second.empty();
        out.push_back(n);
    }
    for (const SameName &n : out)
        links.leave_out(project.objects()[n.object].parts[n.part].uuid);
    return out;
}

} // namespace Onslicer
