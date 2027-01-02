#include "UpdateNotice.hpp"

#include <iterator>

namespace Onslicer {

int UpdateNotice::count_of(const std::string &project) const
{
    if (project.empty())
        return 0;
    for (const auto &entry : m_projects) // as paths: on Windows both kinds of slashes occur
        if (boost::filesystem::path(entry.first) == boost::filesystem::path(project))
            return entry.second;
    return 0;
}

UpdateNotice::Notice UpdateNotice::counted(int total, const std::map<std::string, int> &projects)
{
    const int total_before = m_total;
    const int open_before  = count_of(m_open);
    m_total                = total;
    m_projects             = projects;
    const int open_now     = count_of(m_open);
    // Another number for a project is news again.
    for (auto told = m_told.begin(); told != m_told.end();)
        told = count_of(told->first.string()) == told->second ? std::next(told) : m_told.erase(told);
    if (open_now > open_before) {
        m_told[m_open] = open_now;
        return { open_now, true };
    }
    if (m_total > total_before) {
        for (const auto &entry : m_projects) // all of the total are in this project: that is told now
            if (entry.second == m_total)
                m_told[entry.first] = entry.second;
        return { m_total, false };
    }
    return {};
}

UpdateNotice::Notice UpdateNotice::opened(const std::string &project)
{
    if (project == m_open)
        return {};
    m_open          = project;
    const int count = count_of(project);
    if (count == 0)
        return {};
    int &told = m_told[project];
    if (told == count)
        return {};
    told = count;
    return { count, true };
}

} // namespace Onslicer
