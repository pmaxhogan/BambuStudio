// Parts with a link to a CAD document: link.json, and new meshes for them.
#include "Json.hpp"
#include "MeshFingerprint.hpp"
#include "OpenedFiles.hpp"
#include "PaintLimits.hpp"
#include "RecutLinks.hpp"
#include "RecutDetail.hpp"
#include "RecutReload.hpp"
#include "RecutRemember.hpp"
#include "RecutStore.hpp"

#include "../Geometry.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <tuple>
#include <array>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <map>
#include <numeric>
#include <string_view>

namespace Slic3r { namespace Recut {

using json = nlohmann::json;
using boost::algorithm::iends_with;
using boost::algorithm::iequals;
using Geometry::translation_transform;
namespace fs = boost::filesystem;

// ---- link.json -----------------------------------------------------------------------------

const char *const LinkSchema  = "onslicer.link/1";
const char *const LinkSources = "Onshape/src";

static fs::path link_file(Model &model) { return fs::path(model.get_auxiliary_file_temp_path()) / "Onshape" / "link.json"; }

std::optional<std::string> read_link_file(Model &model, bool *readable)
{
    const auto said = [readable](bool yes) {
        if (readable)
            *readable = yes;
    };
    boost::system::error_code ec;
    const bool                none = fs::status(link_file(model), ec).type() == fs::file_not_found;
    said(none);
    if (none)
        return {};
    const uintmax_t            size = fs::file_size(link_file(model), ec);
    boost::nowide::ifstream    file(link_file(model).string(), std::ios::binary);
    // Read for each step of undo. Too long for parse_json() too, so it only has to be there and make no sense.
    std::optional<std::string> text = ec || !file || size > MaxJsonBytes ? std::nullopt : read_whole(file, size);
    said(text.has_value());
    return text ? std::move(*text) : std::string();
}

static const char *const CannotBeRead = "The link data of this project cannot be read.";

bool read_links(Model &model, std::string &link_data, std::string &error)
{
    bool readable = false;
    link_data     = read_link_file(model, &readable).value_or("");
    if (!readable)
        error = CannotBeRead;
    return readable;
}

bool write_link_file(Model &model, const std::optional<std::string> &text)
{
    const fs::path path = link_file(model);
    if (text)
        return write_bytes(path.string(), *text);
    boost::system::error_code ec;
    fs::remove(path, ec);
    return !ec;
}

static std::string text_at(const json &object, const char *key)
{
    const auto it = object.is_object() ? object.find(key) : object.end();
    return object.is_object() && it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}
static const json &child(const json &object, const char *key)
{
    static const json none;
    return object.is_object() && object.contains(key) ? object.at(key) : none;
}
static json &object_at(json &object, const char *key)
{
    json &out = object[key];
    if (!out.is_object())
        out = json::object();
    return out;
}

static bool has_too_many_links(const json &data)
{
    const size_t count = child(data, "links").size();
    if (count <= MaxLinks)
        return false;
    static std::atomic<size_t> told { 0 }; // the app looks each second
    if (told.exchange(count) != count)
        BOOST_LOG_TRIVIAL(warning) << "onslicer: link.json has " << count << " links. The limit is " << MaxLinks << ", so it counts as a file that cannot be read.";
    return true;
}
// Nothing for a text that is not of this schema, or that has too many links. `readable`: only the second of them.
static std::optional<json> parse_links(const std::string &text, bool *readable = nullptr)
{
    count_links_read();
    json data = parse_json(text);
    if (!data.is_object() || text_at(data, "schema") != LinkSchema || (data.contains("links") && !data["links"].is_array()))
        return {};
    if (has_too_many_links(data)) {
        if (readable)
            *readable = false;
        return {};
    }
    return data;
}
// Why parse_links() gave nothing. Only a whole number after the name of the schema is a newer version, the same rule as
// link_trouble() in onslicer/shell/LinkFile.cpp: the two must not tell the user different things.
static bool is_newer_version(const std::string &text)
{
    static const std::string Name    = "onslicer.link/";
    const std::string        schema  = text_at(parse_json(text), "schema");
    const std::string        version = boost::algorithm::starts_with(schema, Name) ? schema.substr(Name.size()) : std::string();
    return !version.empty() && version != "1" && version[0] != '0' && version.find_first_not_of("0123456789") == std::string::npos;
}
// The shortest text that json_file_text() can write: this one must have room.
static std::string shortest(const json &data)
{
    std::string text = data.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
    count_link_text(text.size());
    return text;
}
static std::optional<std::string> file_text(const json &data)
{
    std::optional<std::string> text = json_file_text(data);
    count_link_text(text ? text->size() : 0);
    return text;
}
// The same with only one link in it. Whatever is around an entry, it adds as many bytes and levels as here.
static std::string shortest_of(const json &entry) { return shortest(json { { "links", json::array({ entry }) } }); }

static const json *entry_of(const json &data, const std::string &link)
{
    for (const json &entry : child(data, "links"))
        if (!link.empty() && text_at(entry, "id") == link)
            return &entry;
    return nullptr;
}
static bool has_guid(const json &list, const std::string &guid)
{
    return !guid.empty() && std::any_of(list.begin(), list.end(), [&guid](const json &g) { return count_guid_read(), g.is_string() && iequals(g.get<std::string>(), guid); });
}
// The same for many questions about one list, which can have any length.
class GuidsOf
{
public:
    explicit GuidsOf(const json &list)
    {
        for (const json &guid : list)
            if (count_guid_read(); guid.is_string())
                add(guid.get<std::string>());
    }
    bool has(const std::string &guid) const { return !guid.empty() && m_guids.count(boost::algorithm::to_upper_copy(guid)) > 0; }
    // False when it is empty or there already.
    bool add(const std::string &guid) { return !guid.empty() && m_guids.insert(boost::algorithm::to_upper_copy(guid)).second; }
    void clear() { m_guids.clear(); }

private:
    std::set<std::string> m_guids; // in capitals
};
static const json &not_this_of(const json &entry) { return child(child(entry, "bind"), "not_this"); }
static bool is_not_this(const json &entry, const std::string &guid) { return has_guid(not_this_of(entry), guid); }

static bool drop_not_this(json &entry, const std::string &guid)
{
    if (guid.empty() || !is_not_this(entry, guid))
        return false;
    json &list = entry["bind"]["not_this"];
    json  left = json::array();
    for (const json &one : list)
        if (!one.is_string() || !iequals(one.get<std::string>(), guid))
            left.push_back(one);
    list = std::move(left);
    return true;
}
static bool add_not_this(json &entry, const std::string &guid)
{
    if (guid.empty() || is_not_this(entry, guid))
        return false;
    json &list = object_at(entry, "bind")["not_this"];
    if (!list.is_array())
        list = json::array();
    list.push_back(guid);
    return true;
}
// For an entry that takes the place of another one. What it says itself stays, and keys that this code does not know go
// along. bind_entry() writes its own keys after this.
static void keep_binding(json &entry, const json &before)
{
    if (const json &old = child(before, "bind"); old.is_object())
        for (const auto &[key, value] : old.items())
            if (json &bind = object_at(entry, "bind"); !bind.contains(key))
                bind[key] = value;
    // As add_not_this() for each of them.
    GuidsOf known(not_this_of(entry));
    for (const json &guid : not_this_of(before))
        if (count_guid_read(); guid.is_string() && known.add(guid.get<std::string>())) {
            json &list = object_at(entry, "bind")["not_this"];
            if (!list.is_array()) {
                list = json::array();
                known.clear();
                known.add(guid.get<std::string>());
            }
            list.push_back(guid);
        }
}

// As ModelObject::sort_volumes(true) puts them. The program can do that after it replaced a part, and a new volume has the
// type of the old one.
static std::vector<const ModelVolume *> by_type(const ModelObject &object)
{
    std::vector<const ModelVolume *> out(object.volumes.begin(), object.volumes.end());
    std::stable_sort(out.begin(), out.end(), [](const ModelVolume *a, const ModelVolume *b) { return a->type() < b->type(); });
    return out;
}

// Also of a project. Both kinds of separator: a project may come from another system.
static std::string last_name(const std::string &path) { return path.substr(path.find_last_of("/\\") + 1); }

PartsInPlace::PartsInPlace(const Model &model)
{
    for (const ModelObject *object : model.objects) {
        const std::vector<const ModelVolume *> volumes = by_type(*object);
        for (size_t i = 0; i < volumes.size(); ++i)
            m_places.push_back({ object->id(), i, volumes[i]->id(), volumes[i]->part_guid(), last_name(volumes[i]->source.input_file.empty() ? volumes[i]->name : volumes[i]->source.input_file) });
    }
}

bool PartsInPlace::replaced(const Model &model) const
{
    return std::any_of(m_places.begin(), m_places.end(), [&model](const Place &p) {
        const auto object = std::find_if(model.objects.begin(), model.objects.end(), [&p](const ModelObject *o) { return o->id() == p.object; });
        return object == model.objects.end() || p.index >= (*object)->volumes.size() || by_type(**object)[p.index]->id() != p.volume;
    });
}

void PartsInPlace::hand_on_ids(Model &model) const
{
    for (const Place &place : m_places)
        for (const ModelObject *object : model.objects)
            if (object->id() == place.object && place.index < object->volumes.size() && !place.guid.empty() && !place.file.empty())
                if (const ModelVolume *now = by_type(*object)[place.index]; iequals(last_name(now->source.input_file), place.file) && std::none_of(m_places.begin(), m_places.end(), [now](const Place &p) { return p.volume == now->id(); }))
                    object->volumes[size_t(std::find(object->volumes.begin(), object->volumes.end(), now) - object->volumes.begin())]->set_part_guid(place.guid);
}

bool PartsInPlace::carry(const Model &model, std::string &link_data, bool *kept, bool *known) const
{
    if (kept)
        *kept = true;
    std::optional<json> data = parse_links(link_data);
    if (known)
        *known = data || link_data.empty();
    if (!data || !data->contains("links"))
        return false;
    bool changed = false;
    for (const Place &place : m_places)
        for (const ModelObject *object : model.objects) {
            if (object->id() != place.object || place.index >= object->volumes.size())
                continue;
            const ModelVolume &now   = *by_type(*object)[place.index];
            auto               was_there = [&now](const Place &p) { return p.volume == now.id(); };
            if (std::any_of(m_places.begin(), m_places.end(), was_there) || iequals(now.part_guid(), place.guid))
                continue;
            for (json &entry : (*data)["links"])
                if (is_not_this(entry, place.guid))
                    changed |= add_not_this(entry, now.ensure_part_guid());
        }
    if (!changed)
        return false;
    std::optional<std::string> text = file_text(*data);
    if (kept)
        *kept = text.has_value();
    if (text)
        link_data = std::move(*text);
    return text.has_value();
}

// "a.stl_A_B" for "a.stl": the program names the halves of a cut like that.
bool is_piece_name(const std::string &name, const std::string &whole)
{
    if (whole.empty() || name.size() <= whole.size() || (name.size() - whole.size()) % 2 != 0 || !boost::algorithm::istarts_with(name, whole))
        return false;
    for (size_t i = whole.size(); i < name.size(); i += 2)
        if (name[i] != '_' || (name[i + 1] != 'A' && name[i + 1] != 'B'))
            return false;
    return true;
}
// "a.stl_1" for "a.stl": the names after a split. `cut`: also "a.stl_1_A", which was cut after that.
static bool is_split_name(const std::string &name, const std::string &whole, bool cut = false)
{
    if (whole.empty() || !boost::algorithm::istarts_with(name, whole))
        return false;
    bool number = false;
    for (size_t i = whole.size(); i < name.size();) {
        size_t to = i + 1;
        while (name[i] == '_' && to < name.size() && name[to] >= '0' && name[to] <= '9')
            ++to;
        if (to > i + 1)
            number = true;
        else if (cut && name[i] == '_' && to < name.size() && (name[to] == 'A' || name[to] == 'B'))
            ++to;
        else
            return false;
        i = to;
    }
    return number;
}
static bool has_name(const ModelVolume &v, const std::string &mesh_file)
{
    return !mesh_file.empty() && (iequals(source_name(v.source.input_file), mesh_file) || iequals(v.name, mesh_file) || is_piece_name(v.name, mesh_file));
}
// Could anybody take this for `mesh_file`, or for something that was made of it? More than has_name(): also "a.stl~2", "a.stl_1" and
// "a.stl.3mf", which keep_origin() gives to a piece without a record.
static std::string bare_name(const std::string &path)
{
    std::string name = path.substr(path.find_last_of("/\\") + 1);
    if (boost::algorithm::iends_with(name, ".3mf"))
        name.resize(name.size() - 4);
    return name;
}
static bool may_be_named(const std::string &name, const std::string &mesh_file)
{
    return !mesh_file.empty() && (iequals(file_name_of(name), mesh_file) || is_piece_name(name, mesh_file) || is_split_name(name, mesh_file, true));
}
static bool may_be_named(const ModelVolume &v, const std::string &mesh_file)
{
    return may_be_named(v.name, mesh_file) || may_be_named(v.get_object()->name, mesh_file) || may_be_named(bare_name(v.source.input_file), mesh_file);
}
// Which links know a part by its guid or by a name, and a piece. Made once for a look at all links: comparing each link with each other
// one takes too long when a project has thousands.
class LinksBy
{
public:
    explicit LinksBy(const json &data)
    {
        for (const json &entry : child(data, "links"))
            count(entry, 1);
    }
    // One link has changed.
    void replace(const json &before, const json &now)
    {
        count(before, -1);
        count(now, 1);
    }
    // Another link than `id`, as PartsBy::bound_to() and has_name() find it.
    bool has_other_with_guid(const std::string &id, const std::string &guid) const { return !guid.empty() && has_other(m_guids, id, boost::algorithm::to_upper_copy(guid)); }
    bool has_other_with_file(const std::string &id, const std::string &mesh_file) const { return has_other(m_files, id, boost::algorithm::to_upper_copy(mesh_file)); }
    bool has_other_for_name(const std::string &id, const ModelVolume &v) const
    {
        if (const std::string source = source_name(v.source.input_file); !source.empty() && has_other_with_file(id, source))
            return true;
        const std::string name = boost::algorithm::to_upper_copy(v.name);
        for (size_t n = name.size(); n > 0; n -= 2) {
            if (has_other(m_files, id, std::string_view(name).substr(0, n)))
                return true;
            if (n < 3 || v.name[n - 2] != '_' || (v.name[n - 1] != 'A' && v.name[n - 1] != 'B')) // see is_piece_name()
                break;
        }
        return false;
    }

    // The ids of the links that know this guid. `piece`: of a recorded one, or of a copy. The list of pieces says nothing
    // about other parts, whatever is in it.
    std::set<std::string> with_guid(const std::string &guid, bool piece) const
    {
        std::set<std::string> out;
        for (const Ids *in : { &m_guids, &m_pieces })
            if (const auto it = guid.empty() || (in == &m_pieces && !piece) ? in->end() : in->find(boost::algorithm::to_upper_copy(guid)); it != in->end())
                for (const auto &[id, count] : it->second)
                    out.insert(id);
        return out;
    }
    // links[].mesh_file
    std::string file_of(const std::string &id) const
    {
        const auto it = m_file_of.find(id);
        return it == m_file_of.end() ? std::string() : it->second;
    }

private:
    using Ids = std::map<std::string, std::map<std::string, int>, std::less<>>; // by a text in capitals: how often each link has it

    void count(const json &entry, int by)
    {
        count_link_known();
        const std::string id   = text_at(entry, "id");
        const json &      bind = child(entry, "bind");
        for (const json &guid : child(bind, "guids"))
            if (guid.is_string())
                add(m_guids, guid.get<std::string>(), id, by);
        for (const json &piece : child(bind, "pieces"))
            add(m_pieces, text_at(piece, "guid"), id, by);
        if (by > 0)
            m_file_of[id] = text_at(entry, "mesh_file");
        add(m_files, text_at(entry, "mesh_file"), id, by);
    }
    static void add(Ids &to, const std::string &text, const std::string &id, int by)
    {
        const auto it = to.try_emplace(boost::algorithm::to_upper_copy(text)).first;
        if ((it->second[id] += by) == 0)
            it->second.erase(id);
        if (it->second.empty())
            to.erase(it);
    }
    static bool has_other(const Ids &in, const std::string &id, std::string_view text)
    {
        const auto it = in.find(text);
        return it != in.end() && (it->second.size() > 1 || it->second.begin()->first != id);
    }

    Ids                                m_guids, m_pieces, m_files;
    std::map<std::string, std::string> m_file_of; // by id
};

// The parts of a project, for a look at all links. Each part is looked up in the record of cuts once, and not once more for
// each link, and a link finds the parts that can be its own without going through all of them.
class PartsBy
{
public:
    struct Part
    {
        LinkedVolume at;
        ModelVolume *v;
        std::string  source;        // of a piece: the name of its solid in the record
        int          solid { -1 };  // the same, its index
        bool         alike { false }; // no piece, but it has the shape of one
        bool         changed { false }; // a noted copy of a piece that the user changed: no part of a link, whatever its name is
    };

