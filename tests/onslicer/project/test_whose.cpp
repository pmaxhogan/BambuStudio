// Whose a part or a piece is: the tool against the plan of the app, for each kind of link, of kept mesh and of parts with the name.
#include <catch2/catch.hpp>

#include "app_project.hpp"
#include "../recut/link_cases.hpp"

#include "onslicer/Owners.hpp"
#include "onslicer/Update.hpp"

#include "libslic3r/onslicer/Copies.hpp"

using namespace Fixtures;

namespace {

const std::string File = "part.stl", Linked = "guid-linked", Another = "guid-another", Gone = "guid-gone";

const std::vector<std::string> Lists{ "nothing", "guid", "pieces", "not-this", "not-this-gone" };
const std::vector<std::string> Keeps{ "none", "same", "other" };
const std::vector<std::string> Haves{ "whole", "two-equal", "two-different", "split", "own-pieces", "other-pieces", "pieces-no-id", "copy-only",
                                      "own-copy-only", "numbered", "own-and-other", "no-id-twice", "pieces-and-whole", "split-and-whole", "split-and-pieces",
                                      "numbered-and-plain", "capitals-and-plain", "whole-and-other-copy", "whole-and-other-pieces" };

indexed_triangle_set main_mesh() { return RT::box({ 0., 0., 0. }, { 60., 20., 12. }); }
indexed_triangle_set second_mesh() { return RT::box({ 0., 0., 0. }, { 58., 26., 12. }); }

// A project without a link, and the ids of its parts by what they are.
struct Base
{
    std::map<std::string, std::string> entries;
    std::vector<std::string>           wholes, pieces;
};

class Maker
{
public:
    void whole(const indexed_triangle_set &mesh, const std::string &guid)
    {
        ModelObject *object                          = m_project.import("whole" + std::to_string(m_at), { mesh });
        object->volumes.front()->name                = File;
        object->volumes.front()->source.input_file   = File;
        object->volumes.front()->source.mesh_offset  = bounding_box(mesh).center().cast<double>();
        object->volumes.front()->set_part_guid(guid);
        put(object);
        m_base.wholes.push_back(guid);
    }
    void split()
    {
        ModelObject *object = m_project.import("split", { RT::box({ 0., 0., 0. }, { 20., 20., 12. }), RT::box({ 40., 0., 0. }, { 66., 20., 12. }) });
        for (size_t i = 0; i < 2; ++i) {
            object->volumes[i]->name              = File + "_" + std::to_string(i + 1);
            object->volumes[i]->source.input_file = "";
            object->volumes[i]->set_part_guid("guid-split-" + std::to_string(i));
        }
        put(object);
    }
    // `guid`: of the part before it was cut; empty: the record does not say it.
    void cut(const indexed_triangle_set &mesh, const std::string &guid, const std::string &recorded = File)
    {
        ModelObject *object                        = m_project.import("cut" + std::to_string(m_at), { mesh });
        object->volumes.front()->name              = File;
        if (!guid.empty())
            object->volumes.front()->set_part_guid(guid);
        put(object);
        m_project.files = { { recorded, mesh } };
        Recut::CutCall call;
        call.C          = RT::plane_at(object->instance_bounding_box(0, true).center(), RT::rotation_to(Vec3d::UnitX()));
        call.attributes = RT::Attrs(RT::Attr::KeepUpper) | RT::Attr::KeepLower;
        int op          = -1;
        for (ModelObject *half : m_project.cut(object, call, op))
            m_base.pieces.push_back(half->volumes.front()->ensure_part_guid());
        REQUIRE(m_project.recorded.can_refresh);
    }
    // One half is copied as in the app, and then both halves are deleted.
    void only_a_copy()
    {
        Model       &model = m_project.model;
        ModelObject *half  = model.objects.back();
        ModelObject *copy  = model.add_object(*half);
        copy->name         = "copy";
        copy->volumes.front()->set_part_guid("guid-copy");
        put(copy);
        Recut::note_copies(*half, *copy);
        REQUIRE(Recut::save_recipe(model, m_project.recipe).ok);
        Recut::load_recipe(model, m_project.recipe);
        while (model.objects.size() > 1)
            model.delete_object(size_t(0));
        m_base.pieces = { "guid-copy" };
    }
    Base made(const Folder &folder)
    {
        REQUIRE(Recut::save_recipe(m_project.model, m_project.recipe).ok);
        Recut::remove_unneeded_files(m_project.model); // as the app before it saves: only then the file knows the copies
        m_base.entries = contents(save(m_project.model, folder.file("base.3mf")));
        return m_base;
    }

private:
    void put(ModelObject *object)
    {
        object->instances.front()->set_offset(Vec3d(50. + 100. * double(m_at % 2), 30. + 40. * double(m_at / 2), 6.));
        ++m_at;
    }
    RT::Project m_project;
    Base        m_base;
    size_t      m_at = 0;
};

Base make(const Folder &folder, const std::string &have)
{
    Maker m;
    if (have == "whole" || have == "two-equal" || have == "two-different" || have == "split-and-whole")
        m.whole(main_mesh(), Linked);
    if (have == "two-equal" || have == "two-different")
        m.whole(have == "two-equal" ? main_mesh() : second_mesh(), Another);
    if (have == "own-pieces" || have == "own-copy-only" || have == "own-and-other")
        m.cut(main_mesh(), Linked);
    if (have == "own-and-other")
        m.cut(second_mesh(), Another);
    if (have == "other-pieces" || have == "copy-only")
        m.cut(main_mesh(), Another);
    if (have == "pieces-no-id" || have == "no-id-twice" || have == "pieces-and-whole" || have == "split-and-pieces")
        m.cut(main_mesh(), "");
    if (have == "no-id-twice")
        m.cut(second_mesh(), "");
    if (have == "numbered-and-plain" || have == "capitals-and-plain") {
        m.cut(main_mesh(), "");
        m.cut(second_mesh(), "", have == "numbered-and-plain" ? File + "~2" : "PART.STL");
    }
    if (have == "whole-and-other-pieces" || have == "whole-and-other-copy")
        m.cut(second_mesh(), Another);
    if (have == "numbered")
        m.cut(main_mesh(), "", File + "~2");
    if (have == "pieces-and-whole")
        m.whole(second_mesh(), Another);
    if (have == "split" || have == "split-and-whole" || have == "split-and-pieces")
        m.split();
    if (have == "copy-only" || have == "own-copy-only" || have == "whole-and-other-copy")
        m.only_a_copy();
    if (have == "whole-and-other-pieces" || have == "whole-and-other-copy")
        m.whole(main_mesh(), Linked);
    return m.made(folder);
}

std::string link_data(const Base &base, const std::string &lists, bool keeps)
{
    std::vector<std::string> all = base.pieces;
    all.insert(all.end(), base.wholes.begin(), base.wholes.end());
    Json bind{ { "guids", Json::array() }, { "pieces", Json::array() } };
    if (lists == "guid")
        bind["guids"] = { Linked };
    else if (lists == "pieces")
        for (size_t i = 0; i < std::max<size_t>(1, std::min<size_t>(2, base.pieces.size())); ++i)
            bind["pieces"].push_back({ { "guid", base.pieces.empty() ? Gone : base.pieces[i] }, { "side", "" } });
    else if (lists == "not-this")
        bind["not_this"] = { all.empty() ? Gone : all.back() };
    else if (lists == "not-this-gone")
        bind["not_this"] = { Gone };
    Json link{ { "id", "l_0" }, { "mesh_file", File }, { "applied", { { "sig", "e:1" } } }, { "bind", bind } };
    if (keeps)
        link["applied"]["src_entry"] = "Auxiliaries/Onshape/src/l_0.stl";
    return Json{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", { link } } }.dump();
}

// Which parts have another shape than before, and what the link knows then.
struct Outcome
{
    std::set<std::string>        changed, bound;
    std::map<std::string, Vec3d> sizes;
    bool                         operator==(const Outcome &other) const
    {
        return changed == other.changed && bound == other.bound &&
               std::all_of(changed.begin(), changed.end(), [&](const std::string &guid) { return (sizes.at(guid) - other.sizes.at(guid)).norm() < 1e-3; });
    }
};

std::map<std::string, Vec3d> sizes(const std::string &path)
{
    std::map<std::string, Vec3d> out;
    const Project                now(path);
    for (const Object &o : now.objects())
        for (const Part &p : o.parts)
            out[p.uuid] = box_of(to_its(now.mesh(p.mesh))).size();
    return out;
}

Outcome outcome(const std::map<std::string, Vec3d> &before, const std::string &path)
{
    Outcome out;
    out.sizes = sizes(path);
    for (const auto &[guid, size] : out.sizes)
        if (const auto was = before.find(guid); was == before.end() || (was->second - size).norm() > 1e-3)
            out.changed.insert(guid);
    const Json bind = Json::parse(Project(path).zip().read(LinkDataEntry))["links"][0]["bind"];
    for (const char *list : { "guids", "pieces" })
        if (bind.contains(list))
            for (const Json &entry : bind[list]) {
                const std::string guid = entry.is_object() ? entry.value("guid", "") : entry.get<std::string>();
                if (before.count(guid))
                    out.bound.insert(guid);
            }
    return out;
}

Json bind_of(const std::string &path) { return Json::parse(Project(path).zip().read(LinkDataEntry))["links"][0]["bind"]; }

struct Placed
{
    std::string guid;
    Vec3d       size;
    bool        is_listed; // by the first link
};
std::vector<Placed> placed(const std::string &path)
{
    std::vector<Placed>   out;
    std::set<std::string> listed;
    const Json            bind = bind_of(path);
    for (const char *list : { "guids", "pieces" })
        if (bind.contains(list))
            for (const Json &entry : bind[list])
                listed.insert(entry.is_object() ? entry.value("guid", "") : entry.get<std::string>());
    const Project now(path);
    for (const Object &o : now.objects())
        for (const Part &part : o.parts)
            out.push_back({ part.uuid, box_of(to_its(now.mesh(part.mesh))).size(), !part.uuid.empty() && listed.count(part.uuid) > 0 });
    return out;
}

std::string text_of(const Outcome &o)
{
    return std::to_string(o.changed.size()) + "/" + std::to_string(o.bound.size());
}

} // namespace

TEST_CASE("The tool updates the same parts as the app, whatever the link lists and keeps and whatever has its name", "[onslicer][links][whose]")
{
    const std::string have = GENERATE(from_range(Haves));
    const Folder      folder;
    const TempFolder  scratch;
    set_temporary_dir(scratch.path());
    const Base        base = make(folder, have);
    // Each half gets another shape with it.
    const std::string mesh = folder.stl(File, RT::box({ 0., 0., 0. }, { 64., 20.5, 12. }));
    const std::string same = read_file(folder.stl(File, main_mesh(), "same")), other = read_file(folder.stl(File, RT::box({ 0., 0., 0. }, { 59., 21., 12. }), "other"));
    std::string       differ;
    size_t            written = 0, calls = 0;
    for (const std::string &lists : Lists)
        for (const std::string &keeps : Keeps) {
            const std::string                  cell    = have + "," + lists + "," + keeps;
            std::map<std::string, std::string> entries = base.entries;
            entries[LinkDataEntry]                     = link_data(base, lists, keeps != "none");
            if (keeps != "none")
                entries["Auxiliaries/Onshape/src/l_0.stl"] = keeps == "same" ? same : other;
            const std::string path = folder.file("p.3mf"), saved = folder.file("app.3mf");
            write_zip(path, entries);
            write_zip(path + ".was", entries);
            const std::map<std::string, Vec3d> before = sizes(path);
            const Recut::LinkResult            app    = update_in_app(path, mesh, saved);
            const Outcome                      theirs = outcome(before, saved);
            std::string                        said;
            UpdateOptions                      options;
            options.replacements  = { { mesh, {} } };
            options.backup_folder = folder.file("backups");
            try {
                const Json result = update(path, options);
                said              = result["status"];
                for (const Json &f : result["findings"])
                    if (f["level"] == "refuse")
                        said += " " + f["code"].get<std::string>();
            } catch (const Error &) {
                said = "error";
            }
            const Outcome ours = outcome(before, path);
            written += theirs.changed.empty() ? 0 : 1;
            if (!(ours == theirs))
                differ += cell + " app " + text_of(theirs) + " " + app.code + " tool " + text_of(ours) + " " + said + "\n";

            // A call can name a part or a cut. That is no answer to the question whose it is: the link lists no more than after the update in the
            // app, and a part in question gets nothing by its guid.
            const Outcome            was  = outcome(before, path + ".was");
            std::vector<std::string> names;
            for (const std::vector<std::string> &guids : { base.pieces, base.wholes })
                if (!guids.empty())
                    names.push_back("guid:" + guids.back());
            if (!base.pieces.empty())
                names.push_back("cut:" + std::string(have == "numbered" ? File + "~2" : File));
            for (const std::string &name : names)
                for (const char *unsure : { "ask", "apply" }) {
                    write_zip(path, entries);
                    options.replacements.front().part = name;
                    options.policy.apply("unsure", unsure);
                    bool asks = false;
                    try {
                        const Json result = update(path, options);
                        for (const Json &f : result["findings"])
                            asks |= f["code"] == "same-name-other-shape" && f.value("guid", "") == name.substr(name.find(':') + 1);
                    } catch (const Error &) {
                    }
                    const Outcome named = outcome(before, path);
                    for (const std::string &guid : named.bound)
                        if (!was.bound.count(guid) && !theirs.bound.count(guid))
                            differ += cell + " " + name + " " + unsure + " is in the list now\n";
                    if (asks && !named.changed.empty())
                        differ += cell + " " + name + " " + unsure + " is written in spite of the question\n";
                    ++calls;
                }
        }
    INFO("changed/bound; the app wrote " << written << " cells\n" << differ);
    CHECK(differ.empty());
    CHECK((base.pieces.empty() && base.wholes.empty()) == (calls == 0));
}

TEST_CASE("The tool does with each part what the rules say, written by hand", "[onslicer][links][whose]")
{
    // The same rows that the app is held to.
    const std::vector<RT::LinkCase> &all = RT::link_cases();
    REQUIRE(all.size() > 40);
    const std::string unsure = GENERATE("ask", "apply", "skip");
    INFO("when unsure " << unsure);
    std::string differ;
    for (const RT::LinkCase &one : all) {
        const Folder     folder;
        const TempFolder scratch;
        set_temporary_dir(scratch.path());
        RT::CaseProject p;
        one.make(p);
        REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
        REQUIRE(Recut::write_link_file(p.model, p.links()));
        const std::string path = save(p.model, folder.file("p.3mf"));
        if (p.who.count("")) { // to save it gives it an id; one from an older app has none
            std::map<std::string, std::string> entries = contents(path);
            std::string                       &config  = entries.at(ModelSettingsEntry);
            size_t                             lost    = 0;
            for (const Placed &part : placed(path))
                if (!p.who.count(part.guid)) {
                    const std::string uuid = " uuid=\"" + part.guid + "\"";
                    REQUIRE(config.find(uuid) != std::string::npos);
                    config.erase(config.find(uuid), uuid.size());
                    ++lost;
                }
            REQUIRE(lost == 1);
            write_zip(path, entries);
        }
        const std::string hash = sha256(read_file(path));
        UpdateOptions     options;
        options.replacements  = { { folder.stl("a.stl", p.fresh), {} } };
        options.backup_folder = folder.file("backups");
        options.policy.apply("unsure", unsure);
        const std::vector<Placed>          was         = placed(path);
        const Json                         before_bind = bind_of(path);
        const std::map<std::string, Vec3d> before      = sizes(path);
        std::string                        said;
        try {
            const Json result = update(path, options);
            said              = result["status"];
            for (const Json &f : result["findings"])
                said += " " + f["code"].get<std::string>();
        } catch (const NoPartError &) {
            said = "no-part";
        } catch (const Error &e) {
            said = std::string("error ") + e.what();
        }
        const Outcome now = outcome(before, path);
        // Two parts have one mesh in the file, and one of them has to stay. The app has two meshes in memory. Then the tool leaves the link.
        if (std::string(one.name) == "a part with the shape of a known piece" || std::string(one.name) == "a yes for a copy after a no for the piece") {
            CHECK(said.find("shared-mesh") != std::string::npos);
            CHECK(now.changed.empty());
            continue;
        }
        // Without a mesh file of the link in the project nothing proves where the part was in its old file, and then the tool refuses.
        if (said.find("two links have the same") != std::string::npos) { // the tool takes no link data where a mesh file has two links
            CHECK(sha256(read_file(path)) == hash);
            continue;
        }
        if (std::string(one.name) == "the part has moved in its file") {
            CHECK(said.find("center-unverified") != std::string::npos);
            CHECK(sha256(read_file(path)) == hash);
            continue;
        }
        const char *const by_answer = unsure == "apply" ? one.apply : unsure == "skip" ? one.skip : nullptr;
        const std::string wanted    = by_answer ? by_answer : one.want;
        // By their places, as some have no id. A part that has none can get one.
        const std::vector<Placed> after = placed(path);
        REQUIRE(after.size() == was.size());
        for (size_t i = 0; i < was.size(); ++i) {
            const auto letter = p.who.find(was[i].guid);
            REQUIRE(letter != p.who.end());
            const std::string is         = std::string(1, letter->second) + ": ";
            const bool        is_written = wanted.find(is + "written") != std::string::npos, is_current = wanted.find(is + "up to date") != std::string::npos || wanted.find(is + "left body-gone") != std::string::npos; // still the link's
            const bool        is_changed = (after[i].size - was[i].size).norm() > 1e-3;
            if (is_changed != is_written || (is_written && !after[i].is_listed) || (!is_written && !is_current && after[i].is_listed && !was[i].is_listed))
                differ += std::string(one.name) + "\n   " + is + "changed " + std::to_string(is_changed) + " listed " + std::to_string(after[i].is_listed) + " " + said + "\n";
        }
        if (bind_of(path)["not_this"] != before_bind["not_this"])
            differ += std::string(one.name) + "\n   another No " + said + "\n";
        // A question or a refusal leaves the file as it is.
        if (wanted.find("asked") != std::string::npos || wanted.find("refused") != std::string::npos)
            if (sha256(read_file(path)) != hash)
                differ += std::string(one.name) + "\n   the file changed " + said + "\n";
        if (wanted.find("asked") == std::string::npos && said.find("needs-decision") == 0)
            differ += std::string(one.name) + "\n   a question " + said + "\n";
        const bool asks_whose = wanted.find("asked same-name") != std::string::npos;
        if (unsure == "ask" ? wanted.find("asked") != std::string::npos && said.find("needs-decision") != 0 : asks_whose && said.find(unsure == "apply" ? "needs-decision" : "unchanged") != 0)
            differ += std::string(one.name) + "\n   no question " + said + "\n";
    }
    INFO(differ);
    CHECK(differ.empty());
}

TEST_CASE("A name gives the new mesh to every part and piece that has it, and none of them to the link", "[onslicer][links][whose]")
{
    // The link knows no part. "1" has the mesh that it keeps, "X" has no id, and nobody knows whose the pieces of "Y" are.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::CaseProject  p;
    p.guids = { "gone" };
    p.keeps_mesh();
    p.whole('1');
    p.cut(p.whole('Y'), RT::CaseProject::Record::NoId);
    const std::string lost = p.whole('X')->volumes.front()->part_guid();
    REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string                  path    = save(p.model, folder.file("p.3mf")), uuid = " uuid=\"" + lost + "\"";
    std::map<std::string, std::string> entries = contents(path);
    std::string                       &config  = entries.at(ModelSettingsEntry);
    REQUIRE(config.find(uuid) != std::string::npos);
    config.erase(config.find(uuid), uuid.size());
    write_zip(path, entries);
    const std::map<std::string, Vec3d> before = sizes(path);
    std::set<std::string>              names;
    const Project                      is(path);
    for (const Object &o : is.objects())
        for (const Part &part : o.parts)
            if (!part.uuid.empty() && p.who.at(part.uuid) == 'Y')
                names.insert(part.name);
    REQUIRE_FALSE(names.empty());
    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    const std::string mesh = folder.stl("a.stl", p.fresh);
    names.insert("a.stl");
    for (const std::string &name : names)
        options.replacements.push_back({ mesh, name });
    const Json done = update(path, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written");
    const Outcome now = outcome(before, path);
    CHECK(now.changed.size() == 4); // both parts and both pieces
    REQUIRE(now.bound.size() == 1);
    CHECK(p.who.at(*now.bound.begin()) == '1');
}

TEST_CASE("Pieces that are left are named also when they have no id, and a name stands for them, too", "[onslicer][links][whose]")
{
    // "1" has the mesh that the link keeps, and nobody knows whose the halves are.
    const std::string how    = GENERATE(as<std::string>{}, "name", "cut", "mesh");
    const bool        listed = GENERATE(false, true);
    const int         ids    = GENERATE(2, 1, 0); // so many halves have one
    INFO("by " << how << ", the link lists its part " << listed << ", halves with an id: " << ids);
    if ((how == "cut" && ids < 2) || (how == "mesh" && ids == 0)) // it can be a question about their shape
        return;
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::CaseProject  p;
    ModelObject *    one = p.whole('1');
    if (listed)
        p.lists(one);
    else
        p.guids = { "gone" };
    p.keeps_mesh();
    p.cut(p.whole('Y'), RT::CaseProject::Record::NoId);
    REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string                  path    = save(p.model, folder.file("p.3mf"));
    std::map<std::string, std::string> entries = contents(path);
    std::string                       &config  = entries.at(ModelSettingsEntry);
    const std::vector<Placed>          was     = placed(path);
    if (ids < 2) {
        int with = 0;
        for (const Placed &part : was)
            if (p.who.at(part.guid) == 'Y' && ++with > ids) {
                const std::string uuid = " uuid=\"" + part.guid + "\"";
                REQUIRE(config.find(uuid) != std::string::npos);
                config.erase(config.find(uuid), uuid.size());
            }
        write_zip(path, entries);
    }
    if (const char *const keep = std::getenv("ONSLICER_KEEP"))
        write_file(std::string(keep) + "/halves" + (ids == 2 ? "-ids" : ids == 1 ? "-one" : "") + (listed ? "-listed" : "") + ".3mf", read_file(path));
    UpdateOptions options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl("a.stl", p.fresh), how == "cut" ? "cut:a.stl" : how == "mesh" ? "" : "a.stl" } };
    const Json done       = update(path, options);
    INFO(done["status"].dump() << "\n" << done["findings"].dump(1));
    const std::vector<Placed> now = placed(path);
    REQUIRE(now.size() == 3);
    // By the name the halves that have an id get the mesh, too. The others are only known by their shape: a question when the link knows no part.
    const bool asks = how == "name" && ids == 0 && !listed;
    CHECK(done["status"] == (asks ? "needs-decision" : "written"));
    int pieces = 0;
    for (size_t i = 0; i < 3; ++i) {
        const bool is_piece = p.who.at(was[i].guid) == 'Y';
        const bool changes  = asks ? false : is_piece ? how == "cut" || (how == "name" && ++pieces <= ids) : how != "cut";
        CHECK(((now[i].size - was[i].size).norm() > 1e-3) == changes);
    }
    if (how != "cut" && !asks) {
        size_t named = 0;
        for (const Json &f : done["findings"])
            if (f["code"] == "same-name-not-linked" && f["level"] == "warn") {
                ++named;
                CHECK(f["link"] == "l_a");
                CHECK_FALSE(f.contains("linked_to")); // they belong to no link
                CHECK(f["text"].get<std::string>().find("belongs to") == std::string::npos);
            }
        CHECK(named == (how == "name" ? size_t(2 - ids) : size_t(2)));
    }
}

