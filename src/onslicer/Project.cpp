#include "Project.hpp"

#include "Centers.hpp"
#include "Verify.hpp"

#include <algorithm>
#include <boost/algorithm/string/predicate.hpp>
#include <cctype>
#include <cstdlib>
#include <fast_float/fast_float.h>
#include <functional>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

using Slic3r::Transform3d;
using Slic3r::Vec3f;
using Slic3r::Vec3i;

namespace Onslicer {

const char *const ModelSettingsEntry   = "Metadata/model_settings.config";
const char *const ProjectSettingsEntry = "Metadata/project_settings.config";
const char *const CutInformationEntry  = "Metadata/cut_information.xml";
const char *const LinkDataEntry        = "Auxiliaries/Onshape/link.json";

static const std::vector<std::string_view> Opaque{ "mesh" };

static std::vector<double> numbers(const std::string &text)
{
    std::vector<double> out;
    std::istringstream  in(text);
    in.imbue(std::locale::classic());
    for (double v; in >> v;)
        out.push_back(v);
    return out;
}

static std::string join(const Transform3d &m, bool by_row, int rows)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    const int outer = by_row ? rows : 4, inner = by_row ? 4 : rows;
    for (int a = 0; a < outer; ++a)
        for (int b = 0; b < inner; ++b) {
            const double v = by_row ? m(a, b) : m(b, a);
            out << (a || b ? " " : "") << (v == 0. ? 0. : v); // no "-0"
        }
    return out.str();
}

Transform3d matrix_from_3mf(const std::string &text)
{
    Transform3d               out = Transform3d::Identity();
    const std::vector<double> v   = numbers(text);
    if (v.size() == 12)
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 3; ++r)
                out(r, c) = v[size_t(c * 3 + r)];
    return out;
}

Transform3d matrix_from_config(const std::string &text)
{
    Transform3d               out = Transform3d::Identity();
    const std::vector<double> v   = numbers(text);
    if (v.size() == 16)
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                out(r, c) = v[size_t(r * 4 + c)];
    return out;
}

std::string matrix_to_3mf(const Transform3d &m) { return join(m, false, 3); }
std::string matrix_to_config(const Transform3d &m) { return join(m, true, 4); }

const Setting *Part::setting(const std::string &key) const
{
    for (const Setting &s : settings)
        if (s.key == key)
            return &s;
    return nullptr;
}

static int to_int(const std::string &text) { return std::atoi(text.c_str()); }

static std::vector<Setting> read_settings(const XmlElement &element)
{
    std::vector<Setting> out;
    for (const XmlElement *m : element.all("metadata"))
        if (const XmlAttribute *value = m->attribute("value"))
            out.push_back({ m->value("key"), value->value, value->value_span });
    return out;
}

static std::string find_setting(const std::vector<Setting> &settings, const std::string &key)
{
    for (const Setting &s : settings)
        if (s.key == key)
            return s.value;
    return {};
}

static std::string without_slash(const std::string &path) { return !path.empty() && path.front() == '/' ? path.substr(1) : path; }

std::unique_ptr<XmlElement> parse_entry(const std::string &entry, std::string_view text, const std::vector<std::string_view> &opaque)
{
    try {
        return parse_xml(text, opaque);
    } catch (const Error &e) {
        throw Error(entry + ": " + e.what());
    }
}

// Real projects have up to 73 objects, 28 places, 73 copies, 20 parts in all copies, and 206 rows of settings. These numbers
// multiply, so each of them has a limit before anything is made from it.
constexpr size_t MaxObjects = 10000, MaxPlaces = 10000, MaxCopies = 10000, MaxParts = 10000, MaxPartsOfCopies = 100000, MaxRows = 100000;
constexpr size_t MaxModelPath = 1024, MaxTransform = 1024, MaxComponent = 4096, MaxVisited = 1000000;

static void limit(size_t found, size_t most, const char *what, const std::string &entry)
{
    if (found > most)
        throw Error(std::string(what) + " (" + std::to_string(found) + ", the limit is " + std::to_string(most) + "): " + entry);
}

static void count_rows(const XmlElement &element, std::map<std::string, size_t> &counts)
{
    ++counts[element.name];
    for (const auto &child : element.children)
        count_rows(*child, counts);
}

