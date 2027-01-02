#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "deep_text.hpp"
#include "libslic3r/onslicer/Json.hpp"
#include "onslicer/shell/LinkFile.hpp"
#include "onslicer/shell/PlainLog.hpp"

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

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

    const auto drop = [&file](std::vector<std::string> entries, const std::function<bool(const std::string &)> &parts) { return drop_replaced_links(file, entries, parts) == Dropped::Done; };
    CHECK_FALSE(drop({ R"({"id":"l_new"})", R"({"id":"l_new","request_key":""})", "broken" }, has_part)); // no key, no match
    CHECK_FALSE(drop({ R"({"id":"l_new","request_key":"k3"})" }, has_part));
    CHECK_FALSE(drop({ R"({"id":"l_gone","request_key":"k1"})" }, has_part)); // the same link comes back
    CHECK_FALSE(drop({ again }, [](const std::string &) { return true; }));
    CHECK(read() == text);

    CHECK(drop({ again }, has_part));
    const auto data = nlohmann::json::parse(read());
    CHECK(data["links"] == nlohmann::json::parse(R"([{"id":"l_used","request_key":"k1","more":{"a":2}},{"id":"l_else","request_key":"k2"},{"id":"l_none"}])"));
    CHECK(data["other"] == nlohmann::json::parse("[1]"));
    CHECK_FALSE(drop({ again }, has_part)); // nothing left to do

    const std::string newer = R"({"schema":"onslicer.link/2","links":[{"id":"l_gone","request_key":"k1"}]})";
    write(newer);
    CHECK_FALSE(drop({ again }, has_part));
    CHECK(read() == newer);
    std::vector<std::string> entries{ again };
    CHECK(drop_replaced_links(folder / "missing.json", entries, has_part) == Dropped::Nothing);
    fs::remove_all(folder);
}

#ifndef _WIN32
TEST_CASE("Link data that cannot be written stays as it was", "[linkfile]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    fs::create_directories(file.parent_path());
    const std::string text = R"({"schema":"onslicer.link/1","links":[{"id":"l_gone","request_key":"k1","bind":{"not_this":["g1"]}},{"id":"l_else","request_key":"k2","more":")" + std::string(100000, 'x') + "\"}]}";
    boost::nowide::ofstream(file.string(), std::ios::binary) << text;
    const std::vector<std::string> before{ R"({"id":"l_new","request_key":"k1"})" };
    std::vector<std::string>       entries = before;

    // As on a full disk: each file may only get this long.
    rlimit limit;
    REQUIRE(::getrlimit(RLIMIT_FSIZE, &limit) == 0);
    const auto on_limit = std::signal(SIGXFSZ, SIG_IGN);
    rlimit     small    = limit;
    small.rlim_cur      = 1000;
    REQUIRE(::setrlimit(RLIMIT_FSIZE, &small) == 0);
    const Dropped result   = drop_replaced_links(file, entries, [](const std::string &) { return false; });
    const bool    restored = ::setrlimit(RLIMIT_FSIZE, &limit) == 0;
    std::signal(SIGXFSZ, on_limit);
    REQUIRE(restored);

    CHECK(result == Dropped::Failed);
    CHECK(entries == before);
    boost::nowide::ifstream stream(file.string(), std::ios::binary);
    CHECK((std::string(std::istreambuf_iterator<char>(stream), {}) == text)); // too long to be printed
    stream.close();
    CHECK(std::distance(fs::directory_iterator(file.parent_path()), fs::directory_iterator()) == 1); // nothing is left beside it
    fs::remove_all(folder);
}
#endif

