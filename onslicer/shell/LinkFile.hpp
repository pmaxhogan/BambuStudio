#ifndef ONSLICER_LINK_FILE_HPP
#define ONSLICER_LINK_FILE_HPP

// Reads the link data that a linked project carries as Auxiliaries/Onshape/link.json.

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace Onslicer {

// With more, link.json counts as a file that cannot be read. The same number as Recut::MaxLinks: the app finds
// no part of a link in such a file, so nobody may take a link out of it because its part is gone.
constexpr size_t MaxLinks = 10000;

// Where it is in the folder with the auxiliary files of an open project.
boost::filesystem::path link_file(const boost::filesystem::path &auxiliaries);

// The id of the project, or an empty text when there is no link data that this version knows. `last` when the file is there
// but cannot be read now: another program may have it open for a moment. Never throws.
std::string read_project_id(const boost::filesystem::path &link_file, const std::string &last = {});

// For parts that are added again after the user deleted them: takes out each link that asks Onshape for the same as one of
// these new entries for links[] (the same request_key) and has no part any more. Two links for the same thing are fine as
// long as both have parts. The new entry takes over "bind" of the link that goes, except for the parts it had: not_this has parts
// of which somebody said that they are another one, and a newer version may have more. Nothing: there is no such link, or this
// version does not know the file. Failed: the file could not be written. TooLong: it would get too long to be read, which is
// in the log. After both the file is as it was, like the entries.
enum class Dropped { Nothing, Done, Failed, TooLong };
Dropped drop_replaced_links(const boost::filesystem::path &link_file, std::vector<std::string> &new_entries, const std::function<bool(const std::string &link_id)> &has_part);

// How often a No, one value of a list not_this, was looked at for that. For tests.
size_t noes_read();

// What the engine is told about the link data of the open project, see open_project in onslicer/bridge/protocol.json: a JSON
// object with links and withoutPart. link_data: the text of link.json, empty without link data. Empty when this version does
// not know the text, or when it is nested too deep or has too many links. Never throws.
std::string current_links(const std::string &link_data, const std::vector<std::string> &without_part);

// What the user has to know about the link data. readable: the app could read it at all. links: from current_links().
enum class LinkTrouble { None, NotReadable, NewerVersion };
LinkTrouble link_trouble(bool readable, const std::string &link_data, const std::string &links);
// For ToldOnce: another project with the same trouble is told again.
std::string link_trouble_key(LinkTrouble trouble, const std::string &project, const std::string &link_data);

} // namespace Onslicer

#endif
