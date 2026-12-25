#ifndef slic3r_GUI_Onslicer_PartActions_hpp_
#define slic3r_GUI_Onslicer_PartActions_hpp_

#include <nlohmann/json.hpp>

#include "onslicer/shell/Bridge.hpp"

namespace Slic3r { namespace GUI {

class Plater;

namespace Onslicer {

// Whether this build can change the parts of the open project.
bool can_change_parts();

// Why this message cannot be carried out now, or an empty text.
// engine_folder: where the engine writes files for the app, or empty.
std::string why_not(Plater &plater, const ::Onslicer::HostMessage &message, const std::string &engine_folder);

// host.reloadLinked and host.addParts. Return the message host.applyResult. Each is one undo step. Main thread only, and not
// from inside an event of a web view.
nlohmann::json reload_linked(Plater &plater, const ::Onslicer::HostMessage &message, const std::string &engine_folder);
nlohmann::json add_parts(Plater &plater, const ::Onslicer::HostMessage &message);

}}} // namespace Slic3r::GUI::Onslicer

#endif
