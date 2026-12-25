#include "UpdateNotice.hpp"

#include <boost/filesystem/path.hpp>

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
    if (open_now > open_before)
        return { open_now, true };
    if (m_total > total_before)
        return { m_total, false };
    return {};
}

UpdateNotice::Notice UpdateNotice::opened(const std::string &project)
{
    if (project == m_open)
        return {};
    m_open          = project;
    const int count = count_of(project);
    return count > 0 ? Notice{ count, true } : Notice{};
}

} // namespace Onslicer
