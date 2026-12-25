#ifndef slic3r_onslicer_OpenedFiles_hpp_
#define slic3r_onslicer_OpenedFiles_hpp_

// The model files that were opened since the program started. A project can name any path as the source of a part, also
// one on somebody's server, and even to look whether that file exists contacts the server. So a path that is read
// without a click that says so has to be one of these.

#include <string>

namespace Slic3r { namespace Recut {

void note_opened(const std::string &path);  // called by Model::read_from_file() and read_from_step(), from any thread
bool was_opened(const std::string &path);   // compares the text and does not look at the disk

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_OpenedFiles_hpp_
