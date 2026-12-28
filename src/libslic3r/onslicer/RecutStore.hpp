#ifndef slic3r_onslicer_RecutStore_hpp_
#define slic3r_onslicer_RecutStore_hpp_

// What a project keeps for its cuts and links outside of the model: the record of cuts (in the metadata), link.json, and
// the meshes that both name (files below Auxiliaries). The project has one mesh file for each linked part, the one that
// its present shape was made from. Undo knows nothing about any of this, so each snapshot holds the state of its time.

#include <cstdint>
#include <istream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
class Model;
class ObjectID;
namespace Recut {

// The bytes of a file whose size is known. Nothing when it has less or more: a stream that cannot go on ends like one that
// is at its end.
std::optional<std::string> read_whole(std::istream &from, uintmax_t size);
// Null when the file cannot be read to its end.
std::shared_ptr<const std::string> read_bytes(const std::string &path);

struct ProjectState
{
    std::optional<std::string> record, links;                         // nothing: the project has none
    std::map<std::string, std::shared_ptr<const std::string>> files;  // the named mesh files, by path below Auxiliaries
    std::set<std::string>      unread;                                // those that were there and could not be read
    bool                       links_known { true };                  // false: they could not be read, so they are left alone
    bool                       known { true };                        // false: nothing of this could be read, so all of it is left alone
};

// Null when there is nothing of all this. States share everything that did not change in between.
std::shared_ptr<const ProjectState> project_state(Model &model);
// Null for a project without any. False when a file could not be written, or when the state is not known as a whole. What
// is not known of it stays as it is now, and so does a link.json that cannot be read now: false, too.
bool   restore_project_state(Model &model, const ProjectState *state);
// Only the kept meshes of the links. For an update that changed no part and could not write link.json, or stopped before:
// that file is still the old one, and tells about the old meshes. Not after a part was changed, as that one was made from
// the new mesh. False when one could not be written.
bool   restore_kept_meshes(Model &model, const ProjectState *state);

// After undo or redo: is what is on a plate still what it was sliced from? `sliced` is the copy of the model
// that Print keeps, `printed` are the instances in its G-code, and `on_plate` are object and instance numbers in `now`.
// Shapes, places, paint and the settings of the parts count, those of the whole project do not. True when the plate was
// not sliced since the project was opened. `stride`: from one plate to the next. Plates move when others come or go.
bool is_as_sliced(const Model &sliced, const std::set<ObjectID> &printed, const Model &now, const std::set<std::pair<int, int>> &on_plate,
                  const Vec2d &stride = Vec2d::Zero());

// Before the project is saved: removes the mesh files that nothing in it needs, which are older versions and those of
// links that are gone. A file with the name of a part that has no link stays. The number of removed files. Also writes the
// noted copies of recorded pieces into the record, see Copies.hpp.
size_t remove_unneeded_files(Model &model);

// ---- What is ours --------------------------------------------------------------------------

// A project holds the whole shape of a part before its cut, also when one half of it is all that is shared. So there
// has to be a way to take everything out that the fork writes. Reloading a cut part, updating a link and undoing the
// removal by hand are not possible after that.

// A file by its path in the project or below Auxiliaries, with either kind of slash.
bool is_own_auxiliary(const std::string &path);
// A key of ModelInfo::metadata_items.
bool is_own_metadata(const std::string &key);

struct RemovedData
{
    std::vector<std::string> removed;  // "Auxiliaries/Onshape/link.json", "OnslicerRecut"
    std::vector<std::string> failed;   // files that are still there
};
RemovedData remove_own_data(Model &model);

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_RecutStore_hpp_
