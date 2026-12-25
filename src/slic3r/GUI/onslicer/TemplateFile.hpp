#ifndef slic3r_GUI_Onslicer_TemplateFile_hpp_
#define slic3r_GUI_Onslicer_TemplateFile_hpp_

#include <string>

namespace Slic3r { namespace GUI { namespace Onslicer {

// Writes a project without objects that has the selected printer, filaments and print settings. Does not touch the
// open project, and does not go through Plater::export_3mf, which would rename it. Returns the problem, or an empty text.
std::string save_template(const std::string &path);

}}} // namespace Slic3r::GUI::Onslicer

#endif
