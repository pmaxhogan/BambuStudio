#include "CutLinks.hpp"

#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()

#include <boost/algorithm/string/case_conv.hpp>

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
    const auto name_of = [](const std::string &file) { return boost::algorithm::to_lower_copy(Recut::file_name_of(file)); };
    for (const std::string &file : m_files)
        if (that_know(file).empty())
            m_unknown[name_of(file)].push_back(file);
    for (const auto &[link, file] : m_others)
        if (that_know(file).empty())
            ++m_other_count[{ link, name_of(file) }];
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
        if (link < 0)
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
    return is_other_file(file, link) || is_unclear(link, names) ? -1 : link;
}

int CutLinks::claimed_by(const std::string &file, const LinkData &names) const
{
    const std::set<int> &links = that_know(file);
    if (!links.empty())
        return *links.begin();
    const int link = names.find_key(Recut::file_name_of(file));
    return link >= 0 && names.id(link) != file && is_other_file(file, link) ? -1 : link;
}

std::set<std::string> CutLinks::names_of(int link, const LinkData &names)
{
    std::set<std::string> out;
    for (const std::string &name : { names.mesh_file(link), names.id(link) })
        if (!name.empty() && names.find_key(name) == link)
            out.insert(boost::algorithm::to_lower_copy(name));
    return out;
}

bool CutLinks::is_unclear(int link, const LinkData &names) const
{
    if (link < 0 || m_know.count(link))
        return false;
    size_t count = 0;
    for (const std::string &name : names_of(link, names))
        if (const auto files = m_unknown.find(name); files != m_unknown.end()) {
            const auto others = m_other_count.find({ link, name });
            count += files->second.size() - (others == m_other_count.end() ? 0 : others->second);
        }
    return count > 1;
}

bool CutLinks::is_unclear(const std::string &file, int link, const LinkData &names) const
{
    return m_files.count(file) > 0 && that_know(file).empty() && !is_other_file(file, link) && names.find_key(Recut::file_name_of(file)) == link && is_unclear(link, names);
}

std::vector<std::string> CutLinks::unclear(int link, const LinkData &names) const
{
    std::vector<std::string> out;
    if (is_unclear(link, names))
        for (const std::string &name : names_of(link, names))
            if (const auto files = m_unknown.find(name); files != m_unknown.end())
                for (const std::string &file : files->second)
                    if (!is_other_file(file, link))
                        out.push_back(file);
    return out;
}

int CutLinks::link_of_piece(const std::string &guid, const std::string &file, const LinkData &links) const
{
    const int bound = links.find_bound(guid);
    if (bound >= 0)
        return bound;
    const int link = link_of(file, links);
    return links.is_not_this(link, guid) ? -1 : link;
}

} // namespace Onslicer
