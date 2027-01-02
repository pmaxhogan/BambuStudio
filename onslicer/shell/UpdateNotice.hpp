#ifndef ONSLICER_UPDATE_NOTICE_HPP
#define ONSLICER_UPDATE_NOTICE_HPP

// Decides when to tell the user that linked parts have a newer version in Onshape. Not about updates of the app.
// The same news is told once: again only when the number for a project has changed.

#include <map>
#include <string>

#include <boost/filesystem/path.hpp>

namespace Onslicer {

class UpdateNotice
{
public:
    struct Notice
    {
        int  count        = 0; // 0: nothing to say
        bool open_project = false; // the parts are in the project that is open
    };

    // The engine counted again. projects: path of a project file -> parts with a newer version.
    Notice counted(int total, const std::map<std::string, int> &projects);
    // Another project is open. Empty: one that was never saved.
    Notice opened(const std::string &project);

    int total() const { return m_total; }

private:
    int count_of(const std::string &project) const;

    int                        m_total = 0;
    std::map<std::string, int> m_projects;
    std::string                m_open;
    // What was told for a project. As paths: on Windows both kinds of slashes occur.
    std::map<boost::filesystem::path, int> m_told;
};

} // namespace Onslicer

#endif