    PartsBy(const Model &model, const Journal &journal, const LinksBy &links, Shapes &shapes) : m_origins(origins_of(model, journal, &shapes))
    {
        std::map<const ModelVolume *, int> &solids = m_solids;
        for (const Live &l : m_origins.live)
            solids[l.v] = root_solid(journal, l.match.op, l.match.output);
        std::set<const ModelVolume *> alike;
        for (const Alike &a : m_origins.alike)
            alike.insert(a.v);
        std::set<const ModelVolume *> changed;
        for (const Live &l : m_origins.changed)
            changed.insert(l.v);
        for (size_t o = 0; o < model.objects.size(); ++o)
            for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i) {
                ModelVolume &v = *model.objects[o]->volumes[i];
                if (!is_solid(v))
                    continue;
                count_look();
                Part part { { o, i, false }, &v, "", -1, alike.count(&v) > 0, changed.count(&v) > 0 };
                if (const auto solid = solids.find(&v); solid != solids.end()) {
                    part.at.piece = true;
                    part.solid    = solid->second;
                    part.source   = journal.solids[part.solid].file;
                    m_sources.emplace(part.source, m_parts.size());
                    m_of_solid[part.solid].push_back(m_parts.size());
                }
                m_places.emplace(&v, m_parts.size());
                m_parts.push_back(std::move(part));
                m_listed.emplace_back();
                list(m_parts.size() - 1, journal);
            }
        for (size_t i = 0; i < m_origins.live.size(); ++i)
            m_live[solids[m_origins.live[i].v]].push_back(i);

        // The links that a recorded solid belongs to, by the ids of its pieces, of their copies, and of the part that was cut
        // or split.
        const auto add_owners = [&](int solid, const std::string &guid, bool piece) {
            for (const std::string &id : links.with_guid(guid, piece))
                if (m_owners[solid].insert(id).second)
                    m_owned[id].push_back(solid);
        };
        for (int op = 0; op < int(journal.ops.size()); ++op) {
            for (int i = 0; i < int(journal.ops[op].outputs.size()); ++i) {
                const Output &of    = journal.ops[op].outputs[i];
                const int     solid = root_solid(journal, op, i);
                add_owners(solid, of.guid, true);
                for (const std::string &copy : of.copies)
                    add_owners(solid, copy, true);
            }
            for (const Input &in : journal.ops[op].inputs)
                if (in.op < 0)
                    add_owners(in.solid, in.guid, false);
        }
    }

    PartsBy(const PartsBy &) = delete;
    PartsBy &operator=(const PartsBy &) = delete;

    // These parts got another mesh, file or id. Everything else that this was made from is as it was. False: what the record says of
    // one of them counts, too, so this has to be made again.
    bool read_again(const std::set<const ModelVolume *> &volumes, const Journal &journal)
    {
        for (const ModelVolume *v : volumes)
            if (const auto place = m_places.find(v); place == m_places.end())
                return false;
            else if (const Part &part = m_parts[place->second]; !journal.ops.empty() && (part.at.piece || part.changed || part.alike || links_with(journal, v->part_guid()).empty()))
                return false; // the shape of a part of a link is never compared with those of the record
        for (const ModelVolume *v : volumes) {
            const size_t place = m_places.at(v);
            count_look();
            Listed &old = m_listed[place];
            for (const auto &name : old.names)
                m_names.erase(name);
            for (const auto &name : old.like)
                m_like.erase(name);
            for (const auto &guid : old.guids)
                m_guids.erase(guid);
            for (const auto &id : old.ids)
                m_ids.erase(id);
            old = {};
            list(place, journal);
        }
        return true;
    }
    // Then the shape tells of all parts which piece they are, as nobody knows an id.
    bool lost() const { return m_origins.lost; }

    const Part &operator[](size_t index) const { return m_parts[index]; }
    // Of a recorded piece, or -1.
    int solid_of(const ModelVolume *v) const
    {
        const auto it = m_solids.find(v);
        return it == m_solids.end() ? -1 : it->second;
    }
    // Those that only have the shape of a piece.
    const std::vector<Alike> &alike() const { return m_origins.alike; }
    // Noted copies of pieces of these solids that were changed, or that are from a state that was left out.
    std::set<const ModelVolume *> changed_of(const Journal &journal, const std::set<int> &solids) const
    {
        std::set<const ModelVolume *> out;
        for (const Live &l : m_origins.changed)
            if (solids.count(root_solid(journal, l.match.op, l.match.output)) != 0)
                out.insert(l.v);
        return out;
    }
    // Those that find_live() finds.
    const std::vector<Live> &live() const { return m_origins.live; }
    // Places in live().
    const std::vector<size_t> &live_of(int solid) const
    {
        static const std::vector<size_t> none;
        const auto                       it = m_live.find(solid);
        return it == m_live.end() ? none : it->second;
    }
    // The ids of the links that a recorded solid belongs to, and the other way round.
    const std::set<std::string> &owners(int solid) const
    {
        static const std::set<std::string> none;
        const auto                         it = m_owners.find(solid);
        return it == m_owners.end() ? none : it->second;
    }
    std::vector<int> solids_of(const std::string &id) const
    {
        const auto it = m_owned.find(id);
        return it == m_owned.end() ? std::vector<int>() : it->second;
    }

    // All below: places in this list, in the order of the model.
    std::vector<size_t> all() const
    {
        std::vector<size_t> out(m_parts.size());
        std::iota(out.begin(), out.end(), size_t(0));
        return out;
    }
    // Each part with a name that is `name`, or begins with it: the pieces of a cut or a split have more behind it.
    std::vector<size_t> with_name(const std::string &name) const { return begins_with(m_names, name); }
    // The same with more names, see may_be_named().
    std::vector<size_t> like(const std::string &name) const { return begins_with(m_like, name); }
    // Those that somebody said No about.
    std::vector<size_t> refused_by(const json &entry) const
    {
        std::vector<size_t> out;
        for (const json &guid : child(child(entry, "bind"), "not_this"))
            if (guid.is_string())
                add_all(out, m_ids, boost::algorithm::to_upper_copy(guid.get<std::string>()));
        return in_order(std::move(out));
    }
    // Each part, not of a recorded cut, whose guid the link has.
    std::vector<size_t> bound_to(const json &entry) const
    {
        const json &        bind = child(entry, "bind");
        std::vector<size_t> out;
        for (const json &guid : child(bind, "guids"))
            if (guid.is_string())
                add_all(out, m_guids, boost::algorithm::to_upper_copy(guid.get<std::string>()));
        return in_order(std::move(out));
    }
    // Each piece of a solid that belongs to the link.
    std::vector<size_t> owned_by(const std::string &id) const
    {
        std::vector<size_t> out;
        for (const int solid : solids_of(id))
            if (const auto it = m_of_solid.find(solid); it != m_of_solid.end())
                out.insert(out.end(), it->second.begin(), it->second.end());
        return in_order(std::move(out));
    }
    std::vector<size_t> from_source(const std::string &source) const
    {
        std::vector<size_t> out;
        add_all(out, m_sources, source);
        return in_order(std::move(out));
    }

    static std::vector<size_t> in_order(std::vector<size_t> list)
    {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
        return list;
    }

private:
    using Places = std::multimap<std::string, size_t>;
    using Names  = std::multiset<std::pair<std::string, size_t>>;
    struct Listed { std::vector<Names::const_iterator> names, like; std::vector<Places::const_iterator> guids, ids; }; // of one part

    void list(size_t place, const Journal &journal)
    {
        const Part &       part = m_parts[place];
        const ModelVolume &v    = *part.v;
        Listed &           to   = m_listed[place];
        const auto         add  = [place](Names &names, std::vector<Names::const_iterator> &of, const std::string &name) { of.push_back(names.emplace(boost::algorithm::to_upper_copy(name), place)); };
        if (part.at.piece)
            add(m_names, to.names, file_name_of(part.source));
        else if (!v.part_guid().empty())
            to.guids.push_back(m_guids.emplace(boost::algorithm::to_upper_copy(v.part_guid()), place));
        add(m_names, to.names, v.name);
        add(m_names, to.names, source_name(v.source.input_file));
        for (const std::string &name : { v.name, v.get_object()->name, bare_name(v.source.input_file), part.at.piece ? file_name_of(journal, part.source) : std::string() })
            add(m_like, to.like, name);
        if (!v.part_guid().empty())
            to.ids.push_back(m_ids.emplace(boost::algorithm::to_upper_copy(v.part_guid()), place));
    }

    static std::vector<size_t> begins_with(const Names &names, const std::string &name)
    {
        const std::string   text = boost::algorithm::to_upper_copy(name);
        std::vector<size_t> out;
        for (auto it = names.lower_bound(std::make_pair(text, size_t(0))); it != names.end() && it->first.compare(0, text.size(), text) == 0 && text.empty() == it->first.empty(); ++it)
            out.push_back(it->second);
        return in_order(std::move(out));
    }

    static void add_all(std::vector<size_t> &to, const Places &from, const std::string &text)
    {
        for (auto [it, end] = from.equal_range(text); it != end; ++it)
            to.push_back(it->second);
    }

