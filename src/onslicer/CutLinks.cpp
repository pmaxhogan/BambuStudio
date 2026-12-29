#include "CutLinks.hpp"

#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()

namespace Onslicer {

using namespace Slic3r;

CutLinks::CutLinks(const Project &project, const CutRecord &record, const LinkData &links, MeshLooks &looks)
{
    for (const Object &object : project.objects())
        for (const Part &part : object.parts)
            if (const auto recorded = record.file_of_guid.find(part.uuid); recorded != record.file_of_guid.end()) {
                m_files.insert(recorded->second);
                if (const int link = links.find_bound(part.uuid); link >= 0)
                    m_links[recorded->second].insert(link);
            }
    for (const std::string &file : m_files)
        if (const int link = links.find_key(file); link >= 0 && links.id(link) == file && !m_links.count(file))
            m_links[file].insert(link);
    for (const auto &[file, known] : m_links)
        m_know.insert(known.begin(), known.end());
    compare(project, record, links, looks);
}

void CutLinks::compare(const Project &project, const CutRecord &record, const LinkData &links, MeshLooks &looks)
{
    const auto read = [&project](const std::string &entry) -> const SourceMesh * {
        if (entry.empty() || !project.zip().has(entry))
            return nullptr;
        try {
            return &project.kept_mesh(entry);
        } catch (const Error &) { // then only the names are left
            return nullptr;
        }
    };
    std::map<std::string, std::vector<const RecordedSolid *>> solids;
    for (const RecordedSolid &solid : record.solids)
        solids[solid.file].push_back(&solid);
    std::vector<std::pair<int, std::string>> same;
    for (const std::string &file : m_files) {
        const int link = that_know(file).empty() ? links.find_key(Recut::file_name_of(file)) : -1;
        if (link < 0 || m_know.count(link))
            continue;
        const SourceMesh *kept = read(links.source_entry(link));
        if (!kept)
            continue;
        // One name can stand for several files in the record, and some bodies of a file say nothing about all of it. Pieces that were
        // updated since the cut can have a newer mesh than the link.
        bool is_same = false, is_other = true;
        for (const RecordedSolid *solid : solids[file]) {
            const SourceMesh *cut = solid->whole_file ? read(solid->entry) : nullptr;
            if (cut && looks.is_same_shape(*cut, *kept))
                is_same = true;
            else if (!cut || solid->was_updated)
                is_other = false;
        }
        if (is_same)
            same.emplace_back(link, file);
        else if (is_other)
            m_others.emplace(link, file);
    }
    for (const auto &[link, file] : same) {
        m_links[file].insert(link);
        m_know.insert(link);
    }
}

const std::set<int> &CutLinks::that_know(const std::string &file) const
{
    static const std::set<int> none;
    const auto                 known = m_links.find(file);
    return known != m_links.end() ? known->second : none;
}

int CutLinks::link_of(const std::string &file, const LinkData &names) const
{
    const std::set<int> &links = that_know(file);
    if (!links.empty())
        return links.size() == 1 ? *links.begin() : -1;
    const int link = names.find_key(file);
    if (link < 0 || names.id(link) == file)
        return link;
    return is_other_file(file, link) || !unclear(link, names).empty() ? -1 : link;
}

int CutLinks::claimed_by(const std::string &file, const LinkData &names) const
{
    const std::set<int> &links = that_know(file);
    if (!links.empty())
        return *links.begin();
    const int link = names.find_key(Recut::file_name_of(file));
    return link >= 0 && names.id(link) != file && is_other_file(file, link) ? -1 : link;
}

std::vector<std::string> CutLinks::unclear(int link, const LinkData &names) const
{
    std::vector<std::string> out;
    if (link >= 0 && !m_know.count(link))
        for (const std::string &file : m_files)
            if (that_know(file).empty() && !is_other_file(file, link) && names.find_key(Recut::file_name_of(file)) == link)
                out.push_back(file);
    return out.size() > 1 ? out : std::vector<std::string>();
}

int CutLinks::link_of_piece(const std::string &guid, const std::string &file, const LinkData &links) const
{
    const int bound = links.find_bound(guid);
    return bound >= 0 ? bound : link_of(file, links);
}

} // namespace Onslicer
