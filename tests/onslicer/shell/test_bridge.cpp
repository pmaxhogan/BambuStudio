#include <catch2/catch.hpp>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <fstream>
#include <set>

#include "deep_text.hpp"
#include "onslicer/shell/Bridge.hpp"

using namespace Onslicer;
using json = nlohmann::json;

#ifdef _WIN32
static const std::string ROOT = "C:/library/";
#else
static const std::string ROOT = "/library/";
#endif

static HostMessage parse(const std::string &type, const json &payload)
{
    return parse_host_message(json{ { "v", 1 }, { "id", "p1" }, { "type", type }, { "payload", payload } }.dump());
}

TEST_CASE("Messages from the page", "[bridge]")
{
    CHECK(parse("host.ready", json::object()).type == HostMessage::Ready);
    CHECK(parse("host.ready", json::object()).id == "p1");
    CHECK(parse("host.focus", json::object()).type == HostMessage::Focus);
    CHECK(parse_host_message(R"({"v":1,"type":"host.focus"})").type == HostMessage::Focus);

    const HostMessage open = parse("host.openProject", { { "path", ROOT + "a b/part.3MF" } });
    CHECK(open.type == HostMessage::OpenProject);
    CHECK(open.path == ROOT + "a b/part.3MF");

    const HostMessage saved = parse("host.saveTemplate", { { "path", ROOT + "data/onslicer-template.3mf" } });
    CHECK(saved.type == HostMessage::SaveTemplate);
    CHECK(saved.path == ROOT + "data/onslicer-template.3mf");

    const HostMessage reload = parse("host.reloadLinked",
                                     { { "projectPath", ROOT + "p.3mf" },
                                       { "updates", { { { "linkId", "l_1" }, { "oldFile", ROOT + "prev/l_1.stl" }, { "newFile", ROOT + "bracket.stl" }, { "link", { { "id", "l_1" } } } } } } });
    REQUIRE(reload.type == HostMessage::ReloadLinked);
    REQUIRE(reload.updates.size() == 1);
    CHECK(reload.path == ROOT + "p.3mf");
    CHECK(reload.updates[0].link_id == "l_1");
    CHECK(reload.updates[0].new_file == ROOT + "bracket.stl");
    CHECK(reload.updates[0].link["id"] == "l_1");

    CHECK(reload.answers.when_moved.empty());
    json again = { { "projectPath", ROOT + "p.3mf" },
                   { "updates", { { { "linkId", "l_1" }, { "oldFile", nullptr }, { "newFile", ROOT + "bracket.stl" }, { "link", json::object() } } } },
                   { "answers", { { "whenMoved", "follow" }, { "whenUnsure", nullptr } } } };
    CHECK(parse("host.reloadLinked", again).updates[0].old_file.empty());
    CHECK(parse("host.reloadLinked", again).answers.when_moved == "follow");
    CHECK(parse("host.reloadLinked", again).answers.when_unsure.empty());
    again["answers"]["whenUnsure"] = "maybe";
    CHECK(parse("host.reloadLinked", again).type == HostMessage::Invalid);

    json added = { { "projectPath", ROOT + "p.3mf" }, { "parts", { { { "file", ROOT + "a.stl" }, { "copies", 3 }, { "link", { { "id", "l_1" } } } }, { { "file", ROOT + "b.stl" }, { "link", { { "id", "l_2" } } } } } } };
    REQUIRE(parse("host.addParts", added).type == HostMessage::AddParts);
    CHECK(parse("host.addParts", added).parts.size() == 2);
    CHECK(parse("host.addParts", added).parts[0].copies == 3);
    CHECK(parse("host.addParts", added).parts[1].copies == 1);
    CHECK(parse("host.addParts", added).one_object.empty());
    added["oneObject"] = "Bracket";
    CHECK(parse("host.addParts", added).one_object == "Bracket");
    added["parts"][0]["copies"] = 0;
    CHECK(parse("host.addParts", added).type == HostMessage::Invalid);

    const HostMessage notify = parse("host.notify", { { "level", "warning" }, { "title", "T" }, { "text", "x" } });
    CHECK(notify.type == HostMessage::Notify);
    CHECK(notify.level == "warning");
    CHECK(parse("host.updatesAvailable", { { "count", 3 }, { "projects", json::array() } }).count == 3);
    const HostMessage counts = parse("host.updatesAvailable", { { "count", 3 }, { "projects", { { { "path", ROOT + "p.3mf" }, { "count", 2 } } } } });
    CHECK(counts.projects == std::map<std::string, int>{ { ROOT + "p.3mf", 2 } });

    const HostMessage check = parse("host.webCheck", { { "url", "https://cad.onshape.com/documents" }, { "cookie", "aws-waf-token" } });
    CHECK(check.type == HostMessage::WebCheck);
}