    const Origins                               m_origins;
    std::map<const ModelVolume *, int>          m_solids;
    std::vector<Part>                           m_parts;
    std::map<const ModelVolume *, size_t>       m_places; // in m_parts
    std::vector<Listed>                         m_listed; // as m_parts: what is in the next four for each
    Names                                       m_names, m_like; // in capitals
    Places                                      m_guids, m_ids;  // in capitals
    Places                                      m_sources;
    std::map<int, std::vector<size_t>>          m_of_solid, m_live;
    std::map<int, std::set<std::string>>        m_owners;
    std::map<std::string, std::vector<int>>     m_owned; // by the id of a link
};

// For a volume that the record of cuts does not know.
static bool is_cut_elsewhere(const ModelObject &object, const ModelVolume &v, const std::string &mesh_file)
{
    return object.is_cut() || is_piece_name(v.name, mesh_file) || is_piece_name(object.name, v.name) || is_piece_name(object.name, mesh_file);
}

// The recorded piece that this one was cut from in a cut without a record. Such a piece is no longer in the project.
static std::string cut_from(const Journal &journal, const std::vector<Live> &live, const ModelVolume &v)
{
    for (int op = 0; op < int(journal.ops.size()); ++op)
        for (int i = 0; i < int(journal.ops[op].outputs.size()); ++i)
            if (const std::string &name = journal.ops[op].outputs[i].object_name; is_piece_name(v.name, name) || is_piece_name(v.get_object()->name, name))
                if (std::none_of(live.begin(), live.end(), [&](const Live &l) { return l.match.op == op && l.match.output == i; }))
                    return name;
    return {};
}
static std::string not_recorded_cut(const std::string &name, const std::string &from, const std::string &mesh_file)
{
    const std::string close = "Save and close the project, and update it under \"Projects\" in the Onshape tab.";
    return from.empty() ? name + ": The project has no record of this cut. " + close :
                          name + ": The project has no record of how it was cut from " + from + ". Either " + from + " was changed before that, for example with \"Simplify model\": then delete the parts of " + mesh_file +
                              " and import the new file. Or another program made the cut: then do this: " + close;
}

// Empty when the project keeps none.
static std::string kept_path(const json &entry, const std::string &auxiliaries)
{
    const std::string name = stored_mesh(text_at(child(entry, "applied"), "src_entry"));
    return auxiliaries.empty() || name.empty() ? std::string() : (fs::path(auxiliaries) / name).string();
}
static std::optional<indexed_triangle_set> kept_mesh(const json &entry, const std::string &auxiliaries)
{
    const std::string path = kept_path(entry, auxiliaries);
    return path.empty() ? std::nullopt : read_source(path);
}

// The other links that have the id of a piece of these solids that is in the project, by the names of their files.
static std::set<std::string> sharing(const Journal &journal, const PartsBy &parts, const LinksBy &links, const std::string &id, const std::set<int> &solids)
{
    std::set<std::string> out;
    const auto            add = [&](const std::string &guid, bool piece) {
        for (const std::string &other : links.with_guid(guid, piece))
            if (other != id)
                out.insert(links.file_of(other));
    };
    for (const int solid : solids)
        for (const size_t place : parts.live_of(solid)) {
            const Live &l = parts.live()[place];
            add(l.v->part_guid(), true);
            for (int op = l.match.op, output = l.match.output; op >= 0;) {
                const Input &in = journal.ops[op].inputs[journal.ops[op].outputs[output].input];
                add(journal.ops[op].outputs[output].guid, true);
                if (in.op < 0)
                    add(in.guid, false);
                op     = in.op;
                output = in.output;
            }
        }
    return out;
}

// Is it recorded with a file that no link has?
static bool is_of_no_link(const Journal &journal, int solid)
{
    const std::string &file = journal.solids[solid].file;
    return !file.empty() && std::none_of(journal.links.begin(), journal.links.end(), [&](const auto &link) { return is_named_for(journal, solid, link.first, link.second.file); });
}

struct Found
{
    std::vector<LinkedVolume> volumes;
    std::set<int>             solids;        // that the pieces come from
    std::set<std::string>     shared;        // files of the links that have pieces of these solids, too
    std::vector<LinkedVolume> others;        // that only have the name
    std::vector<LinkedVolume> twins;         // recorded with another file of this name, but they have the kept mesh, and no part is known: see in_doubt()
    bool                      known { false };   // one of them has an id that the link lists, or is a recorded piece
    bool                      compared { true }; // false: nothing is left of the old shape, so nobody knows about the others
};

// Apart from a shift, and from what the matrix of the volume does.
static bool is_same_mesh(const ModelVolume &v, const indexed_triangle_set &mesh)
{
    if (v.mesh().its.indices.size() != mesh.indices.size()) // else it could have to take them apart
        return false;
    const std::optional<Located> at = locate_in_file(v.mesh().its, mesh, Vec3d::Zero());
    return at && at->whole_file;
}

// What the entry of a link says for name_links(). `before`: what it was; its solids can have got the id of the link since.
// `same_id`: the entry before this one with its id, of which only the No goes.
static void name_link(Journal &journal, const json &before, const json &entry, const std::string &auxiliaries, const json *same_id = nullptr)
{
    const std::string id = text_at(entry, "id"), file = text_at(entry, "mesh_file");
    if (id.empty())
        return;
    if (!file.empty() && std::any_of(journal.solids.begin(), journal.solids.end(), [&id](const Solid &s) { return s.file == id; }))
        journal.link_files[id] = file;
    journal.links[id] = { file, kept_path(entry, auxiliaries) };
    const auto guids  = [](const json &of, const char *list) {
        std::set<std::string> out;
        for (const json &guid : child(child(of, "bind"), list))
            if (count_guid_read(); guid.is_string() && !guid.get<std::string>().empty())
                out.insert(boost::algorithm::to_lower_copy(guid.get<std::string>()));
        return out;
    };
    const auto drop = [&id](std::map<std::string, std::set<std::string>> &from, const std::set<std::string> &list) {
        for (const std::string &guid : list)
            if (const auto it = from.find(guid); it != from.end()) {
                it->second.erase(id);
                if (it->second.empty())
                    from.erase(it);
            }
    };
    drop(journal.bound, guids(before, "guids"));
    for (const std::string &guid : guids(entry, "guids"))
        journal.bound[guid].insert(id);
    drop(journal.not_this, guids(same_id ? *same_id : before, "not_this"));
    for (const std::string &guid : guids(entry, "not_this"))
        journal.not_this[guid].insert(id);
}
static void name_links(Journal &journal, const json *data, const std::string &auxiliaries)
{
    journal.link_files.clear();
    journal.links.clear();
    journal.bound.clear();
    journal.not_this.clear();
    std::map<std::string, const json *> last; // by the id: a file can have an id twice
    if (data)
        for (const json &entry : child(*data, "links")) {
            const json *&same_id = last[text_at(entry, "id")];
            name_link(journal, {}, entry, auxiliaries, same_id);
            same_id = &entry;
        }
}
void name_links(Journal &journal, const std::string &link_data, const std::string &auxiliaries)
{
    const std::optional<json> data = parse_links(link_data);
    name_links(journal, data ? &*data : nullptr, auxiliaries);
}

// The journal of a caller may not know the links of this text.
static Journal with_links(const Journal &journal, const json *data, const std::string &auxiliaries)
{
    Journal out = journal;
    name_links(out, data, auxiliaries);
    return out;
}

// Nothing tells whose pieces these are when the record has no id of the part, as for old pieces that "Reload from disk" found.
static bool cut_part_has_id(const Journal &journal, int solid)
{
    return std::any_of(journal.ops.begin(), journal.ops.end(), [solid](const Op &op) { return std::any_of(op.inputs.begin(), op.inputs.end(), [solid](const Input &in) { return in.op < 0 && in.solid == solid && !in.guid.empty(); }); });
}

// Of a file of this name, and not all of it. The app asks each second, so the shape comes last.
static bool has_shape_of_piece(const Journal &journal, const ModelVolume &v, const std::string &mesh_file, Shapes &shapes)
{
    std::optional<Fingerprint> shape;
    for (int op = 0; op < int(journal.ops.size()); ++op)
        for (int output = 0; output < int(journal.ops[op].outputs.size()); ++output) {
            if (!iequals(file_name_of(journal, journal.solids[root_solid(journal, op, output)].file), mesh_file))
                continue;
            if (!shape)
                shape = shapes.fingerprint(v);
            const std::vector<Generation> &gens = journal.ops[op].outputs[output].gens;
            if (std::any_of(gens.begin(), gens.end(), [&shape](const Generation &g) { return !g.all && same_shape(g.fp, *shape); }))
                return true;
        }
    return false;
}

// `sure`: beside a bound part, one that has no guid, or was cut, needs more than the name, too.
static Found find_entry(const Model &model, const Journal &journal, const PartsBy &parts, const LinksBy &links, const json &entry, const std::string &auxiliaries, Shapes &shapes, bool sure = false)
{
    const std::string mesh_file = text_at(entry, "mesh_file"), id = text_at(entry, "id");
    Found             out;
    struct Candidate { LinkedVolume at; std::string guid, source; bool bound, named; int solid; bool kept { false }, twin { false }, body { false }; }; // `kept`: a piece of the mesh that the link keeps
    std::vector<Candidate> all;
    const GuidsOf             not_this(not_this_of(entry));
    const std::vector<size_t> bound_parts = parts.bound_to(entry);
    std::vector<size_t>       places      = parts.with_name(mesh_file);
    for (const std::vector<size_t> &more : { bound_parts, parts.from_source(id), parts.owned_by(id) })
        places.insert(places.end(), more.begin(), more.end());
    for (const size_t place : PartsBy::in_order(std::move(places))) {
        count_look();
        const PartsBy::Part &part = parts[place];
        // Whatever its name or its shape says.
        if (not_this.has(part.v->part_guid()) && (!part.at.piece || is_not_from(journal, part.v->part_guid(), part.solid) || is_named_for(journal, part.solid, id, mesh_file)))
            continue;
        Candidate            c { part.at, part.v->part_guid(), part.source, false, false, part.solid };
        // Also a piece that was edited since: it is no part in one piece.
        if (part.at.piece) {
            const std::set<std::string> &of        = parts.owners(part.solid);
            c.bound                                = of.count(id) > 0;
            const bool                   elsewhere = !of.empty() && !c.bound;
            // The id is as good as a guid, and stays when a piece is cut again.
            const bool of_link                     = !elsewhere && is_named_for(journal, c.solid, id, mesh_file);
            c.bound |= of_link && !id.empty() && c.source == id;
            // "a.stl~2" is another file of that name.
            c.named = of_link && iequals(c.source, mesh_file);
            c.twin  = of_link && !c.bound && !c.named;
        } else {
            c.bound = std::binary_search(bound_parts.begin(), bound_parts.end(), place);
            c.named = !links.has_other_with_guid(id, c.guid) && has_name(*part.v, mesh_file);
            if (!c.bound && part.changed)
                continue;
            // Only the shape and the name of a piece. That can be a copy that nobody noted, or another part.
            if (!c.bound && part.alike && !iequals(part.v->name, mesh_file) && !iequals(source_name(part.v->source.input_file), mesh_file))
                continue;
            c.body = !c.bound && c.named && has_shape_of_piece(journal, *part.v, mesh_file, shapes);
        }
        if (c.bound || c.named || c.twin)
            all.push_back(std::move(c));
    }
    std::optional<KeptFile> kept;
    // Never as the whole part, whatever its name is: a Yes would give the whole file to one body or one half of it. But a file can have
    // got the shape of one: then the known part has it, too, or the mesh that the link keeps.
    const auto              is_body = [&](const Candidate &c) {
        if (!c.body)
            return false;
        const ModelVolume &v = *model.objects[c.at.object]->volumes[c.at.volume];
        if (std::any_of(all.begin(), all.end(), [&](const Candidate &b) { return b.bound && !b.at.piece && shapes.same(v, *model.objects[b.at.object]->volumes[b.at.volume]); }))
            return false;
        if (!kept)
            kept.emplace(shapes, kept_path(entry, auxiliaries));
        return !kept->is_whole(v);
    };
    std::vector<Candidate>  whole_ones;
    for (const Candidate &c : all)
        if (is_body(c))
            out.others.push_back(c.at);
        else
            whole_ones.push_back(c);
    all = std::move(whole_ones);
    // The record says which part was cut. When that was none of the link, or nobody knows, only the mesh that the link keeps can
    // still tell. Without it the first ones are of another part, and the others are in doubt, see in_doubt().
    for (Candidate &c : all)
        if (!c.bound && c.at.piece) {
            if (!kept)
                kept.emplace(shapes, kept_path(entry, auxiliaries));
            c.kept = kept->is_solid_of(journal.solids[c.solid]);
        }
    // Pieces of "a.stl~2" that have the kept mesh: the mesh says that they are of the link, and the name that they are not. They are in
    // doubt when the link knows no part. All others of this name are of another file.
    std::vector<Candidate>  twins;
    for (const Candidate &c : all)
        if (c.twin && c.kept)
            twins.push_back(c);
    all.erase(std::remove_if(all.begin(), all.end(), [](const Candidate &c) { return c.twin; }), all.end());
    const auto              theirs   = std::stable_partition(all.begin(), all.end(), [&](const Candidate &c) { return c.bound || !c.at.piece || c.kept || !cut_part_has_id(journal, c.solid); });
    for (auto it = theirs; it != all.end(); ++it)
        out.others.push_back(it->at);
    all.erase(theirs, all.end());
    out.known = std::any_of(all.begin(), all.end(), [](const Candidate &c) { return c.bound || c.kept; });
    for (const Candidate &c : twins)
        (out.known ? out.others : out.twins).push_back(c.at);
    // A file beside the project: is it that of one of these parts? The mesh that the link keeps tells, when one of them has it.
    bool                    by_mesh = false;
    if (sure && !out.known && all.size() > 1) {
        if (!kept)
            kept.emplace(shapes, kept_path(entry, auxiliaries));
        by_mesh = std::any_of(all.begin(), all.end(), [&](const Candidate &c) { return kept->is_whole(*model.objects[c.at.object]->volumes[c.at.volume]); });
    }
    // While something is bound, a part that was given a guid and has another shape is another part of the same name.
    if (out.known || by_mesh) {
        auto                    volume = [&model](const Candidate &c) -> const ModelVolume & { return *model.objects[c.at.object]->volumes[c.at.volume]; };
        auto                    stays  = [&](const Candidate &c) {
            if (c.at.piece)
                return c.bound || (c.kept && !(sure && std::any_of(all.begin(), all.end(), [](const Candidate &b) { return b.bound; })));
            if (c.bound || is_cut_elsewhere(*model.objects[c.at.object], volume(c), mesh_file))
                return true;
            if (std::any_of(all.begin(), all.end(), [&](const Candidate &b) { return b.bound && !b.at.piece && shapes.same(volume(c), volume(b)); }))
                return true;
            if (!kept)
                kept.emplace(shapes, kept_path(entry, auxiliaries));
            return kept->is_whole(volume(c));
        };
        std::vector<Candidate> mine;
        const bool             whole = std::any_of(all.begin(), all.end(), [](const Candidate &c) { return c.bound && !c.at.piece; });
        for (const Candidate &c : all)
            if (stays(c))
                mine.push_back(c);
            else
                out.others.push_back(c.at);
        all          = std::move(mine);
        out.compared = whole || (kept && kept->can_be_read());
    }
    // Two sources can have the same file name, "a.stl" and "a.stl~2". Then the bound pieces tell which one it is.
    std::set<std::string> bound, named;
    for (const Candidate &c : all)
        if (c.at.piece)
            (c.bound ? bound : named).insert(c.source);
    // The id tells nothing about pieces with the file name. They belong here unless another link has the same file name.
    const bool by_id = bound.erase(id) > 0;
    if (by_id && bound.empty() && links.has_other_with_file(id, mesh_file))
        named.clear();
    std::set<std::string> sources = !bound.empty() ? bound : named; // "A.STL" is as good as "a.stl"
    if (by_id)
        sources.insert(id);
    for (const Candidate &c : all)
        if (!c.at.piece)
            out.volumes.push_back(c.at);
        else if (c.bound || sources.count(c.source) > 0) {
            out.volumes.push_back(c.at);
            out.solids.insert(c.solid);
        }
    out.shared = sharing(journal, parts, links, id, out.solids);
    return out;
}

std::vector<LinkedVolume> find_link(const Model &model, const Journal &given, const std::string &link_data, const std::string &link, const std::string &auxiliaries)
{
    const std::optional<json> data  = parse_links(link_data);
    const json *              entry = data ? entry_of(*data, link) : nullptr;
    if (!entry)
        return {};
    const Journal journal = with_links(given, data ? &*data : nullptr, auxiliaries);
    const LinksBy links(*data);
    Shapes        shapes;
    return find_entry(model, journal, PartsBy(model, journal, links, shapes), links, *entry, auxiliaries, shapes).volumes;
}

std::vector<LinkedVolume> find_all_links(const Model &model, const Journal &given, const std::string &link_data, const std::string &auxiliaries)
{
    const std::optional<json> data = parse_links(link_data);
    std::vector<LinkedVolume> out;
    if (!data)
        return out;
    const Journal         journal = with_links(given, data ? &*data : nullptr, auxiliaries);
    const LinksBy         links(*data);
    Shapes                shapes;
    const PartsBy         parts(model, journal, links, shapes);
    std::set<std::string> seen;
    for (const json &entry : child(*data, "links"))
        if (const std::string id = text_at(entry, "id"); !id.empty() && seen.insert(id).second) {
            const std::vector<LinkedVolume> found = find_entry(model, journal, parts, links, entry, auxiliaries, shapes).volumes;
            out.insert(out.end(), found.begin(), found.end());
        }
    return out;
}

// Says in the entry which volumes it is about.
static void bind_entry(json &entry, Model &model, const Journal &journal, const std::vector<LinkedVolume> &volumes)
{
    json guids = json::array(), names = json::array(), pieces = json::array();
    auto add = [](json &list, const json &value) {
        if (std::find(list.begin(), list.end(), value) == list.end())
            list.push_back(value);
    };
    // Before a part gets its first id. Only for pieces, as it goes through the whole record.
    std::vector<const ModelVolume *> parts;
    if (std::any_of(volumes.begin(), volumes.end(), [](const LinkedVolume &at) { return at.piece; }))
        for (const LinkedVolume &at : volumes)
            parts.push_back(model.objects[at.object]->volumes[at.volume]);
    const std::vector<Match> matches = matches_of(journal, parts);
    for (size_t n = 0; n < volumes.size(); ++n) {
        const LinkedVolume &at   = volumes[n];
        ModelVolume &       v    = *model.objects[at.object]->volumes[at.volume];
        const std::string   guid = v.ensure_part_guid();
        add(names, v.name);
        if (!at.piece)
            add(guids, guid);
        else if (const Match match = matches[n]; match.op >= 0)
            add(pieces, json { { "guid", guid }, { "journal_op", match.op }, { "output", match.output } });
    }
    json &out           = object_at(entry, "bind");
    out["guids"]        = guids;
    out["pieces"]       = pieces;
    out["object_names"] = names;
}

static std::string utc_now()
{
    char              text[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    return text;
}

// `keep`: the entry already says which revision this is.
static void set_applied(json &entry, const std::optional<Vec3d> &center, bool keep)
{
    json &applied = object_at(entry, "applied");
    if (!keep)
        // Nobody said which revision of the document the new mesh is, and an old fingerprint must not stay beside it.
        for (const char *key : { "sig", "sig16", "mid", "exported_at", "fp", "src_entry", "applied_at", "by" })
            applied[key] = nullptr;
    if (text_at(applied, "applied_at").empty())
        applied["applied_at"] = utc_now();
    if (text_at(applied, "by").empty())
        applied["by"] = "app";
    if (center)
        applied["cad_center"] = { center->x(), center->y(), center->z() };
}

// Keeps the mesh file in the project, byte by byte. onslicer-cli proves with it where the old mesh was. The fingerprint
// is of the same file: the next change in the document is found by comparing with it. Both are null when that is not
// possible: an entry must never describe another mesh.
// In two steps: note_source() writes the entry, and store_source() the file, once it is known that the entry can be stored.
struct Source
{
    std::string                        path;  // empty: the project has no folder for it
    std::shared_ptr<const std::string> bytes; // null: no file belongs there
};
static Source note_source(json &entry, const std::string &auxiliaries, const std::string &file)
{
    json &applied = object_at(entry, "applied");
    applied["src_entry"] = nullptr;
    applied["fp"]        = mesh_fingerprint(file);
    Source out;
    if (auxiliaries.empty())
        return out;
    const std::string name = std::string(LinkSources) + "/" + text_at(entry, "id") + ".stl";
    out.path               = (fs::path(auxiliaries) / name).string();
    out.bytes              = iends_with(file, ".stl") ? read_bytes(file) : nullptr;
    if (out.bytes)
        applied["src_entry"] = "Auxiliaries/" + name;
    return out;
}
// False: the file could not be written, and "src_entry" must become null.
static bool store_source(const Source &source)
{
    if (source.path.empty() || (source.bytes && write_bytes(source.path, *source.bytes)))
        return true;
    boost::system::error_code ec;
    fs::remove(source.path, ec);
    return !source.bytes;
}
// Both, and the text of `data`, which has `entry` in it. Nothing, and no file is changed, when the text could not be read
// again.
static std::optional<std::string> store_entry(const json &data, json &entry, const Source &source)
{
    std::optional<std::string> text = file_text(data);
    if (text && !store_source(source)) {
        object_at(entry, "applied")["src_entry"] = nullptr;
        text = file_text(data); // shorter
    }
    return text;
}

static std::optional<json> parse_entry(const std::string &text, std::string &error)
{
    json              entry = parse_json(text);
    const std::string id    = text_at(entry, "id");
    if (!entry.is_object())
        error = "The entry of the link is not JSON.";
    // The id becomes part of a file name.
    else if (id.empty() || !std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }))
        error = "The entry of the link has no usable id.";
    else if (text_at(entry, "mesh_file").empty())
        error = "The entry of the link does not name its mesh file.";
    else
        return entry;
    return {};
}

const Journal *journal_of(Model &model)
{
    static std::string            text, links, folder;
    static std::optional<Journal> journal;
    if (!model.model_info)
        return nullptr;
    const auto it = model.model_info->metadata_items.find(MetadataKey);
    if (it == model.model_info->metadata_items.end() || it->second.empty())
        return nullptr;
    const std::string now = read_link_file(model).value_or(""), auxiliaries = model.get_auxiliary_file_temp_path();
    const bool        fresh = it->second != text;
    if (fresh) {
        journal = from_json(it->second);
        text    = it->second;
    }
    if (journal && (fresh || now != links || auxiliaries != folder))
        name_links(*journal, now, auxiliaries);
    links  = now;
    folder = auxiliaries;
    return journal && !is_of_another_project(model, *journal) ? &*journal : nullptr;
}

bool set_link(Model &model, const Journal &given, std::string &link_data, const std::string &text, const std::vector<size_t> &objects, const std::string &project_id, std::string &error,
              const std::string &auxiliaries, std::optional<Journal> *followed)
{
    if (followed)
        followed->reset();
    std::optional<json> entry = parse_entry(text, error);
    if (!entry)
        return false;
    std::optional<json> data = link_data.empty() ? json { { "schema", LinkSchema }, { "project_id", project_id }, { "links", json::array() } } : parse_links(link_data);
    if (!data) {
        error = is_newer_version(link_data) ? "The links of this project were made by another version." : CannotBeRead;
        return false;
    }
    const std::string id = text_at(*entry, "id"), mesh_file = text_at(*entry, "mesh_file");
    if (child(*data, "links").size() >= MaxLinks && !entry_of(*data, id)) {
        error = "A project cannot have more than " + std::to_string(MaxLinks) + " links.";
        return false;
    }
    for (const json &other : child(*data, "links"))
        if (text_at(other, "id") != id && iequals(text_at(other, "mesh_file"), mesh_file)) {
            error = "Another link of this project has the mesh file " + mesh_file + ".";
            return false;
        }
    std::vector<LinkedVolume> named, solids;
    for (size_t o : objects) {
        if (o >= model.objects.size()) {
            error = "There is no such object.";
            return false;
        }
        for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i)
            if (const ModelVolume &v = *model.objects[o]->volumes[i]; is_solid(v)) {
                solids.push_back({ o, i, false });
                if (has_name(v, mesh_file))
                    named.push_back(solids.back());
            }
    }
    if (named.empty() && solids.size() == 1)
        named = solids;
    if (named.empty()) {
        error = "None of the new parts comes from " + mesh_file + ".";
        return false;
    }
    // Before the first new id: with one part that is known the shape of the others counts no longer.
    Journal    journal = with_links(given, data ? &*data : nullptr, auxiliaries);
    const bool lost    = follow_ids(model, journal);
    bind_entry(*entry, model, journal, named);
    const ModelVolume &first = *model.objects[named.front().object]->volumes[named.front().volume];
    set_applied(*entry, first.source.input_file.empty() ? std::nullopt : std::optional<Vec3d>(first.source.mesh_offset), true);
    // Only a file that was read just now.
    const Source source = note_source(*entry, auxiliaries, was_opened(first.source.input_file) ? first.source.input_file : std::string());
    json &links = (*data)["links"];
    if (!links.is_array())
        links = json::array();
    auto place = std::find_if(links.begin(), links.end(), [&id](const json &l) { return text_at(l, "id") == id; });
    if (place == links.end())
        place = links.insert(links.end(), *entry);
    else {
        keep_binding(*entry, *place);
        *place = *entry;
    }
    // Sent again as the part of this link.
    for (const LinkedVolume &at : named)
        drop_not_this(*place, model.objects[at.object]->volumes[at.volume]->part_guid());
    std::optional<std::string> stored = store_entry(*data, *place, source);
    if (!stored) {
        error = "This link was not stored. With it, the app could no longer read the link data of this project.";
        return false;
    }
    link_data = std::move(*stored);
    if (lost && followed)
        *followed = std::move(journal);
    return true;
}

