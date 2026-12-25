#include "Splits.hpp"

#include "libslic3r/TriangleMesh.hpp"

#include <algorithm>
#include <boost/algorithm/string/predicate.hpp>

using namespace Slic3r;

namespace Onslicer {

// "x.stl" of "x.stl_12"
static std::string without_number(const std::string &name)
{
    size_t end = name.size();
    while (end > 0 && name[end - 1] >= '0' && name[end - 1] <= '9')
        --end;
    return end == name.size() || end < 2 || name[end - 1] != '_' ? std::string() : name.substr(0, end - 1);
}

std::string split_parent(const Project &project, const Part &part)
{
    const std::string parent = without_number(part.name);
    if (parent.empty() || part.type != "normal_part" || part.setting("source_file"))
        return {};
    // A split of a split has two numbers.
    std::string file = parent;
    for (std::string next = without_number(file); !next.empty(); next = without_number(file))
        file = next;
    for (const char *mesh : { ".stl", ".obj", ".amf", ".step", ".stp" })
        if (boost::algorithm::iends_with(file, mesh))
            return file;
    // Other names need a brother.
    for (const Object &object : project.objects())
        for (const Part &other : object.parts)
            if (&other != &part && other.name != part.name && !other.setting("source_file") && without_number(other.name) == parent)
                return parent;
    return {};
}

SplitBodies find_bodies(const indexed_triangle_set &stored, const SourceMesh &file, double tolerance)
{
    SplitBodies                             out;
    const std::vector<indexed_triangle_set> bodies = its_split(file.its);
    out.count                                      = int(bodies.size());
    if (bodies.size() < 2)
        return out;
    for (size_t i = 0; i < bodies.size(); ++i) {
        if (bodies[i].indices.size() != stored.indices.size())
            continue;
        SourceMesh body;
        body.its    = bodies[i];
        body.center = file.center;
        if (const std::optional<Vec3d> center = center_in_file(stored, body, {}, tolerance)) {
            out.bodies.push_back(int(i + 1));
            if (!out.center)
                out.center = center;
        }
    }
    if (out.bodies.size() > 1)
        out.center.reset(); // it could be any of them
    return out;
}

} // namespace Onslicer
