#ifndef slic3r_GUI_onslicer_LinkedParts_hpp_
#define slic3r_GUI_onslicer_LinkedParts_hpp_

// New meshes for parts of the open project that are linked to a CAD document, without any selection. The links are in
// Auxiliaries/Onshape/link.json, see libslic3r/onslicer/RecutLinks.hpp, where the types are explained.
//
// Main thread only, and not from inside an event of a web view. Only update_links() opens windows,
// to ask about old cuts and new bodies: other events of the app can run meanwhile.

#include "libslic3r/onslicer/RecutLinks.hpp"

#include <string>
#include <vector>

namespace Slic3r { namespace GUI {
class Plater;
namespace Onslicer {

using Recut::LinkedVolume;
using Recut::LinkResult;
using Recut::LinkState;
using Recut::LinkStatus;
using Recut::LinkUpdate;
using Recut::UpdateAnswers;
using Recut::WhenMoved;
using Recut::WhenUnsure;

// One result per update, in the same order. One undo step for all of them, none when no mesh changes. As long as one
// of them needs a decision nothing is done at all: call again with all updates and the answers.
std::vector<LinkResult> update_links(Plater &plater, const std::vector<LinkUpdate> &updates, const UpdateAnswers &answers = {});

// The parts and cut pieces of a link in the open project.
std::vector<LinkedVolume> find_link(Plater &plater, const std::string &link);

// The links of the open project as they are now, also after undo and redo. It can be asked again and again.
LinkState link_state(Plater &plater);

// After the mesh file of a new link was loaded as an object, or as a part of one: puts the entry for links[], a JSON
// text, into link.json and binds it to the parts of these objects that come from its mesh file. Call it while the undo
// snapshot of the loading is still open. False with an error text: link.json is as before, and
// the caller takes back the rest.
bool set_link(Plater &plater, const std::string &entry, const std::vector<size_t> &objects, std::string &error);

}}} // namespace Slic3r::GUI::Onslicer

#endif // slic3r_GUI_onslicer_LinkedParts_hpp_