TEST_CASE("A new link takes over what is known about parts that are not its own", "[linkfile]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    fs::create_directories(file.parent_path());
    using nlohmann::json;
    const std::string used = R"({"id":"l_used","request_key":"k1","bind":{"guids":["g9"],"not_this":["g4"],"newer":{"a":1}}})";
    boost::nowide::ofstream(file.string(), std::ios::binary)
        << R"({"schema":"onslicer.link/1","links":[)"
           R"({"id":"l_1","request_key":"k1","bind":{"guids":["g0"],"pieces":[{"guid":"p0"}],"object_names":["old"],"not_this":["g1","G2"],"left":[{"guid":"g7","name":"half"}],"newer":true}},)"
           R"({"id":"l_2","request_key":"k2","bind":{"not_this":["g3"]}},{"id":"l_3","request_key":"k3"},{"id":"l_4","request_key":"k4","bind":5},)" + used + "]}";

    const std::string        other = R"({"id":"n_5","request_key":"k5"})", plain = R"({"id":"n_3","request_key":"k3"})", odd = R"({"id":"n_4","request_key":"k4"})";
    std::vector<std::string> entries{ R"({"id":"n_1","request_key":"k1"})",
                                      R"({"id":"n_2","request_key":"k1","bind":{"guids":["n0"],"not_this":["g2","g6"],"left":[{"guid":"g8"}],"newer":false}})", other, plain, odd, "broken" };
    CHECK(drop_replaced_links(file, entries, [](const std::string &id) { return id == "l_used"; }) == Dropped::Done);
    REQUIRE(entries.size() == 6);
    // Not the parts of the old link: those are gone, and the new parts must not count as its parts.
    CHECK(json::parse(entries[0]) == json::parse(R"({"id":"n_1","request_key":"k1","bind":{"not_this":["g1","G2"],"left":[{"guid":"g7","name":"half"}],"newer":true}})"));
    CHECK(json::parse(entries[1]) == json::parse(R"({"id":"n_2","request_key":"k1","bind":{"guids":["n0"],"not_this":["g2","g6","g1"],"left":[{"guid":"g8"}],"newer":false}})"));
    CHECK(json::parse(entries[2]) == json::parse(other));
    CHECK(json::parse(entries[3]) == json::parse(plain));
    CHECK(json::parse(entries[4]) == json::parse(odd));
    CHECK(entries[5] == "broken");

    // The links that stay have all their fields.
    boost::nowide::ifstream stream(file.string(), std::ios::binary);
    const json              links = json::parse(stream)["links"];
    REQUIRE(links.size() == 2);
    CHECK(links[0]["id"] == "l_2");
    CHECK(links[1] == json::parse(used));
    stream.close();
    fs::remove_all(folder);
}