TEST_CASE("Messages that are refused", "[bridge]")
{
    const auto refused = [](const HostMessage &message) { return message.type == HostMessage::Invalid && !message.error.empty(); };
    CHECK(refused(parse_host_message("")));
    CHECK(refused(parse_host_message("[]")));
    CHECK(refused(parse_host_message(R"({"v":2,"id":"a","type":"host.focus"})")));
    CHECK(parse_host_message(R"({"v":2,"id":"a","type":"host.focus"})").id == "a");
    CHECK(refused(parse_host_message(R"({"v":1,"type":"host.focus","payload":[]})")));
    CHECK(refused(parse_host_message(R"({"v":1,"type":5})")));
    CHECK(refused(parse("host.print", json::object())));

    CHECK(refused(parse("host.openProject", json::object())));
    CHECK(refused(parse("host.openProject", { { "path", "relative.3mf" } })));
    CHECK(refused(parse("host.openProject", { { "path", ROOT + "script.sh" } })));
    CHECK(refused(parse("host.openProject", { { "path", ROOT + "../x.3mf" } })));
    // It overwrites the file, so it must not be able to name a project of the user.
    CHECK(refused(parse("host.saveTemplate", { { "path", ROOT + "project.3mf" } })));
    CHECK(refused(parse("host.saveTemplate", { { "path", ROOT + "my onslicer-template.3mf" } })));
    CHECK(refused(parse("host.saveTemplate", { { "path", "onslicer-template.3mf" } })));
    CHECK(refused(parse("host.reloadLinked", { { "projectPath", ROOT + "p.3mf" }, { "updates", json::array() } })));
    CHECK(refused(parse("host.reloadLinked", { { "projectPath", ROOT + "p.3mf" }, { "updates", { 1 } } })));
    CHECK(refused(parse("host.addParts", { { "projectPath", ROOT + "p.3mf" }, { "parts", json::array() } })));
    CHECK(refused(parse("host.addParts", { { "projectPath", ROOT + "p.3mf" }, { "parts", { { { "file", ROOT + "a.stl" } } } } })));
    CHECK(refused(parse("host.addParts", { { "projectPath", ROOT + "p.3mf" }, { "parts", { { { "file", ROOT + "a.txt" }, { "link", { { "id", "l_1" } } } } } } })));
    CHECK(refused(parse("host.addParts", { { "projectPath", ROOT + "p.3mf" }, { "parts", { { { "file", ROOT + "a.stl" }, { "link", { { "id", 1 } } } } } } })));
    CHECK(refused(parse("host.notify", { { "level", "loud" }, { "title", "" }, { "text", "" } })));
    CHECK(refused(parse("host.notify", { { "level", "info" }, { "title", "" }, { "text", std::string(501, 'x') } })));
    CHECK(refused(parse("host.updatesAvailable", { { "count", -1 } })));
    CHECK(refused(parse("host.updatesAvailable", { { "count", "3" } })));

    // The page must not be able to read other cookies, such as the sign-in, or those of other sites.
    CHECK(refused(parse("host.webCheck", { { "url", "https://cad.onshape.com/" }, { "cookie", "session" } })));
    CHECK(refused(parse("host.webCheck", { { "url", "https://example.com/" }, { "cookie", "aws-waf-token" } })));
}

