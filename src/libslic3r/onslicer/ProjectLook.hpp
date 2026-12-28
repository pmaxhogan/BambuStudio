#ifndef slic3r_onslicer_ProjectLook_hpp_
#define slic3r_onslicer_ProjectLook_hpp_

#include "libslic3r/Model.hpp"

#include <optional>
#include <string>

namespace Slic3r { namespace Onslicer {

// The objects, copies and parts of the project, in their order, and its link data (from Recut::read_link_file()). For "were
// the new parts really taken back?". Undo keeps the ids. It does not see a change inside of a part, such as another mesh,
// place, name or setting under the same id. So it cannot say whether update_links() changed something.
struct ProjectLook
{
    std::string                objects;
    std::optional<std::string> links;
    bool                       links_readable = true;
};

inline ProjectLook look_at_project(const Model &model, const std::optional<std::string> &links, bool links_readable = true)
{
    std::string out;
    for (const ModelObject *object : model.objects) {
        out += "object " + std::to_string(object->id().id);
        for (const ModelInstance *instance : object->instances)
            out += " copy " + std::to_string(instance->id().id);
        for (const ModelVolume *volume : object->volumes)
            out += " part " + std::to_string(volume->id().id);
        out += "\n";
    }
    return { out, links, links_readable };
}

// Nothing: not known, because the link data could not be read at one of the two looks.
inline std::optional<bool> is_same_project(const ProjectLook &a, const ProjectLook &b)
{
    if (a.objects != b.objects)
        return false;
    if (!a.links_readable || !b.links_readable)
        return {};
    return a.links == b.links;
}

}} // namespace Slic3r::Onslicer

#endif
