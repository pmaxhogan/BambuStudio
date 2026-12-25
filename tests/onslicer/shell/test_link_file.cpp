#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <iterator>

#include <nlohmann/json.hpp>

#include "onslicer/shell/LinkFile.hpp"

using namespace Onslicer;
namespace fs = boost::filesystem;

TEST_CASE("A part that is added again replaces the link of the deleted one", "[linkfile]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    fs::create_directories(file.parent_path());
    const auto write = [&file](const std::string &text) { boost::nowide::ofstream(file.string(), std::ios::binary) << text; };
    const auto read  = [&file] {
        boost::nowide::ifstream stream(file.string(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    const std::string text = R"({"schema":"onslicer.link/1","project_id":"p_1","other":[1],"links":[)"
                             R"({"id":"l_gone","request_key":"k1"},{"id":"l_used","request_key":"k1","more":{"a":2}},{"id":"l_else","request_key":"k2"},{"id":"l_none"}]})";
    const auto has_part = [](const std::string &id) { return id == "l_used"; };
    const std::string again = R"({"id":"l_new","request_key":"k1"})";
    write(text);

    CHECK_FALSE(drop_replaced_links(file, { R"({"id":"l_new"})", R"({"id":"l_new","request_key":""})", "broken" }, has_part)); // no key, no match
    CHECK_FALSE(drop_replaced_links(file, { R"({"id":"l_new","request_key":"k3"})" }, has_part));
    CHECK_FALSE(drop_replaced_links(file, { R"({"id":"l_gone","request_key":"k1"})" }, has_part)); // the same link comes back
    CHECK_FALSE(drop_replaced_links(file, { again }, [](const std::string &) { return true; }));
    CHECK(read() == text);

    CHECK(drop_replaced_links(file, { again }, has_part));
    const auto data = nlohmann::json::parse(read());
    CHECK(data["links"] == nlohmann::json::parse(R"([{"id":"l_used","request_key":"k1","more":{"a":2}},{"id":"l_else","request_key":"k2"},{"id":"l_none"}])"));
    CHECK(data["other"] == nlohmann::json::parse("[1]"));
    CHECK_FALSE(drop_replaced_links(file, { again }, has_part)); // nothing left to do

    const std::string newer = R"({"schema":"onslicer.link/2","links":[{"id":"l_gone","request_key":"k1"}]})";
    write(newer);
    CHECK_FALSE(drop_replaced_links(file, { again }, has_part));
    CHECK(read() == newer);
    CHECK_FALSE(drop_replaced_links(folder / "missing.json", { again }, has_part));
    fs::remove_all(folder);
}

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
    CHECK(read_project_id(file, "p_0").empty());
    fs::remove(file);
    CHECK(read_project_id(file, "p_0").empty());

    fs::create_directory(file); // it is there, and no file that can be read
    CHECK(read_project_id(file, "p_0") == "p_0");
    fs::remove_all(folder);
}

TEST_CASE("The links that the open project has now", "[linkfile]")
{
    using nlohmann::json;
    CHECK(json::parse(current_links("", {})) == json{ { "links", json::array() }, { "withoutPart", json::array() } }); // no link data

    const json        links = json::parse(R"([{"id":"l_1","applied":{"sig":"a"},"new":[1]},{"id":"l_2"},{"no":"id"},5])");
    const std::string text  = json{ { "schema", "onslicer.link/1" }, { "links", links } }.dump();
    CHECK(json::parse(current_links(text, {})) == json{ { "links", links }, { "withoutPart", json::array() } });
    CHECK(json::parse(current_links(text, { "l_1", "l_2" })) == json{ { "links", links }, { "withoutPart", { "l_1", "l_2" } } });

    for (const char *unknown : { R"({"schema":"onslicer.link/2","links":[]})", R"({"schema":"onslicer.link/1"})", R"({"schema":"onslicer.link/1","links":{}})", "[]", "{ broken" })
        CHECK(current_links(unknown, {}).empty());
}
