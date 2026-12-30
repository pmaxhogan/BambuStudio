#ifndef slic3r_onslicer_Copies_hpp_
#define slic3r_onslicer_Copies_hpp_

// Which part is a copy of which, by their guids, since the program started. The program gives a copy a guid of its own, so
// nothing else in the project tells that a part is the copy of a recorded piece and not another part of the same shape.
// The record of cuts keeps the ones that matter, see keep_copies().

#include <string>

namespace Slic3r {

class ModelObject;
class ModelVolume;

namespace Recut {

// Right after the copy got its new guid, from any thread. Does nothing when it still has the old one, or one is empty.
void note_copy(const ModelVolume &of, const ModelVolume &copy);
// All volumes of an object that was copied as a whole.
void note_copies(const ModelObject &of, const ModelObject &copy);
// The guid that a noted copy was made from; empty for others. That can be a copy, too.
std::string original_of(const std::string &guid);

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_Copies_hpp_