static Transform3d transform_of(const XmlElement &element, const std::string &entry)
{
    const XmlAttribute *text = element.attribute("transform");
    limit(text ? text->value.size() : 0, MaxTransform, "a transform is too long", entry);
    return matrix_from_3mf(text ? text->value : std::string());
}

// The root has to be the one that the format has in this entry, or all of its content would be missing without a word.
static std::unique_ptr<XmlElement> parse_root(const std::string &entry, const char *root, std::string_view text, const std::vector<std::string_view> &opaque = {})
{
    auto out = parse_entry(entry, text, opaque);
    if (out->name != root)
        throw Error(entry + ": the XML is not well-formed for a project: its first element is not <" + root + ">");
    return out;
}

Project::Project(const std::string &path) : m_zip(path)
{
    check_directory(m_zip);
    m_root_entry = "3D/3dmodel.model";
    if (m_zip.has("_rels/.rels")) {
        const auto rels = parse_root("_rels/.rels", "Relationships", read_checked(m_zip, "_rels/.rels"));
        for (const XmlElement *r : rels->all("Relationship")) {
            const std::string type = r->value("Type"), suffix = "3dmodel";
            if (type.size() > suffix.size() && type.compare(type.size() - suffix.size(), suffix.size(), suffix) == 0) {
                m_root_entry = without_slash(r->value("Target"));
                break;
            }
        }
    }
    if (!m_zip.has(m_root_entry))
        throw Error("not a 3mf file: it has no model");
    if (!m_zip.has(ModelSettingsEntry) || !m_zip.has(ProjectSettingsEntry))
        throw Error("not a Bambu Studio project: it has no model or project settings");
    m_root_text   = read_checked(m_zip, m_root_entry, true);
    m_config_text = read_checked(m_zip, ModelSettingsEntry);
    m_root        = parse_root(m_root_entry, "model", m_root_text, Opaque);
    m_config      = parse_root(ModelSettingsEntry, "config", m_config_text);
    size_t metadata_bytes = 0; // a <mesh> in it is not a mesh, so it has the limit of other text
    for (const XmlElement *m : m_root->all("metadata"))
        metadata_bytes += m->content.size();
    limit(metadata_bytes, MaxXmlBytes, "the metadata is too long", m_root_entry);
    for (const XmlElement *m : m_root->all("metadata"))
        m_metadata.push_back({ m->value("name"), xml_unescape(std::string_view(m_root_text).substr(m->content.begin, m->content.size())), m->content });
    if (const std::string unit = m_root->value("unit"); !unit.empty() && unit != "millimeter")
        throw Error("the project is not in millimeters");
    read_objects();
    read_config();
    read_cuts();
}

std::string Project::metadata(const std::string &name) const { return find_setting(m_metadata, name); }

