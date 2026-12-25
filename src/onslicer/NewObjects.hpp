#ifndef ONSLICER_NEW_OBJECTS_HPP
#define ONSLICER_NEW_OBJECTS_HPP

#include "Geometry.hpp"
#include "LinkData.hpp"
#include "Plates.hpp"
#include "Update.hpp"
#include "Verify.hpp"

#include <functional>

namespace Onslicer {

// Objects that are made from mesh files. In the frame of an object, its parts lie as they do in their files, around
// the center of all of them.
struct NewObject
{
    struct Solid
    {
        std::string path;
        SourceMesh  source;
        int         mesh_id = 0;
        std::string entry, guid;
    };
    std::string           name;
    int                   id = 0, copies = 1;
    std::vector<Solid>    parts;
    Slic3r::Vec3d         center = Slic3r::Vec3d::Zero(); // in the files
    Slic3r::BoundingBoxf3 box;                            // in the frame of the object

    Slic3r::Transform3d part_transform(size_t part) const;
};

// Loads the files. Each becomes an object with its name, or all become parts of one object when it gets a name.
std::vector<NewObject> load_new_objects(const std::vector<NewPart> &parts, const std::string &one_object, Findings &findings);

// The pieces of text that make them part of a project.
struct NewObjectsText
{
    std::map<std::string, std::string> entries;       // meshes
    std::string                        relationships; // of the root model
    std::string                        resources, build;
    std::string                        config;
    std::map<int, std::string>         instances;     // plate from 0 -> rows for it
};
// Writes the objects with new ids from `id` and `identify` on. There is one place for each copy, in order. Fills in the
// ids, the names of the entries, which are ones that `taken` does not have, and the guids.
struct NewIds
{
    int id = 1, identify = 1, entry = 1;
};
NewObjectsText write_new_objects(std::vector<NewObject> &objects, const std::vector<Place> &places, const PlateGrid &grid, NewIds ids, const std::function<bool(const std::string &)> &taken);

// Where the copies are, for the check after writing.
void add_expected(Expected &expected, const std::vector<NewObject> &objects, const std::vector<Place> &places, const PlateGrid &grid);
Json new_objects_json(const std::vector<NewObject> &objects, const std::vector<Place> &places, const PlateGrid &grid);
// Embeds the mesh files and brings the link data in line. The last ones are for LinkData::set_applied(). Returns whether the link data changed.
bool link_new_objects(const std::vector<NewObject> &objects, LinkData &links, const Extras &extras, bool embed, bool forget_revision, const std::string &by, ZipChanges &zip);

std::string new_plate(int number, const std::string &settings, const std::string &instances);
std::string plate_settings_of(const Project &project); // what new plates take over from the first one
std::string new_uuid();
std::string mesh_model(int id, const std::string &mesh);                         // an entry with one mesh, from the content of <mesh>
std::string relationship(const std::string &entry, const std::string &guid);     // of the root model to such an entry

extern const char *const ModelHead, *const RelsHead, *const ModelType;

} // namespace Onslicer

#endif
