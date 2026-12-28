#ifndef slic3r_onslicer_ProjectLook_hpp_
#define slic3r_onslicer_ProjectLook_hpp_

#include "libslic3r/Model.hpp"

#include <optional>
#include <string>

namespace Slic3r { namespace Onslicer {

// Two looks are equal when the project has the same objects, copies and parts, in the same order, and the same link data
// (links: from Recut::read_link_file()). For "were the new parts really taken back?". Undo keeps the ids. It does not see a
// change inside of a part, such as another place, another name or other settings.
inline std::string look_at_project(const Model &model, const std::optional<std::string> &links)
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
    return out + (links ? "links " + *links : "no link data");
}

}} // namespace Slic3r::Onslicer

#endif
