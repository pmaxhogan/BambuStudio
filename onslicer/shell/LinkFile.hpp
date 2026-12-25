#ifndef ONSLICER_LINK_FILE_HPP
#define ONSLICER_LINK_FILE_HPP

// Reads the link data that a linked project carries as Auxiliaries/Onshape/link.json.

#include <string>

#include <boost/filesystem/path.hpp>

namespace Onslicer {

// Where it is in the folder with the auxiliary files of an open project.
boost::filesystem::path link_file(const boost::filesystem::path &auxiliaries);

// The id of the project, or an empty text when there is no link data that this version knows. Never throws.
std::string read_project_id(const boost::filesystem::path &link_file);

} // namespace Onslicer

#endif