TEST_CASE("Names with control characters are refused", "[bridge]")
{
    const auto add = [](const std::string &name, const std::string &file, const json &link) {
        return parse("host.addParts", { { "projectPath", ROOT + "p.3mf" }, { "oneObject", name }, { "parts", { { { "file", ROOT + file }, { "link", link } } } } }).type == HostMessage::AddParts;
    };
    const json link = { { "id", "l_1" }, { "source", { { "name", "Lid" } } } };
    CHECK(add("Bracket \xC3\xA4 \xE2\x82\xAC", "a.stl", link)); // other letters are fine
    for (const std::string bad : { "\n", "\r", "\t", "\x01", "\x1F", "\x7F", "\xE2\x80\xA8", "\xE2\x80\xA9" }) {
        CHECK_FALSE(add("a" + bad + "b", "a.stl", link));
        CHECK_FALSE(add("a", "a" + bad + "b.stl", link));
        CHECK_FALSE(add("a", "a.stl", { { "id", "l_1" }, { "source", { { "name", "a" + bad } } } }));
        CHECK_FALSE(add("a", "a.stl", { { "id", "l_1" }, { "history", { { { "by", "a" + bad } } } } }));
        CHECK_FALSE(add("a", "a.stl", { { "id", "l_1" + bad } }));
    }
    CHECK(add(std::string(200, 'x'), "a.stl", link));
    CHECK_FALSE(add(std::string(201, 'x'), "a.stl", link));
    CHECK_FALSE(add("a", std::string(201, 'x') + ".stl", link));
    CHECK_FALSE(add("a", "a.stl", { { "id", "l_1" }, { "source", { { "name", std::string(201, 'x') } } } }));
    CHECK(add("a", "a.stl", { { "id", "l_1" }, { "sig", std::string(300, 'x') } }));

    json update = { { "projectPath", ROOT + "p.3mf" }, { "updates", { { { "linkId", "l_1" }, { "newFile", ROOT + "a.stl" }, { "link", { { "name", "a\nb" } } } } } } };
    CHECK(parse("host.reloadLinked", update).type == HostMessage::Invalid);
}

TEST_CASE("Files on other computers and beside other projects", "[bridge]")
{
    for (const std::string path : { "//server/share/x.3mf", "\\\\server\\share\\x.3mf", "\\\\?\\C:\\x.3mf", "/\\server/x.3mf" })
        CHECK(parse("host.openProject", { { "path", path } }).type == HostMessage::Invalid);
    // A count only compares the path, and must not get lost for all other projects.
    UpdateCount count;
    CHECK(parse_update_count(json{ { "updatesAvailable", 1 }, { "perProject", { { { "path", "//server/share/x.3mf" }, { "count", 1 } } } } }.dump(), count));

    namespace fs = boost::filesystem;
    const fs::path root = fs::temp_directory_path() / fs::unique_path("onslicer-inside-%%%%%%%%");
    fs::create_directories(root / "project" / "sub");
    fs::create_directories(root / "project two");
    const std::string folder = (root / "project").string();
    CHECK(is_inside((root / "project" / "a.stl").string(), folder));
    CHECK(is_inside((root / "project" / "sub" / "a.stl").string(), folder));
    CHECK_FALSE(is_inside(folder, folder));
    CHECK_FALSE(is_inside((root / "a.stl").string(), folder));
    CHECK_FALSE(is_inside((root / "project two" / "a.stl").string(), folder));
    CHECK_FALSE(is_inside((root / "project" / ".." / "a.stl").string(), folder));
    CHECK_FALSE(is_inside((root / "project" / "a.stl").string(), ""));

    const std::string old_file = (root / "project" / "sub" / "old.stl").string(), outside = (root / "old.stl").string(), other = (root / "project two").string();
    CHECK(usable_old_file(old_file, { other, folder }).empty()); // not there
    for (const std::string &file : { old_file, outside })
        boost::nowide::ofstream(file, std::ios::binary) << "solid";
    CHECK(usable_old_file(old_file, { other, folder }) == old_file);
    CHECK(usable_old_file(old_file, { other }).empty());
    CHECK(usable_old_file(outside, { other, folder, "" }).empty());
    CHECK(usable_old_file("", { folder }).empty());
    CHECK(usable_old_file((root / "project" / "sub").string(), { folder }).empty());
#ifndef _WIN32
    fs::create_directory_symlink(root / "project two", root / "project" / "link");
    CHECK_FALSE(is_inside((root / "project" / "link" / "a.stl").string(), folder));
#endif
    boost::system::error_code ec;
    fs::remove_all(root, ec);
}

TEST_CASE("Pages", "[bridge]")
{
    CHECK(is_engine_page("http://127.0.0.1:5000/?embedded=1#token=a", 5000));
    CHECK(is_engine_page("http://127.0.0.1:5000/?embedded=1", 5000)); // the page takes the token out of its address
    CHECK_FALSE(is_engine_page("http://127.0.0.1:50001/", 5000));
    CHECK_FALSE(is_engine_page("http://127.0.0.1:5000.example.com/", 5000));
    CHECK_FALSE(is_engine_page("http://127.0.0.1:5000@example.com/", 5000));
    CHECK_FALSE(is_engine_page("http://127.0.0.1:0/", 0));

    CHECK(is_onshape_page("https://onshape.com"));
    CHECK(is_onshape_page("https://CAD.onshape.com/x?y"));
    CHECK_FALSE(is_onshape_page("http://cad.onshape.com/"));
    CHECK_FALSE(is_onshape_page("https://notonshape.com/"));
    CHECK_FALSE(is_onshape_page("https://onshape.com.example.com/"));
    CHECK_FALSE(is_onshape_page("https://onshape.com@example.com/"));
    CHECK_FALSE(is_onshape_page("https://example.com/#.onshape.com"));
    CHECK_FALSE(is_onshape_page("https://example.com\\.onshape.com/"));
}

