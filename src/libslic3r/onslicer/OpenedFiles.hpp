#ifndef slic3r_onslicer_OpenedFiles_hpp_
#define slic3r_onslicer_OpenedFiles_hpp_

// The model files that were opened since the program started. The fork's code reads a path that comes from a project only
// when it is one of these, or when the user clicked for it.

#include <string>

namespace Slic3r { namespace Recut {

void note_opened(const std::string &path);  // called by Model::read_from_file() and read_from_step(), from any thread
bool was_opened(const std::string &path);   // compares the text and does not look at the disk

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_OpenedFiles_hpp_
