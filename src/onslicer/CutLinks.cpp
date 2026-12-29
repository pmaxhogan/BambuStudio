#include "CutLinks.hpp"

#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()

namespace Onslicer {

using namespace Slic3r;

CutLinks::CutLinks(const Project &project, const CutRecord &record, const LinkData &links)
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
            if (that_know(file).empty() && names.find_key(Recut::file_name_of(file)) == link)
                out.push_back(file);
    return out.size() > 1 ? out : std::vector<std::string>();
}

} // namespace Onslicer