AnswerStored store_answer(Model &model, const Recipe &recipe, const std::string &link_data, const std::function<void()> &ready)
{
    AnswerStored                     out;
    const std::optional<std::string> before = read_link_file(model);
    const bool                       links  = link_data != before.value_or(""), record = !is_stored(model, recipe.journal);
    // Tried once and put back: an undo step has to begin before the file changes.
    if (links) {
        out.links = !write_link_file(model, link_data);
        write_link_file(model, before);
        if (out.links)
            return out;
    }
    const auto begin = [&] {
        if (ready)
            ready();
        if (links)
            out.links = !write_link_file(model, link_data);
    };
    if (record) {
        const SaveResult saved = save_recipe(model, recipe, begin);
        out.full = saved.full;
        out.ok   = saved.ok && !out.links;
    } else {
        if (links)
            begin();
        out.ok = !out.links;
    }
    return out;
}

bool leave_by_shape(Model &model, Journal &journal, std::string &link_data, const std::string &link, const RefreshPlan &plan, const std::string &auxiliaries, bool *full)
{
    if (full)
        *full = false;
    std::optional<json> data = parse_links(link_data);
    if (!data || !data->contains("links"))
        return false;
    Journal next = journal;
    follow_ids(model, next); // all of them, as the others are known by their id from then on
    bool found = false;
    for (json &entry : (*data)["links"])
        if (text_at(entry, "id") == link) {
            found = true;
            for (const ShapeOnly &s : plan.by_shape)
                for (const ModelObject *object : model.objects)
                    for (const ModelVolume *v : object->volumes)
                        if (object->id() == s.object_id && v->id() == s.volume_id) {
                            add_not_this(entry, v->ensure_part_guid());
                            Output &of = next.ops[s.op].outputs[s.output];
                            if (iequals(of.guid, v->part_guid())) {
                                of.guid.clear();
                                of.by_shape = false;
                            }
                            of.copies.erase(std::remove(of.copies.begin(), of.copies.end(), v->part_guid()), of.copies.end());
                        }
        }
    std::optional<std::string> text = found ? file_text(*data) : std::nullopt;
    if (!text)
        return false;
    if (!has_room(next)) {
        if (full)
            *full = true;
        return false;
    }
    link_data = std::move(*text);
    journal   = std::move(next);
    name_links(journal, &*data, auxiliaries);
    return true;
}

bool store_link(Model &model, const Journal &journal, const std::string &entry, const std::vector<size_t> &objects, std::string &error, bool *ids_lost)
{
    std::string before;
    if (!read_links(model, before, error))
        return false;
    // The name of the field is that of onslicer-cli.
    static const std::string IdKey = "OnslicerProjectId";
    std::string              id;
    if (model.model_info)
        if (const auto it = model.model_info->metadata_items.find(IdKey); it != model.model_info->metadata_items.end())
            id = it->second;
    if (id.empty()) {
        id = "p_";
        for (char c : boost::uuids::to_string(boost::uuids::random_generator()()))
            if (c != '-' && id.size() < 18)
                id += c;
    }
    std::string            links = before, record;
    std::optional<Journal> followed;
    if (ids_lost)
        *ids_lost = false;
    if (!set_link(model, journal, links, entry, objects, id, error, model.get_auxiliary_file_temp_path(), &followed))
        return false;
    // With this link a part of the project is known, and then nobody finds the pieces by their shape any more.
    if (followed) {
        if (!has_room(*followed)) {
            error = describe(Finding { Reason::RecordFull }, {});
            return false;
        }
        record = to_json(*followed);
    }
    if (!write_link_file(model, links)) {
        error = "The links could not be stored in the project.";
        return false;
    }
    if (before.empty() || followed) {
        if (!model.model_info)
            model.model_info = std::make_shared<ModelInfo>();
        if (before.empty())
            model.model_info->metadata_items[IdKey] = id;
        if (followed)
            model.model_info->metadata_items[MetadataKey] = record;
    }
    if (ids_lost)
        *ids_lost = followed.has_value();
    return true;
}

// ---- Updates -------------------------------------------------------------------------------

static std::string mm(const Vec3d &size)
{
    char text[100];
    std::snprintf(text, sizeof(text), "%.1f x %.1f x %.1f mm", size.x(), size.y(), size.z());
    return text;
}
static std::vector<double> list_of(const Vec3d &v) { return { v.x(), v.y(), v.z() }; }

// The mesh that the parts of the link were made from. The one that the project keeps is always right. The one that comes
// with the update can be any file: a part has to prove it.
struct OldMesh
{
    std::optional<indexed_triangle_set> mesh;
    bool                                given { false };
};
static OldMesh old_mesh(const json &entry, const LinkUpdate &update, const std::string &auxiliaries)
{
    if (std::optional<indexed_triangle_set> mesh = kept_mesh(entry, auxiliaries))
        return { std::move(mesh), false };
    if (update.old_file.empty() || !fs::path(update.old_file).is_absolute())
        return {};
    std::optional<indexed_triangle_set> mesh = read_source(update.old_file);
    return { std::move(mesh), true };
}

// The point of the old mesh file that the mesh of a volume is centered around.
static Vec3d old_center(const ModelVolume &v, const json &entry, const indexed_triangle_set &file, const OldMesh &old, const Options &options, bool &guessed)
{
    const indexed_triangle_set &mesh = v.mesh().its;
    std::vector<Vec3d>          known;
    if (!v.source.input_file.empty() || v.source.mesh_offset != Vec3d::Zero())
        known.push_back(v.source.mesh_offset);
    const json &applied = child(entry, "applied");
    if (const json &c = child(applied, "cad_center"); c.is_array() && c.size() == 3 && std::all_of(c.begin(), c.end(), [](const json &x) { return x.is_number(); }))
        known.emplace_back(c[0].get<double>(), c[1].get<double>(), c[2].get<double>());

    // The mesh file that it was made from proves it.
    const auto in_old = [&] { return locate_in_file(mesh, *old.mesh, known.empty() ? Vec3d(Vec3d::Zero()) : known.front(), options.same_vertex); };
    if (old.mesh && !old.given)
        if (const std::optional<Located> at = in_old())
            return at->shift;

    // The program leaves the point of the old mesh behind when it reloads a part. The new mesh tells which one is right.
    std::optional<Vec3d> best;
    double               most = -1.;
    for (const Vec3d &c : known)
        if (const double on = surface_agreement(translated(mesh, c), file, options.surface_distance); on > most) {
            best = c;
            most = on;
        }
    if (best)
        return *best;
    // Better than a guess, but a file of another time can have the same part at another place.
    if (old.mesh && old.given)
        if (const std::optional<Located> at = in_old())
            return at->shift;
    // Nothing is known: where most of it is on the new mesh. A move in the file cannot be seen then.
    // Whether it looks like growth or like a move does not matter here.
    guessed = true;
    const Vec3d                center = used_bounding_box(file).center();
    std::optional<Vec3d>       grew;
    const std::optional<Vec3d> by = frame_shift(translated(mesh, center), file, options, &grew);
    return center + (by ? *by : grew.value_or(Vec3d::Zero()));
}

static bool has_bodies(const std::optional<indexed_triangle_set> &mesh) { return mesh && split_shells(normalized(*mesh)).size() > 1; }
bool is_body_of(const ModelVolume &v, const indexed_triangle_set &file, const Options &options)
{
    const std::optional<Located> at = locate_in_file(v.mesh().its, file, Vec3d::Zero(), options.same_vertex);
    if (at)
        return !at->whole_file;
    // One of several equal bodies.
    const BodyMatch match = match_bodies({ &v }, file, "").front();
    return match.unsure || (!match.bodies.empty() && !match.whole);
}

using IsBody = std::function<bool(const ModelVolume &)>;
static IsBody body_of(const std::optional<indexed_triangle_set> &file, const Options &options)
{
    return file ? IsBody([&file, &options](const ModelVolume &v) { return is_body_of(v, *file, options); }) : IsBody();
}
// The parts without a record that look split off from the file of the link. `is_body` of the file that the project keeps,
// which has several bodies; empty when it is not known.
// `by_shape`: also when all of them have other names.
static std::vector<ModelVolume *> split_off(const PartsBy &parts, const LinksBy &links, const json &entry, const IsBody &is_body, bool by_shape = false)
{
    const std::string          mesh_file = text_at(entry, "mesh_file"), id = text_at(entry, "id");
    const std::vector<size_t>  places    = is_body ? parts.all() : parts.with_name(mesh_file); // a body can have any name
    const GuidsOf              not_this(not_this_of(entry));
    std::vector<ModelVolume *> out;
    for (auto it = places.begin(); it != places.end();) {
        const size_t               at     = parts[*it].at.object;
        const ModelObject *        object = parts[*it].v->get_object();
        std::vector<ModelVolume *> others;
        bool                       any = by_shape;
        for (; it != places.end() && parts[*it].at.object == at; ++it) {
            count_look();
            ModelVolume *v = parts[*it].v;
            if (parts[*it].at.piece || parts[*it].changed)
                continue;
            if (not_this.has(v->part_guid()) || links.has_other_with_guid(id, v->part_guid()) || links.has_other_for_name(id, *v))
                continue;
            // Before 1.10 the program gave the number only to the object.
            const bool split = is_split_name(v->name, mesh_file, true) || (iequals(v->name, mesh_file) && (is_split_name(object->name, mesh_file, true) || (is_body && is_body(*v))));
            any |= split;
            if (split)
                out.push_back(v);
            else if (is_body && source_name(v->source.input_file).empty() && !is_from_other_file(*v, mesh_file) && is_body(*v))
                others.push_back(v); // renamed
        }
        if (any)
            out.insert(out.end(), others.begin(), others.end());
    }
    return out;
}

static std::vector<std::string> without_part(const Model &model, const Journal &given, const std::optional<json> &data, const std::string &auxiliaries, const Options &options)
{
    const Journal             journal = with_links(given, data ? &*data : nullptr, auxiliaries);
    Shapes                    shapes;
    std::vector<std::string>  out;
    const LinksBy             links(data ? *data : json());
    const PartsBy             parts(model, journal, links, shapes);
    if (data)
        for (const json &entry : child(*data, "links")) {
            const std::string id = text_at(entry, "id");
            if (id.empty())
                continue;
            const Found found = find_entry(model, journal, parts, links, entry, auxiliaries, shapes);
            if (!found.volumes.empty() || !found.twins.empty())
                continue;
            KeptFile     kept(shapes, kept_path(entry, auxiliaries));
            const IsBody is_body = kept.can_be_read() ? IsBody([&](const ModelVolume &v) { return kept.has_body(v, options); }) : IsBody();
            if ((is_body && !kept.has_bodies()) || split_off(parts, links, entry, is_body, true).empty())
                out.push_back(id);
        }
    return out;
}

std::vector<std::string> links_without_part(const Model &model, const Journal &journal, const std::string &link_data, const std::string &auxiliaries, const Options &options)
{
    return without_part(model, journal, parse_links(link_data), auxiliaries, options);
}

LinkState link_state(Model &model, const Journal &journal, const Options &options)
{
    LinkState out;
    out.links = read_link_file(model, &out.readable).value_or("");
    if (!out.links.empty())
        out.without_part = without_part(model, journal, parse_links(out.links, &out.readable), model.get_auxiliary_file_temp_path(), options);
    if (!out.readable)
        out.links.clear();
    return out;
}

std::string linked_mesh_file(const Model &model, const Journal &given, const std::string &link_data, const std::vector<const ModelVolume *> &parts, const indexed_triangle_set &old, const Options &options)
{
    const std::optional<json> data    = parse_links(link_data);
    const Journal             journal = with_links(given, data ? &*data : nullptr, "");
    std::string               out;
    std::set<const ModelVolume *> linked;
    Shapes                        shapes;
    const IsBody                  is_body = [&](const ModelVolume &v) { return is_body_of(v, old, options); };
    const LinksBy                 links(data ? *data : json());
    const PartsBy                 parts_by(model, journal, links, shapes);
    if (data)
        for (const json &entry : child(*data, "links")) {
            std::set<const ModelVolume *> of_entry;
            for (const LinkedVolume &at : find_entry(model, journal, parts_by, links, entry, "", shapes).volumes)
                of_entry.insert(model.objects[at.object]->volumes[at.volume]);
            for (const ModelVolume *v : split_off(parts_by, links, entry, is_body))
                of_entry.insert(v);
            if (std::none_of(parts.begin(), parts.end(), [&of_entry](const ModelVolume *v) { return of_entry.count(v) > 0; }))
                continue;
            const std::string name = text_at(entry, "mesh_file");
            if (!is_file_name(name) || (!out.empty() && !iequals(out, name)))
                return {};
            out = name;
            linked.insert(of_entry.begin(), of_entry.end());
        }
    return std::all_of(parts.begin(), parts.end(), [&linked](const ModelVolume *v) { return linked.count(v) > 0; }) ? out : std::string();
}

static std::string name_of(const ModelVolume &v)
{
    const ModelObject &object = *v.get_object();
    return std::count_if(object.volumes.begin(), object.volumes.end(), [](const ModelVolume *w) { return is_solid(*w); }) == 1 ? object.name : v.name;
}

std::vector<ReloadFile> files_of_reload(Model &model, const Journal &given, const PathMemory &memory, const PiecesFound &found, const std::vector<std::set<int>> &same_file)
{
    const std::optional<json> data    = parse_links(read_link_file(model).value_or(""));
    const Journal             journal = with_links(given, data ? &*data : nullptr, model.get_auxiliary_file_temp_path());
    const LinksBy             links(data ? *data : json());
    Shapes                    shapes;
    const PartsBy             parts(model, journal, links, shapes);
    enum class Is { Same, Other, Unknown };
    const auto compare = [&](int a, int b) {
        if (std::any_of(same_file.begin(), same_file.end(), [a, b](const std::set<int> &of) { return of.count(a) > 0 && of.count(b) > 0; }))
            return Is::Same;
        const Solid &s = journal.solids[a], &o = journal.solids[b];
        if (s.not_of != o.not_of)
            return Is::Other;
        const std::set<std::string> &of = parts.owners(a), &to = parts.owners(b);
        if (!of.empty() && !to.empty())
            return std::any_of(of.begin(), of.end(), [&to](const std::string &id) { return to.count(id) > 0; }) ? Is::Same : Is::Other;
        const std::string path = remembered_path(memory, journal, a), other = remembered_path(memory, journal, b);
        if (!path.empty() && !other.empty())
            return path == other ? Is::Same : Is::Other;
        return !s.versions.empty() && !o.versions.empty() && s.versions.back().id == o.versions.back().id ? Is::Same : Is::Unknown;
    };
    // One that is of the same file as a part of it is of that file, and one of another file is not.
    const auto belongs = [&](const ReloadFile &file, int solid) {
        bool other = false;
        for (const int of : file.solids) {
            const Is is = compare(of, solid);
            if (is == Is::Same)
                return is;
            other |= is == Is::Other;
        }
        return other ? Is::Other : Is::Unknown;
    };
    std::vector<ReloadFile> out;
    for (const auto &[name, selected] : found.solids) {
        const size_t first = out.size();
        std::vector<int> others; // with a file of this name, and nothing told yet whether it is one of these
        for (const int solid : selected) {
            const auto to = std::find_if(out.begin() + long(first), out.end(), [&](const ReloadFile &f) { return belongs(f, solid) != Is::Other; });
            if (to == out.end())
                out.push_back({ out.size() == first ? name : name + "~" + std::to_string(1000 + out.size() - first), name, { solid }, {}, {} });
            else if (belongs(*to, solid) == Is::Same || name.empty())
                to->solids.push_back(solid);
            else
                others.push_back(solid); // also when the user selected both
        }
        for (int s = 0; s < int(journal.solids.size()) && !name.empty(); ++s)
            if (journal.solids[s].file == name && !parts.live_of(s).empty() && std::count(selected.begin(), selected.end(), s) == 0)
                others.push_back(s);
        // Each solid gets one file: what is known first, and as long as that brings in more.
        for (bool more = true; more;) {
            more = false;
            for (size_t i = first; i < out.size(); ++i)
                for (auto it = others.begin(); it != others.end();)
                    if (belongs(out[i], *it) == Is::Same) {
                        out[i].solids.push_back(*it);
                        it   = others.erase(it);
                        more = true;
                    } else
                        ++it;
            // A selected one that is of none of these files has one of its own.
            const auto alone = std::find_if(others.begin(), others.end(), [&](int solid) {
                return std::count(selected.begin(), selected.end(), solid) != 0 && std::none_of(out.begin() + long(first), out.end(), [&](const ReloadFile &f) { return belongs(f, solid) != Is::Other; });
            });
            if (!more && alone != others.end()) {
                out.push_back({ out.size() == first ? name : name + "~" + std::to_string(1000 + out.size() - first), name, { *alone }, {}, {} });
                others.erase(alone);
                more = true;
            }
        }
        for (const int solid : others)
            if (const auto to = std::find_if(out.begin() + long(first), out.end(), [&](const ReloadFile &f) { return belongs(f, solid) == Is::Unknown; }); to != out.end())
                to->unsure.push_back(solid);
        for (size_t i = first; i < out.size(); ++i)
            for (const ModelVolume *v : found.parts.at(name))
                if (const Match m = match_of(journal, *v); m.op >= 0 && std::count(out[i].solids.begin(), out[i].solids.end(), root_solid(journal, m.op, m.output)) != 0)
                    out[i].parts.push_back(v);
    }
    for (ReloadFile &file : out) {
        std::set<std::string> of;
        for (const int solid : file.solids)
            of.insert(parts.owners(solid).begin(), parts.owners(solid).end());
        file.link = of.size() == 1 ? *of.begin() : std::string();
    }
    return out;
}

