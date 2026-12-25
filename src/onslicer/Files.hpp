#ifndef ONSLICER_FILES_HPP
#define ONSLICER_FILES_HPP

#include <functional>
#include <string>

namespace Onslicer {

std::string read_file(const std::string &path);
void        write_file(const std::string &path, const std::string &content);
std::string sha256(const std::string &content); // hex

// A new private folder that is deleted with the object.
class TempFolder
{
public:
    TempFolder();
    ~TempFolder();
    TempFolder(const TempFolder &)            = delete;
    TempFolder &operator=(const TempFolder &) = delete;
    const std::string &path() const { return m_path; }

private:
    std::string m_path;
};

struct SaveOptions
{
    std::string backup_folder; // empty = .onslicer/backups beside the project
    int         keep_backups = 5; // older ones that this function made for the same project are deleted; 0 = keep all
    std::function<void()> before_replace; // for tests
};

// Puts a finished file, which must be in the same folder, in the place of the project. Keeps a copy of the old
// project and returns its path. Fails without changing anything when the project no longer has the expected hash.
std::string replace_project(const std::string &finished, const std::string &project, const std::string &expected_sha256, const SaveOptions &options);

// A name for the finished file in the folder of the project.
std::string temporary_name(const std::string &project);

} // namespace Onslicer

#endif