TEST_CASE("A question about one link holds back the other links of the call", "[onslicer][links][whose]")
{
    // The plan of the app says of the part of the other link that it is written. Nothing is written before the question has an answer.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::CaseProject  p;
    p.whole('1');
    p.whole('X');
    ModelObject *other = p.whole('Y', "b.stl");
    p.more.push_back({ { "id", "l_b" }, { "mesh_file", "b.stl" }, { "applied", { { "mid", "m1" } } }, { "bind", { { "guids", { other->volumes.front()->part_guid() } }, { "pieces", Json::array() } } } });
    REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string path = save(p.model, folder.file("p.3mf")), hash = sha256(read_file(path));
    UpdateOptions     options;
    options.replacements  = { { folder.stl("a.stl", p.fresh), {} }, { folder.stl("b.stl", RT::case_block(44., 21.)), {} } };
    options.backup_folder = folder.file("backups");
    const Json asked      = update(path, options);
    INFO(asked.dump(1));
    CHECK(asked["status"] == "needs-decision");
    CHECK(sha256(read_file(path)) == hash);
    // An answer in advance is no Yes either.
    options.policy.apply("unsure", "apply");
    CHECK(update(path, options)["status"] == "needs-decision");
    CHECK(sha256(read_file(path)) == hash);
    // To put it off leaves this link alone, and only this one.
    const std::map<std::string, Vec3d> before = sizes(path);
    options.policy.apply("unsure", "skip");
    const Json done = update(path, options);
    INFO(done.dump(1));
    CHECK(done["status"] == "written");
    CHECK(done["skipped"].size() == 1);
    const Outcome now = outcome(before, path);
    REQUIRE(now.changed.size() == 1);
    CHECK(p.who.at(*now.changed.begin()) == 'Y');
    CHECK(now.bound.empty()); // of the first link
}

