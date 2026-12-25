#ifndef slic3r_onslicer_RecutStore_hpp_
#define slic3r_onslicer_RecutStore_hpp_

// What a project keeps for its cuts and links outside of the model: the record of cuts (in the metadata), link.json, and
// the meshes that both name (files below Auxiliaries). The project has one mesh file for each linked part, the one that
// its present shape was made from. Undo knows nothing about any of this, so each snapshot holds the state of its time.

#include <map>
#include <memory>
#include <optional>
#include <string>

namespace Slic3r {
class Model;
namespace Recut {

struct ProjectState
{
    std::optional<std::string> record, links;                         // nothing: the project has none
    std::map<std::string, std::shared_ptr<const std::string>> files;  // the named mesh files, by path below Auxiliaries
};

// Null when there is nothing of all this. States share everything that did not change in between.
std::shared_ptr<const ProjectState> project_state(Model &model);
// Null for a project without any. False when a file could not be written.
bool   restore_project_state(Model &model, const ProjectState *state);

// Before the project is saved: removes the mesh files that nothing in it needs, which are older versions and those of
// links that are gone. A file with the name of a part that has no link stays. The number of removed files.
size_t remove_unneeded_files(Model &model);

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_RecutStore_hpp_
