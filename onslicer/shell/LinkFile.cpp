#include "LinkFile.hpp"

#include <boost/nowide/fstream.hpp>

#include <nlohmann/json.hpp>

namespace Onslicer {

using json = nlohmann::json;

boost::filesystem::path link_file(const boost::filesystem::path &auxiliaries) { return auxiliaries / "Onshape" / "link.json"; }

std::string read_project_id(const boost::filesystem::path &link_file)
{
    boost::nowide::ifstream file(link_file.string(), std::ios::binary);
    const json              data = file ? json::parse(file, nullptr, false) : json();
    if (!data.is_object())
        return {};
    const auto schema = data.find("schema");
    const auto id     = data.find("project_id");
    if (schema == data.end() || *schema != "onslicer.link/1" || id == data.end() || !id->is_string())
        return {};
    return id->get<std::string>();
}

} // namespace Onslicer