std::string same_file_question(const Model &model, const Journal &journal, const ReloadFile &file)
{
    std::set<std::string> names;
    for (const Live &l : find_live(model, journal))
        if (l.match.op >= 0 && std::count(file.unsure.begin(), file.unsure.end(), root_solid(journal, l.match.op, l.match.output)) != 0)
            names.insert(name_of(*l.v));
    return boost::algorithm::join(names, ", ") + (names.size() == 1 ? " also comes from a file named " : " also come from a file named ") + file_name_of(journal, file.name) + ". Is it the same file? If it is, " +
           (names.size() == 1 ? "this part changes" : "these parts change") + ", too.";
}

void name_apart(Journal &journal, const std::vector<int> &solids)
{
    if (solids.empty())
        return;
    const std::string whole = file_name_of(journal.solids[solids.front()].file);
    std::string       name;
    for (int n = 2; name.empty(); ++n)
        if (const std::string next = whole + "~" + std::to_string(n); std::none_of(journal.solids.begin(), journal.solids.end(), [&next](const Solid &s) { return s.file == next; }))
            name = next;
    for (const int s : solids)
        journal.solids[s].file = name;
}

// The links that have the name of a file. The parts are looked at once, and only when there is such a link.
class FileOwners
{
public:
    // `data` must live as long as this.
    FileOwners(const Model &model, const Journal &journal, const json &data, const std::string &auxiliaries) : m_model(model), m_given(journal), m_data(data), m_auxiliaries(auxiliaries)
    {
        for (const json &entry : child(data, "links"))
            m_entries.emplace(boost::algorithm::to_upper_copy(text_at(entry, "mesh_file")), &entry);
    }
    std::optional<std::string> linked_part(const std::string &path, const std::vector<const ModelVolume *> &parts)
    {
        const std::string file        = fs::path(path).filename().string();
        const auto        at          = [this](const LinkedVolume &l) -> const ModelVolume * { return m_model.objects[l.object]->volumes[l.volume]; };
        auto [it, end]                = m_entries.equal_range(boost::algorithm::to_upper_copy(file));
        for (; it != end; ++it) {
            const std::vector<LinkedVolume> &found = parts_of(*it->second);
            if (std::all_of(parts.begin(), parts.end(), [&](const ModelVolume *v) { return std::any_of(found.begin(), found.end(), [&](const LinkedVolume &l) { return at(l) == v; }); }))
                continue;
            const auto linked = std::find_if(found.begin(), found.end(), [&](const LinkedVolume &l) { return std::count(parts.begin(), parts.end(), at(l)) == 0; });
            return linked == found.end() ? file : name_of(*at(*linked));
        }
        return {};
    }

private:
    const std::vector<LinkedVolume> &parts_of(const json &entry)
    {
        const auto known = m_found.find(&entry);
        if (known != m_found.end())
            return known->second;
        if (!m_links) {
            m_links.emplace(m_data);
            m_journal.emplace(with_links(m_given, &m_data, m_auxiliaries));
            m_parts.emplace(m_model, *m_journal, *m_links, m_shapes);
        }
        return m_found[&entry] = find_entry(m_model, *m_journal, *m_parts, *m_links, entry, m_auxiliaries, m_shapes, true).volumes;
    }

    const Model &                                      m_model;
    const Journal &                                    m_given;
    const json &                                       m_data;
    const std::string                                  m_auxiliaries;
    std::multimap<std::string, const json *>           m_entries; // by the name of the file in capitals
    Shapes                                             m_shapes;
    std::optional<Journal>                             m_journal; // with the names of the links
    std::optional<LinksBy>                             m_links;
    std::optional<PartsBy>                             m_parts;
    std::map<const json *, std::vector<LinkedVolume>>  m_found;
};

std::vector<WhoseFile> whose_files(Model &model, const Journal &journal, const std::string &project_file, const std::vector<FileOfParts> &files)
{
    std::vector<WhoseFile> out(files.size());
    // A link never names a project. The user knows a file that is not beside the project.
    const auto in_doubt = [&project_file](const FileOfParts &f) { return !f.parts.empty() && !source_name(f.path).empty() && is_beside(project_file, f.path); };
    if (std::none_of(files.begin(), files.end(), in_doubt))
        return out;
    bool                      known     = true;
    const std::string         link_data = read_link_file(model, &known).value_or("");
    const std::optional<json> data      = known && !link_data.empty() ? parse_links(link_data) : std::nullopt;
    known                               = known && (data || link_data.empty());
    if (known && !data)
        return out;
    std::optional<FileOwners> owners;
    if (known)
        owners.emplace(model, journal, *data, model.get_auxiliary_file_temp_path());
    for (size_t i = 0; i < files.size(); ++i)
        if (in_doubt(files[i])) {
            out[i].known = known;
            if (known)
                out[i].linked = owners->linked_part(files[i].path, files[i].parts);
        }
    return out;
}

// The name in the recipe: another file of the same name gets a number.
static std::string source_of(const Journal &journal, const std::string &mesh_file, const indexed_triangle_set &mesh)
{
    const std::string id = content_id(normalized(mesh));
    for (int n = 1;; ++n) {
        const std::string name = n == 1 ? mesh_file : mesh_file + "~" + std::to_string(n);
        if (std::none_of(journal.solids.begin(), journal.solids.end(), [&](const Solid &s) { return s.file == name && s.versions.back().id != id; }))
            return name;
    }
}

// What all updates of a call look at. Nothing of it changes while they are planned.
struct LookedAt
{
    LookedAt(const Model &model, const Journal &journal, const json &data) : links(data), parts(model, journal, links, shapes) {}
    Shapes        shapes;
    const LinksBy links;
    const PartsBy parts;
};

std::vector<ModelVolume *> record_link_splits(Model &model, Recipe &recipe, const std::string &link_data, const std::vector<LinkUpdate> &updates, const std::string &auxiliaries, const Options &options)
{
    std::vector<ModelVolume *> marked;
    const std::optional<json>  data = parse_links(link_data);
    name_links(recipe.journal, data ? &*data : nullptr, auxiliaries);
    std::optional<LookedAt> looked_at; // until a split is recorded
    for (const LinkUpdate &update : updates) {
        const json *entry = data ? entry_of(*data, update.link) : nullptr;
        if (!entry)
            continue;
        const std::optional<indexed_triangle_set> kept = old_mesh(*entry, update, auxiliaries).mesh;
        try {
            if (!has_bodies(kept))
                continue;
        } catch (const TooMuchWork &) {
            continue; // plan_links() tells
        }
        if (!looked_at)
            looked_at.emplace(model, recipe.journal, *data);
        const std::vector<ModelVolume *> split = split_off(looked_at->parts, looked_at->links, *entry, body_of(kept, options));
        if (split.empty() || std::any_of(split.begin(), split.end(), [](const ModelVolume *v) { return v->get_object()->is_cut(); }))
            continue;
        looked_at.reset();
        Recipe           next = recipe;
        const SplitParts done = adopt_split(next, split, *kept, source_of(recipe.journal, text_at(*entry, "mesh_file"), *kept), options);
        if (done.other.empty() && done.unsure.empty()) {
            // The old mesh proves that the part of the link was split here, so the record says that.
            std::string part;
            for (const json &guid : child(child(*entry, "bind"), "guids"))
                if (part.empty() && guid.is_string())
                    part = guid.get<std::string>();
            const auto is_found = [&done](const Output &o) { return std::any_of(done.found.begin(), done.found.end(), [&o](const ModelVolume *v) { return iequals(v->part_guid(), o.guid); }); };
            for (Op &op : next.journal.ops)
                if (op.mode == Mode::Split && std::any_of(op.outputs.begin(), op.outputs.end(), is_found))
                    for (Input &in : op.inputs)
                        if (in.op < 0 && in.guid.empty())
                            in.guid = part;
            recipe = std::move(next);
            marked.insert(marked.end(), done.marked.begin(), done.marked.end());
        } else
            for (ModelVolume *v : done.marked)
                v->set_part_guid("");
    }
    return marked;
}

namespace {
struct Doubt { bool moved { false }, unsure { false }; };
}

// For LinkPlan::grows. apply_links() knows the exact text, but only after the parts have changed. So this has a reserve for
// what is written there. All texts here can have any length, and JSON makes up to six bytes of one.
static std::optional<long long> growth(const Model &model, const json &entry, const LinkPlan &plan, const std::vector<LinkedVolume> &volumes)
{
    const json fresh = plan.update.entry.empty() ? entry : parse_json(plan.update.entry);
    if (!is_within_json_limits(shortest_of(fresh)))
        return {};
    size_t out = 4096 + 6 * text_at(entry, "id").size(); // set_applied() and note_source()
    for (const LinkedVolume &at : volumes) {         // bind_entry()
        const ModelVolume &v = *model.objects[at.object]->volumes[at.volume];
        out += 512 + 6 * (v.name.size() + v.part_guid().size());
    }
    for (const NewBody &body : plan.refresh.new_bodies)
        out += 512 + 6 * body.name.size();
    if (!plan.update.entry.empty())
        out += shortest_of(json { { "bind", child(entry, "bind") } }).size(); // keep_binding()
    return (long long) (out + shortest_of(fresh).size()) - (long long) shortest_of(entry).size();
}
// Whether the link data, which has `size` bytes now, may have no room for an update. Then the plan is Failed.
static bool is_without_room(LinkPlan &plan, size_t size)
{
    if (plan.grows && (long long) size + *plan.grows <= (long long) MaxJsonBytes)
        return false;
    LinkResult out;
    out.link    = plan.result.link;
    out.message = plan.grows ? "The part was not updated. Its new version might not fit into the link data of this project." :
                               "The part was not updated. The link data of this project cannot take in its new version.";
    plan.result = std::move(out);
    plan.swaps.clear();
    plan.has_refresh = false;
    return true;
}

static std::vector<LinkedVolume> elsewhere_in(const Journal &journal, const std::set<int> &solids, const std::string &link, const std::string &mesh_file, const indexed_triangle_set &old_mesh, const std::vector<Live> &live)
{
    std::vector<LinkedVolume> out;
    std::set<int>             others; // recorded with another file
    std::copy_if(solids.begin(), solids.end(), std::inserter(others, others.end()), [&](int s) { return journal.solids[s].file != link && !iequals(file_name_of(journal, journal.solids[s].file), mesh_file); });
    if (others.empty())
        return out;
    const indexed_triangle_set              file = normalized(old_mesh);
    std::vector<std::pair<Fingerprint, Vec3d>> bodies; // and where they are
    auto add = [&bodies](const indexed_triangle_set &its) {
        const Vec3d center = used_bounding_box(its).center();
        bodies.emplace_back(fingerprint(translated(its, -center)), center);
    };
    add(file);
    if (const std::vector<indexed_triangle_set> parts = split_solid(file); parts.size() > 1)
        for (const indexed_triangle_set &its : parts)
            add(its);
    for (const Live &l : live) {
        if (!l.match.found() || journal.ops[l.match.op].mode != Mode::Split)
            continue;
        const Output &of = journal.ops[l.match.op].outputs[l.match.output];
        const Input & in = journal.ops[l.match.op].inputs[of.input];
        if (in.op >= 0 || others.count(in.solid) == 0)
            continue;
        const Generation &gen = of.gens[l.match.generation];
        const Vec3d       at  = gen.c + journal.solids[in.solid].versions[gen.version].follow;
        std::vector<Vec3d> found;
        for (const auto &[shape, center] : bodies)
            if (same_shape(shape, gen.fp))
                found.push_back(center);
        if (found.size() == 1 && !close_abs(found.front(), at, 0.05))
            out.push_back({ l.object, l.volume, true });
    }
    return out;
}

std::vector<LinkedVolume> recorded_elsewhere(const Model &model, const Journal &given, const std::string &link_data, const std::string &link, const indexed_triangle_set &old_mesh)
{
    const std::optional<json> data  = parse_links(link_data);
    const json *              entry = data ? entry_of(*data, link) : nullptr;
    if (!entry)
        return {};
    const Journal journal = with_links(given, data ? &*data : nullptr, {});
    const LinksBy links(*data);
    Shapes        shapes;
    const PartsBy parts(model, journal, links, shapes);
    return elsewhere_in(journal, find_entry(model, journal, parts, links, *entry, {}, shapes).solids, link, text_at(*entry, "mesh_file"), old_mesh, parts.live());
}

// The link knows no part by its id. Those with the mesh that the link keeps, or with the new one, are its part. The others are
// named when there is such a one. Else nothing tells, unless it is a single part, or several copies of it, the link never listed
// an id or a piece, and it keeps no mesh that says something else. Pieces of one recorded file count as one part, and then
// nothing else may have the name.
// The parts in doubt, the first one to be asked about in front; none: do not ask. `fresh`: the new mesh of the link; empty when nobody has one.
static std::vector<LinkedVolume> in_doubt(Found &found, const Model &model, const Journal &journal, const PartsBy &parts, const LinksBy &links, const json &entry, const std::string &auxiliaries, Shapes &shapes, const indexed_triangle_set &fresh)
{
    const std::string file   = text_at(entry, "mesh_file");
    const auto        volume = [&model](const LinkedVolume &at) -> const ModelVolume & { return *model.objects[at.object]->volumes[at.volume]; };
    // A cut or a converted one is refused later, whoever it is.
    const auto        cannot = [&](const LinkedVolume &at) { const ModelVolume &v = volume(at); return !at.piece && (is_cut_elsewhere(*v.get_object(), v, file) || v.source.is_converted_from_inches || v.source.is_converted_from_meters); };
    if (found.known || std::any_of(found.volumes.begin(), found.volumes.end(), cannot))
        return {};
    KeptFile   kept(shapes, kept_path(entry, auxiliaries));
    std::vector<LinkedVolume> mine, others;
    bool                      old = false, old_part = false; // one has the mesh that the link keeps; one that is no piece
    for (const LinkedVolume &at : found.volumes) {
        const bool was = kept.is_whole(volume(at));
        old |= was;
        old_part |= was && !at.piece;
        (was || (!fresh.indices.empty() && is_same_mesh(volume(at), fresh)) ? mine : others).push_back(at);
    }
    others.insert(others.end(), found.twins.begin(), found.twins.end());
    if (others.empty())
        return {};
    const auto has_no_id = [&](const LinkedVolume &at) { return volume(at).part_guid().empty(); };
    // One with the kept mesh is the part of the link. The others are other parts then, with an id or without, as beside a known one. When it
    // is only a piece, one without an id can be a piece of the same part, and then the mesh does not decide.
    if (old && (old_part || std::none_of(others.begin(), others.end(), has_no_id))) {
        found.volumes = std::move(mine);
        found.solids.clear();
        found.others.insert(found.others.end(), others.begin(), others.end());
        return {};
    }
    // Whatever the link has listed, also as a part that is not its own.
    const json &bind   = child(entry, "bind");
    const bool  listed = !child(bind, "guids").empty() || !child(bind, "pieces").empty() || !child(bind, "not_this").empty();
    // Without an id it can be the linked part after somebody changed it, so it is asked about first.
    const auto nameless = std::find_if(others.begin(), others.end(), has_no_id);
    if (nameless != others.end())
        std::rotate(others.begin(), nameless, others.end());
    if (listed || kept.can_be_read() || !mine.empty())
        return others;
    // Without an id nothing keeps the part of another link to a file of this name out.
    if (links.has_other_with_file(text_at(entry, "id"), file) && std::any_of(others.begin(), others.end(), [&](const LinkedVolume &at) { return at.piece || volume(at).part_guid().empty(); }))
        return others;
    // All that has the name in the project, whether find_entry() took it or not. Better one too many: that is only a question.
    std::set<int>                    files;
    std::vector<const ModelVolume *> whole;
    for (const size_t place : parts.like(file)) {
        const PartsBy::Part &part = parts[place];
        const bool           named = may_be_named(*part.v, file);
        if (part.at.piece ? named || iequals(file_name_of(journal, part.source), file) : named)
            part.at.piece ? void(files.insert(part.solid)) : whole.push_back(part.v);
    }
    const bool one = files.empty() ? std::all_of(whole.begin(), whole.end(), [&](const ModelVolume *v) { return has_name(*v, file) && shapes.same(*v, *whole.front()); }) : files.size() == 1 && whole.empty();
    return one ? std::vector<LinkedVolume>() : others;
}