TEST_CASE("To name a part does not get past a refusal", "[onslicer][links][whose]")
{
    // What the app refuses for the part itself.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool      converted = GENERATE(true, false), listed = GENERATE(true, false), by_guid = GENERATE(true, false);
    RT::CaseProject p;
    ModelObject    *part = p.whole('1');
    if (converted)
        part->volumes.front()->source.is_converted_from_inches = true;
    else
        part->name = "a.stl_1"; // one body of a file that was split
    if (listed)
        p.lists(part);
    const std::string guid = part->volumes.front()->part_guid();
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string path = save(p.model, folder.file("p.3mf")), hash = sha256(read_file(path));
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.policy.apply("unsure", GENERATE("ask", "apply", "skip"));
    if (GENERATE(false, true)) // nor does the policy: this mesh cannot be this part
        options.policy.apply(converted ? "levels.converted-unit" : "levels.split-part", "warn");
    options.replacements = { { folder.stl("a.stl", p.fresh), by_guid ? "guid:" + guid : std::string() } };
    const Json result    = update(path, options);
    INFO("converted " << converted << ", listed " << listed << ", by " << options.replacements[0].part << "\n" << result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(result["findings"].dump().find(converted ? "converted-unit" : "split-part") != std::string::npos);
    CHECK(sha256(read_file(path)) == hash);
}

TEST_CASE("Pieces that lost their ids are a question for a new link, too", "[onslicer][links][whose]")
{
    // Only the name speaks for them, or only the record has it, and only their shape says that they are the recorded pieces. Nobody can
    // confirm that here.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::CaseProject            p;
    std::vector<ModelObject *> pieces;
    for (ModelObject *piece : p.cut(p.whole('1'), RT::CaseProject::Record::NoId))
        pieces.push_back(piece);
    const bool renamed = GENERATE(false, true), listed = GENERATE(true, false);
    INFO("renamed " << renamed << ", the link lists a part that is gone " << listed);
    for (ModelObject *piece : pieces) {
        piece->volumes.front()->ensure_part_guid(true);
        if (renamed)
            p.rename(piece, "thing");
    }
    if (listed)
        p.guids = { "gone" };
    REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string path = save(p.model, folder.file("p.3mf")), hash = sha256(read_file(path));
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl("a.stl", p.fresh), {} } };
    const Json asked      = update(path, options);
    INFO(asked.dump(1));
    CHECK(asked["status"] == "needs-decision");
    CHECK(asked["findings"].dump().find("cut-found-by-shape") != std::string::npos);
    for (const char *answer : { "apply", "skip" }) {
        options.policy.apply("unsure", answer);
        const Json left = update(path, options);
        INFO(left.dump(1));
        CHECK(left["status"] == "unchanged");
        CHECK(left["skipped"].size() == 1);
    }
    CHECK(sha256(read_file(path)) == hash);
}

