#ifndef ONSLICER_CUT_LINKS_HPP
#define ONSLICER_CUT_LINKS_HPP

#include "CutRefresh.hpp"
#include "LinkData.hpp"
#include "MeshLooks.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace Onslicer {

// Which link the pieces of a cut belong to. The record has the name that their mesh file had at the time of the cut, and a
// link can have another file name now. So a link that knows one of the pieces counts, and the name only when no link does.
// Different files can have had the same name. The second one is "a.stl~2" in the record then, but the first one can be the one
// that has nothing to do with the link. So the name does not count for a link that knows pieces of another file in the record.
// A cut in the app gives new guids, so before the next update no link knows its pieces. Then the mesh file that the project keeps
// for the link is compared with the one that was cut: when it is the same, the link knows the pieces, else they are of another file.
// A copy of the link's own file can be "a.stl~2", too.
class CutLinks
{
public:
    // Only the guids that are bound now count, and the parts that are in the project. This tool records a file under the id of
    // its link, and such a file is known.
    CutLinks(const Project &project, const CutRecord &record, const LinkData &links, MeshLooks &looks);

    // The links that know a piece of this file. Two different files can have one name in the record, and then these can be several.
    const std::set<int> &that_know(const std::string &file) const;
    // The link whose data is about this file. The link with the name "a.stl" is not about "a.stl~2". -1 = none, or nobody can
    // tell, see unclear(). `names` can have more links.
    int link_of(const std::string &file, const LinkData &names) const;
    // The link that may have a say in it: also the one with the name "a.stl" for "a.stl~2", the first one of several, and the one of
    // unclear() files.
    int claimed_by(const std::string &file, const LinkData &names) const;
    // For one recorded piece: the link that knows it, or else link_of() its file.
    int link_of_piece(const std::string &guid, const std::string &file, const LinkData &links) const;
    bool has_pieces(const std::string &file) const { return m_files.count(file) > 0; } // in the project now
    // No link knows a piece of this file, and this link knows pieces of others, or its mesh file is another one.
    bool is_other_file(const std::string &file, int link) const { return that_know(file).empty() && (m_know.count(link) > 0 || m_others.count({ link, file }) > 0); }
    // The files with pieces in the project that no link knows and that the name of this link stands for. Nobody can tell which
    // one of several belongs to it. Empty when there are not several, or when the link knows a piece.
    std::vector<std::string> unclear(int link, const LinkData &names) const;
    // Whether there are such files, and whether this is one of them. These do not go through the files.
    bool is_unclear(int link, const LinkData &names) const;
    bool is_unclear(const std::string &file, int link, const LinkData &names) const;

private:
    void compare(const Project &project, const CutRecord &record, const LinkData &links, MeshLooks &looks);
    // The names that stand for the link, in lower case: its mesh file, if no other link has it before, and its id.
    static std::set<std::string> names_of(int link, const LinkData &names);

    std::map<std::string, std::set<int>>  m_links;  // by the name in the record
    std::set<std::string>                 m_files;  // with a piece in the project
    std::set<int>                         m_know;   // the links that know a piece
    std::set<std::pair<int, std::string>> m_others; // link and file: they have one name, but the mesh of the link is another one
    std::map<std::string, std::vector<std::string>> m_unknown; // files that no link knows, by their name without a number, in lower case
    std::map<std::pair<int, std::string>, size_t>   m_other_count; // of m_others, by link and that name
};

} // namespace Onslicer

#endif
