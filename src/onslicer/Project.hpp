#ifndef ONSLICER_PROJECT_HPP
#define ONSLICER_PROJECT_HPP

#include "Xml.hpp"
#include "Zip.hpp"

#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Onslicer {

extern const char *const ModelSettingsEntry;
extern const char *const ProjectSettingsEntry;
extern const char *const CutInformationEntry;
extern const char *const LinkDataEntry;

// 3mf matrices: 12 numbers, column by column.
Slic3r::Transform3d matrix_from_3mf(const std::string &text);
std::string         matrix_to_3mf(const Slic3r::Transform3d &matrix);
// The matrix in model_settings.config: 16 numbers, row by row.
Slic3r::Transform3d matrix_from_config(const std::string &text);
std::string         matrix_to_config(const Slic3r::Transform3d &matrix);

struct Setting
{
    std::string key;
    std::string value;
    Span        value_span;
};

struct SourceMesh; // see Geometry.hpp

// A mesh lives in one archive entry under an id. Several parts can use the same one.
struct MeshKey
{
    std::string entry;
    int         id = 0;
    bool        operator<(const MeshKey &o) const { return std::tie(entry, id) < std::tie(o.entry, o.id); }
    bool        operator==(const MeshKey &o) const { return entry == o.entry && id == o.id; }
};

struct PaintCount
{
    size_t supports = 0, seam = 0, color = 0, fuzzy_skin = 0, face_property = 0;
    bool   any() const { return supports || seam || color || fuzzy_skin; }
};

struct Mesh
{
    std::vector<Slic3r::Vec3f> vertices; // as stored, millimeters
    std::vector<Slic3r::Vec3i> triangles;
    PaintCount                 paint;
};

struct Part
{
    int                  id = 0; // id of the mesh object
    std::string          type;   // normal_part, negative_part, modifier_part, support_enforcer, support_blocker
    std::string          uuid;
    std::string          name;
    std::vector<Setting> settings; // every metadata row, also name, matrix and source_*
    MeshKey              mesh;
    Slic3r::Transform3d  transform = Slic3r::Transform3d::Identity(); // part to object
    const XmlElement    *component = nullptr;                         // in the root model
    const XmlElement    *config    = nullptr;                         // in model_settings.config, can be missing

    const Setting *setting(const std::string &key) const;
};

struct Instance
{
    Slic3r::Transform3d transform = Slic3r::Transform3d::Identity(); // object to world
    bool                printable = true;
    int                 plate     = 0; // from 1; 0 = on no plate
    int                 identify  = 0;
    const XmlElement   *item      = nullptr;
};

struct Connector
{
    int    part = 0; // position in Object::parts
    int    type = 0;
    double radius = 0, height = 0, radius_tolerance = 0, height_tolerance = 0;
};

struct Object
{
    int                    id = 0;
    std::string            name;
    std::vector<Setting>   settings;
    std::vector<Part>      parts;     // in the order of ModelObject::volumes
    std::vector<Instance>  instances; // in the order of ModelObject::instances
    const XmlElement      *element = nullptr;
    const XmlElement      *config  = nullptr;
    unsigned long long     cut_id = 0, cut_check_sum = 0, cut_connectors = 0; // cut_id 0 = not cut
    std::vector<Connector> connectors;
    bool                   nested = false; // components of components: can be shown, not changed

    bool is_cut() const { return cut_id != 0; }
};

bool is_named_as_piece(const Object &object, const Part &part); // of a cut

struct Plate
{
    int                              index = 0; // from 1
    std::string                      name;
    std::vector<Setting>             settings;
    std::vector<std::pair<int, int>> instances; // object id, instance position
};

// Reads a Bambu Studio project straight from the archive. The objects come in the order in which the
// Bambu loader creates them, which is the order that cut information and layer ranges count in.
class Project
{
public:
    explicit Project(const std::string &path);

    const ZipReader               &zip() const { return m_zip; }
    const std::string             &root_entry() const { return m_root_entry; }
    const std::string             &root_text() const { return m_root_text; }
    const std::string             &config_text() const { return m_config_text; }
    const XmlElement              &root() const { return *m_root; }
    const XmlElement              &config() const { return *m_config; }
    const std::vector<Object>     &objects() const { return m_objects; }
    const std::vector<Plate>      &plates() const { return m_plates; }
    const std::vector<Setting>    &metadata() const { return m_metadata; }
    std::string                    metadata(const std::string &name) const;
    size_t                         users(const MeshKey &mesh) const; // number of parts that use the mesh

    Mesh        mesh(const MeshKey &key) const; // reads it from the archive, each time
    size_t      mesh_reads() const { return m_mesh_reads; }   // for tests
    size_t      entry_reads() const { return m_entry_reads; } // the same: how often an entry with meshes was unpacked and taken apart
    // Text of the entry, and the place of the object with this mesh in it.
    std::shared_ptr<const std::string> mesh_entry_text(const MeshKey &key, Span &object, Span &mesh) const;
    // A mesh file that the project keeps. These have the limits of models for their length, see Verify.hpp.
    std::string read_kept(const std::string &entry) const;
    // The same as a mesh. It is loaded once, as many parts and links can have the same one, and stays as long as the project. One that
    // cannot be read is not tried again either: there is the same error each time.
    const SourceMesh &kept_mesh(const std::string &entry) const;
    // The same, at its place in the file and not moved to the center, for the search for a cut.
    std::shared_ptr<const indexed_triangle_set> kept_as_exported(const std::string &entry) const;
    size_t            kept_loads() const { return m_kept_loads; } // for tests

private:
    // An entry with meshes, and the places of its objects by id: all of an object, and its mesh.
    struct MeshEntry
    {
        std::string                          name;
        std::shared_ptr<const std::string>   text;
        std::map<int, std::pair<Span, Span>> objects;
    };
    std::shared_ptr<const MeshEntry> read_entry(const std::string &name) const;
    template<class Loaded, class Load> const std::shared_ptr<const Loaded> &load_once(std::map<int, std::shared_ptr<const Loaded>> &known, const std::string &entry, Load load) const;
    void read_objects();
    void read_config();
    void read_cuts();

    ZipReader                   m_zip;
    std::string                 m_root_entry, m_root_text, m_config_text;
    std::unique_ptr<XmlElement> m_root, m_config;
    std::vector<Object>         m_objects;
    std::vector<Plate>          m_plates;
    std::vector<Setting>        m_metadata;
    mutable size_t                m_mesh_reads = 0, m_entry_reads = 0;
    mutable std::set<std::string> m_checked; // entries with meshes that are within the limits
    mutable std::shared_ptr<const MeshEntry> m_last_entry; // when it has several meshes: they are mostly read one after the other
    mutable std::set<int>         m_kept;    // the mesh files that the project keeps and those that were read, by their number in the archive
    mutable unsigned long long    m_kept_bytes = 0;
    mutable std::map<int, std::shared_ptr<const SourceMesh>> m_kept_meshes; // by the same number
    mutable std::map<int, std::shared_ptr<const indexed_triangle_set>> m_kept_as_exported;
    mutable std::map<int, std::string> m_unreadable; // the errors of the others, by the same number
    mutable size_t                     m_kept_loads = 0;
};

Mesh parse_mesh(std::string_view mesh_content);

// parse_xml(), with the name of the entry in the error.
std::unique_ptr<XmlElement> parse_entry(const std::string &entry, std::string_view text, const std::vector<std::string_view> &opaque = {});

} // namespace Onslicer

#endif
