#ifndef ONSLICER_OWNERS_HPP
#define ONSLICER_OWNERS_HPP

#include "CutRefresh.hpp"
#include "LinkData.hpp"
#include "Verify.hpp"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Slic3r { namespace Recut { struct LinkPart; }}

namespace Onslicer {

// What a verdict of the plan of the app says about whose a part is.
enum class Ownership { Own, Asked, Other };
Ownership ownership_of(const Slic3r::Recut::LinkPart &part);

// A part in one piece, or the pieces of one cut, with only the name of a link.
struct SameName
{
    size_t object, part;
    int    link;
    bool   undecided; // nobody but a person can tell whether it is the linked part
    bool   compared;  // it has another shape; else nothing is left in the project to compare it with
    bool   bound;     // a part that does belong to the link is there as well
    bool   has_new_mesh = false; // it is the part of the link, which lists only others: the call has to note it
    std::string file; // of pieces: the key in the record, see CutRecord::split_names(). `object` and `part` are the first one then
};

// Whose the parts and the pieces of cuts are. The app decides that, with Recut::parts_of_links(), and there is no other rule here.
// The answer for a piece is one for all pieces of the same solid in the record. Different files can have one name in the record.
// When their pieces do not belong to the same links, each group gets a key of its own, see CutRecord::split_names(). `file` below
// is always such a key.
class Owners
{
public:
    // Loads the project, unless it has no link, or no part gets a new mesh (`asks`) and only the record matters. Throws when the app cannot
    // load it. Parts in one piece are assigned to their links, or left out of them. `new_meshes`:
    // of the links that get one. `old_files`: paths of the meshes from before, where the call has them. `options` for the plan.
    // `record` gets the keys.
    Owners(const std::string &path, const Project &project, CutRecord &record, LinkData &links, const std::map<int, const SourceMesh *> &new_meshes, const std::map<int, std::string> &old_files = {}, const Slic3r::Recut::Options &options = {},
           bool asks = true);

    const std::vector<SameName> &same_names() const { return m_same_names; } // in the order of the project
    // The project as the app loads it, for more looks at it. Null when nobody needed it.
    std::unique_ptr<LoadedProject> take_loaded() { return std::move(m_loaded); }

    const std::set<int> &links_of(const std::string &file) const { return find_in(m_own, file); } // several: an update would change them all
    // The one link of these pieces. -1 = none, or several, or nobody can tell. `names` can have more links than there were. A file
    // that is not in the record yet goes by its name.
    int  link_of(const std::string &file, const LinkData &names) const;
    // Also one of several.
    int  claimed_by(const std::string &file, const LinkData &names) const;
    int  link_of_piece(const std::string &guid, const std::string &file, const LinkData &links) const;
    bool has_pieces(const std::string &file) const { return m_files.count(file) > 0; } // in the project now
    // These pieces are of no link, and not in a question of this one either.
    bool is_other_file(const std::string &file, int link) const { return link >= 0 && has_pieces(file) && links_of(file).empty() && !is_asked(file, link); }
    bool is_asked(const std::string &file, int link) const { return find_in(m_asked, file).count(link) > 0; }
    const std::set<int> &asked_by(const std::string &file) const { return find_in(m_asked, file); } // the links that these pieces are in doubt for
    // After a Yes.
    void take(const std::string &file, int link)
    {
        m_asked[file].erase(link);
        m_own[file].insert(link);
    }
    // The pieces of the link have the name of another mesh file in the record, and nobody has said yet that they get this one.
    bool is_recorded_elsewhere(const std::string &file) const { return m_elsewhere.count(file) > 0; }
    // Links whose update the app refuses before it is sure whose the parts are, or for parts that it only takes by their name. This tool
    // has nothing that could go on there, so the reason counts here, too.
    struct Refused
    {
        std::string code, text; // of a finding
    };
    const std::map<int, Refused> &refused_links() const { return m_refused; }
    // The link of which this part or recorded piece only has the name, so that it is left, however the link knows its own part. -1: none.
    // It does not get a new mesh through another part that has the same one. With several such links it is the last of them.
    int only_name_of(size_t object, size_t part) const
    {
        const auto known = m_only_name.find({ object, part });
        return known == m_only_name.end() ? -1 : known->second;
    }
    // Why a part in one piece cannot be updated at all: Recut::LinkPart::code. Empty: it can.
    std::string refusal(size_t object, size_t part) const
    {
        const auto known = m_refusals.find({ object, part });
        return known == m_refusals.end() ? std::string() : known->second;
    }

private:
    using Links = std::map<std::string, std::set<int>>; // by the file
    static const std::set<int> &find_in(const Links &links, const std::string &file)
    {
        static const std::set<int> none;
        const auto                 known = links.find(file);
        return known == links.end() ? none : known->second;
    }

    Links                          m_own, m_asked;
    std::set<std::string>          m_files; // with a piece in the project
    std::set<std::string>          m_elsewhere;
    std::map<int, Refused>         m_refused;
    std::map<std::pair<size_t, size_t>, std::string> m_refusals;
    std::map<std::pair<size_t, size_t>, int> m_only_name;
    std::vector<SameName>          m_same_names;
    std::unique_ptr<LoadedProject> m_loaded;
};

} // namespace Onslicer

#endif
