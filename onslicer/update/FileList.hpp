#ifndef onslicer_update_FileList_hpp_
#define onslicer_update_FileList_hpp_

// Every package has a list of its files. What is in the app's folder and not on that list belongs to the user, and an
// update would take it away with the old version. The packaging calls `onslicer-updater --write-file-list`, so the list
// is written and read by the same code.
//
// The format must stay readable for installed versions: UTF-8, one path per line, relative to the app folder, with '/'.

#include <filesystem>
#include <string>
#include <vector>

namespace Slic3r { namespace Onslicer {

// onslicer-files.txt in the app folder, on macOS in Contents/Resources.
std::filesystem::path file_list_in(const std::filesystem::path &app);

bool write_file_list(const std::filesystem::path &app, std::string &error);

// `extra`: files, links and anything else that is not a plain folder, when the list does not name it. `missing`: listed and
// not there. False when there is no list or a folder cannot be read; then nothing is known.
bool compare_with_list(const std::filesystem::path &app, std::vector<std::string> &extra, std::vector<std::string> &missing, std::string &error);

// Empty when an update may take this folder away. Otherwise the reason, for the user.
std::string why_not_replaceable(const std::filesystem::path &app);

}} // namespace Slic3r::Onslicer

#endif // onslicer_update_FileList_hpp_