void Project::read_objects()
{
    std::map<int, const XmlElement *> by_id;
    if (const XmlElement *resources = m_root->child("resources")) {
        const auto objects = resources->all("object");
        limit(objects.size(), MaxObjects, "the project has too many objects", m_root_entry);
        for (const XmlElement *o : objects)
            by_id[to_int(o->value("id"))] = o;
    }

    // Objects are created when the build section names them for the first time.
    if (const XmlElement *build = m_root->child("build")) {
        const auto items = build->all("item");
        limit(items.size(), MaxCopies, "the project has too many copies", m_root_entry);
        for (const XmlElement *item : items) {
            const int id = to_int(item->value("objectid"));
            auto      it = std::find_if(m_objects.begin(), m_objects.end(), [id](const Object &o) { return o.id == id; });
            if (it == m_objects.end()) {
                const auto element = by_id.find(id);
                if (element == by_id.end())
                    throw Error("the build section names an object that does not exist");
                Object object;
                object.id      = id;
                object.element = element->second;
                m_objects.push_back(std::move(object));
                it = std::prev(m_objects.end());
            }
            Instance instance;
            instance.transform = transform_of(*item, m_root_entry);
            instance.printable = !item->attribute("printable") || to_int(item->value("printable")) != 0;
            instance.item      = item;
            it->instances.push_back(instance);
        }
    }

    // Breadth first, like the loader.
    size_t places = 0, visited = 0, copied = 0; // of the objects before; elements; parts of all copies
    for (Object &object : m_objects) {
        struct Todo
        {
            const XmlElement *element, *component;
            std::string       entry;
            Transform3d       transform;
            int               depth;
        };
        std::vector<Todo> queue{ { object.element, nullptr, m_root_entry, Transform3d::Identity(), 0 } };
        for (size_t i = 0; i < queue.size(); ++i) {
            const Todo todo = queue[i];
            if (todo.depth > 16)
                throw Error("the components are nested too deeply: " + m_root_entry);
            if (places + queue.size() > MaxPlaces)
                throw Error("the objects have too many components: " + m_root_entry); // or one is a component of itself
            const XmlElement *components = todo.element ? todo.element->child("components") : nullptr;
            visited += (todo.element ? todo.element->children.size() : 0) + (components ? components->children.size() : 0);
            if (visited > MaxVisited)
                throw Error("the objects have too many components: " + m_root_entry);
            if (components && !components->children.empty()) {
                object.nested |= todo.depth > 0;
                for (const XmlElement *c : components->all("component")) {
                    if (places + queue.size() > MaxPlaces)
                        break; // see above
                    const int   id    = to_int(c->value("objectid"));
                    std::string entry = c->attribute("p:path") ? without_slash(c->value("p:path")) : m_root_entry;
                    if (entry.size() > MaxModelPath)
                        throw Error("the path of a component is too long: " + m_root_entry);
                    if (entry != m_root_entry && !boost::algorithm::iends_with(entry, ".model"))
                        throw Error("the entry of a part is not a model: " + entry);
                    // An entry is found in upper and lower case. All parts with a mesh of it have to give it one name, see MeshKey.
                    if (const int known = entry == m_root_entry ? -1 : m_zip.find(entry); known >= 0)
                        entry = known == m_zip.find(m_root_entry) ? m_root_entry : m_zip.names()[size_t(known)];
                    const Transform3d local = todo.transform * transform_of(*c, m_root_entry);
                    limit(c->start_tag.size(), MaxComponent, "a component is too long", m_root_entry);
                    if (entry == m_root_entry) {
                        const auto found = by_id.find(id);
                        if (found == by_id.end())
                            throw Error("a component names an object that does not exist");
                        queue.push_back({ found->second, c, entry, local, todo.depth + 1 });
                    } else
                        queue.push_back({ nullptr, c, entry, local, todo.depth + 1 });
                }
                continue;
            }
            Part part;
            part.id        = todo.component ? to_int(todo.component->value("objectid")) : object.id;
            part.mesh      = { todo.entry, part.id };
            part.transform = todo.transform;
            part.component = todo.component;
            object.parts.push_back(std::move(part));
        }
        places += queue.size();
        copied += object.parts.size() * object.instances.size();
        limit(copied, MaxPartsOfCopies, "the copies have too many parts", m_root_entry);
    }
}

