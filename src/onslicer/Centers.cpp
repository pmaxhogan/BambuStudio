#include "Centers.hpp"

#include "MeshLooks.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <cstdlib>
#include <set>

using namespace Slic3r;

namespace Onslicer {

const std::string SourcesFolder = "Auxiliaries/Onshape/src/";

std::optional<Vec3d> stored_center(const Part &part)
{
    const Setting *x = part.setting("source_offset_x"), *y = part.setting("source_offset_y"), *z = part.setting("source_offset_z");
    if (!x || !y || !z)
        return {};
    return Vec3d(std::atof(x->value.c_str()), std::atof(y->value.c_str()), std::atof(z->value.c_str()));
}

bool is_source_of(const std::string &file_name, const Part &part)
{
    if (boost::algorithm::iequals(part.name, file_name))
        return true;
    const Setting *source = part.setting("source_file");
    return source && boost::algorithm::iequals(source->value, file_name);
}

static EmbeddedSource read_embedded(const Project &project, const std::string &entry)
{
    return EmbeddedSource{ entry, project.kept_mesh(entry) };
}

std::optional<EmbeddedSource> embedded_source_file(const Project &project, const LinkData &links, const std::string &file_name)
{
    if (const std::string linked = links.source_entry(links.find_file(file_name)); !linked.empty() && project.zip().has(linked))
        return read_embedded(project, linked);
    const int entry = project.zip().find_any_case(SourcesFolder + file_name);
    return entry < 0 ? std::nullopt : std::optional<EmbeddedSource>(read_embedded(project, project.zip().names()[size_t(entry)]));
}

std::vector<std::string> kept_entries(const Project &project, const LinkData &links, const Part &part)
{
    std::vector<std::string> out;
    if (const std::string linked = links.source_entry(links.find(part)); !linked.empty() && project.zip().has(linked))
        out.push_back(linked);
    const auto     find   = [&project](const std::string &name) { return name.empty() ? -1 : project.zip().find_any_case(SourcesFolder + name); };
    const Setting *source = part.setting("source_file"); // see is_source_of()
    std::set<int>  named{ find(part.name), source ? find(source->value) : -1 }; // in the order of the archive
    for (const int entry : named)
        if (entry >= 0 && (out.empty() || project.zip().find(out.front()) != entry))
            out.push_back(project.zip().names()[size_t(entry)]);
    return out;
}

std::optional<EmbeddedSource> embedded_source(const Project &project, const LinkData &links, const Part &part)
{
    const std::vector<std::string> entries = kept_entries(project, links, part);
    return entries.empty() ? std::nullopt : std::optional<EmbeddedSource>(read_embedded(project, entries.front()));
}

std::optional<Vec3d> center_in_file(const indexed_triangle_set &stored, const SourceMesh &file, const std::optional<Vec3d> &hint, double tolerance, Work *work)
{
    // The app centers a mesh on import, so the first guess is nearly always right.
    std::vector<Vec3d> guesses{ box_of(file.its).center() - box_of(stored).center(), Vec3d::Zero() };
    if (hint)
        guesses.push_back(*hint - file.center);
    for (const Vec3d &by : guesses)
        if (same_mesh(stored, file.its, by, tolerance, work))
            return by + file.center;
    return {};
}

std::optional<KeptCenter> center_in_project(const Project &project, const LinkData &links, const Part &part, const indexed_triangle_set &stored, const std::optional<Vec3d> &hint, MeshLooks &looks)
{
    for (const std::string &entry : kept_entries(project, links, part)) // a file is only loaded when those before it do not have the mesh
        if (const std::optional<Vec3d> center = looks.center_of(part.mesh, stored, project.kept_mesh(entry), hint))
            return KeptCenter{ entry, *center };
    return {};
}

} // namespace Onslicer
