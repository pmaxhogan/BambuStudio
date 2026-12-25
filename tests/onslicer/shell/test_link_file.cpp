#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include "onslicer/shell/LinkFile.hpp"

using namespace Onslicer;
namespace fs = boost::filesystem;

TEST_CASE("Project id in the link data", "[linkfile]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    CHECK(read_project_id(file).empty());

    fs::create_directories(file.parent_path());
    const auto id_of = [&file](const std::string &text) {
        boost::nowide::ofstream(file.string(), std::ios::binary) << text;
        return read_project_id(file);
    };
    CHECK(id_of(R"({"schema":"onslicer.link/1","project_id":"p_1","links":[]})") == "p_1");
    CHECK(id_of(R"({"schema":"onslicer.link/2","project_id":"p_1"})").empty());
    CHECK(id_of(R"({"project_id":"p_1"})").empty());
    CHECK(id_of(R"({"schema":"onslicer.link/1","project_id":5})").empty());
    CHECK(id_of(R"({"schema":"onslicer.link/1"})").empty());
    CHECK(id_of("[1]").empty());
    CHECK(id_of("{ broken").empty());
    CHECK(id_of("").empty());
    fs::remove_all(folder);
}
