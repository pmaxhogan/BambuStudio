#ifndef ONSLICER_LINK_DATA_HPP
#define ONSLICER_LINK_DATA_HPP

#include "Geometry.hpp"
#include "Policy.hpp"

#include "libslic3r/onslicer/MeshFingerprint.hpp"

#include <map>
#include <optional>
#include <set>

namespace Onslicer {

struct Part;

extern const char *const ProjectIdName; // of the model metadata

using Slic3r::Recut::triangle_set_hash;
Json triangle_set(const std::string &mesh_file); // mesh_fingerprint(), or an error

struct LinkDataLimit : Error // too much of it; "inspect" says why it shows no links
{
    using Error::Error;
};
struct TooManyLinks : LinkDataLimit
{
    using LinkDataLimit::LinkDataLimit;
};

// Auxiliaries/Onshape/link.json with the schema onslicer.link/1. The caller owns what it says about the source of a
// part. What only the writer of a project knows is filled in here: which mesh the project has now, where its center
// was, and which parts it is. Everything else stays as it is, known or not.
class LinkData
{
public:
    LinkData() = default;
    // Throws when the text is not JSON, has a newer major version, or has more than Recut::MaxLinks links.
    // JSON with another schema, or none, is carried along.
    explicit LinkData(const std::string &text);

    bool        managed() const { return m_managed; }
    std::string project_id() const;
    std::string dump() const; // throws when nothing could read it again, see check_length()
    static void check_length(size_t bytes);

    struct PartRef
    {
        std::string guid, name;
    };
    // Position in links: the one that was assigned, or by a guid that is bound to it, or else by the name of its mesh file.
    // -1 = none.
    int         find(const Part &part) const;
    int         find_bound(const std::string &guid) const; // only by guid
    // Somebody has said that this part is none of the link, see Recut::Journal::not_this. Then neither its name nor its cut counts.
    bool        is_not_this(int link, const std::string &guid) const;
    // For a part of the project, which must stay where it is in memory. leave_out(): it has the name by chance, so find()
    // does not go by the name for it. assign(): it belongs to this link.
    void        leave_out(const Part &part);
    bool        is_left_out(const Part &part) const;
    void        assign(const Part &part, int link);
    bool        is_assigned(const Part &part) const { return m_assigned.count(&part) > 0; } // else find() can go by the name alone
    void        add_guid(int link, const std::string &guid); // of its part
    void        add_piece(int link, const Json &piece);
    bool        lists_a_part(int link) const; // also one that is gone
    int         find_file(const std::string &mesh_file) const;
    int         find_key(const std::string &id_or_mesh_file) const; // as in the record of a cut
    int         count() const { return m_managed && m_data.contains("links") ? int(m_data.at("links").size()) : 0; }
    std::string id(int link) const;
    std::string mesh_file(int link) const;
    const Json &applied_fingerprint(int link) const; // null when there is none
    std::string source_entry(int link) const;     // where the project has a copy of the mesh file, or empty
    std::string new_source_entry(int link) const; // where a new copy goes
    // For links that do not say where the copy is: what `before`, the link data in the project, says. True if any did.
    bool        inherit_source_entries(const LinkData &before);
    // The caller does not have to know all fields of `bind`. An entry without `bind` gets all of it.
    bool        inherit_binding(const LinkData &before);
    // For links that are new to the project: until now it kept the mesh file under the name of the part. `entries` of the archive.
    bool        adopt_source_entries(const LinkData &before, const std::vector<std::string> &entries);

    // `forget_revision`: nobody said which revision of the source the new mesh is.
    void set_applied(int link, const Json &fingerprint, const Slic3r::Vec3d &center, const std::string &source_entry, const std::string &by, bool forget_revision);
    // Takes back what a caller says about a part that was not updated after all: the entry of `before`, if there is one.
    void restore(int link, const LinkData &before);
    void bind(int link, const std::vector<PartRef> &parts);
    void bind_pieces(int link, const Json &pieces);
    // Pieces that have an older shape than the link says: a list of { guid, name }.
    void        set_left(int link, const Json &pieces);
    const Json &left(int link) const;

private:
    // For every change of a link. It can be one of the guids.
    Json &link(int i)
    {
        m_guids.reset();
        m_not_this.reset();
        return m_data["links"][size_t(i)];
    }
    using Names = std::set<std::pair<std::string, int>>; // of links. Only restore() can bring one twice, and then the first link counts.
    static int first_of(const Names &names, const std::string &name); // -1 = none

    Names                                             m_ids, m_files; // files and guids in lower case
    mutable std::optional<std::map<std::string, int>> m_guids;        // made when somebody asks
    mutable std::optional<std::set<std::pair<int, std::string>>> m_not_this; // link and guid, made in the same way

    Json m_data;
    bool m_managed = false;
    std::set<const Part *>      m_left_out;
    std::map<const Part *, int> m_assigned;
};

} // namespace Onslicer

#endif