TEST_CASE("Messages to the page", "[bridge]")
{
    CHECK(result_message("p1", true) == json{ { "v", 1 }, { "type", "host.result" }, { "id", "p1" }, { "ok", true } });
    CHECK(result_message("p1", false, "no")["error"] == "no");
    CHECK(project_changed_message("", "", false)["payload"] == json{ { "path", nullptr }, { "projectId", nullptr }, { "dirty", false } });
    CHECK(project_changed_message("/a.3mf", "p_1", true)["payload"] == json{ { "path", "/a.3mf" }, { "projectId", "p_1" }, { "dirty", true } });

    // Messages that are only accepted, but not acted on yet, must not be listed.
    const json ready = ready_message("p1", false);
    CHECK(ready["ok"] == true);
    CHECK(std::count(ready["methods"].begin(), ready["methods"].end(), "host.saveTemplate") == 1);
    CHECK(std::count(ready["methods"].begin(), ready["methods"].end(), "host.reloadLinked") == 0);
    CHECK(ready_message("p1", true)["methods"].size() == ready["methods"].size() + 2);
    CHECK(theme_message(true)["payload"]["dark"] == true);

    const json applied = apply_result_message("/p.3mf", { { "l_1", "updated", "", { "w" } }, { "l_2", "declined", "" }, { "l_3", "refused", "bad", {}, "cut-not-recorded" } });
    CHECK(applied["payload"]["results"][0]["ok"] == true);
    CHECK(applied["payload"]["results"][0]["warnings"] == json{ "w" });
    CHECK(applied["payload"]["results"][1]["ok"] == false);
    CHECK(applied["payload"]["results"][1]["warnings"] == json::array());
    CHECK(applied["payload"]["results"][2]["error"] == "bad");
    CHECK(applied["payload"]["results"][2]["code"] == "cut-not-recorded");

    const json left = apply_result_message("/p.3mf", { { "l_1", "left-in-part", "bad" } })["payload"]["results"][0];
    CHECK((left["ok"] == false && left["status"] == "left-in-part" && left["error"] == "bad"));

    CHECK_FALSE(applied["payload"].contains("question"));

    const json moved = question_message("/p.3mf", std::vector<MovedPart>{ { "l_1", "a.stl", true, "s", "f" } });
    CHECK(moved["type"] == "host.applyResult");
    CHECK(moved["payload"]["results"] == json::array());
    CHECK(moved["payload"]["question"] == json{ { "kind", "moved" }, { "parts", { { { "linkId", "l_1" }, { "meshFile", "a.stl" }, { "cut", true }, { "stay", "s" }, { "follow", "f" } } } } });
    const json unsure = question_message("/p.3mf", std::vector<UnsurePart>{ { "l_1", "a.stl", { 1, 2, 3 }, {}, -1 } });
    CHECK(unsure["payload"]["question"]["kind"] == "unsure");
    CHECK(unsure["payload"]["question"]["parts"][0]["sizeBefore"] == json{ 1.0, 2.0, 3.0 });
    CHECK(unsure["payload"]["question"]["parts"][0]["sizeAfter"] == json::array());
    CHECK(unsure["payload"]["question"]["parts"][0]["stayed"].is_null());
    CHECK(unsure["payload"]["question"]["parts"][0]["code"] == "");
    const json replaced = question_message("/p.3mf", std::vector<UnsurePart>{ { "l_1", "a.stl", {}, {}, -1, "A body is gone.", "cut-body-replaced" } });
    CHECK(replaced["payload"]["question"]["parts"][0]["message"] == "A body is gone.");
    CHECK(replaced["payload"]["question"]["parts"][0]["code"] == "cut-body-replaced");

    // Line separators and broken text must not end the script early.
    const std::string script = deliver_script(result_message("p1", false, "a\xE2\x80\xA8" "b\xFF'\")"));
    for (const char c : script)
        CHECK((c >= 32 && c < 127));
    CHECK(script.find("\\u2028") != std::string::npos);
}

