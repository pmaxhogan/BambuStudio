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

// Windows does not open files with longer paths, and says no more than that they do not exist. 0 = no limit.
#ifdef _WIN32
constexpr size_t MaxPath = 259;
#else
constexpr size_t MaxPath = 0;
#endif
// These throw an error that says so. The first is for a file that is there or gets written as it is.
void check_path(const std::string &path, size_t limit = MaxPath);
// For a new or changed project: it is written under a longer name first, and with `in_place` it gets a backup.
void check_paths_to_write(const std::string &project, bool in_place, const std::string &backup_folder, size_t limit = MaxPath);

} // namespace Onslicer

#endif