TEST_CASE("A new link takes over long lists without comparing each with each", "[linkfile][count]")
{
    // Three links go for the one entry.
    static constexpr int Guids = 2000; // Visual C++ wants a capture for one that is not static
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    fs::create_directories(file.parent_path());
    using nlohmann::json;
    const auto list = [](const std::string &name) {
        json out = json::array({ 5, { { "guid", name } } });
        for (int i = 0; i < Guids; ++i)
            out.push_back(name + std::to_string(i));
        return out;
    };
    json data = { { "schema", "onslicer.link/1" }, { "links", json::array() } };
    data["links"].push_back({ { "id", "l_1" }, { "request_key", "k1" }, { "bind", { { "not_this", list("G-") } } } });
    data["links"].push_back({ { "id", "l_2" }, { "request_key", "k1" }, { "bind", { { "not_this", list("g-") } } } });
    data["links"].push_back({ { "id", "l_3" }, { "request_key", "k1" }, { "bind", { { "not_this", list("h-") } } } });
    boost::nowide::ofstream(file.string(), std::ios::binary) << data.dump();
    std::vector<std::string> entries { R"({"id":"n_1","request_key":"k1","bind":{"not_this":["g-7","own"]}})" };
    const size_t             before = noes_read();
    CHECK(drop_replaced_links(file, entries, [](const std::string &) { return false; }) == Dropped::Done);
    const size_t             read = noes_read() - before;
    std::printf("three lists of %d: %zu looked at, limit 5 times all\n", Guids, read);
    CHECK(read > 0);
    CHECK(read <= size_t(5 * 3 * Guids));

    json want = json::array({ "g-7", "own" });
    for (const json &one : list("G-"))
        if (one != "G-7")
            want.push_back(one);
    want.push_back({ { "guid", "g-" } });
    for (const json &one : list("h-"))
        if (one != 5)
            want.push_back(one);
    const bool as_wanted = json::parse(entries[0])["bind"]["not_this"] == want; // too long to print
    CHECK(as_wanted);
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

// Somebody else's project can have any bytes there, and the app asks these functions each second.
TEST_CASE("Damaged link data is refused or read, and never throws", "[linkfile][damaged]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    fs::create_directories(file.parent_path());
    const std::string good = R"({"schema":"onslicer.link/1","project_id":"p_1","links":[{"id":"l_1","request_key":"k1","bind":{"guids":["g\u00e4"],"not_this":["a",1.5e3]}},{"id":null,"x":true}]})";

    std::vector<std::string> damaged;
    for (size_t at = 0; at < good.size(); ++at) {
        damaged.push_back(good.substr(0, at)); // cut off
        damaged.push_back(good.substr(0, at) + good.substr(at + 1));
        for (const char c : { '\0', '"', '\\', '{', '}', '[', ']', ',', ':', '9', '\x80', '\xff' })
            damaged.push_back(good.substr(0, at) + c + good.substr(at + 1));
    }
    size_t refused = 0;
    for (const std::string &text : damaged) {
        std::string what = "the links";
        try {
            const std::string links = current_links(text, { "l_1" });
            link_trouble(true, text, links);
            refused += links.empty();
            if (!links.empty() && !nlohmann::json::parse(links)["links"].is_array())
                FAIL_CHECK("not what the engine reads: " << links);
            what = "the file";
            boost::nowide::ofstream(file.string(), std::ios::binary).write(text.data(), std::streamsize(text.size()));
            read_project_id(file);
            std::vector<std::string> entries{ R"({"id":"l_new","request_key":"k1"})" };
            drop_replaced_links(file, entries, [](const std::string &) { return false; });
        } catch (const std::exception &problem) {
            FAIL_CHECK(what << " threw " << problem.what());
        }
    }
    CHECK(refused > damaged.size() / 2);
    CHECK(refused < damaged.size()); // some are still JSON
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

    for (const char *unknown : { R"({"schema":"onslicer.link/2","links":[]})", R"({"schema":"onslicer.link/1","links":{}})", "[]", "{ broken" })
        CHECK(current_links(unknown, {}).empty());
    CHECK(json::parse(current_links(R"({"schema":"onslicer.link/1"})", {})) == json{ { "links", json::array() }, { "withoutPart", json::array() } });
}

TEST_CASE("A project with too many links loses none of them", "[linkfile]")
{
    // The app finds the part of no link in such a file, so each link would look like one of a deleted part.
    const auto no_part = [](const std::string &) { return false; };
    const auto data    = [](size_t count) {
        nlohmann::json links = nlohmann::json::array();
        for (size_t i = 0; i < count; ++i)
            links.push_back({ { "id", "l_" + std::to_string(i) }, { "request_key", i < 2 ? "k1" : "k" + std::to_string(i + 10) } });
        return nlohmann::json{ { "schema", "onslicer.link/1" }, { "links", links } }.dump();
    };
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    fs::create_directories(file.parent_path());
    const auto write = [&file](const std::string &text) { boost::nowide::ofstream(file.string(), std::ios::binary) << text; };
    const auto read  = [&file] {
        boost::nowide::ifstream stream(file.string(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    std::vector<std::string> entries{ R"({"id":"l_new","request_key":"k1"})" };

    const std::string most = data(MaxLinks), more = data(MaxLinks + 1);
    write(more);
    CHECK((drop_replaced_links(file, entries, no_part) == Dropped::Nothing));
    CHECK((read() == more)); // in brackets: a failure does not print the file
    CHECK(current_links(more, {}).empty());
    CHECK((link_trouble(true, more, current_links(more, {})) == LinkTrouble::NotReadable));

    write(most);
    CHECK((link_trouble(true, most, current_links(most, {})) == LinkTrouble::None));
    CHECK((drop_replaced_links(file, entries, no_part) == Dropped::Done));
    CHECK(nlohmann::json::parse(read())["links"].size() == MaxLinks - 2);
    fs::remove_all(folder);
}

TEST_CASE("Link data that would get too long to be read is not written", "[linkfile]")
{
    const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
    const fs::path file   = link_file(folder);
    fs::create_directories(file.parent_path());
    const auto write = [&file](const std::string &text) { boost::nowide::ofstream(file.string(), std::ios::binary) << text; };
    const auto read  = [&file] {
        boost::nowide::ifstream stream(file.string(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    // Another program may write it without spaces and line ends. With them each number gets a line of its own.
    const auto data = [](size_t numbers, const std::string &number) {
        std::string out = R"({"schema":"onslicer.link/1","links":[{"id":"l_gone","request_key":"k1","bind":{"not_this":["g1"]}},{"id":"l_other","new":[)" + number;
        for (size_t i = 1; i < numbers; ++i)
            out += "," + number;
        return out + "]}]}";
    };
    const auto        no_part = [](const std::string &) { return false; };
    const std::string again   = R"({"id":"l_new","request_key":"k1"})";
    // 1e9 is written as 1000000000.0, so this gets too long also without spaces.
    const std::string fits = data(1000, "1"), without_spaces = data(1700000, "1"), grows = data(1700000, "1e9");
    REQUIRE(without_spaces.size() < Slic3r::Recut::MaxJsonBytes / 4);
    REQUIRE(grows.size() < Slic3r::Recut::MaxJsonBytes / 2);

    std::vector<std::string> entries{ again };
    write(grows);
    open_plain_log(folder / "log");
    CHECK((drop_replaced_links(file, entries, no_part) == Dropped::TooLong));
    CHECK((read() == grows)); // in brackets: a failure does not print the file
    std::string log;
    std::getline(boost::nowide::ifstream((folder / "log" / "onslicer-app.log").string()), log, '\0');
    open_plain_log(fs::temp_directory_path() / "onslicer-log-end"); // so that this folder can go on Windows too
    CHECK_THAT(log, Catch::Contains("the link data was not written: it would have more than 16777216 bytes"));
    CHECK(entries == std::vector<std::string>{ again });

    write(fits);
    CHECK((drop_replaced_links(file, entries, no_part) == Dropped::Done));
    CHECK(nlohmann::json::parse(read())["links"].size() == 1);
    CHECK(entries != std::vector<std::string>{ again }); // it took over what the old link knew
    CHECK(std::count(entries.front().begin(), entries.front().end(), '\n') == 0);
    const std::string with_spaces = read();
    CHECK(std::count(with_spaces.begin(), with_spaces.end(), '\n') > 1000);

    write(without_spaces);
    entries = { again };
    CHECK((drop_replaced_links(file, entries, no_part) == Dropped::Done));
    const std::string short_text = read();
    CHECK(std::count(short_text.begin(), short_text.end(), '\n') == 1);
    CHECK(short_text.size() < without_spaces.size());
    CHECK((Slic3r::Recut::parse_json(short_text)["links"][0]["new"].size() == 1700000));

    SECTION("one byte decides")
    {
        const auto padded = [](size_t length) {
            return R"({"schema":"onslicer.link/1","links":[{"id":"l_gone","request_key":"k1"},{"id":"l_other","more":")" + std::string(length, 'x') + "\"}]}";
        };
        write(padded(1));
        entries = { again };
        REQUIRE((drop_replaced_links(file, entries, no_part) == Dropped::Done));
        const size_t most = Slic3r::Recut::MaxJsonBytes - fs::file_size(file) + 1;

        write(padded(most));
        CHECK((drop_replaced_links(file, entries, no_part) == Dropped::Done));
        CHECK(fs::file_size(file) == Slic3r::Recut::MaxJsonBytes);
        CHECK((Slic3r::Recut::parse_json(read()).is_object()));
        CHECK(read().find("\n  ") != std::string::npos);
        write(padded(most + 1));
        CHECK((drop_replaced_links(file, entries, no_part) == Dropped::Done));
        CHECK(fs::file_size(file) < Slic3r::Recut::MaxJsonBytes); // the spaces are gone
        CHECK((Slic3r::Recut::parse_json(read()).is_object()));
    }
    fs::remove_all(folder);
}

TEST_CASE("The user hears of link data that cannot be read, and of a newer version only when it is one", "[linkfile]")
{
    const auto trouble = [](const std::string &text) { return link_trouble(true, text, current_links(text, {})); };
    CHECK(trouble("") == LinkTrouble::None);
    CHECK(trouble(R"({"schema":"onslicer.link/1","links":[{"id":"l_1"}]})") == LinkTrouble::None);
    CHECK(trouble(R"({"schema":"onslicer.link/1"})") == LinkTrouble::None);

    CHECK(trouble(R"({"schema":"onslicer.link/2","links":[]})") == LinkTrouble::NewerVersion);
    CHECK(trouble(R"({"schema":"onslicer.link/10"})") == LinkTrouble::NewerVersion);

    for (const std::string &text : { std::string(R"({"schema":"onslicer.link/1","links":[{"id")"), std::string("{ broken"), std::string("[]"), std::string("{}"), std::string(R"({"schema":2})"),
                                     std::string(R"({"schema":"onslicer.link/1","links":{}})"), std::string(R"({"schema":"onslicer.link/"})"), std::string(R"({"schema":"onslicer.link/0"})"),
                                     std::string(R"({"schema":"onslicer.link/2b"})"), std::string(R"({"schema":"other/2"})"), R"({"schema":"onslicer.link/2","links":[)" + deep_list() + "]}" }) {
        INFO(text.substr(0, 60));
        CHECK((trouble(text) == LinkTrouble::NotReadable));
    }
    CHECK(link_trouble(false, "", "") == LinkTrouble::NotReadable); // too long, or it cannot be opened
}

TEST_CASE("Trouble with the link data is told once for each project", "[linkfile]")
{
    const std::string told = link_trouble_key(LinkTrouble::NotReadable, "/a.3mf", "");
    CHECK(link_trouble_key(LinkTrouble::NotReadable, "/a.3mf", "") == told);
    CHECK(link_trouble_key(LinkTrouble::NotReadable, "/b.3mf", "") != told); // of a file that cannot be read there is no text
    CHECK(link_trouble_key(LinkTrouble::NotReadable, "/a.3mf", "{") != told);
    CHECK(link_trouble_key(LinkTrouble::NewerVersion, "/a.3mf", "") != told);
}

TEST_CASE("Link data that is nested too deep is refused", "[linkfile][deep]")
{
    const auto        data = [](const std::string &link) { return R"({"schema":"onslicer.link/1","project_id":"p_1","links":[)" + link + "]}"; };
    const std::string deep = data(deep_list()), fine = data(deep_list(20));
    SECTION("what the engine is told")
    {
        CHECK(current_links(deep, {}).empty());
        CHECK_FALSE(current_links(fine, {}).empty());
    }
    SECTION("files")
    {
        const fs::path folder = fs::temp_directory_path() / fs::unique_path("onslicer-link-%%%%%%%%");
        const fs::path file   = link_file(folder);
        fs::create_directories(file.parent_path());
        const auto write = [&file](const std::string &text) { boost::nowide::ofstream(file.string(), std::ios::binary) << text; };
        const auto read  = [&file] {
            boost::nowide::ifstream stream(file.string(), std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(stream), {});
        };
        const auto no_part = [](const std::string &) { return false; };
        const std::string gone = R"({"id":"l_gone","request_key":"k1"})", again = R"({"id":"l_new","request_key":"k1"})";

        write(deep);
        CHECK(read_project_id(file).empty());
        write(fine);
        CHECK(read_project_id(file) == "p_1");

        const std::string deep_file = data(gone + "," + deep_list());
        write(deep_file);
        std::vector<std::string> entries{ again };
        CHECK(drop_replaced_links(file, entries, no_part) == Dropped::Nothing);
        CHECK(read() == deep_file);

        write(data(gone));
        entries = { R"({"id":"l_new","request_key":"k1","more":)" + deep_list() + "}" };
        CHECK(drop_replaced_links(file, entries, no_part) == Dropped::Nothing);
        CHECK(read() == data(gone));
        fs::remove_all(folder);
    }
}