TEST_CASE("To name a part does not say where it was in its old file", "[onslicer][links][whose]")
{
    // The new file has the part at another place. The project keeps no mesh, so nothing proves the old place.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::CaseProject p;
    ModelObject    *part = p.whole('1');
    p.lists(part);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string path = save(p.model, folder.file("p.3mf")), hash = sha256(read_file(path));
    const bool        by_guid = GENERATE(true, false);
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.policy.apply("unsure", GENERATE("ask", "apply"));
    options.replacements = { { folder.stl("a.stl", Recut::translated(RT::CaseProject::new_mesh(), Vec3d(9., 0., 0.))), by_guid ? "guid:" + part->volumes.front()->part_guid() : std::string() } };
    const Json result    = update(path, options);
    INFO("by guid " << by_guid << "\n" << result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(result["findings"].dump().find("center-unverified") != std::string::npos);
    CHECK(sha256(read_file(path)) == hash);
}

TEST_CASE("Nothing is updated when the kept mesh of the link cannot be taken apart", "[onslicer][links][whose]")
{
    // It has too many triangles at one edge. Then nobody has looked whose the parts are.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool cut = GENERATE(true, false), gone = GENERATE(true, false), by_name = GENERATE(true, false);
    RT::CaseProject p;
    ModelObject    *part = p.whole('1');
    std::string     guid = part->volumes.front()->part_guid();
    if (cut)
        guid = p.cut(part, RT::CaseProject::Record::NoId).front()->volumes.front()->part_guid();
    if (gone)
        p.guids = { "gone" };
    p.keeps_mesh();
    REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string                  path    = save(p.model, folder.file("p.3mf"));
    std::map<std::string, std::string> entries = contents(path);
    entries.at("Auxiliaries/Onshape/src/l_a.stl") = read_file(folder.stl("a.stl", fan(TooMany), "fan"));
    write_zip(path, entries);
    const std::string hash = sha256(read_file(path));
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.policy.apply("unsure", GENERATE("ask", "apply"));
    options.replacements = { { folder.stl("a.stl", RT::case_block(40., 21.)), by_name ? std::string() : "guid:" + guid } };
    const Json result    = update(path, options);
    INFO("cut " << cut << ", the link lists a part that is gone " << gone << ", by name " << by_name << "\n" << result.dump(1));
    CHECK(sha256(read_file(path)) == hash);
    CHECK(result["status"] == "refused");
    CHECK(result["findings"].dump().find("cut-too-large") != std::string::npos);
}

TEST_CASE("A part belongs to a link only by a verdict that says so", "[onslicer][links][whose]")
{
    using V = Recut::Verdict;
    const auto of = [](V verdict, const std::string &code, bool known) {
        Recut::LinkPart part;
        part.verdict = verdict;
        part.code    = code;
        part.known   = known;
        return ownership_of(part);
    };
    for (const V verdict : { V::Written, V::UpToDate, V::Waits })
        CHECK(of(verdict, "", false) == Ownership::Own);
    for (const V verdict : { V::Asked, V::Refused, V::Left, V::None }) {
        CHECK(of(verdict, "a-code-from-a-later-version", false) != Ownership::Own);
        CHECK(of(verdict, "", false) != Ownership::Own);
        for (const char *code : { "too-large", "piece-ambiguous", Recut::UpdateFailed })
            CHECK(of(verdict, code, false) != Ownership::Own);
    }
    for (const char *code : { Recut::SameName, Recut::SameNameOtherShape })
        CHECK(of(V::Asked, code, false) == Ownership::Asked);
    CHECK(of(V::Left, Recut::SameName, false) == Ownership::Other);
    CHECK(of(V::Refused, "a-code-from-a-later-version", true) == Ownership::Own); // the link lists it
}

TEST_CASE("The answer that pieces with another name in the record get this mesh file is kept", "[onslicer][links][whose]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::CaseProject p;
    ModelObject    *part = p.whole('1');
    p.lists(part);
    const std::string piece = p.cut(part, RT::CaseProject::Record::Full, "c.stl").front()->volumes.front()->part_guid();
    REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string path    = save(p.model, folder.file("p.3mf"));
    const bool        by_guid = GENERATE(false, true);
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl("a.stl", RT::case_block(40., 21.)), {} } };
    CHECK(update(path, options)["status"] == "needs-decision");
    if (by_guid)
        options.replacements.front().part = "guid:" + piece;
    else
        options.policy.apply("unsure", "apply");
    REQUIRE(update(path, options)["status"] == "written");
    UpdateOptions next;
    next.backup_folder = options.backup_folder;
    next.replacements  = { { folder.stl("a.stl", RT::case_block(40., 22.), "next"), {} } };
    const Json second  = update(path, next);
    INFO("by guid " << by_guid << "\n" << second.dump(1));
    CHECK(second["status"] == "written");
}