void Project::read_config()
{
    std::map<std::string, size_t> counts;
    count_rows(*m_config, counts);
    limit(counts["object"], MaxObjects, "the project has too many objects", ModelSettingsEntry);
    limit(counts["part"], MaxParts, "the project has too many parts", ModelSettingsEntry);
    limit(counts["model_instance"], MaxCopies, "the project has too many copies", ModelSettingsEntry);
    limit(counts["metadata"], MaxRows, "the project has too many rows of settings", ModelSettingsEntry);
    std::map<int, const XmlElement *> by_id; // the last one of an id counts
    for (const XmlElement *c : m_config->all("object"))
        by_id[to_int(c->value("id"))] = c;
    size_t copied = 0; // parts with a shared mesh can share their settings, too
    for (Object &object : m_objects) {
        if (const auto config = by_id.find(object.id); config != by_id.end())
            object.config = config->second;
        if (!object.config)
            continue;
        object.settings = read_settings(*object.config);
        object.name     = find_setting(object.settings, "name");
        limit(object.name.size(), MaxNameBytes, "the name of an object is too long", ModelSettingsEntry); // each finding about a copy has it
        const auto                        parts = object.config->all("part");
        std::map<int, const XmlElement *> part_by_id; // the first one of an id counts
        for (const XmlElement *p : parts)
            part_by_id.emplace(to_int(p->value("id")), p);
        for (size_t i = 0; i < object.parts.size(); ++i) {
            // The loader first looks at the same position, because parts with a shared mesh have the same id.
            Part &part = object.parts[i];
            if (i < parts.size() && to_int(parts[i]->value("id")) == part.id)
                part.config = parts[i];
            else if (const auto config = part_by_id.find(part.id); config != part_by_id.end())
                part.config = config->second;
            if (!part.config)
                continue;
            copied += part.config->whole.size();
            limit(copied, MaxXmlBytes, "the settings of the parts are too long", ModelSettingsEntry);
            part.settings = read_settings(*part.config);
            part.name     = find_setting(part.settings, "name");
            limit(part.name.size(), MaxNameBytes, "the name of a part is too long", ModelSettingsEntry); // each finding about a connector next to it has it
            part.uuid     = part.config->value("uuid");
            limit(part.uuid.size(), MaxNameBytes, "the uuid of a part is too long", ModelSettingsEntry); // each new part next to it has it in the output
            part.type     = part.config->value("subtype");
        }
        for (Part &part : object.parts)
            if (part.type.empty())
                part.type = "normal_part";
    }
    std::map<int, std::vector<Object *>> object_by_id;
    for (Object &object : m_objects)
        object_by_id[object.id].push_back(&object);
    for (const XmlElement *p : m_config->all("plate")) {
        Plate plate;
        plate.settings = read_settings(*p);
        plate.index    = to_int(find_setting(plate.settings, "plater_id"));
        plate.name     = find_setting(plate.settings, "plater_name");
        for (const XmlElement *m : p->all("model_instance")) {
            const std::vector<Setting> row      = read_settings(*m);
            const int                  id       = to_int(find_setting(row, "object_id"));
            const int                  position = to_int(find_setting(row, "instance_id"));
            plate.instances.emplace_back(id, position);
            if (const auto known = object_by_id.find(id); known != object_by_id.end())
                for (Object *object : known->second)
                    if (position >= 0 && size_t(position) < object->instances.size()) {
                        object->instances[size_t(position)].plate    = plate.index;
                        object->instances[size_t(position)].identify = to_int(find_setting(row, "identify_id"));
                    }
        }
        m_plates.push_back(std::move(plate));
    }
}

void Project::read_cuts()
{
    if (!m_zip.has(CutInformationEntry))
        return;
    const std::string text = read_checked(m_zip, CutInformationEntry);
    if (text.empty())
        return;
    const auto root = parse_root(CutInformationEntry, "objects", text);
    for (const XmlElement *o : root->all("object")) {
        const int position = to_int(o->value("id")); // counts from 1
        if (position < 1 || size_t(position) > m_objects.size())
            continue;
        Object &object = m_objects[size_t(position - 1)];
        if (const XmlElement *c = o->child("cut_id")) {
            const std::string id = c->value("id");
            // An object that was never cut has the invalid id, which is 0 or -1 cast to size_t.
            object.cut_id = std::strtoull(id.c_str(), nullptr, 10);
            if (object.cut_id == std::numeric_limits<unsigned long long>::max())
                object.cut_id = 0;
            object.cut_check_sum  = std::strtoull(c->value("check_sum").c_str(), nullptr, 10);
            object.cut_connectors = std::strtoull(c->value("connectors_cnt").c_str(), nullptr, 10);
        }
        if (const XmlElement *list = o->child("connectors"))
            for (const XmlElement *c : list->all("connector")) {
                auto number = [c](const char *key) { const auto v = numbers(c->value(key)); return v.empty() ? 0. : v.front(); };
                object.connectors.push_back({ to_int(c->value("volume_id")), to_int(c->value("type")), number("radius"), number("height"), number("r_tolerance"), number("h_tolerance") });
            }
    }
}

size_t Project::users(const MeshKey &mesh) const
{
    size_t out = 0;
    for (const Object &o : m_objects)
        out += size_t(std::count_if(o.parts.begin(), o.parts.end(), [&mesh](const Part &p) { return p.mesh == mesh; }));
    return out;
}