// One question is about parts of one shape, or about the pieces of one solid.
static NameOnly first_question(const std::vector<LinkedVolume> &doubt, const Model &model, const Journal &journal, const PartsBy &parts, const json &entry, const std::string &auxiliaries, Shapes &shapes)
{
    const auto volume = [&model](const LinkedVolume &at) { return model.objects[at.object]->volumes[at.volume]; };
    const LinkedVolume &  first = doubt.front();
    const int             solid = first.piece ? parts.solid_of(volume(first)) : -1;
    NameOnly              out;
    std::set<std::string> names;
    for (const LinkedVolume &at : doubt)
        if (at.piece == first.piece && (at.piece ? parts.solid_of(volume(at)) == solid : shapes.same(*volume(at), *volume(first)))) {
            out.volumes.push_back(volume(at)->id());
            names.insert(name_of(*volume(at)));
        }
    out.names       = boost::algorithm::join(names, ", ");
    out.file        = text_at(entry, "mesh_file");
    KeptFile kept(shapes, kept_path(entry, auxiliaries));
    out.other_shape = kept.can_be_read() && !(solid >= 0 && kept.is_solid_of(journal.solids[solid]));
    return out;
}

// What plan_link() found out about the parts, also when it ends early.
namespace { struct Whose { bool found { false }; std::vector<LinkedVolume> own, doubt, others; std::vector<ModelVolume *> split; }; }

static std::string left_untold(const std::string &mesh_file, const std::set<std::string> &names)
{
    return "Another part named " + mesh_file + " was not updated, because nothing tells whether it is the same part: " + boost::algorithm::join(names, ", ") + ".";
}

static void plan_link(LinkPlan &plan, const Model &model, const Recipe &recipe, const json &data, std::optional<LookedAt> &looked_at, const UpdateAnswers &answers, const std::string &auxiliaries, Doubt &doubt, Whose &whose)
{
    LinkResult &r     = plan.result;
    const auto  end   = [&r](LinkStatus status, std::string message, std::string code = {}) {
        r.status  = status;
        r.message = std::move(message);
        r.code    = std::move(code);
    };
    const json *entry = entry_of(data, plan.update.link);
    if (!entry)
        return end(LinkStatus::NotFound, "This project has no such link.");
    const std::string mesh_file = text_at(*entry, "mesh_file");
    const bool        no_mesh   = plan.update.file.empty();
    if (!no_mesh && !iequals(fs::path(plan.update.file).filename().string(), mesh_file))
        return end(LinkStatus::Failed, "The new file must have the name " + mesh_file + ".");
    if (!plan.update.entry.empty()) {
        std::string               error;
        const std::optional<json> fresh = parse_entry(plan.update.entry, error);
        if (!fresh)
            return end(LinkStatus::Failed, error);
        if (text_at(*fresh, "id") != plan.update.link || !iequals(text_at(*fresh, "mesh_file"), mesh_file))
            return end(LinkStatus::Failed, "The new entry is about another link or another mesh file.");
    }
    if (!looked_at)
        looked_at.emplace(model, recipe.journal, data);
    auto &[shapes, links, parts] = *looked_at;
    Found                                     found = find_entry(model, recipe.journal, parts, links, *entry, auxiliaries, shapes);
    whose.found  = true;
    whose.own    = found.volumes;
    whose.others = found.others;
    const OldMesh                             old   = old_mesh(*entry, plan.update, auxiliaries);
    const std::optional<indexed_triangle_set> kept  = old.given ? std::nullopt : old.mesh;
    const bool                                many  = has_bodies(kept);
    // What record_link_splits() could not record. Without the old mesh only the names tell, so then a part that is found
    // counts more, unless it is one of them: it must not become the whole file.
    if (many || !kept)
        if (const std::vector<ModelVolume *> &split = whose.split = split_off(parts, links, *entry, body_of(kept, plan.options));
            !split.empty() && (many || found.volumes.empty() || std::any_of(split.begin(), split.end(), [&mesh_file](const ModelVolume *v) { return iequals(v->name, mesh_file); }))) {
            const auto cut = std::find_if(split.begin(), split.end(), [&mesh_file](const ModelVolume *v) {
                return v->get_object()->is_cut() || (is_split_name(v->name, mesh_file, true) && !is_split_name(v->name, mesh_file)) || (is_split_name(v->get_object()->name, mesh_file, true) && !is_split_name(v->get_object()->name, mesh_file));
            });
            std::vector<BodyMatch>       matches = many || has_bodies(old.mesh) ? match_bodies({ split.begin(), split.end() }, *old.mesh, mesh_file) : std::vector<BodyMatch>(split.size());
            // A file that does not have all of them says nothing about any of them.
            if (old.given && std::any_of(matches.begin(), matches.end(), [](const BodyMatch &m) { return m.bodies.empty() && !m.unsure; }))
                matches.assign(split.size(), BodyMatch());
            size_t                       what    = 0;
            while (what + 1 < split.size() && !matches[what].bodies.empty() && !matches[what].whole)
                ++what;
            if (cut != split.end())
                return end(LinkStatus::Refused, not_recorded_cut(name_of(**cut), cut_from(recipe.journal, parts.live(), **cut), mesh_file), CutNotRecorded);
            if (matches[what].unsure)
                return end(LinkStatus::Refused, name_of(*split[what]) + ": The project has no record of how this part was split. It is equal to several parts of the old " + mesh_file +
                                                    ", and nothing tells which one it is. Delete the parts of " + mesh_file + " and import the new file.", SplitEqualBodies);
            // A part that was split since the project was opened has no file name yet, and "Reload from disk" needs one.
            const std::string reload = split[what]->source.input_file.empty() ? "Save and close the project, open it again, right-click the part" : many ? "Right-click it" : "Right-click the part";
            return end(LinkStatus::Refused, name_of(*split[what]) + ": The project has no record of how this part was split" +
                                                (many ? ". It is not a part of the old " + mesh_file + " that this project keeps. " : ", and it does not keep the old " + mesh_file + ". ") + reload +
                                                ", choose \"Reload from disk\", and pick the file as it was when the part was split. Then update it again.",
                       SplitNotRecorded);
        }
    if (found.volumes.empty() && found.twins.empty()) {
        std::string message = "No part of this project is known to come from " + mesh_file + ".";
        // Copies that nobody noted, of pieces that are gone.
        RefreshEntry gone { plan.mesh, {} };
        for (const int solid : parts.solids_of(plan.update.link))
            if (parts.owners(solid).size() == 1)
                gone.solids.insert(solid);
        for (int i = 0; i < int(recipe.journal.solids.size()); ++i)
            if (recipe.journal.solids[i].file == plan.update.link && recipe.journal.solids[i].not_of != plan.update.link)
                gone.solids.insert(i);
        if (!gone.solids.empty() && !no_mesh)
            for (const std::string &line : left_lines(plan_refresh(model, recipe, std::vector<RefreshEntry> { std::move(gone) }, plan.options), recipe))
                message += " " + line;
        std::set<std::string> names;
        for (const LinkedVolume &at : found.others)
            names.insert(name_of(*model.objects[at.object]->volumes[at.volume]));
        if (!names.empty())
            message += " " + left_untold(mesh_file, names);
        return end(LinkStatus::NotFound, message);
    }
    if (const std::vector<LinkedVolume> doubt = in_doubt(found, model, recipe.journal, parts, links, *entry, auxiliaries, shapes, plan.mesh); !doubt.empty()) {
        whose.doubt = doubt;
        // Nobody can say which of them is which, so an answer whose they are would not help.
        std::set<std::string> alike_names;
        for (const LinkedVolume &at : doubt)
            if (std::any_of(parts.live().begin(), parts.live().end(), [&at](const Live &l) { return l.object == at.object && l.volume == at.volume && l.match.how == Match::How::Ambiguous; }))
                alike_names.insert(name_of(*model.objects[at.object]->volumes[at.volume]));
        if (!alike_names.empty())
            return end(LinkStatus::Refused, boost::algorithm::join(alike_names, ", ") + ": " + describe(Finding { Reason::PieceAmbiguous }, {}), to_string(Reason::PieceAmbiguous));
        plan.by_name = first_question(doubt, model, recipe.journal, parts, *entry, auxiliaries, shapes);
        plan.grows = growth(model, *entry, plan, found.volumes);
        return end(LinkStatus::Declined, name_question(plan.by_name), plan.by_name.other_shape ? SameNameOtherShape : SameName);
    }
    whose.own    = found.volumes; // some can be others now
    whose.others = found.others;
    if (!found.shared.empty()) {
        std::string others;
        for (const std::string &file : found.shared)
            others += (others.empty() ? "" : ", ") + file;
        return end(LinkStatus::Refused, "This project has one record for the parts of " + mesh_file + " and " + others + ", so an update would change all of them. Delete the part of " + others +
                                            ", send it to this project again, and then update both.", RecordShared);
    }
    std::set<std::string> other_shape, not_told; // names of the parts that stay
    // Pieces of a part that the record has no file for. When it had the shape of the linked part they are named, now and later.
    std::set<int>              alike;
    std::optional<Fingerprint> shape;
    if (kept)
        shape = fingerprint(translated(*kept, -used_bounding_box(*kept).center()));
    for (const Live &l : parts.live()) {
        const int solid = l.match.op < 0 ? -1 : root_solid(recipe.journal, l.match.op, l.match.output);
        if (solid < 0 || !recipe.journal.solids[solid].file.empty())
            continue;
        const auto mesh = recipe.solids.find(recipe.journal.solids[solid].versions.back().id);
        if (recipe.journal.solids[solid].not_of == plan.update.link ||
            (recipe.journal.solids[solid].not_of.empty() && shape && mesh != recipe.solids.end() && same_shape(*shape, fingerprint(translated(mesh->second, -used_bounding_box(mesh->second).center())))))
            alike.insert(solid);
    }
    for (const Live &l : parts.live())
        if (l.match.op >= 0 && alike.count(root_solid(recipe.journal, l.match.op, l.match.output)) != 0)
            not_told.insert(name_of(*l.v));
    for (const LinkedVolume &at : found.others) {
        const ModelVolume &v = *model.objects[at.object]->volumes[at.volume];
        plan.others.insert(v.id());
        if (!is_same_mesh(v, plan.mesh)) // else somebody has updated it already
            (found.compared && !at.piece ? other_shape : not_told).insert(name_of(v));
    }
    const Options &options = plan.options;

    std::string text;
    double      moved = 0.;
    std::vector<std::string> painted; // and moved in the file
    // Parts in one piece.
    for (const LinkedVolume &at : found.volumes) {
        const ModelObject &object = *model.objects[at.object];
        const ModelVolume &v      = *object.volumes[at.volume];
        if (at.piece)
            continue;
        if (is_cut_elsewhere(object, v, mesh_file))
            return end(LinkStatus::Refused, not_recorded_cut(object.name, cut_from(recipe.journal, parts.live(), v), mesh_file), CutNotRecorded);
        if (v.source.is_converted_from_inches || v.source.is_converted_from_meters)
            return end(LinkStatus::Refused, object.name + " was converted from another unit, so its mesh cannot be replaced.", "converted-unit");
    }
    if (no_mesh) { // whatever is known without it
        for (const LinkedVolume &at : found.volumes)
            if (const auto l = std::find_if(parts.live().begin(), parts.live().end(), [&](const Live &p) { return p.object == at.object && p.volume == at.volume && p.match.by_shape; }); l != parts.live().end())
                plan.refresh.by_shape.push_back({ model.objects[at.object]->id(), l->v->id(), name_of(*l->v), root_solid(recipe.journal, l->match.op, l->match.output), l->match.op, l->match.output });
        if (!plan.refresh.by_shape.empty())
            return end(LinkStatus::Declined, shape_question(plan.refresh, recipe), to_string(Reason::FoundByShape));
        const bool other_file = std::any_of(found.solids.begin(), found.solids.end(), [&](int solid) { return is_of_no_link(recipe.journal, solid); });
        return end(LinkStatus::Waiting, "There is no new file.", other_file ? RecordOtherFile : "");
    }
    for (const LinkedVolume &at : found.volumes) {
        if (at.piece)
            continue;
        const ModelObject &object = *model.objects[at.object];
        const ModelVolume &v      = *object.volumes[at.volume];
        bool     guessed = false;
        PartSwap swap { object.id(), v.id(), old_center(v, *entry, plan.mesh, old, options, guessed) };
        if (const std::optional<Located> same = locate_in_file(v.mesh().its, plan.mesh, swap.c_old, options.same_vertex);
            same && same->whole_file && (same->shift - swap.c_old).cwiseAbs().maxCoeff() < 1e-3)
            continue;
        if (!is_paint_within_limits(v))
            return end(LinkStatus::Refused, object.name + ": " + describe(Finding { Reason::PaintTooDeep }, {}), PaintTooDeep);
        const SourceChange change = compare_source(translated(v.mesh().its, swap.c_old), plan.mesh, options);
        if (change.moved) {
            moved = change.moved->norm();
            if (const std::string name = name_of(v); is_painted(v) && std::find(painted.begin(), painted.end(), name) == painted.end())
                painted.push_back(name);
            if (answers.moved == WhenMoved::Ask)
                doubt.moved = true;
            else if (answers.moved == WhenMoved::Stay)
                swap.c_old += *change.moved;
        }
        if (guessed)
            r.warnings.push_back(object.name + ": The project does not say where the old mesh was in its file. Please check where the part is on the plate.");
        if (change.reason && change.level == Level::Warn)
            r.warnings.push_back(object.name + ": The part changed a lot: " + mm(change.size_old) + " before, " + mm(change.size_new) + " now.");
        plan.swaps.push_back(swap);
        ++r.parts;
    }
    if (doubt.moved) {
        r.stay   = "The part stays where it is on the plate.";
        r.follow = "The part moves on the plate as it did in its CAD file.";
    }

    // Pieces of recorded cuts.
    const char *unsure_code = "";
    if (!found.solids.empty()) {
        const bool whole_copy = std::any_of(found.volumes.begin(), found.volumes.end(), [](const LinkedVolume &at) { return !at.piece; });
        plan.entries = { { plan.mesh, found.solids, whole_copy } };
        plan.options.moved_part = answers.moved == WhenMoved::Stay ? MovedPart::KeepPlane : answers.moved == WhenMoved::Follow ? MovedPart::FollowPart : MovedPart::Ask;
        if (plan.update.body_is_same)
            plan.options.levels[Reason::BodyReplaced] = Level::Warn;
        plan.refresh            = plan_refresh(model, recipe, plan.entries, plan.options);
        plan.grows              = growth(model, *entry, plan, found.volumes);
        // Before every other question: those are about parts that are pieces of the file. When it is refused, nobody is asked.
        if (plan.refresh.level < Level::Refuse && !plan.refresh.by_shape.empty()) {
            plan.swaps.clear();
            r.parts = 0;
            r.warnings.clear();
            plan.grows = growth(model, *entry, plan, found.volumes);
            return end(LinkStatus::Declined, shape_question(plan.refresh, recipe), to_string(Reason::FoundByShape));
        }
        const bool undecided    = std::any_of(plan.refresh.findings.begin(), plan.refresh.findings.end(), [](const Finding &f) { return f.reason == Reason::InferredAmbiguous && f.level == Level::Ask; });
        if (undecided && answers.unsure != WhenUnsure::Ask && !plan.refresh.has(Reason::PaintTooDeep)) {
            std::string message = "The part was left as it is.";
            for (const Finding &f : plan.refresh.findings)
                if (const std::string line = describe(f, plan.refresh); f.reason == Reason::InferredAmbiguous && message.find(line) == std::string::npos)
                    message += " " + line;
            plan.swaps.clear();
            r.parts = 0;
            r.warnings.clear();
            return end(LinkStatus::Declined, message, CutReadingUndecided);
        }
        const bool replaced     = !plan.update.body_is_same && plan.refresh.level == Level::Ask && std::any_of(plan.refresh.replaced.begin(), plan.refresh.replaced.end(), [](const ReplacedBody &b) { return !b.likely; });
        unsure_code             = replaced ? BodyUndecided : "";
        if (answers.unsure == WhenUnsure::Apply && replaced) {
            std::string message = "The part was left as it is.";
            for (const std::string &line : lines_of(plan.refresh, recipe, Level::Ask))
                message += " " + line;
            plan.swaps.clear();
            r.parts = 0;
            r.warnings.clear();
            return end(LinkStatus::Declined, message + " If they are different parts, delete the old one and update again.", BodyUndecided);
        }
        if (answers.unsure == WhenUnsure::Apply && plan.refresh.level == Level::Ask) {
            plan.options = overridden(plan.options, plan.refresh, Level::Ask);
            plan.refresh = plan_refresh(model, recipe, plan.entries, plan.options);
        }
        std::string reasons;
        for (const std::string &line : lines_of(plan.refresh, recipe, plan.refresh.level))
            reasons += (reasons.empty() ? "" : " ") + line;
        if (plan.refresh.level == Level::Refuse)
            for (const Finding &f : plan.refresh.findings)
                if (f.level == Level::Refuse)
                    return end(LinkStatus::Refused, reasons, to_string(f.reason));
        if (plan.refresh.level == Level::Ask) {
            r.cut = true;
            for (const Finding &f : plan.refresh.findings)
                if (f.level == Level::Ask) {
                    if (f.reason == Reason::PartMoved) {
                        doubt.moved = true;
                        moved       = f.value;
                        r.stay      = "The cut stays where it was in CAD.";
                        r.follow    = "The cut moves along with the part.";
                    } else
                        doubt.unsure = true;
                }
            if (doubt.unsure && !plan.refresh.solids.empty()) {
                const SolidPlan &s = plan.refresh.solids.front();
                r.size_before      = list_of(s.size_old);
                if (!s.mesh.indices.empty())
                    r.size_after = list_of(s.size_new);
                r.stayed = std::clamp(1. - s.changed, 0., 1.);
            }
            text = asks_for_place(plan.refresh) ? may_be_moved(plan.refresh) : reasons;
            if (!plan.refresh.replaced.empty())
                text += " If they are different parts, leave them as they are, delete the old one, and update again.";
        }
        plan.has_refresh = !plan.refresh.pieces.empty();
        r.pieces         = int(plan.refresh.pieces.size());
        for (int solid : found.solids)
            if (is_of_no_link(recipe.journal, solid)) {
                if (answers.unsure != WhenUnsure::Apply && plan.has_refresh) {
                    r.cut        = true;
                    doubt.unsure = true;
                    unsure_code  = RecordOtherFile;
                    text += (text.empty() ? "" : " ") + std::string("The pieces of ") + mesh_file + " are recorded as pieces of " + file_name_of(recipe.journal, recipe.journal.solids[solid].file) + ". Update them from " + mesh_file + "?";
                }
                plan.adopted.insert(solid);
            }
        if (kept && plan.has_refresh)
            for (const LinkedVolume &at : elsewhere_in(recipe.journal, found.solids, plan.update.link, mesh_file, *kept, parts.live()))
                r.warnings.push_back(name_of(*model.objects[at.object]->volumes[at.volume]) + ": The record of its split may be about another part. Please check where it is on the plate.");
        for (const std::string &line : left_lines(plan.refresh, recipe))
            r.warnings.push_back(line);
        for (const std::string &line : lines_of(plan.refresh, recipe, Level::Warn))
            r.warnings.push_back(line);
        // One with the shape of a piece is not that piece when another part is.
        const std::vector<Live> &live = parts.live();
        if (many && plan.has_refresh)
            for (const ModelObject *object : model.objects)
                for (const ModelVolume *v : object->volumes)
                    if (is_solid(*v) && std::none_of(live.begin(), live.end(), [v](const Live &l) { return l.v == v && l.match.op >= 0; }) && source_name(v->source.input_file).empty() && !v->source.input_file.empty() && is_body_of(*v, *kept, options))
                        r.warnings.push_back(name_of(*v) + ": It has the shape of a part of the old " + mesh_file + ", but another name, so it was not updated.");
    }

    plan.grows = growth(model, *entry, plan, found.volumes);
    if (doubt.moved) {
        char by[100];
        std::snprintf(by, sizeof(by), "The part seems to have moved by %.2f mm in its CAD file.", moved);
        r.decision = "moved";
        return end(LinkStatus::NeedsDecision, text.empty() ? by : text);
    }
    if (doubt.unsure) {
        if (answers.unsure == WhenUnsure::Skip) {
            doubt.unsure = false;
            plan.swaps.clear();
            plan.has_refresh = false;
            r.parts = r.pieces = 0;
            r.warnings.clear();
            return end(LinkStatus::Declined, asks_for_place(plan.refresh) ? left_where_it_is(plan.refresh, recipe) : "The part was left as it is. " + text);
        }
        r.decision = "unsure";
        return end(LinkStatus::NeedsDecision, text, unsure_code);
    }
    for (const int solid : alike)
        plan.refresh.not_of[solid] = plan.update.link; // after the plans: each of them starts anew
    if (!other_shape.empty())
        r.warnings.push_back("Another part named " + mesh_file + " has a different shape and was not updated: " + boost::algorithm::join(other_shape, ", ") + ".");
    if (!not_told.empty())
        r.warnings.push_back(left_untold(mesh_file, not_told));
    if (plan.swaps.empty() && !plan.has_refresh)
        return end(LinkStatus::Unchanged, "The part is up to date.");
    if (plan.has_refresh)
        for (const std::string &name : painted_and_moved(plan.refresh))
            if (std::find(painted.begin(), painted.end(), name) == painted.end())
                painted.push_back(name);
    if (!painted.empty())
        r.warnings.push_back(paint_may_be_missing(painted));
    if (plan.has_refresh)
        text = report(plan.refresh, recipe, {}, false);
    else
        text = "Updated " + mesh_file + ".";
    end(LinkStatus::Updated, text);
}