TEST_CASE("The engine tells how many parts have a newer version", "[bridge]")
{
    UpdateCount count;
    REQUIRE(parse_update_count(json{ { "version", 7 }, { "updatesAvailable", 3 }, { "perProject", { { { "path", ROOT + "p.3mf" }, { "count", 3 } } } }, { "lastCheck", nullptr } }.dump(), count));
    CHECK(count.total == 3);
    CHECK(count.projects == std::map<std::string, int>{ { ROOT + "p.3mf", 3 } });
    REQUIRE(parse_update_count(R"({"updatesAvailable":0,"perProject":[]})", count));
    CHECK((count.total == 0 && count.projects.empty() && count.to_front == 0));
    REQUIRE(parse_update_count(R"({"updatesAvailable":0,"perProject":[],"toFront":2,"changed":1})", count));
    CHECK(count.to_front == 2);
    CHECK_FALSE(parse_update_count("{}", count));
    CHECK_FALSE(parse_update_count("no json", count));
    CHECK_FALSE(parse_update_count(R"({"updatesAvailable":-1})", count));
}

TEST_CASE("A message that cannot be read still says whom to answer", "[bridge][deep]")
{
    const auto id = [](const std::string &text) {
        const HostMessage message = parse_host_message(text);
        CHECK(message.type == HostMessage::Invalid);
        CHECK(message.error == "not a JSON object");
        return message.id;
    };
    const std::string deep = deep_list();
    CHECK(id(R"({"v":1,"id":"a","type":"host.addParts","payload":{"x":)" + deep + "}}") == "a");
    CHECK(id(R"({"payload":{"id":"other","x":)" + deep + R"(},"id":"a"})") == "a"); // only the one at the top
    CHECK(id(R"({"v":1,"payload":")" + std::string(17 * 1024 * 1024, 'x') + R"(","id":"a"})") == "a");
    CHECK(id(R"({"id":"a","payload":{"cut)") == "a");
    CHECK(id(R"({"id":5,"payload":")" + deep + "x") == "");
    CHECK(id(R"({"id":["a"],"payload":)" + deep) == "");
    CHECK(id(R"(["id","a",)" + deep + "]") == "");
    CHECK(id("") == "");
}

TEST_CASE("A message that is nested too deep is refused", "[bridge][deep]")
{
    const auto message = parse_host_message(R"({"v":1,"id":"a","type":"host.focus","payload":{"x":)" + deep_list() + "}}");
    CHECK(message.type == HostMessage::Invalid);
    CHECK_FALSE(message.error.empty());
    UpdateCount count;
    CHECK_FALSE(parse_update_count(R"({"updatesAvailable":1,"x":)" + deep_list() + "}", count));
}

TEST_CASE("Each status of the contract is one that an older page can show", "[bridge]")
{
    std::ifstream file(ONSLICER_PROTOCOL_FILE);
    const json    protocol = json::parse(file, nullptr, false);
    REQUIRE(protocol.is_object());
    CHECK(protocol["host_to_page"]["host.applyResult"]["statuses"] == json(link_statuses()));

    // Such a page goes by "ok" alone and shows the error as it is.
    const std::set<std::string> good = { "updated", "unchanged" };
    for (const std::string &status : link_statuses())
        for (const std::string &error : { std::string(), std::string("A sentence.") }) {
            INFO(status << ", error: " << error);
            const json result = apply_result_message("/p.3mf", { { "l_1", status, error } })["payload"]["results"][0];
            CHECK(result["status"] == status);
            CHECK(result["ok"] == (good.count(status) == 1));
            if (good.count(status) == 0 && status != "declined")
                CHECK_FALSE(result["error"].get<std::string>().empty());
            if (!error.empty())
                CHECK(result["error"] == error);
        }
}

TEST_CASE("The contract file is valid and names every message", "[bridge]")
{
    std::ifstream file(ONSLICER_PROTOCOL_FILE);
    const json    protocol = json::parse(file, nullptr, false);
    REQUIRE(protocol.is_object());
    for (const char *type : { "host.ready", "host.openProject", "host.saveTemplate", "host.reloadLinked", "host.addParts", "host.notify", "host.focus", "host.updatesAvailable", "host.webCheck" }) {
        CHECK(protocol["page_to_host"].contains(type));
        CHECK(parse(type, json::object()).error != "unknown type");
    }
    for (const char *type : { "host.result", "host.projectChanged", "host.applyResult", "host.theme" })
        CHECK(protocol["host_to_page"].contains(type));
}