std::shared_ptr<const Project::MeshEntry> Project::read_entry(const std::string &name) const
{
    if (m_last_entry && m_last_entry->name == name)
        return m_last_entry;
    m_last_entry.reset(); // its text can be long
    // Many parts can be in the same entry, and one look at it is enough.
    const bool known = name == m_root_entry || m_checked.count(name) > 0;
    auto       out   = std::make_shared<MeshEntry>();
    out->name        = name;
    out->text        = std::make_shared<const std::string>(!known ? read_checked(m_zip, name, true) : name == m_root_entry ? m_root_text : m_zip.read(name));
    m_checked.insert(name);
    ++m_entry_reads;
    const auto root = parse_root(name, "model", *out->text, Opaque);
    if (const std::string unit = root->value("unit"); !unit.empty() && unit != "millimeter")
        throw Error("a mesh is not in millimeters: " + name);
    if (const XmlElement *resources = root->child("resources"))
        for (const XmlElement *o : resources->all("object"))
            if (const XmlElement *m = o->child("mesh"))
                out->objects.emplace(to_int(o->value("id")), std::make_pair(o->whole, m->content)); // the first one of an id counts
    if (out->objects.size() > 1)
        m_last_entry = out;
    return out;
}

std::shared_ptr<const std::string> Project::mesh_entry_text(const MeshKey &key, Span &object, Span &mesh) const
{
    const std::shared_ptr<const MeshEntry> entry = read_entry(key.entry);
    const auto                             found = entry->objects.find(key.id);
    if (found == entry->objects.end())
        throw Error("a part has no mesh in the archive: object " + std::to_string(key.id) + " in " + key.entry);
    std::tie(object, mesh) = found->second;
    return entry->text;
}

std::string Project::read_kept(const std::string &entry) const
{
    const int index = m_zip.find(entry);
    if (index < 0)
        return m_zip.read(entry); // throws
    limit(m_zip.size(size_t(index)), MaxModelBytes, "a mesh file that the project keeps is too long", entry);
    static const char *const Together = "the mesh files that the project keeps are too long together";
    if (m_kept.empty()) {
        std::set<int>      kept;
        unsigned long long bytes = 0;
        for (size_t i = 0; i < m_zip.names().size(); ++i)
            if (boost::algorithm::istarts_with(m_zip.names()[i], SourcesFolder)) {
                limit(m_zip.size(i), MaxAllModelBytes, Together, SourcesFolder); // the sum of any sizes could start again at 0
                bytes += m_zip.size(i);
                kept.insert(int(i));
            }
        m_kept       = std::move(kept); // only when all of them were counted
        m_kept_bytes = bytes;
    }
    if (m_kept.insert(index).second) // a link can name one in another folder
        m_kept_bytes += m_zip.size(size_t(index));
    limit(m_kept_bytes, MaxAllModelBytes, Together, SourcesFolder);
    ++m_kept_loads;
    return m_zip.read(size_t(index));
}

template<class Loaded, class Load> const std::shared_ptr<const Loaded> &Project::load_once(std::map<int, std::shared_ptr<const Loaded>> &known, const std::string &entry, Load load) const
{
    const int index = m_zip.find(entry);
    if (const auto at = known.find(index); at != known.end())
        return at->second;
    if (const auto failed = m_unreadable.find(index); failed != m_unreadable.end())
        throw Error(failed->second);
    try {
        return known.emplace(index, std::make_shared<const Loaded>(load(read_kept(entry)))).first->second;
    } catch (const Error &e) {
        if (index >= 0) // else there is no such entry, and others can be missing, too
            m_unreadable.emplace(index, e.what());
        throw;
    }
}

const SourceMesh &Project::kept_mesh(const std::string &entry) const
{
    return *load_once(m_kept_meshes, entry, [&entry](const std::string &content) { return load_source(entry.substr(entry.rfind('/') + 1), content); });
}

std::shared_ptr<const indexed_triangle_set> Project::kept_as_exported(const std::string &entry) const
{
    return load_once(m_kept_as_exported, entry, [](const std::string &content) { return load_as_exported(content); });
}