TEST_CASE("What is known is not updated either while another part of the link is a question", "[onslicer][links][whose]")
{
    // The link lists the first part, whose paint has too many levels for the app: it refuses the link, and the tool goes on without the
    // paint. No mesh is kept, and nobody has said whose the other part is, which has no id.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const std::vector<FixtureObject> objects{ { "same", { { "a.stl", bracket(40) } }, { place({ 40, 40, 5 }) } }, { "other", { { "a.stl", bracket(40) } }, { place({ 40, 120, 5 }) } } };
    const Json        link{ { "id", "l_a" }, { "mesh_file", "a.stl" }, { "applied", { { "sig", "e:1" } } }, { "bind", { { "guids", { "guid-same-0" } }, { "pieces", Json::array() } } } };
    const std::string path = make_project(folder, "p.3mf", objects, { { LinkDataEntry, Json{ { "schema", "onslicer.link/1" }, { "links", { link } } }.dump() } });
    std::map<std::string, std::string> entries = contents(path);
    std::string                       &config  = entries.at(ModelSettingsEntry);
    const std::string                  uuid    = " uuid=\"guid-other-0\"";
    REQUIRE(config.find(uuid) != std::string::npos);
    config.erase(config.find(uuid), uuid.size());
    std::string      &model    = entries.at("3D/Objects/object_1.model");
    const std::string triangle = "<triangle ";
    REQUIRE(model.find(triangle) != std::string::npos);
    model.insert(model.find(triangle) + triangle.size(), "paint_supports=\"" + std::string(66, '4') + std::string(65, '1') + "\" ");
    write_zip(path, entries);
    const std::string hash = sha256(read_file(path));
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl("a.stl", bracket(48)), {} } };
    Json asked;
    for (const char *unsure : { "ask", "apply" }) {
        options.policy.apply("unsure", unsure);
        asked = update(path, options);
        INFO(unsure << "\n" << asked.dump(1));
        REQUIRE(asked["status"] == "needs-decision");
        CHECK(asked["decision"]["unsure"][0]["bound"] == true);
        CHECK(sha256(read_file(path)) == hash);
    }
    options.policy.apply("unsure", "skip");
    const Json left = update(path, options);
    INFO(left.dump(1));
    CHECK(left["status"] == "unchanged");
    REQUIRE(left["skipped"].size() == 1);
    CHECK(left["skipped"][0]["reason"] == "same-name-other-shape");
    CHECK(sha256(read_file(path)) == hash);
    options.same_names = { { "l_a", asked["decision"]["unsure"][0]["same_name"][0]["id"] } };
    CHECK(update(path, options)["status"] == "written");
    CHECK(bind_of(path)["guids"].size() == 2);
}