// LinkPlan::parts. Only tells what plan_link() has decided.
static void note_parts(LinkPlan &plan, const Model &model, const Journal &journal, const PartsBy &parts, const json &entry, const Whose &whose, const std::string &auxiliaries, Shapes &shapes)
{
    const LinkResult &r         = plan.result;
    const std::string id        = plan.update.link, mesh_file = text_at(entry, "mesh_file"),
                      code     = !r.code.empty() ? r.code : !r.decision.empty() ? r.decision : r.status == LinkStatus::Failed ? UpdateFailed : r.status == LinkStatus::Declined ? Skipped : "";
    const bool        by_name   = r.code == SameName || r.code == SameNameOtherShape, by_shape = r.code == to_string(Reason::FoundByShape);
    std::set<const ModelVolume *> told;
    const std::vector<size_t>     bound = parts.bound_to(entry);
    KeptFile                      kept(shapes, kept_path(entry, auxiliaries));
    const auto add = [&](size_t object, size_t volume, Verdict verdict, const std::string &why, bool own = false) {
        const ModelVolume *v = model.objects[object]->volumes[volume];
        if (!told.insert(v).second)
            return;
        LinkPart part;
        part.link    = id;
        part.solid   = parts.solid_of(v);
        part.at      = { object, volume, part.solid >= 0 };
        part.verdict = verdict;
        part.code    = why;
        part.known   = own && (part.solid >= 0 ? parts.owners(part.solid).count(id) > 0 || journal.solids[part.solid].file == id || kept.is_solid_of(journal.solids[part.solid]) :
                                                 std::any_of(bound.begin(), bound.end(), [&](size_t place) { return parts[place].v == v; }) || kept.is_whole(*v));
        plan.parts.push_back(std::move(part));
    };
    for (const LinkedVolume &at : whose.doubt)
        add(at.object, at.volume, by_name ? Verdict::Asked : Verdict::Refused, code);
    const bool refused = r.status == LinkStatus::Refused || r.status == LinkStatus::Failed || r.status == LinkStatus::NotFound;
    // Pieces whose body is no longer in the file.
    std::set<const ModelVolume *> gone;
    for (const Live &l : parts.live())
        if (std::any_of(plan.refresh.kept.begin(), plan.refresh.kept.end(), [&l](const std::array<int, 3> &k) { return k[0] == l.match.op && k[1] == l.match.output; }))
            gone.insert(l.v);
    for (const LinkedVolume &at : whose.own) {
        const ObjectID volume = model.objects[at.object]->volumes[at.volume]->id();
        Verdict        verdict = Verdict::Refused;
        if (r.status == LinkStatus::Updated)
            verdict = std::any_of(plan.swaps.begin(), plan.swaps.end(), [&](const PartSwap &s) { return s.volume == volume; }) ||
                              (plan.has_refresh && std::any_of(plan.refresh.pieces.begin(), plan.refresh.pieces.end(), [&](const PiecePlan &p) { return p.volume_id == volume; })) ?
                          Verdict::Written :
                          Verdict::UpToDate;
        else if (r.status == LinkStatus::Unchanged)
            verdict = Verdict::UpToDate;
        else if (r.status == LinkStatus::Waiting || by_name || (by_shape && std::none_of(plan.refresh.by_shape.begin(), plan.refresh.by_shape.end(), [&](const ShapeOnly &s) { return s.volume_id == volume; })))
            verdict = Verdict::Waits;
        else if (!refused)
            verdict = code == Skipped ? Verdict::Left : Verdict::Asked;
        const auto stays = std::find_if(plan.refresh.staying.begin(), plan.refresh.staying.end(), [&volume](const StayingPiece &s) { return s.volume_id == volume && s.old; });
        if (verdict == Verdict::UpToDate && stays != plan.refresh.staying.end())
            add(at.object, at.volume, Verdict::Left, to_string(stays->reason), true);
        else if (verdict == Verdict::UpToDate && gone.count(model.objects[at.object]->volumes[at.volume]) != 0)
            add(at.object, at.volume, Verdict::Left, to_string(Reason::BodyGone), true);
        else
            add(at.object, at.volume, verdict, verdict == Verdict::Written || verdict == Verdict::UpToDate ? std::string() : code, true);
    }
    // The rest stays as it is, and can be named.
    std::set<int> solids; // of the link
    for (const LinkPart &part : plan.parts)
        if (part.solid >= 0)
            solids.insert(part.solid);
    for (const int solid : parts.solids_of(id))
        solids.insert(solid);
    for (const LinkedVolume &at : whose.others)
        add(at.object, at.volume, Verdict::Left, SameName);
    const std::set<const ModelVolume *> split(whose.split.begin(), whose.split.end());
    std::set<const ModelVolume *>       alike;
    for (const Alike &a : parts.alike())
        if (std::any_of(a.of.begin(), a.of.end(), [&](const Match &m) { return solids.count(root_solid(journal, m.op, m.output)) != 0; }))
            alike.insert(a.v);
    const std::set<const ModelVolume *> changed = parts.changed_of(journal, solids);
    const std::vector<size_t> like = parts.like(mesh_file);
    const auto                rest = [&](const std::set<const ModelVolume *> &of, Verdict verdict, const std::string &why) {
        for (const ModelVolume *v : of) {
            const auto &objects = model.objects;
            const auto  o       = std::find(objects.begin(), objects.end(), v->get_object());
            const auto &volumes = (*o)->volumes;
            add(size_t(o - objects.begin()), size_t(std::find(volumes.begin(), volumes.end(), v) - volumes.begin()), verdict, why);
        }
    };
    rest(split, refused ? Verdict::Refused : Verdict::Left, refused ? code : std::string(SplitNotRecorded));
    for (const size_t place : parts.refused_by(entry))
        add(parts[place].at.object, parts[place].at.volume, Verdict::Left, NotThis);
    rest(changed, Verdict::Left, ChangedCopy);
    for (const size_t place : like)
        if (may_be_named(*parts[place].v, mesh_file) || (parts[place].at.piece && iequals(file_name_of(journal, parts[place].source), mesh_file)))
            add(parts[place].at.object, parts[place].at.volume, Verdict::Left, SameName);
    rest(alike, Verdict::Left, SameShape);
    // The sets above are in the order of the memory.
    std::sort(plan.parts.begin(), plan.parts.end(), [](const LinkPart &a, const LinkPart &b) { return std::tie(a.at.object, a.at.volume) < std::tie(b.at.object, b.at.volume); });
}

std::vector<LinkPart> all_parts(const Model &model, const LinkPlan &plan)
{
    std::vector<LinkPart> out;
    for (size_t o = 0; o < model.objects.size(); ++o)
        for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i) {
            if (!is_solid(*model.objects[o]->volumes[i]))
                continue;
            const auto it = std::find_if(plan.parts.begin(), plan.parts.end(), [&](const LinkPart &p) { return p.at.object == o && p.at.volume == i; });
            if (it != plan.parts.end()) {
                out.push_back(*it);
                continue;
            }
            LinkPart none;
            none.link = plan.update.link;
            none.at   = { o, i, false };
            out.push_back(std::move(none));
        }
    return out;
}

static const char *const TooManyAtOnce = "Repeating the cuts and splits of all these parts at once would take too much work. Update the project again to go on with the rest.";

std::vector<LinkPlan> plan_links(const Model &model, const Recipe &given, const std::string &link_data, const std::vector<LinkUpdate> &updates, const UpdateAnswers &answers, const MeshReader &read,
                                 const std::string &auxiliaries, const Options &options)
{
    const std::optional<json> data = parse_links(link_data);
    const Journal named     = with_links(given.journal, data ? &*data : nullptr, auxiliaries);
    const bool    same      = named.link_files == given.journal.link_files && named.links == given.journal.links && named.bound == given.journal.bound && named.not_this == given.journal.not_this;
    const Recipe with_names = same ? Recipe() : Recipe { named, given.solids };
    const Recipe &recipe    = same ? given : with_names;
    std::vector<LinkPlan>     out;
    std::set<std::string>     seen;
    std::optional<size_t>     size; // of the link data
    std::optional<LookedAt>   looked_at;
    bool                      moved = false, unsure = false;
    PlanWork                  all; // of the links so far
    for (const LinkUpdate &update : updates) {
        LinkPlan plan;
        plan.update            = update;
        plan.result.link       = update.link;
        plan.options           = options;
        plan.options.same_part = true;
        Doubt doubt;
        Whose whose;
        if (!data) {
            plan.result.status  = LinkStatus::NotFound;
            plan.result.message = link_data.empty() || is_newer_version(link_data) ? "This project has no links that this version can read." : CannotBeRead + std::string(" No part was updated.");
        } else if (!seen.insert(update.link).second)
            plan.result.message = "The link is in the list twice.";
        else if (std::optional<indexed_triangle_set> mesh = update.file.empty() ? indexed_triangle_set() : read(update.file); !mesh || (mesh->indices.empty() && !update.file.empty()))
            plan.result.message = "The new file cannot be read: " + update.file;
        else {
            plan.mesh = std::move(*mesh);
            bool  edge = false; // it cannot be taken apart
            plan.options.max_work = std::min(options.max_work, options.max_work_of_call - all.done);
            plan.options.max_kept = std::min(options.max_kept, options.max_kept_of_call - all.kept);
            try {
                plan_link(plan, model, recipe, *data, looked_at, answers, auxiliaries, doubt, whose);
            } catch (const TooMuchWork &e) { // one part does not stop the others
                plan.result         = {};
                plan.result.link    = update.link;
                plan.result.status  = LinkStatus::Refused;
                plan.result.code    = to_string(Reason::TooLarge);
                plan.result.message = e.what();
                plan.swaps.clear();
                plan.has_refresh = false;
                doubt            = {};
                // Also when the work of the links before left less for this one: the file is too large for any call.
                edge = dynamic_cast<const TooManyAtOneEdge *>(&e) != nullptr;
                if (edge)
                    plan.result.message = text_at(*entry_of(*data, update.link), "mesh_file") + " has too many triangles at one edge to be taken apart.";
            }
            // One that is refused for its size does not take the room of those after it: it would do so again in the next call.
            if (plan.result.code != to_string(Reason::TooLarge)) {
                all.done += plan.refresh.work.done;
                all.kept += plan.refresh.work.kept;
            }
            // It is not this part that is too large when it would have been taken alone.
            if (plan.result.code == to_string(Reason::TooLarge) && !edge && (plan.options.max_work < options.max_work || plan.options.max_kept < options.max_kept))
                plan.result.message = TooManyAtOnce;
            // Before anybody is asked a question about it. The app asks about these two that were left, too.
            const LinkResult &r = plan.result;
            if (!update.file.empty() && (r.status == LinkStatus::Updated || r.status == LinkStatus::NeedsDecision || (r.status == LinkStatus::Declined && (r.code == CutReadingUndecided || r.code == BodyUndecided || r.code == to_string(Reason::FoundByShape) || r.code == SameName || r.code == SameNameOtherShape)))) {
                if (!size)
                    size = shortest(*data).size();
                is_without_room(plan, *size);
            }
        }
        if (const json *entry = data ? entry_of(*data, update.link) : nullptr) {
            if (!looked_at)
                looked_at.emplace(model, recipe.journal, *data);
            auto &[shapes, links, parts] = *looked_at;
            if (!whose.found) { // it has failed before that
                Found found  = find_entry(model, recipe.journal, parts, links, *entry, auxiliaries, shapes);
                whose.doubt  = in_doubt(found, model, recipe.journal, parts, links, *entry, auxiliaries, shapes, {});
                whose.own    = found.volumes;
                whose.others = found.others;
            }
            note_parts(plan, model, recipe.journal, parts, *entry, whose, auxiliaries, shapes);
        }
        moved |= plan.result.decision == "moved";
        unsure |= plan.result.decision == "unsure";
        out.push_back(std::move(plan));
    }
    // All or nothing until the last question is answered, and one question at a time.
    if (moved || unsure)
        for (LinkPlan &plan : out) {
            LinkResult &r = plan.result;
            if (r.status == LinkStatus::NeedsDecision && (r.decision == "moved") == moved) {
                r.parts = r.pieces = 0;
                r.warnings.clear();
            } else if (r.status == LinkStatus::NeedsDecision || r.status == LinkStatus::Updated || r.status == LinkStatus::Unchanged || r.status == LinkStatus::Declined) {
                LinkResult waiting;
                waiting.link    = r.link;
                waiting.status  = LinkStatus::Waiting;
                waiting.message = "Nothing was done yet, because another part needs an answer first.";
                r               = std::move(waiting);
            }
            plan.swaps.clear();
            plan.has_refresh = false;
            for (LinkPart &part : plan.parts)
                if (part.verdict == Verdict::Written)
                    part.verdict = Verdict::Waits;
        }
    return out;
}