Mesh Project::mesh(const MeshKey &key) const
{
    ++m_mesh_reads;
    Span       object, content;
    const auto text = mesh_entry_text(key, object, content);
    try {
        return parse_mesh(std::string_view(*text).substr(content.begin, content.size()));
    } catch (const Error &e) {
        throw Error(std::string(e.what()) + ": object " + std::to_string(key.id) + " in " + key.entry);
    }
}

namespace {

// Calls row(name, attribute, value) for every attribute of every <tag .../> in the text.
template<class Begin, class Attribute> void scan_rows(std::string_view text, std::string_view tag, Begin begin, Attribute attribute)
{
    const std::string open = "<" + std::string(tag);
    for (size_t at = text.find(open); at != std::string_view::npos; at = text.find(open, at)) {
        at += open.size();
        if (at >= text.size() || !std::isspace(static_cast<unsigned char>(text[at])))
            continue; // <vertices>, <triangles>
        begin();
        while (at < text.size() && text[at] != '>' && text[at] != '/') {
            while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])))
                ++at;
            const size_t equal = text.find_first_of("=/><", at);
            if (equal == std::string_view::npos || text[equal] == '<')
                throw Error("a mesh row is broken"); // and does not end before the next one
            if (text[equal] != '=')
                break;
            std::string_view name = text.substr(at, equal - at);
            while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back())))
                name.remove_suffix(1);
            const size_t open_quote = text.find_first_of("\"'", equal);
            const size_t end        = open_quote == std::string_view::npos ? open_quote : text.find(text[open_quote], open_quote + 1);
            if (end == std::string_view::npos)
                throw Error("a mesh row is broken");
            attribute(name, text.substr(open_quote + 1, end - open_quote - 1));
            at = end + 1;
            while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])))
                ++at;
        }
    }
}

template<class T> T parse_number(std::string_view text)
{
    T value{};
    while (!text.empty() && (std::isspace(static_cast<unsigned char>(text.front())) || text.front() == '+'))
        text.remove_prefix(1);
    if constexpr (std::is_same_v<T, float>)
        fast_float::from_chars(text.data(), text.data() + text.size(), value);
    else
        value = T(std::strtol(std::string(text).c_str(), nullptr, 10));
    return value;
}

} // namespace

Mesh parse_mesh(std::string_view content)
{
    Mesh         out;
    const size_t split = content.find("<triangles");
    scan_rows(content.substr(0, split), "vertex", [&out] { out.vertices.push_back(Vec3f::Zero()); }, [&out](std::string_view name, std::string_view value) {
        if (name.size() == 1 && name[0] >= 'x' && name[0] <= 'z')
            out.vertices.back()[name[0] - 'x'] = parse_number<float>(value);
    });
    if (split != std::string_view::npos)
        scan_rows(content.substr(split), "triangle", [&out] { out.triangles.push_back(Vec3i::Zero()); }, [&out](std::string_view name, std::string_view value) {
            if (name.size() == 2 && name[0] == 'v' && name[1] >= '1' && name[1] <= '3')
                out.triangles.back()[name[1] - '1'] = parse_number<int>(value);
            else if (value.empty())
                return;
            else if (name == "paint_supports")
                ++out.paint.supports;
            else if (name == "paint_seam")
                ++out.paint.seam;
            else if (name == "paint_color")
                ++out.paint.color;
            else if (name == "paint_fuzzy_skin")
                ++out.paint.fuzzy_skin;
            else if (name == "face_property")
                ++out.paint.face_property;
        });
    for (const Vec3i &t : out.triangles)
        if (t.minCoeff() < 0 || size_t(t.maxCoeff()) >= out.vertices.size())
            throw Error("a triangle names a vertex that does not exist");
    return out;
}

// A cut without connectors leaves no other trace than the names: "x.stl" in "x.stl_A", or in "x.stl_B_A" after two.
bool is_named_as_piece(const Object &o, const Part &part)
{
    if (part.name.empty() || o.name.size() <= part.name.size() || o.name.compare(0, part.name.size(), part.name) != 0 || (o.name.size() - part.name.size()) % 2 != 0)
        return false;
    for (size_t i = part.name.size(); i < o.name.size(); i += 2)
        if (o.name[i] != '_' || (o.name[i + 1] != 'A' && o.name[i + 1] != 'B'))
            return false;
    return true;
}

} // namespace Onslicer