TEST_CASE("When the app refuses a link that goes by the name, its reason is said and no question is asked", "[onslicer][links][whose]")
{
    // A new link takes the pieces, and one of them was changed by hand.
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    RT::CaseProject p;
    p.fresh = RT::box({ 5., 5., 0. }, { 9., 35., 21. }); // nothing of it is on one side of the cut
    p.cut(p.whole('1'), RT::CaseProject::Record::NoId);
    REQUIRE(Recut::save_recipe(p.model, p.recipe).ok);
    REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string path = save(p.model, folder.file("p.3mf")), hash = sha256(read_file(path));
    UpdateOptions     options;
    options.backup_folder = folder.file("backups");
    options.policy.apply("unsure", GENERATE("ask", "apply", "skip"));
    options.replacements = { { folder.stl("a.stl", p.fresh), {} } };
    const Json result    = update(path, options);
    INFO(result.dump(1));
    CHECK(result["status"] == "refused");
    CHECK(result["findings"].dump().find("cut-piece-empty") != std::string::npos);
    CHECK(result["findings"].dump().find("same-name-other-shape") == std::string::npos);
    CHECK(sha256(read_file(path)) == hash);
}

TEST_CASE("A mesh file is for solid parts, and another volume with its name is left and named", "[onslicer][links][whose]")
{
    const Folder     folder;
    const TempFolder scratch;
    set_temporary_dir(scratch.path());
    const bool       linked = GENERATE(true, false);
    const auto       type   = GENERATE(ModelVolumeType::NEGATIVE_VOLUME, ModelVolumeType::PARAMETER_MODIFIER);
    RT::CaseProject  p;
    ModelObject     *object = p.whole('1');
    p.lists(object);
    ModelVolume *other = object->add_volume(TriangleMesh(RT::case_block(10.)));
    other->set_type(type);
    other->name = other->source.input_file = "a.stl";
    const std::string guid = other->ensure_part_guid(), solid = object->volumes.front()->part_guid();
    if (linked)
        REQUIRE(Recut::write_link_file(p.model, p.links()));
    const std::string                  path   = save(p.model, folder.file("p.3mf"));
    const std::map<std::string, Vec3d> before = sizes(path);
    UpdateOptions                      options;
    options.backup_folder = folder.file("backups");
    options.replacements  = { { folder.stl("a.stl", p.fresh), {} } };
    if (!linked)
        options.old_meshes = { { folder.stl("a.stl", RT::case_block(40.), "old"), {} } };
    const Json result = update(path, options);
    INFO("linked " << linked << ", type " << int(type) << "\n" << result.dump(1));
    REQUIRE(result["status"] == "written");
    const std::map<std::string, Vec3d> after = sizes(path);
    CHECK((after.at(guid) - before.at(guid)).norm() < 1e-6);
    CHECK((after.at(solid) - before.at(solid)).norm() > 0.5);
    size_t named = 0;
    for (const Json &f : result["findings"])
        named += f["code"] == "same-name-not-linked" && f["guid"] == guid;
    CHECK(named == 1);
}