bool changes_model(const std::vector<LinkPlan> &plans)
{
    return std::any_of(plans.begin(), plans.end(), [](const LinkPlan &p) { return p.result.status == LinkStatus::Updated; });
}

bool stores_recipe(const std::vector<LinkPlan> &plans, const Journal &before, const Journal &now)
{
    const bool found = to_json(before) != to_json(now);
    return std::any_of(plans.begin(), plans.end(), [found](const LinkPlan &p) { return p.has_refresh || (found && p.result.status == LinkStatus::Unchanged && !p.update.entry.empty()); });
}

std::string name_question(const NameOnly &parts)
{
    if (parts.other_shape)
        return parts.names + ": this has the name of the file " + parts.file + ", but not the shape that the project kept for the linked part. Is it the linked part? Yes gives it the new shape.";
    return parts.names + ": this has the name of the file " + parts.file + ", but the project does not know whether it is the linked part. Is it? Yes gives it the new shape.";
}
std::string name_no(const NameOnly &parts)
{
    return parts.volumes.size() == 1 ? "It stays as it is and no longer belongs to " + parts.file + ". You will not be asked about it again." :
                                       "They stay as they are and no longer belong to " + parts.file + ". You will not be asked about them again.";
}
std::string name_left(const NameOnly &parts) { return parts.names + ": left as " + (parts.volumes.size() == 1 ? "it is." : "they are."); }

NewIds::NewIds(Model &model) : m_model(model)
{
    for (const ModelObject *object : model.objects)
        for (const ModelVolume *v : object->volumes)
            if (v->part_guid().empty())
                m_without.insert(v);
}
void NewIds::take_back() const
{
    for (ModelObject *object : m_model.objects)
        for (ModelVolume *v : object->volumes)
            if (m_without.count(v) != 0)
                v->set_part_guid("");
}

bool answer_name(Model &model, std::string &link_data, const std::string &link, const NameOnly &parts, bool yes, Journal &journal, bool *full)
{
    if (full)
        *full = false;
    std::optional<json> data = parse_links(link_data);
    if (!data || !data->contains("links"))
        return false;
    std::vector<const ModelVolume *> asked;
    for (const ModelObject *object : model.objects)
        for (const ModelVolume *v : object->volumes)
            if (std::count(parts.volumes.begin(), parts.volumes.end(), v->id()) != 0)
                asked.push_back(v);
    const NewIds ids(model);
    if (yes) {
        const std::vector<Match> matches = matches_of(journal, asked);
        if (std::any_of(matches.begin(), matches.end(), [](const Match &m) { return m.how == Match::How::Ambiguous; }))
            return false; // see plan_link(): it does not ask about these
    }
    // Before the first new id: with one part that is known the shape of the others counts no longer. After a Yes the record has the
    // ids of its pieces, so that they stay pieces, and the link lists them as such.
    std::map<const ModelVolume *, OutputId> pieces;
    std::optional<Journal>                  next;
    if (yes) {
        next.emplace(journal);
        const std::vector<Match> matches = matches_of(*next, asked);
        follow_ids(model, *next);
        for (size_t i = 0; i < asked.size(); ++i)
            if (const Match &match = matches[i]; match.found()) {
                pieces[asked[i]] = { match.op, match.output };
                if (match.how == Match::How::Lost && next->ops[match.op].outputs[match.output].guid.empty())
                    take_over_id(*next, { match.op, match.output }, asked[i]->ensure_part_guid());
            }
        if (!pieces.empty() && !has_room(*next)) {
            ids.take_back();
            if (full)
                *full = true;
            return false;
        }
    }
    bool found = false;
    for (json &entry : (*data)["links"])
        if (text_at(entry, "id") == link)
            for (const ModelObject *object : model.objects)
                for (const ModelVolume *v : object->volumes)
                    if (std::count(parts.volumes.begin(), parts.volumes.end(), v->id()) != 0) {
                        found = true;
                        if (!yes) {
                            add_not_this(entry, v->ensure_part_guid());
                            continue;
                        }
                        drop_not_this(entry, v->ensure_part_guid());
                        if (const auto piece = pieces.find(v); piece != pieces.end()) {
                            json &list = object_at(entry, "bind")["pieces"];
                            if (!list.is_array())
                                list = json::array();
                            list.push_back({ { "guid", v->part_guid() }, { "journal_op", piece->second.first }, { "output", piece->second.second } });
                            continue;
                        }
                        json &guids = object_at(entry, "bind")["guids"];
                        if (!guids.is_array())
                            guids = json::array();
                        if (!has_guid(guids, v->part_guid()))
                            guids.push_back(v->part_guid());
                    }
    std::optional<std::string> text = found ? file_text(*data) : std::nullopt;
    if (!text) {
        ids.take_back();
        return false;
    }
    if (next)
        journal = std::move(*next);
    else {
        for (const Match &match : matches_of(journal, asked)) // all pieces of a solid are in one question
            if (match.op >= 0)
                if (Solid &solid = journal.solids[root_solid(journal, match.op, match.output)]; solid.not_of.empty())
                    solid.not_of = link;
    }
    link_data = std::move(*text);
    return true;
}

bool AskedOnce::is_new(const std::string &link, const std::string &what, const std::vector<ObjectID> &volumes)
{
    if (std::any_of(volumes.begin(), volumes.end(), [&](const ObjectID &id) { return m_asked.count({ link, what, id }) > 0; }))
        return false;
    for (const ObjectID &id : volumes)
        m_asked.insert({ link, what, id });
    return true;
}

static ModelVolume *find_volume(Model &model, const PartSwap &swap)
{
    for (ModelObject *object : model.objects)
        if (object->id() == swap.object)
            for (ModelVolume *v : object->volumes)
                if (v->id() == swap.volume)
                    return v;
    return nullptr;
}

// As apply_refresh() does it for a piece: all that can fail or needs memory first.
struct ReadySwap
{
    ModelVolume *volume { nullptr };
    NewMesh      is;
    Vec3d        c_old, c_new;
    std::string  input_file; // for a later cut, or "Reload from disk"
};

static bool prepare_swap(ReadySwap &to, ModelVolume *volume, const indexed_triangle_set &file, const Vec3d &c_old, const std::string &path)
{
    // An update before this one can have changed the part, when two links have the same.
    if (volume == nullptr || !is_paint_within_limits(*volume) || !volume->reproject_paint_keep(TriangleMesh(translated(file, -c_old)), to.is.paint, nullptr, {}))
        return false;
    to.volume     = volume;
    to.c_old      = c_old;
    to.c_new      = used_bounding_box(file).center();
    to.input_file = path;
    set_new_mesh(to.is, translated(file, -to.c_new));
    return true;
}

static void swap_mesh(ReadySwap &from)
{
    put_mesh(*from.volume, from.is, from.c_new - from.c_old, from.c_new);
    from.volume->source.input_file.swap(from.input_file);
}

// Is what a record of cuts asks of an entry the same in both? See LinksBy::with_guid(), Journal::bound and Journal::not_this.
static bool knows_the_same(const json &a, const json &b)
{
    return text_at(a, "mesh_file") == text_at(b, "mesh_file") && [&a, &b] {
        for (const char *key : { "guids", "pieces", "not_this" })
            if (const json &was = child(child(a, "bind"), key), &is = child(child(b, "bind"), key); was != is && !(was.empty() && is.empty()))
                return false;
        return true;
    }();
}

std::vector<LinkResult> apply_links(Model &model, Recipe &recipe, std::string &link_data, std::vector<LinkPlan> plans, std::set<ObjectID> &changed, const std::string &auxiliaries,
                                    const std::function<void(const LinkPlan &)> &starts)
{
    std::optional<json>     data = parse_links(link_data);
    name_links(recipe.journal, data ? &*data : nullptr, auxiliaries);
    size_t                  size = data ? shortest(*data).size() : 0; // with the updates so far
    bool                    noted = false;
    std::map<std::string, const json *> last; // the last entry of each id: name_links() goes by it, and the first one is updated
    if (data)
        for (const json &entry : child(*data, "links"))
            last[text_at(entry, "id")] = &entry;
    std::optional<LinksBy>  links;
    std::optional<PartsBy>  parts; // kept as long as the updates change nothing but parts in one piece, and those are in `stale`
    std::set<const ModelVolume *> stale;
    // Those that change parts first: noting an update writes its mesh file, and the first `starts` has to see the project as
    // it was.
    std::vector<LinkPlan *> order;
    for (const bool changes : { true, false })
        for (LinkPlan &plan : plans)
            if ((plan.result.status == LinkStatus::Updated) == changes)
                order.push_back(&plan);
    for (LinkPlan *next : order) {
        LinkPlan &  plan = *next;
        LinkResult &r    = plan.result;
        std::set<const ModelVolume *> swapped;
        if (r.status == LinkStatus::Updated && !is_without_room(plan, size)) {
            if (plan.has_refresh && state_of(recipe.journal) != plan.refresh.journal) { // another link of this call was updated
                const auto not_of   = plan.refresh.not_of;
                plan.refresh        = plan_refresh(model, recipe, plan.entries, plan.options);
                plan.refresh.not_of = not_of;
            }
            const auto start = [&starts, &plan] {
                if (starts)
                    starts(plan);
            };
            // From `start` on nothing can fail any more, so a link is updated in all of its parts or in none.
            std::vector<ReadySwap> swaps(plan.swaps.size());
            std::set<ObjectID>     objects;
            bool                   ok = true;
            for (size_t i = 0; ok && i < swaps.size(); ++i) {
                ok = prepare_swap(swaps[i], find_volume(model, plan.swaps[i]), plan.mesh, plan.swaps[i].c_old, plan.update.file);
                objects.insert(plan.swaps[i].object);
                swapped.insert(swaps[i].volume);
                if (ok) // now, as this needs memory
                    stale.insert(swaps[i].volume);
            }
            if (plan.has_refresh) {
                for (const PiecePlan &piece : plan.refresh.pieces)
                    objects.insert(piece.object_id);
                for (const NewBody &body : plan.refresh.new_bodies)
                    for (const auto &[object, volume] : body.next_to)
                        objects.insert(object);
            }
            std::string code, why = "The part could not be updated.";
            if (ok && !plan.has_refresh)
                start();
            else if (ok) {
                for (int solid : plan.adopted)
                    plan.refresh.files[solid] = plan.update.link;
                SaveResult        saved;
                const ApplyResult done = apply_refresh(model, recipe, plan.refresh, plan.options, [&](const Recipe &next) { return (saved = save_recipe(model, next, start)).ok; });
                if (done.error == Reason::RecordNotStored) {
                    const Reason reason = saved.full ? Reason::RecordFull : Reason::RecordNotStored;
                    code                = to_string(reason);
                    why                 = "The part was not updated. " + describe(Finding { reason }, {});
                }
                ok = done.ok;
            }
            if (ok) {
                for (ReadySwap &swap : swaps)
                    swap_mesh(swap);
                if (plan.has_refresh)
                    parts.reset();
                changed.merge(objects);
            } else {
                LinkResult failed;
                failed.link    = r.link;
                failed.code    = std::move(code);
                failed.message = std::move(why);
                r              = std::move(failed);
                swapped.clear();
            }
        }
        if (data && (r.status == LinkStatus::Updated || (r.status == LinkStatus::Unchanged && !plan.update.entry.empty())))
            for (json &entry : (*data)["links"])
                if (text_at(entry, "id") == plan.update.link) {
                    Shapes                    shapes;
                    if (!links)
                        links.emplace(*data);
                    if (parts && (!plan.refresh.not_of.empty() || !parts->read_again(stale, recipe.journal)))
                        parts.reset();
                    stale.clear();
                    // Before the first new id: with one part that is known the shape of the others counts no longer. Nothing is lost when
                    // `parts` is still there.
                    if (!parts)
                        follow_ids(model, recipe.journal);
                    for (const auto &[solid, of] : plan.refresh.not_of)
                        recipe.journal.solids[solid].not_of = of;
                    if (!parts)
                        parts.emplace(model, recipe.journal, *links, shapes);
                    std::vector<LinkedVolume> volumes = find_entry(model, recipe.journal, *parts, *links, entry, auxiliaries, shapes).volumes;
                    // Somebody said that they are its pieces.
                    for (int solid : r.status == LinkStatus::Updated ? plan.adopted : std::set<int>())
                        recipe.journal.solids[solid].file = plan.update.link;
                    // One that has the new shape already looks like a bound one now.
                    volumes.erase(std::remove_if(volumes.begin(), volumes.end(), [&](const LinkedVolume &v) { return plan.others.count(model.objects[v.object]->volumes[v.volume]->id()) > 0; }), volumes.end());
                    // One that only the old mesh told was changed with them, and has another mesh by now.
                    for (const LinkedVolume &v : volumes)
                        swapped.erase(model.objects[v.object]->volumes[v.volume]);
                    for (size_t o = 0; o < model.objects.size() && !swapped.empty(); ++o)
                        for (size_t i = 0; i < model.objects[o]->volumes.size(); ++i)
                            if (swapped.count(model.objects[o]->volumes[i]) != 0)
                                volumes.push_back({ o, i, false });
                    const bool                      fresh   = !plan.update.entry.empty();
                    const json                      before  = entry;
                    if (fresh) {
                        entry = parse_json(plan.update.entry);
                        keep_binding(entry, before);
                    }
                    set_applied(entry, used_bounding_box(plan.mesh).center(), fresh);
                    const Source source = note_source(entry, auxiliaries, plan.update.file);
                    bind_entry(entry, model, recipe.journal, volumes);
                    // Counted with this entry alone: the whole text can be long, and there can be thousands of updates.
                    const size_t      others = size - shortest_of(before).size();
                    const std::string text   = shortest_of(entry);
                    if (is_within_json_limits(text) && others + text.size() <= MaxJsonBytes) {
                        if (!store_source(source))
                            object_at(entry, "applied")["src_entry"] = nullptr; // shorter
                        size  = others + shortest_of(entry).size();
                        noted = true;
                        links->replace(before, entry);
                    } else {
                        // The link stays as it was, together with its mesh file, so the next look finds the same new mesh.
                        entry = before;
                        // A warning in both cases: the page does not show the message of a part that is up to date.
                        r.warnings.push_back(r.status == LinkStatus::Updated ? "This update was not noted in the project. With it, the app could no longer read the link data of this project." :
                                                                               "The part already has the shape of the new version, but that version was not noted in the project. With it, the app could no longer read the link data of this project.");
                    }
                    const json *same_id = last[plan.update.link] == &entry ? nullptr : last[plan.update.link];
                    name_link(recipe.journal, before, entry, auxiliaries, same_id);
                    for (const LinkedVolume &v : volumes) // they can have got an id
                        stale.insert(model.objects[v.object]->volumes[v.volume]);
                    if (!recipe.journal.ops.empty() && (same_id || parts->lost() || !plan.adopted.empty() || !knows_the_same(before, entry)))
                        parts.reset();
                    break;
                }
    }
    if (noted) {
        std::optional<std::string> text = file_text(*data);
        if (!text)
            throw std::runtime_error("The link data is longer than it was counted.");
        link_data = std::move(*text);
    }
    std::vector<LinkResult> out;
    for (LinkPlan &plan : plans)
        out.push_back(std::move(plan.result));
    return out;
}

AnswersApplied apply_answered(Model &model, Recipe &recipe, std::string &link_data, const Recipe &before, const std::string &links_before, const NewIds &ids, std::vector<LinkPlan> plans, std::set<ObjectID> &changed,
                              const std::string &auxiliaries, const std::function<void()> &begins, const std::function<void(const LinkPlan &)> &starts)
{
    AnswersApplied out;
    out.results.resize(plans.size());
    bool       begun = false;
    const auto begin = [&] {
        if (!begun && begins)
            begins();
        begun = true;
    };
    // Those that change parts first. Noting one that is up to date can bring its mesh file into the project.
    const auto apply = [&](bool changes) {
        std::vector<size_t>   places;
        std::vector<LinkPlan> some;
        for (size_t i = 0; i < plans.size(); ++i)
            if ((plans[i].result.status == LinkStatus::Updated) == changes) {
                places.push_back(i);
                some.push_back(std::move(plans[i]));
                plans[i].result.status = some.back().result.status; // for the second round
            }
        if (some.empty())
            return;
        std::vector<LinkResult> done = apply_links(model, recipe, link_data, std::move(some), changed, auxiliaries, [&](const LinkPlan &plan) {
            begin();
            if (starts)
                starts(plan);
        });
        for (size_t n = 0; n < places.size(); ++n)
            out.results[places[n]] = std::move(done[n]);
    };
    apply(true);
    if (!begun) {
        out.stored  = store_answer(model, recipe, link_data, begin);
        out.refused = !out.stored.ok;
    }
    if (!out.refused) {
        apply(false);
        return out;
    }
    recipe    = before;
    link_data = links_before;
    ids.take_back();
    for (size_t i = 0; i < plans.size(); ++i) {
        if (plans[i].result.status == LinkStatus::Updated)
            continue; // it has failed, and says why
        LinkResult &r = out.results[i];
        r             = {};
        r.link        = plans[i].update.link;
        r.message     = (out.stored.links ? "The links of the parts could not be stored in the project." : describe(Finding { out.stored.full ? Reason::RecordFull : Reason::RecordNotStored }, {})) + " No part was changed. You will be asked again.";
    }
    return out;
}

}} // namespace Slic3r::Recut
