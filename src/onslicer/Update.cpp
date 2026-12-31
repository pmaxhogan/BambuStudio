#include "Update.hpp"

#include "Centers.hpp"
#include "CutRefresh.hpp"
#include "Files.hpp"
#include "Geometry.hpp"
#include "LinkData.hpp"
#include "NewObjects.hpp"
#include "Owners.hpp"
#include "Splits.hpp"
#include "OpenProjects.hpp"
#include "Paint.hpp"
#include "Plates.hpp"
#include "Save.hpp"
#include "Verify.hpp"

#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()
#include "libslic3r/onslicer/RecutLinks.hpp" // MaxLinks

#include <algorithm>
#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <cmath>
#include <memory>
#include <set>

using namespace Slic3r;

namespace Onslicer {

// ---- Extras ----------------------------------------------------------------------------------

// On a disk "a/./b", "a//b" and, on Windows, "a./b" and "a /b" can be the same file as "a/b".
static bool is_plain_path(const std::string &name)
{
    std::vector<std::string> folders;
    boost::split(folders, name, [](char c) { return c == '/'; });
    return std::none_of(folders.begin(), folders.end(), [](const std::string &s) { return s.empty() || s.back() == '.' || s.back() == ' '; });
}

void Extras::check() const
{
    LinkData{ link_data }; // throws
    for (const auto &[name, content] : auxiliaries) {
        if (!is_plain_path(name) || name.find("..") != std::string::npos || name.find('\\') != std::string::npos)
            throw Error("this is no name for an auxiliary file: " + name);
        if (content.empty())
            throw Error("the app drops empty auxiliary files: " + name);
        if (boost::algorithm::iequals("Auxiliaries/" + name, LinkDataEntry))
            throw Error("the link data can only be given with --link-data: " + name);
    }
    for (const auto &[name, value] : metadata) {
        if (name.empty())
            throw Error("a metadata name is empty");
        if (name == Recut::MetadataKey)
            throw Error("the record of the cuts cannot be given: " + name);
    }
}

void Extras::add_to(ZipChanges &changes) const
{
    LinkData::check_length(link_data.size());
    if (!link_data.empty())
        changes.add[LinkDataEntry] = link_data;
    for (const auto &[name, content] : auxiliaries)
        changes.add["Auxiliaries/" + name] = content;
}

void Extras::add_metadata(const std::string &text, const XmlElement &root, TextEdits &edits) const
{
    for (const auto &[name, value] : metadata) {
        const std::string row   = "<metadata name=\"" + xml_escape(name) + "\">" + xml_escape(value) + "</metadata>";
        bool              found = false;
        for (const XmlElement *m : root.all("metadata"))
            if (m->value("name") == name && !found) {
                edits.replace(m->whole, row);
                found = true;
            }
        if (!found) {
            const XmlElement *resources = root.child("resources");
            if (!resources)
                throw Error("the model has no resources");
            edits.insert(resources->whole.begin, row + "\n ");
        }
    }
}

// ---- Changing XML in place -------------------------------------------------------------------

static void set_attribute(TextEdits &edits, const std::string &text, const XmlElement &element, const char *name, const std::string &value)
{
    if (const XmlAttribute *a = element.attribute(name)) {
        edits.replace(a->value_span, xml_escape(value));
        return;
    }
    size_t at = element.start_tag.end - 1;
    if (text[at - 1] == '/')
        --at;
    edits.insert(at, " " + std::string(name) + "=\"" + xml_escape(value) + "\"");
}

static const XmlElement *metadata_row(const XmlElement &element, const std::string &key)
{
    for (const XmlElement *m : element.all("metadata"))
        if (m->value("key") == key && m->attribute("value"))
            return m;
    return nullptr;
}

// Sets rows of a part or a plate. New ones go in front of the end tag of the last row.
static void set_rows(TextEdits &edits, const std::string &text, const XmlElement &element, const std::vector<std::pair<std::string, std::string>> &rows)
{
    std::string added;
    for (const auto &[key, value] : rows)
        if (const XmlElement *m = metadata_row(element, key))
            set_attribute(edits, text, *m, "value", value);
        else
            added += "\n      <metadata key=\"" + xml_escape(key) + "\" value=\"" + xml_escape(value) + "\"/>";
    if (added.empty())
        return;
    const auto all = element.all("metadata");
    if (all.empty() && element.content.size() == 0)
        throw Error("a part in the model settings is empty");
    edits.insert(all.empty() ? element.content.begin : all.back()->whole.end, added);
}

// Adds something at the end of the content, also when the element was <a/>.
static void append_to(TextEdits &edits, const std::string &text, const XmlElement &element, const std::string &added)
{
    if (text[element.start_tag.end - 2] == '/')
        edits.replace({ element.start_tag.end - 2, element.start_tag.end }, ">\n" + added + "</" + element.name + ">");
    else
        edits.insert(element.content.end, added);
}

static std::string number_text(double v)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.17g", v == 0. ? 0. : v);
    return buffer;
}

// ---- The plan --------------------------------------------------------------------------------

namespace {

// One mesh of the project that gets a new shape or place, with all the parts that use it.
struct MeshChange
{
    MeshKey                                key;
    const SourceMesh                      *source = nullptr;
    const CutPiece                        *cut    = nullptr; // set for a piece that was cut again
    std::string                            source_path;
    bool                                   certain = false; // named by guid
    std::vector<std::pair<size_t, size_t>> parts; // object, part
    Mesh                                   old_mesh;
    indexed_triangle_set                   old_its;

    Vec3d       old_center = Vec3d::Zero();
    std::string old_center_from;
    double      fit        = 1;
    bool        same_shape = false;
    bool        write_mesh = false;
    bool        write_center = false; // only the position that the project remembers is wrong
    Vec3d       new_center = Vec3d::Zero(); // of the mesh that the project will have
    Vec3d       shift      = Vec3d::Zero(); // new_center - old_center, in the frame of the mesh
    bool        changed() const { return write_mesh || write_center || shift != Vec3d::Zero(); }
};

static LinkData links_of(const ZipReader &project)
{
    const std::string text = read_data(project, LinkDataEntry); // its errors name the entry
    try {
        return LinkData(text);
    } catch (const Error &e) {
        throw Error(std::string("in the project, ") + e.what()); // and not in the file of the call
    }
}

// The link data of the call, or else that of the project.
static LinkData links_to_use(const ZipReader &project, const std::string &given)
{
    if (given.empty())
        return links_of(project);
    try {
        return LinkData(given);
    } catch (const TooManyLinks &) {
        if (links_of(project).count() == int(Recut::MaxLinks))
            throw Error("A project cannot have more than " + std::to_string(Recut::MaxLinks) + " links.");
        throw;
    }
}

class Updater
{
public:
    Updater(const std::string &path, const UpdateOptions &options)
        : m_path(path), m_options(options), m_policy(options.policy), m_hash(sha256(read_file(path))), m_project(path), m_findings(m_policy), m_record(read_cut_record(m_project)),
          m_links(links_to_use(m_project.zip(), options.extras.link_data))
    {
        // The caller does not have to know where the project keeps its mesh files.
        if (!options.extras.link_data.empty()) {
            const LinkData before = links_of(m_project.zip());
            m_inherited = m_links.inherit_source_entries(before);
            m_inherited |= m_links.adopt_source_entries(before, m_project.zip().names());
            m_inherited |= m_links.inherit_binding(before);
        }
    }

    Json run()
    {
        m_options.extras.check();
        check_limits(m_project.zip());
        const std::vector<long> pids = open_in(m_path, m_options.temp_folders);
        if (!pids.empty())
            m_findings.add("project-open", "Bambu Studio has this project open", Json{ { "pids", pids } });
        select_parts();
        refresh_pieces();
        for (MeshChange &change : m_changes)
            if (!change.cut)
                find_center(change);

        name_others();
        note_left_pieces();
        // As for a link without any part. Other parts of the call are updated in spite of it.
        const bool only_looks = std::any_of(m_left_files.begin(), m_left_files.end(), [this](const std::string &file) { return m_shape_files.count(file) > 0; });
        if (only_looks && m_changes.empty() && m_cut_files.empty() && m_options.additions.empty() && m_cuts.skipped.empty() && m_left_links.empty() && !m_findings.asks() && !m_findings.refused())
            throw NoPartError("the project has no part for " + m_sources.front().name, m_findings.json());
        m_looks.release(); // the answers to a question make plans of their own
        load_additions();

        const bool changed = !m_new.empty() || std::any_of(m_changes.begin(), m_changes.end(), [](const MeshChange &c) { return c.changed(); });
        Json       out{ { "schema", "onslicer.update/1" }, { "path", m_path }, { "sha256_before", m_hash } };
        if (!m_findings.refused() && !m_findings.asks() && changed) {
            check_settings(m_project.zip().read(ProjectSettingsEntry), m_findings);
            place_objects();
            check_plates();
            place_additions();
            write_places();
        }
        out["parts"]    = m_findings.asks() ? Json::array() : parts_json(); // it depends on the answer
        out["objects"]  = m_objects_json;
        out["dropped_connectors"] = Json::array();
        for (const DroppedConnector &d : m_cuts.dropped) {
            Json entry          = part_ref(object(d.object), d.part);
            entry["guid"]       = object(d.object).parts[d.part].uuid;
            entry["connector"]  = d.connector;
            entry["sticks_out"] = d.sticks_out;
            out["dropped_connectors"].push_back(entry);
        }
        out["cuts"]     = Json::array();
        for (const CutSummary &solid : m_cuts.solids)
            if (!m_findings.asks())
                out["cuts"].push_back(cut_json(solid));
        out["skipped"] = Json::array();
        for (const auto &[file, skipped] : m_cuts.skipped) {
            out["skipped"].push_back(link_and_file(file));
            out["skipped"].back()["reason"]   = skipped.reason;
            out["skipped"].back()["readings"] = skipped.readings;
            out["skipped"].back()["replaced"] = skipped.replaced;
        }
        for (const std::string &file : m_left_files) {
            const Json left = link_and_file(file);
            if (is_updated(left["link"].is_null() ? -1 : link_of_record(file)))
                continue; // by other parts of it
            out["skipped"].push_back(left);
            out["skipped"].back()["reason"]   = m_shape_files.count(file) ? "cut-found-by-shape" : "split-part-left";
            out["skipped"].back()["readings"] = Json::array();
            out["skipped"].back()["replaced"] = Json::array();
        }
        for (const std::string &file : m_left_alone)
            out["skipped"].push_back(Json{ { "link", Json() }, { "mesh_file", file }, { "reason", "shared-mesh" }, { "readings", Json::array() }, { "replaced", Json::array() } });
        for (const int link : m_left_links)
            out["skipped"].push_back(Json{ { "link", m_links.id(link) }, { "mesh_file", m_links.mesh_file(link) }, { "reason", "shared-mesh" }, { "readings", Json::array() }, { "replaced", Json::array() } });
        for (const auto &[link, path] : m_called_links) {
            const Json id = m_links.id(link);
            if (is_updated(link) || std::none_of(m_same_names.begin(), m_same_names.end(), [link = link](const Named &n) { return n.is.link == link && n.is.undecided; }) ||
                std::any_of(out["skipped"].begin(), out["skipped"].end(), [&id](const Json &s) { return s["link"] == id; }))
                continue;
            out["skipped"].push_back(Json{ { "link", id }, { "mesh_file", m_links.mesh_file(link) }, { "reason", "same-name-other-shape" }, { "readings", Json::array() }, { "replaced", Json::array() } });
        }
        out["new_parts"] = Json::array();
        out["added"]    = Json::array();
        out["policy"]   = m_policy.to_json();
        out["findings"] = m_findings.json();
        if (!pids.empty())
            out["status"] = "project-open";
        else if (m_findings.refused())
            out["status"] = "refused";
        else if (m_findings.asks() && m_is_choice)
            out["status"] = "needs-decision"; // a question that this answer leaves open; planning its answers would never end
        else if (m_findings.asks()) {
            const Json question = decision(), &choices = question["choices"], &first = choices.front();
            if (std::all_of(choices.begin(), choices.end(), [](const Json &choice) { return choice["status"] == "refused"; })) {
                // There is nothing to choose.
                for (const char *key : ChoiceKeys)
                    out[key] = first[key];
                m_refused_either_way = true;
            } else {
                out["status"]   = "needs-decision";
                out["decision"] = question;
            }
        }
        else if (!changed && m_options.extras.empty() && !learned())
            out["status"] = "unchanged";
        else {
            // Also in a dry run, so that everything that can go wrong does.
            target().check_paths();
            write_entries();
            drop_same_entries();
            out["new_parts"] = m_new_parts;
            out["added"]    = m_new.empty() ? Json::array() : new_objects_json(m_new, m_places, *m_grid);
            out["findings"] = m_findings.json();
            out["entries"]  = entries_json();
            if (m_findings.refused())
                out["status"] = "refused";
            else if (!changed && m_zip.empty())
                out["status"] = "unchanged"; // and no backup, or calls that do nothing would push out the real ones
            else if (m_options.dry_run)
                out["status"] = "planned";
            else
                save(out);
        }
        // The status first, for people.
        Json sorted{ { "status", out["status"] }, { "level", m_refused_either_way ? "refuse" : m_findings.level() } };
        sorted.update(out);
        if (m_options.looks) {
            const MeshLooks::Counts counts = m_looks.counts();
            m_options.looks->reads += counts.reads;
            m_options.looks->all_reads += counts.all_reads;
            m_options.looks->comparisons += counts.comparisons;
            m_options.looks->kept += counts.kept;
            m_options.looks->work += counts.work;
            m_options.looks->old_loads += m_project.kept_loads() + m_old_loads;
        }
        return sorted;
    }

private:
    const Object &object(size_t i) const { return m_project.objects()[i]; }
    static Json   part_ref(const Object &o, size_t part) { return Json{ { "object_id", o.id }, { "part", part }, { "name", o.parts[part].name } }; }
    static Json   object_ref(const Object &o) { return Json{ { "object_id", o.id }, { "name", o.name } }; }

    bool selects(const Replacement &r, const SourceMesh &source, const Object &o, size_t part) const
    {
        return (!r.part.empty() || !m_links.is_left_out(o.parts[part])) && names(r, source, o, part);
    }
    static bool names(const Replacement &r, const SourceMesh &source, const Object &o, size_t part)
    {
        if (r.part.empty())
            return is_source_of(source.name, o.parts[part]);
        if (r.part.rfind("guid:", 0) == 0)
            return !o.parts[part].uuid.empty() && boost::algorithm::iequals(o.parts[part].uuid, r.part.substr(5));
        if (r.part.rfind("part:", 0) == 0)
            return r.part.substr(5) == std::to_string(o.id) + "/" + std::to_string(part);
        return o.parts[part].name == r.part;
    }
    // A mesh file is for the parts of its own link, or for parts without a link when it has none, unless the call names the
    // part. A part that is bound to another link can have its name, too.
    bool is_of_another_link(const Replacement &r, const SourceMesh &source, size_t o, size_t p) const
    {
        if (!r.part.empty())
            return false;
        const int link = link_of_part(o, p), own = m_links.find_file(source.name);
        if (const auto recorded = m_record.file_of_guid.find(object(o).parts[p].uuid); link < 0 && recorded != m_record.file_of_guid.end())
            return m_owners->is_other_file(recorded->second, own);
        return link >= 0 && link != own;
    }
    // Also the one that the part may belong to, when that is a question.
    int link_of_part(size_t o, size_t p) const
    {
        if (is_undecided(o, p))
            return named_at(o, p)->is.link;
        const Part &part     = object(o).parts[p];
        const auto  recorded = m_record.file_of_guid.find(part.uuid);
        if (recorded == m_record.file_of_guid.end())
            return m_links.find(part);
        const int bound = m_links.find_bound(part.uuid); // two links can know pieces of files with one name
        if (bound >= 0)
            return bound;
        const int link = link_of_cut(recorded->second);
        return m_links.is_not_this(link, part.uuid) ? -1 : link;
    }
    // See Owners for the difference between these two.
    int link_of_cut(const std::string &file) const { return m_owners->claimed_by(file, m_links); }
    int link_of_record(const std::string &file) const { return link_of_record(file, m_links); }
    int link_of_record(const std::string &file, const LinkData &links) const { return m_owners->link_of(file, links); } // these can have more links than there were
    // Before anything is selected. A part that has the new mesh of its link already is no question.
    void find_owners()
    {
        std::map<int, const SourceMesh *> meshes;
        for (const SourceMesh &source : m_sources)
            if (const int link = m_links.find_file(source.name); link >= 0)
                meshes.emplace(link, &source);
        std::map<int, std::string> old_files;
        for (size_t i = 0; i < m_old_sources.size(); ++i)
            if (const int link = m_links.find_file(m_old_sources[i].name); link >= 0)
                old_files.emplace(link, m_options.old_meshes[i].mesh_file);
        m_owners.emplace(m_path, m_project, m_record, m_links, meshes, old_files, options_of(m_policy), !m_options.replacements.empty());
        m_loaded = m_owners->take_loaded();
        for (const auto &[link, why] : m_owners->refused_links())
            m_findings.add(why.code, why.text, Json{ { "file", m_links.mesh_file(link) } }, "refuse");
        for (const SameName &n : m_owners->same_names())
            m_same_names.push_back({ n });
        index_names();
    }
    void index_names()
    {
        m_named_at.clear();
        for (size_t i = 0; i < m_same_names.size(); ++i)
            if (const SameName &is = m_same_names[i].is; is.file.empty())
                m_named_at.emplace(PartAt(is.object, is.part), i);
            else
                for (const PartAt &at : parts_of_cuts().at(is.file))
                    m_named_at.emplace(at, i);
    }
    bool is_shared_cut(const std::string &file) const { return m_owners->links_of(file).size() > 1; }

    using PartAt = std::pair<size_t, size_t>; // object, part

    enum class By { Name, SourceFile, Body, Cut, Answered, NoSolid }; // Answered: somebody has said that it is another part. NoSolid: a modifier
    void pass_by(const SourceMesh &source, size_t o, size_t p, By by)
    {
        if (m_passed_by.emplace(PartAt(o, p), source.name).second)
            m_of_other_links.push_back({ o, p, source.name, by });
    }
    // Also when the file had another name at the time of the cut.
    bool is_cut_of(const SourceMesh &source, const std::string &recorded) const
    {
        const int link = m_links.find_file(source.name);
        return link >= 0 && (CutRecord::name_of(recorded) == m_links.id(link) || m_owners->links_of(recorded).count(link) > 0);
    }
    // True when the pieces belong to another link than the file, or are from another file than the pieces of its link.
    bool pass_by_cut(const SourceMesh &source, const std::string &recorded)
    {
        const int link = link_of_cut(recorded), own = m_links.find_file(source.name);
        if (!m_owners->is_other_file(recorded, own) && (link < 0 || link == own || m_owners->links_of(recorded).count(own) > 0))
            return false;
        if (const auto pieces = parts_of_cuts().find(recorded); pieces != parts_of_cuts().end())
            for (const auto &[o, p] : pieces->second)
                pass_by(source, o, p, By::Cut);
        return true;
    }
    bool is_answered_no(const SourceMesh &source, size_t o, size_t p) const { return m_links.is_not_this(m_links.find_file(source.name), object(o).parts[p].uuid); }
    // The pieces of a file of which somebody has said that they are none of the link. True when that is so for all of them.
    bool pass_by_answered(const SourceMesh &source, const std::string &recorded)
    {
        const auto pieces = parts_of_cuts().find(recorded);
        if (pieces == parts_of_cuts().end())
            return false;
        size_t count = 0;
        for (const auto &[o, p] : pieces->second)
            if (is_answered_no(source, o, p)) {
                pass_by(source, o, p, By::Answered);
                ++count;
            }
        return count == pieces->second.size();
    }
    // By the name in the record.
    const std::map<std::string, std::vector<PartAt>> &parts_of_cuts()
    {
        if (m_parts_of_cut.empty())
            for (size_t o = 0; o < m_project.objects().size(); ++o)
                for (size_t p = 0; p < object(o).parts.size(); ++p)
                    if (const auto piece = m_record.file_of_guid.find(object(o).parts[p].uuid); piece != m_record.file_of_guid.end())
                        m_parts_of_cut[piece->second].push_back({ o, p });
        return m_parts_of_cut;
    }

    // `passed_by`: how many parts of other links the calls before this one came by.
    [[noreturn]] void throw_no_part(const Replacement &r, const SourceMesh &source, size_t passed_by)
    {
        const std::string text = "the project has no part for " + (r.part.empty() ? source.name : r.part);
        if (m_of_other_links.size() == passed_by)
            throw Error(text);
        for (size_t i = passed_by; i < m_of_other_links.size(); ++i)
            name_part_of(m_of_other_links[i]);
        throw NoPartError(text, m_findings.json());
    }

    void select_parts()
    {
        m_sources.reserve(m_options.replacements.size()); // pointers into it must stay valid
        for (const Replacement &r : m_options.old_meshes)
            m_old_sources.push_back(load_source(r.mesh_file));
        for (const Replacement &r : m_options.replacements) {
            m_sources.push_back(load_source(r.mesh_file));
            m_source_of.emplace(r.mesh_file, &m_sources.back());
        }
        find_owners();
        decide_same_names();
        for (size_t at = 0; at < m_options.replacements.size(); ++at) {
            const Replacement &r         = m_options.replacements[at];
            const SourceMesh  &source    = m_sources[at];
            size_t             found     = 0;
            const size_t       passed_by = m_of_other_links.size();
            if (r.part.rfind("cut:", 0) == 0) {
                const std::vector<std::string> cuts = m_record.keys_of(r.part.substr(4)); // several when they are not all of one link
                if (cuts.empty())
                    throw Error("the project has no recorded cut of " + r.part.substr(4));
                std::set<int> of;
                for (const std::string &recorded : cuts)
                    of.insert(m_owners->links_of(recorded).begin(), m_owners->links_of(recorded).end());
                if (of.size() > 1) { // the name stands for the parts of each of them
                    tell_shared_cut(cuts.front(), of);
                    continue;
                }
                for (const std::string &recorded : cuts) {
                    if (pass_by_answered(source, recorded))
                        continue;
                    ++found;
                    add_cut_file(recorded, r.mesh_file, false);
                    // The call names this cut, and that says nothing about a link.
                    if (const int link = m_links.find_key(Recut::file_name_of(CutRecord::name_of(recorded))); link >= 0 && (m_owners->is_other_file(recorded, link) || m_owners->is_asked(recorded, link)))
                        m_findings.add("same-name-not-linked", "the cut " + CutRecord::name_of(recorded) + " is updated because the call names it; its pieces are not the ones of the link with this name, so the link stays as it was",
                                       Json{ { "file", CutRecord::name_of(recorded) }, { "link", m_links.id(link) } }, "info");
                }
                if (found == 0)
                    throw_no_part(r, source, passed_by);
                continue;
            }
            if (r.part.empty())
                for (const std::string &recorded : m_record.files)
                    if ((boost::algorithm::iequals(CutRecord::name_of(recorded), source.name) || is_cut_of(source, recorded)) && !pass_by_answered(source, recorded) && !pass_by_cut(source, recorded)) {
                        ++found;
                        // When only their shape tells the pieces, that is the question, see refresh_pieces().
                        if (m_owners->has_pieces(recorded) && m_owners->is_asked(recorded, m_links.find_file(source.name)))
                            continue;
                        m_by_name.insert(recorded);
                        add_cut_file(recorded, r.mesh_file, false);
                    }
            for (size_t o = 0; o < m_project.objects().size(); ++o)
                for (size_t p = 0; p < object(o).parts.size(); ++p) {
                    if (!names(r, source, object(o), p))
                        continue;
                    if (r.part.empty() && object(o).parts[p].type != "normal_part") { // the app only updates solid parts, too
                        pass_by(source, o, p, By::NoSolid);
                        continue;
                    }
                    if (is_answered_no(source, o, p)) {
                        pass_by(source, o, p, By::Answered);
                        continue;
                    }
                    if (is_of_another_link(r, source, o, p)) {
                        pass_by(source, o, p, boost::algorithm::iequals(object(o).parts[p].name, source.name) ? By::Name : By::SourceFile);
                        continue;
                    }
                    if (const auto piece = m_like_pieces.find({ o, p }); piece != m_like_pieces.end()) {
                        ++found;
                        add_cut_file(piece->second.file, r.mesh_file, is_certain(r));
                        m_selected_pieces.push_back({ o, p, true, true, piece->second.file, r.mesh_file, is_certain(r) });
                        continue;
                    }
                    // To name a part is no answer to the question whether it is the linked one.
                    if (is_undecided(o, p)) {
                        ++found;
                        continue;
                    }
                    if (!selects(r, source, object(o), p))
                        continue;
                    ++found;
                    if (select_piece(r, source, o, p))
                        continue;
                    if (const std::string why = m_owners->refusal(o, p); !why.empty()) {
                        if (why == "converted-unit")
                            m_findings.add(why, "the part was converted from another unit, so its mesh cannot be replaced", part_ref(object(o), p), "refuse");
                        else
                            m_findings.add("split-part", split_text(split_ref(o, p)) + ask_for_file(split_ref(o, p)), split_ref(o, p), "refuse");
                    }
                    m_selected.emplace(o, p);
                    const MeshKey &key = object(o).parts[p].mesh;
                    auto           it  = std::find_if(m_changes.begin(), m_changes.end(), [&key](const MeshChange &c) { return c.key == key; });
                    if (it == m_changes.end()) {
                        MeshChange change;
                        change.key         = key;
                        change.source      = &source;
                        change.source_path = r.mesh_file;
                        change.certain     = is_certain(r);
                        m_changes.push_back(std::move(change));
                    } else if (it->source_path != r.mesh_file)
                        throw Error("two mesh files are meant for the same part: " + object(o).parts[p].name);
                }
            // Bodies of this file, which the app made to parts of their own.
            bool                                   any_split = false;
            std::vector<std::pair<size_t, size_t>> unknown;
            if (r.part.empty())
                for (size_t o = 0; o < m_project.objects().size(); ++o)
                    for (size_t p = 0; p < object(o).parts.size(); ++p)
                        if (boost::algorithm::iequals(m_split_parents.of(object(o).parts[p]), source.name) && !m_record.file_of_guid.count(object(o).parts[p].uuid)) {
                            if (is_answered_no(source, o, p)) {
                                pass_by(source, o, p, By::Answered);
                                continue;
                            }
                            if (is_of_another_link(r, source, o, p)) {
                                pass_by(source, o, p, By::Body);
                                continue;
                            }
                            any_split = true;
                            if (select_split(r, o, p))
                                ++found;
                            else
                                unknown.emplace_back(o, p);
                        }
            for (const auto &[o, p] : unknown)
                if (found == 0)
                    m_findings.add("split-part", split_text(split_ref(o, p)) + ask_for_file(split_ref(o, p)), split_ref(o, p));
                else
                    leave_split(o, p);
            if (found == 0 && !any_split)
                throw_no_part(r, source, passed_by);
        }
        take_same_names();
        // Put off: nothing of such a link is updated, also not what is known.
        if (!m_open_links.empty()) {
            std::set<int> left = m_open_links;
            std::swap(left, m_left_links);
            drop_left({}, {});
            std::swap(left, m_left_links);
        }
        m_loaded.reset();
    }

    // ---- Parts that only have the name of a link, see Owners ----

    struct Named
    {
        SameName is;
        bool     taken = false; // it belongs to the link from now on: somebody has said so, or it has the new shape
        mutable std::string question; // see question_of()
    };
    struct OfAnotherLink
    {
        size_t      object, part;
        std::string file; // the name of the mesh file
        By          by;
    };
    const Named *named_at(size_t o, size_t p) const
    {
        const auto known = m_named_at.find({ o, p });
        return known != m_named_at.end() ? &m_same_names[known->second] : nullptr;
    }
    bool is_undecided(size_t o, size_t p) const
    {
        const Named *named = named_at(o, p);
        return named && named->is.undecided;
    }
    const Part &part_of(const Named &n) const { return object(n.is.object).parts[n.is.part]; }
    // Whether this call finds out something about them that the project has to remember.
    bool learned() const
    {
        return std::any_of(m_same_names.begin(), m_same_names.end(), [](const Named &n) { return n.taken; });
    }
    std::string question_of(const Named &n) const
    {
        if (n.question.empty()) // each answer of the call is compared with all of them
            n.question = sha256(m_hash + " " + m_links.id(n.is.link) + " " + std::to_string(object(n.is.object).id) + "/" + std::to_string(n.is.part)).substr(0, 16);
        return n.question;
    }

    void decide_same_names()
    {
        // Which links this call is about, with the first mesh file for each.
        for (size_t i = 0; i < m_options.replacements.size(); ++i) {
            const Replacement &r   = m_options.replacements[i];
            const auto         add = [&](int link) {
                if (link >= 0)
                    m_called_links.emplace(link, r.mesh_file);
            };
            if (r.part.empty())
                add(m_links.find_file(m_sources[i].name));
            else if (r.part.rfind("cut:", 0) == 0)
                for (const std::string &recorded : m_record.keys_of(r.part.substr(4)))
                    add(link_of_cut(recorded));
            for (size_t o = 0; o < m_project.objects().size(); ++o)
                for (size_t p = 0; p < object(o).parts.size(); ++p)
                    if (names(r, m_sources[i], object(o), p) && !is_of_another_link(r, m_sources[i], o, p))
                        add(link_of_part(o, p));
        }

        // One that looks like a piece of a cut is no part in one piece, so it is no such question whether it is the linked part.
        std::set<PartAt> undecided;
        for (const Named &n : m_same_names)
            if (n.is.undecided && m_called_links.count(n.is.link))
                undecided.insert({ n.is.object, n.is.part });
        if (m_record.present && m_record.readable && !undecided.empty()) {
            m_like_pieces = by_shape_with(undecided);
            m_same_names.erase(std::remove_if(m_same_names.begin(), m_same_names.end(), [this](const Named &n) { return m_like_pieces.count({ n.is.object, n.is.part }) > 0; }), m_same_names.end());
            index_names();
        }

        std::set<std::pair<int, std::string>> answers;
        for (const SameNameAnswer &a : m_options.same_names) {
            const int link = m_links.find_key(a.link);
            if (!m_called_links.count(link))
                throw Error("--same-name is not about a link of this call: " + a.link);
            if (!answers.emplace(link, a.id).second)
                throw Error("--same-name is there twice for " + a.id);
        }
        // With an answer to another question none of the link counts: the project is not the one that somebody has looked at.
        for (const auto &answer : answers)
            if (std::none_of(m_same_names.begin(), m_same_names.end(), [&](const Named &n) { return n.is.undecided && n.is.link == answer.first && question_of(n) == answer.second; }))
                m_outdated_names.insert(answer.first);

        for (Named &n : m_same_names) {
            const auto called = m_called_links.find(n.is.link);
            if (n.is.has_new_mesh && called != m_called_links.end()) {
                n.taken = true;
                if (part_of(n).uuid.empty())
                    new_guid_for(part_of(n));
            }
            if (!n.is.undecided || called == m_called_links.end())
                continue;
            if (!answers.count({ n.is.link, question_of(n) }) || m_outdated_names.count(n.is.link))
                continue;
            n.taken        = true;
            n.is.undecided = false;
            if (!n.is.file.empty()) {
                m_owners->take(n.is.file, n.is.link);
                add_cut_file(n.is.file, called->second, true);
                continue;
            }
            m_links.assign(part_of(n), n.is.link);
            if (part_of(n).uuid.empty())
                new_guid_for(part_of(n));
        }
        // Beside a part that somebody has just said Yes to, the others are known as other parts. Else no answer in advance settles it.
        std::set<int> known;
        for (const Named &n : m_same_names)
            if (n.taken)
                known.insert(n.is.link);
        for (const Named &n : m_same_names)
            if (n.is.undecided && m_called_links.count(n.is.link) && !m_owners->refused_links().count(n.is.link)) { // else no answer would help
                // One mesh has one shape: it cannot be new for one part and stay for the other.
                const bool half = std::any_of(m_same_names.begin(), m_same_names.end(), [&](const Named &other) { return other.taken && part_of(other).mesh == part_of(n).mesh; });
                const bool asks = m_policy.unsure == "ask" || (m_policy.unsure == "apply" && !known.count(n.is.link)) || half || m_outdated_names.count(n.is.link);
                if (!asks && !known.count(n.is.link))
                    m_open_links.insert(n.is.link);
                Json       ref  = part_ref(object(n.is.object), n.is.part);
                ref.update(same_name_json(n));
                ref["link"] = m_links.id(n.is.link);
                ref.erase("id");
                m_findings.add("same-name-other-shape",
                               std::string("a part has the name of the linked one, ") + (n.is.compared ? "but another shape" : "and nothing is left to compare it with") + (asks ? "" : ", so it was not updated"),
                               ref, asks ? "ask" : "");
            }
    }

    // The ones that the call did not name.
    void take_same_names()
    {
        for (const Named &n : m_same_names) {
            if (!n.taken || !n.is.file.empty())
                continue;
            m_selected.emplace(n.is.object, n.is.part);
            const MeshKey &key    = part_of(n).mesh;
            const auto     change = std::find_if(m_changes.begin(), m_changes.end(), [&key](const MeshChange &c) { return c.key == key; });
            if (change != m_changes.end()) {
                change->certain = true;
                continue;
            }
            const std::string &path = m_called_links.at(n.is.link);
            MeshChange         added;
            added.key         = key;
            added.source_path = path;
            added.certain     = true;
            added.source      = m_source_of.at(path);
            m_changes.push_back(std::move(added));
        }
    }

    // A part needs one before the project can remember something about it.
    void new_guid_for(const Part &part)
    {
        if (!part.config)
            throw Error("a part has no settings: " + part.name);
        if (!m_new_guids.count(part.config))
            m_new_guids[part.config] = new_uuid();
    }
    std::string guid_of(const Part &part) const
    {
        const auto added = m_new_guids.find(part.config);
        return part.uuid.empty() && added != m_new_guids.end() ? added->second : part.uuid;
    }

    Json same_name_json(const Named &n) const
    {
        const Part       &part   = part_of(n);
        const std::string entry  = m_links.source_entry(n.is.link);
        const bool        stored = !entry.empty() && m_project.zip().has(entry);
        return Json{ { "id", question_of(n) },
                     { "name", part.name },
                     { "guid", part.uuid.empty() ? Json() : Json(part.uuid) },
                     { "object_id", object(n.is.object).id },
                     { "part", n.is.part },
                     { "object_name", object(n.is.object).name },
                     { "size_here", to_json(m_looks.size_of(part.mesh)) },
                     { "size_stored", stored ? to_json(m_looks.size_of(m_project.kept_mesh(entry))) : Json() } };
    }

    // Adds them to the parts in doubt, for each link of the call.
    void add_undecided_names(Json &unsure) const
    {
        for (const auto &[link, path] : m_called_links) {
            Json names = Json::array(), parts = Json::array();
            bool bound = false;
            for (const Named &n : m_same_names)
                if (n.is.link == link && n.is.undecided) {
                    names.push_back(same_name_json(n));
                    parts.push_back(part_ref(object(n.is.object), n.is.part));
                    bound = n.is.bound;
                }
            if (names.empty())
                continue;
            const Json id    = m_links.id(link);
            auto       entry = std::find_if(unsure.begin(), unsure.end(), [&id](const Json &u) { return u["link"] == id; });
            if (entry == unsure.end()) {
                unsure.push_back(Json{ { "link", id }, { "mesh_file", m_links.mesh_file(link) }, { "reasons", Json::array() }, { "parts", parts } });
                entry = unsure.end() - 1;
            }
            (*entry)["reasons"].push_back("same-name-other-shape");
            (*entry)["bound"]     = bound;
            (*entry)["same_name"] = names;
        }
    }

    // Parts with the name of a link of this call that do not belong to it. The user can link them, or knows that they are others.
    void name_others()
    {
        std::map<int, std::string> links = m_called_links; // link -> new mesh file
        for (const MeshChange &c : m_changes)
            if (!c.cut)
                links.emplace(link_of(c), c.source_path);
        for (const CutFile &file : m_cut_files)
            links.emplace(link_of_cut(file.name), file.path);
        std::set<PartAt> updated;
        for (const MeshChange &c : m_changes)
            updated.insert(c.parts.begin(), c.parts.end());
        const auto is_updated_part = [&updated](const PartAt &at) { return updated.count(at) > 0; };
        for (const Named &named : m_same_names) {
            const SameName &other = named.is;
            if (other.undecided || named.taken)
                continue;
            const auto link = links.find(other.link);
            if (link == links.end() || is_updated_part({ other.object, other.part }))
                continue;
            // Somebody has given it the new shape already, by a reload in the app.
            if (m_looks.is_in_file(object(other.object).parts[other.part].mesh, *m_source_of.at(link->second)))
                continue;
            Json ref    = part_ref(object(other.object), other.part);
            ref["guid"] = object(other.object).parts[other.part].uuid;
            ref["link"] = m_links.id(other.link);
            m_findings.add("same-name-not-linked", std::string("another part has the same name as the linked one") +
                           (other.compared ? ", but another shape, so it was not updated" : " and was not updated, because nothing tells whether it is the same part"), ref);
        }
        // Pieces of a file with the name of the link that may be another one. A call that names its parts did not come by them.
        std::set<std::pair<int, PartAt>> passed_by;
        for (const OfAnotherLink &other : m_of_other_links)
            passed_by.insert({ m_links.find_file(other.file), { other.object, other.part } });
        for (const auto &[recorded, pieces] : parts_of_cuts()) {
            const int link = m_links.find_key(Recut::file_name_of(CutRecord::name_of(recorded)));
            if (link < 0 || !links.count(link) || m_called_cuts.count(recorded) || !m_owners->is_other_file(recorded, link))
                continue;
            for (const PartAt &at : pieces)
                if (passed_by.insert({ link, at }).second)
                    m_of_other_links.push_back({ at.first, at.second, m_links.mesh_file(link), By::Cut });
        }
        for (const OfAnotherLink &other : m_of_other_links)
            if (!is_updated_part({ other.object, other.part })) // else it has the same mesh as one that is, or the call names it, too
                name_part_of(other);
    }
    void name_part_of(const OfAnotherLink &other)
    {
        const Part &part = object(other.object).parts[other.part];
        Json        ref  = part_ref(object(other.object), other.part);
        ref["guid"]      = part.uuid;
        const int   link = m_links.find_file(other.file);
        ref["link"]      = link < 0 ? Json() : Json(m_links.id(link));
        const int   of   = link_of_part(other.object, other.part);
        if (of >= 0)
            ref["linked_to"] = m_links.id(of);
        if (other.by == By::Answered) {
            m_findings.add("same-name-not-linked", part.name + " was not updated: it was answered before that it is not the part from " + other.file + ".", ref);
            return;
        }
        if (other.by == By::NoSolid) {
            ref["type"] = part.type;
            m_findings.add("same-name-not-linked", "a modifier, or a negative part, has the name of this mesh file; only solid parts get it, so it was not updated", ref);
            return;
        }
        const char *which = other.by == By::Name ? "a part has the name of this mesh file, but it" :
                            other.by == By::Body ? "a part has the name of a body of this mesh file, but it" :
                            other.by == By::Cut  ? "a part that was cut from a file with this name" :
                                                   "a part that was loaded from a file with this name";
        const std::string why = of < 0 ? " may be from another file than the parts of the link" :
                                         std::string(is_undecided(other.object, other.part) ? " may belong" : " belongs") + (link < 0 ? " to a link" : " to another link");
        m_findings.add("same-name-not-linked", which + why + ", so it was not updated", ref);
    }

    // Somebody who names a part by its guid knows which part it is. A name can be a coincidence.
    static bool is_certain(const Replacement &r) { return r.part.rfind("guid:", 0) == 0; }

    void add_cut_file(const std::string &name, const std::string &path, bool certain)
    {
        m_called_cuts.insert(name);
        for (CutFile &file : m_cut_files)
            if (file.name == name) {
                if (file.path != path && !is_shared_cut(name)) // that one is refused, see refuse_shared_cuts()
                    throw Error("two mesh files are meant for the same cut: " + CutRecord::name_of(name));
                file.certain |= certain;
                return;
            }
        m_cut_files.push_back({ name, path, {}, certain });
    }

    // Why a part from a split without a record cannot be updated, for programs and for people.
    Json split_ref(size_t o, size_t p) const
    {
        Json       out   = part_ref(object(o), p);
        const auto known = m_split_why.find({ o, p });
        out["reason"]    = known == m_split_why.end() ? "no-old-file" : known->second;
        return out;
    }
    static std::string split_text(const Json &ref)
    {
        const std::string why = ref["reason"];
        return std::string("the part was split off from its mesh file, ") +
               (why == "equal-bodies"    ? "which has several equal bodies, and nothing says which one it is" :
                why == "not-named"       ? "and this update did not name it" :
                why == "not-in-old-file" ? "but it no longer matches the version of the file that it was made from" :
                                           "and the version of the file that it was made from is missing");
    }
    static std::string ask_for_file(const Json &ref) { return ref["reason"] == "equal-bodies" ? "" : "; give that version with --old-part"; }
    void leave_split(size_t o, size_t p)
    {
        const Json ref = split_ref(o, p);
        if (m_split_left.insert({ o, p }).second)
            m_findings.add("split-part-left", split_text(ref) + ", so it was not updated; delete it and split the updated part again, or leave it as it is", ref);
    }

    // Their link goes on to the new mesh file, so no later update has to be about them. The link keeps a note of them.
    void note_left_pieces()
    {
        std::set<PartAt> changed;
        for (const MeshChange &c : m_changes)
            changed.insert(c.parts.begin(), c.parts.end());
        for (size_t o = 0; o < m_project.objects().size(); ++o)
            for (size_t p = 0; p < object(o).parts.size(); ++p) {
                const Part &part = object(o).parts[p];
                if (part.type != "normal_part" || m_record.file_of_guid.count(part.uuid) || is_selected_split(o, p) || m_links.is_left_out(part) || changed.count({ o, p }))
                    continue;
                const bool        is_left = m_split_left.count({ o, p }) > 0;
                const std::string parent  = m_split_parents.of(part);
                if (!is_left && parent.empty())
                    continue;
                int link = m_links.find(part);
                if (link < 0 && !parent.empty())
                    link = m_links.find_file(parent);
                if (m_links.is_not_this(link, part.uuid))
                    continue;
                const std::string file = file_of(link);
                if (file.empty() || m_looks.is_body_of(part.mesh, *m_source_of.at(file)))
                    continue; // it may have the new shape, too
                if (!is_left) {
                    m_split_why[{ o, p }] = "not-named";
                    leave_split(o, p);
                }
                if (part.uuid.empty())
                    new_guid_for(part);
                m_left_pieces[link].emplace_back(o, p);
            }
    }

    bool is_selected_split(size_t o, size_t p) const { return m_split_pieces.count({ o, p }) > 0; }
    bool is_piece(size_t o, size_t p) const { return object(o).is_cut() || is_named_as_piece(object(o), object(o).parts[p]); }

    // Which of these parts are bodies of the file, or cut from one, and which one is certain. For the others it keeps why not.
    std::set<PartAt> parts_from(const UnrecordedSplit &split)
    {
        try {
            return parts_from_file(split);
        } catch (const Recut::TooMuchWork &e) {
            if (m_too_large.insert(split.file).second)
                m_findings.add("cut-too-large", e.what(), Json{ { "file", split.file } }, "refuse");
            return {};
        }
    }
    std::set<PartAt> parts_from_file(const UnrecordedSplit &split)
    {
        if (!m_loaded)
            m_loaded = load_checked(m_path, m_project);
        // What another old file said before does not count any more.
        for (const PartAt &at : split.parts) {
            m_split_why.erase(at);
            m_split_matched.erase(at);
        }
        UnrecordedSplit whole{ split.file, split.old_mesh, {} };
        std::set<PartAt> out, equal;
        for (const auto &[o, p] : split.parts) {
            if (!is_piece(o, p)) {
                whole.parts.push_back({ o, p });
                continue;
            }
            const std::optional<Recut::Inferred> is = Recut::infer_view(to_its(m_project.mesh(object(o).parts[p].mesh)), *split.old_mesh, options_of(m_policy));
            if (is && is->reproduced && is->equal_bodies > 0)
                equal.insert({ o, p });
            else if (is && is->reproduced && !is->whole_file)
                out.insert({ o, p });
        }
        SplitSearch is = find_split(m_loaded->model, whole, m_policy);
        out.merge(is.found);
        for (const auto &[at, by] : is.matched_by)
            m_split_matched[at] = by;
        for (const PartAt &at : split.parts)
            if (!out.count(at))
                m_split_why[at] = is.unsure.count(at) || equal.count(at) ? "equal-bodies" : "not-in-old-file";
        return out;
    }

    // A file of the call. It is loaded once, as many pieces can be from one.
    std::shared_ptr<const indexed_triangle_set> old_as_exported(const std::string &path)
    {
        std::shared_ptr<const indexed_triangle_set> &old = m_old_as_exported[path];
        if (!old) {
            ++m_old_loads;
            old = std::make_shared<const indexed_triangle_set>(load_mesh_file(path).its);
        }
        return old;
    }

    // A body that the app split off without a record of it, perhaps cut afterwards. The old mesh file shows which body it is,
    // and then all parts from this split get a record. The others would be out of reach once the project has the next version
    // of the file.
    bool select_split(const Replacement &r, size_t o, size_t p)
    {
        const Part &part = object(o).parts[p];
        if (is_selected_split(o, p)) {
            add_cut_file(m_split_pieces.at({ o, p }), r.mesh_file, is_certain(r));
            return true;
        }
        const std::string parent = m_split_parents.of(part);
        // Once it was looked at together with all others, a second look at what is left would know less.
        if (m_split_undecided.count({ o, p }) || part.type != "normal_part" || has_source_file(part) || (parent.empty() && is_piece(o, p)))
            return false;
        int link = m_links.find(part);
        if (link < 0 && !parent.empty())
            link = m_links.find_file(parent);
        if (m_links.is_not_this(link, part.uuid))
            return false;
        UnrecordedSplit split{ link >= 0 ? m_links.id(link) : parent.empty() ? boost::filesystem::path(r.mesh_file).filename().string() : parent, {}, {} };
        std::set<PartAt> found;
        const auto       is_of_other = [&](size_t i, size_t j) {
            const int other = link_of_part(i, j);
            return other >= 0 && other != link;
        };
        const auto       is_from = [&](std::shared_ptr<const indexed_triangle_set> old_mesh) {
            split.parts.clear(); // only a mesh file makes a look at all parts necessary
            for (size_t i = 0; i < m_project.objects().size(); ++i)
                for (size_t j = 0; j < object(i).parts.size(); ++j) {
                    const Part &other = object(i).parts[j];
                    if (m_links.is_not_this(link, other.uuid)) {
                        if (!parent.empty() && m_split_parents.of(other) == parent)
                            pass_by(*m_source_of.at(r.mesh_file), i, j, By::Answered);
                        continue;
                    }
                    if ((i == o && j == p) || (!parent.empty() && other.type == "normal_part" && m_split_parents.of(other) == parent && !m_record.file_of_guid.count(other.uuid) && !is_selected_split(i, j) && !is_of_other(i, j)))
                        split.parts.push_back({ i, j });
                }
            split.old_mesh = std::move(old_mesh);
            found          = parts_from(split);
            return found.count({ o, p }) > 0;
        };
        bool known = false;
        for (size_t i = 0; i < m_old_sources.size() && !known; ++i)
            if (selects(m_options.old_meshes[i], m_old_sources[i], object(o), p) || (m_options.old_meshes[i].part.empty() && !parent.empty() && boost::algorithm::iequals(parent, m_old_sources[i].name)))
                known = is_from(old_as_exported(m_options.old_meshes[i].mesh_file));
        if (!known && !parent.empty())
            if (const std::string entry = embedded_entry_of_file(m_project, m_links, parent); !entry.empty())
                known = is_from(m_project.kept_as_exported(entry));
        if (!known)
            return false;
        UnrecordedSplit whole{ split.file, split.old_mesh, {} };
        for (const auto &[i, j] : split.parts) {
            const bool cut = is_piece(i, j);
            if (!cut)
                whole.parts.push_back({ i, j }); // also those that stay: they say something about the others
            if (!found.count({ i, j })) {
                m_split_undecided.insert({ i, j });
                leave_split(i, j);
                continue;
            }
            m_split_pieces[{ i, j }] = split.file;
            m_selected_pieces.push_back({ i, j, cut, !r.part.empty(), split.file, r.mesh_file, is_certain(r) });
            if (cut)
                m_unrecorded.push_back({ i, j, split.file, split.old_mesh });
        }
        if (!whole.parts.empty())
            m_unrecorded_splits.push_back(std::move(whole));
        add_cut_file(split.file, r.mesh_file, is_certain(r));
        return true;
    }

    // True when the part is a piece of a cut, which gets a cut mesh and not the whole one.
    bool select_piece(const Replacement &r, const SourceMesh &source, size_t o, size_t p)
    {
        const Part &part     = object(o).parts[p];
        const auto  recorded = m_record.file_of_guid.find(part.uuid);
        const bool  known = recorded != m_record.file_of_guid.end(), marked = known || is_piece(o, p);
        if (!known && select_split(r, o, p))
            return true;
        std::shared_ptr<const indexed_triangle_set> old;
        if (!known)
            for (size_t i = 0; i < m_old_sources.size() && !old; ++i)
                if (selects(m_options.old_meshes[i], m_old_sources[i], object(o), p)) {
                    // Without any mark it is a piece only if it is neither the old mesh, nor a whole body of it, nor the new one.
                    if (marked || (!m_looks.is_in_file(part.mesh, m_old_sources[i], MeshLooks::TooMuchForAll) && !m_looks.is_in_file(part.mesh, source, MeshLooks::TooMuchForAll) &&
                                   !m_looks.is_body_of(part.mesh, m_old_sources[i])))
                        old = old_as_exported(m_options.old_meshes[i].mesh_file);
                }
        if (!marked && !old)
            return false;
        const int         link = m_links.find(part);
        const std::string file = known ? recorded->second : link >= 0 ? m_links.id(link) : source.name;
        m_selected_pieces.push_back({ o, p, marked, !r.part.empty(), file, r.mesh_file, is_certain(r) });
        if (!known) {
            if (!old)
                if (const std::vector<std::string> entries = kept_entries(m_project, m_links, part); !entries.empty())
                    old = m_project.kept_as_exported(entries.front());
            if (old)
                m_unrecorded.push_back({ o, p, file, old });
            else if (m_record.keys_of(file).empty())
                return true; // nothing to go by, see refresh_pieces()
        }
        add_cut_file(file, r.mesh_file, is_certain(r));
        return true;
    }

    // The name of a file in the record for people: not the id of a link, and without a number.
    std::string name_of_record(const std::string &key) const
    {
        const std::string file = CutRecord::name_of(key);
        const int link = m_links.find_key(file);
        return link >= 0 && m_links.id(link) == file && !m_links.mesh_file(link).empty() ? m_links.mesh_file(link) : Recut::file_name_of(file);
    }

    // The name in the record of what an option calls by its link, or by its mesh file when it has none.
    std::string cut_file_of(const std::string &name, const std::string &option) const
    {
        for (const CutFile &file : m_cut_files)
            if (const Json is = link_and_file(file.name); is[is["link"].is_null() ? "mesh_file" : "link"] == name)
                return file.name;
        throw Error(option + " is not about a cut part that gets a new mesh: " + name);
    }
    CutAnswers cut_answers() const
    {
        CutAnswers out;
        for (const auto &[name, n] : m_options.readings)
            out.readings.push_back({ cut_file_of(name, "--reading"), n });
        out.project = m_hash;
        for (const auto &[name, answer] : m_options.same_parts)
            if (!out.same_parts.emplace(cut_file_of(name, "--same-part"), SamePart{ answer != "no", answer, name }).second)
                throw Error("--same-part is there twice for " + name);
        return out;
    }

    // Pieces that two links know, of one solid, or of several that a call means with one name. Each link has a mesh for its own ones only.
    void tell_shared_cut(const std::string &file, const std::set<int> &of)
    {
        Json links = Json::array();
        for (const int link : of)
            links.push_back(m_links.id(link));
        m_findings.add("cut-record-shared", "parts of more than one link were cut from files that have the same name in the record of the cuts; nothing was updated",
                       Json{ { "file", CutRecord::name_of(file) }, { "links", links } }, "refuse");
    }
    bool refuse_shared_cuts()
    {
        bool any = false;
        for (const CutFile &file : m_cut_files) {
            if (!is_shared_cut(file.name))
                continue;
            tell_shared_cut(file.name, m_owners->links_of(file.name));
            any = true;
        }
        // A piece without a record gets the name of its mesh file, and pieces of another file can have this name already.
        for (const SelectedPiece &s : m_selected_pieces) {
            const Part &part = object(s.object).parts[s.part];
            if (m_record.file_of_guid.count(part.uuid) || !m_owners->has_pieces(s.file))
                continue;
            const int            of = m_links.find(part), own = of >= 0 ? of : m_links.find_key(s.file);
            const std::set<int> &known = m_owners->links_of(s.file);
            if (known.empty() ? !m_owners->is_other_file(s.file, own) : known.count(own) > 0)
                continue;
            Json ref    = part_ref(object(s.object), s.part);
            ref["file"] = CutRecord::name_of(s.file);
            for (const int link : known.empty() ? std::set<int>{ own } : known)
                ref["links"].push_back(m_links.id(link));
            m_findings.add("cut-record-shared",
                           std::string(known.empty() ? "this part and other parts" : "this part and the parts of a link") +
                               " were cut from files that have the same name in the record of the cuts; nothing was updated",
                           ref, "refuse");
            any = true;
        }
        return any;
    }

    // The data of a link has to stay true for its parts. So a mesh that two links have is not replaced, and neither is the one of a
    // link when the call is only about a part without a link that has it, too. The other way round that part is a copy.
    void check_shared_mesh(const MeshChange &change)
    {
        std::set<int> links, own, held;
        Json          not_linked    = Json::array();
        bool          is_for_a_link = false, is_for_another = false;
        for (const auto &[o, p] : change.parts) {
            const int link = change.cut ? -1 : link_of_part(o, p);
            (link >= 0 ? is_for_a_link : is_for_another) |= m_selected.count({ o, p }) > 0;
            // It only has the name of a link, and the call does not name it: it has to stay as it is.
            if (const int left = change.cut ? -1 : m_owners->only_name_of(o, p); left >= 0 && !m_selected.count({ o, p }))
                held.insert(left);
            if (link >= 0) {
                links.insert(link);
                if (m_links.is_assigned(object(o).parts[p])) // a modifier only has the name
                    own.insert(link);
                continue;
            }
            Json ref    = part_ref(object(o), p);
            ref["guid"] = object(o).parts[p].uuid;
            not_linked.push_back(ref);
        }
        Json       shared{ { "name", part_of(change).name }, { "count", change.parts.size() } };
        for (const int link : own) // it is a copy of the part of this link
            held.erase(link);
        const bool two_links = links.size() > 1, is_not_for_it = links.size() == 1 && is_for_another && !is_for_a_link, is_refused = two_links || is_not_for_it || !held.empty();
        links.insert(held.begin(), held.end());
        if (is_refused)
            for (const int link : links)
                shared["links"].push_back(m_links.id(link));
        else if (links.size() == 1 && !not_linked.empty())
            shared["not_linked"] = not_linked;
        m_findings.add("shared-mesh",
                       two_links        ? "parts of two links share this mesh, so it cannot be replaced for one of them alone" :
                       is_not_for_it    ? "a part without a link shares this mesh with a part of a link, so it cannot be replaced for one of them alone" :
                       is_refused       ? "a part that only has the name of a link shares this mesh, and the call does not name it, so it cannot be replaced for one of them alone" :
                                          "several parts share this mesh and all get the new one",
                       shared, is_refused ? "refuse" : "");
    }

    // A part that is none of the link, or of which only the shape says that it is a piece, cannot stay as it is when another part gets a new
    // mesh and both have the same one. So the other one is left, with all parts of its link.
    void leave_links_with_shared_mesh()
    {
        std::set<MeshKey> left;
        for (const MeshChange &change : m_changes) {
            std::vector<PartAt> parts;
            for (size_t o = 0; o < m_project.objects().size(); ++o)
                for (size_t p = 0; p < object(o).parts.size(); ++p)
                    if (object(o).parts[p].mesh == change.key)
                        parts.push_back({ o, p });
            if (parts.size() < 2)
                continue;
            bool is_told = false; // of the parts without a link, once for the mesh
            for (const PartAt &mine : parts) {
                const int link = link_of_part(mine.first, mine.second);
                if ((link < 0 ? m_selected.count(mine) == 0 : m_left_links.count(link) > 0) || !by_shape(mine).empty())
                    continue;
                auto other = std::find_if(parts.begin(), parts.end(), [&](const PartAt &at) { return m_links.is_not_this(link, object(at.first).parts[at.second].uuid); });
                const bool is_answered = other != parts.end();
                if (!is_answered)
                    other = std::find_if(parts.begin(), parts.end(), [&](const PartAt &at) { return !by_shape(at).empty(); });
                if (other == parts.end())
                    continue;
                left.insert(change.key);
                if (link >= 0)
                    m_left_links.insert(link);
                else if (is_told)
                    continue;
                else {
                    m_left_alone.push_back(change.source->name);
                    is_told = true;
                }
                tell_shared_mesh(mine, *other, link, is_answered);
            }
        }
        if (!left.empty())
            drop_left(left, {});
    }

    // The same for a piece of a cut. The parts that only look like pieces have to have their file already.
    void leave_cuts_with_shared_mesh()
    {
        std::set<std::string> left;
        for (const CutFile &file : m_cut_files) {
            const auto pieces = parts_of_cuts().find(file.name);
            if (pieces == parts_of_cuts().end())
                continue;
            const int link = link_of_record(file.name);
            for (const PartAt &mine : pieces->second) {
                const MeshKey &mesh = object(mine.first).parts[mine.second].mesh;
                if (m_project.users(mesh) < 2 || left.count(file.name))
                    continue;
                for (size_t o = 0; o < m_project.objects().size() && !left.count(file.name); ++o)
                    for (size_t p = 0; p < object(o).parts.size() && !left.count(file.name); ++p) {
                        const Part &part = object(o).parts[p];
                        if (!(part.mesh == mesh) || m_record.file_of_guid.count(part.uuid))
                            continue;
                        const bool is_answered = m_links.is_not_this(link, part.uuid);
                        if (!is_answered && by_shape({ o, p }).empty())
                            continue;
                        left.insert(file.name);
                        if (link >= 0)
                            m_left_links.insert(link);
                        else
                            m_left_alone.push_back(m_source_of.at(file.path)->name);
                        tell_shared_mesh(mine, { o, p }, link, is_answered);
                    }
            }
        }
        if (!left.empty())
            drop_left({}, left);
    }

    // The file, in the record, of the piece that the part looks like. Empty when it is a known part or looks like none.
    std::string by_shape(const PartAt &at) const
    {
        const auto piece = m_links.find_bound(object(at.first).parts[at.second].uuid) >= 0 ? pieces_by_shape().end() : pieces_by_shape().find(at);
        return piece == pieces_by_shape().end() ? std::string() : piece->second.file;
    }
    void tell_shared_mesh(const PartAt &mine, const PartAt &other, int link, bool is_answered)
    {
        const auto shown = [this](const PartAt &at) { return object(at.first).parts.size() > 1 ? object(at.first).parts[at.second].name : object(at.first).name; };
        Json       ref   = part_ref(object(mine.first), mine.second);
        ref["link"]      = link < 0 ? Json() : Json(m_links.id(link));
        ref["other"]     = part_ref(object(other.first), other.second);
        m_findings.add("shared-mesh", shown(mine) + " shares its mesh with " + shown(other) + ", and " +
                       (is_answered ? "it was answered before that " + shown(other) + " is not the part from " + m_links.mesh_file(link) :
                                      shown(other) + " has the shape of a piece of " + name_of_record(by_shape(other)) + ", but the project does not know it as one") +
                       ", so the mesh was not replaced.", ref, "warn");
    }
    // Takes these meshes, these files of the record, and all of m_left_links out of the call.
    void drop_left(const std::set<MeshKey> &left, const std::set<std::string> &files)
    {
        const auto is_left_part = [this](size_t o, size_t p) { return m_left_links.count(link_of_part(o, p)) > 0; };
        m_changes.erase(std::remove_if(m_changes.begin(), m_changes.end(), [&](const MeshChange &c) {
                            if (left.count(c.key))
                                return true;
                            for (size_t o = 0; o < m_project.objects().size(); ++o)
                                for (size_t p = 0; p < object(o).parts.size(); ++p)
                                    if (object(o).parts[p].mesh == c.key && is_left_part(o, p))
                                        return true;
                            return false;
                        }),
                        m_changes.end());
        const auto is_left_file = [this, &files](const std::string &file) { return files.count(file) > 0 || m_left_links.count(link_of_record(file)) > 0; };
        m_cut_files.erase(std::remove_if(m_cut_files.begin(), m_cut_files.end(), [&](const CutFile &f) { return is_left_file(f.name); }), m_cut_files.end());
        m_selected_pieces.erase(std::remove_if(m_selected_pieces.begin(), m_selected_pieces.end(), [&](const SelectedPiece &s) { return is_left_file(s.file); }), m_selected_pieces.end());
        m_unrecorded.erase(std::remove_if(m_unrecorded.begin(), m_unrecorded.end(), [&](const UnrecordedPiece &p) { return is_left_file(p.file); }), m_unrecorded.end());
        m_unrecorded_splits.erase(std::remove_if(m_unrecorded_splits.begin(), m_unrecorded_splits.end(), [&](const UnrecordedSplit &s) { return is_left_file(s.file); }), m_unrecorded_splits.end());
    }

    // Parts that look like recorded pieces although the record does not know them. The project is loaded for it once, and only when somebody
    // asks and there is a part that it can be.
    const PartsByShape &pieces_by_shape() const
    {
        if (!m_by_shape) {
            m_by_shape.emplace();
            const auto &objects = m_project.objects();
            if (m_record.present && m_record.readable && std::any_of(objects.begin(), objects.end(), [this](const Object &o) {
                    return std::any_of(o.parts.begin(), o.parts.end(), [this](const Part &part) { return part.type == "normal_part" && !m_record.file_of_guid.count(part.uuid) && m_links.find_bound(part.uuid) < 0; });
                }))
                m_by_shape = find_by_shape(m_loaded ? *m_loaded : *load_checked(m_path, m_project), m_record);
        }
        return *m_by_shape;
    }
    // Those of these parts, and the others of the same files: the question is about a file.
    PartsByShape by_shape_with(const std::set<PartAt> &parts) const
    {
        PartsByShape          out = pieces_by_shape();
        std::set<std::string> files;
        for (const auto &[at, piece] : out)
            if (parts.count(at))
                files.insert(piece.file);
        for (auto it = out.begin(); it != out.end();)
            it = files.count(it->second.file) ? std::next(it) : out.erase(it);
        return out;
    }

    // A part that the record does not know can have the shape of a recorded piece. Then its cut is not read off its shape, and it does not
    // get all of the mesh file either: the re-cut code asks whether it is that piece, or it is only named and stays as it is.
    void find_pieces_by_shape()
    {
        std::set<PartAt> parts;
        for (const UnrecordedPiece &piece : m_unrecorded)
            parts.insert({ piece.object, piece.part });
        for (const UnrecordedSplit &split : m_unrecorded_splits)
            parts.insert(split.parts.begin(), split.parts.end());
        for (const auto &[at, piece] : m_like_pieces)
            parts.insert(at);
        for (const SelectedPiece &s : m_selected_pieces)
            parts.insert({ s.object, s.part });
        for (const PartAt &at : m_selected)
            if (const std::string &uuid = object(at.first).parts[at.second].uuid; m_links.find_bound(uuid) < 0)
                parts.insert(at);
        if (!m_record.present || !m_record.readable || parts.empty())
            return;
        const PartsByShape files = by_shape_with(parts);
        for (const PartAt &at : parts)
            if (const auto file = files.find(at); file != files.end() && m_selected.erase(at) > 0) { // it is no part in one piece
                const MeshKey &key    = object(at.first).parts[at.second].mesh;
                const auto     change = std::find_if(m_changes.begin(), m_changes.end(), [&key](const MeshChange &c) { return c.key == key; });
                if (change == m_changes.end())
                    continue;
                add_cut_file(file->second.file, change->source_path, change->certain);
                m_selected_pieces.push_back({ at.first, at.second, true, true, file->second.file, change->source_path, change->certain });
                if (std::none_of(m_selected.begin(), m_selected.end(), [&](const PartAt &other) { return object(other.first).parts[other.second].mesh == key; }))
                    m_changes.erase(change);
            }
        std::set<std::string> before;
        for (SelectedPiece &s : m_selected_pieces)
            if (const auto file = files.find({ s.object, s.part }); file != files.end() && file->second.file != s.file) {
                before.insert(s.file);
                add_cut_file(file->second.file, s.path, s.certain); // without an old mesh file there was none for it
                s.file = file->second.file;
            }
        m_unrecorded.erase(std::remove_if(m_unrecorded.begin(), m_unrecorded.end(), [&files](const UnrecordedPiece &p) { return files.count({ p.object, p.part }) > 0; }), m_unrecorded.end());
        for (UnrecordedSplit &split : m_unrecorded_splits)
            split.parts.erase(std::remove_if(split.parts.begin(), split.parts.end(), [&files](const PartAt &at) { return files.count(at) > 0; }), split.parts.end());
        m_unrecorded_splits.erase(std::remove_if(m_unrecorded_splits.begin(), m_unrecorded_splits.end(), [](const UnrecordedSplit &split) { return split.parts.empty(); }), m_unrecorded_splits.end());
        for (const SelectedPiece &s : m_selected_pieces)
            before.erase(s.file);
        m_selected_pieces.erase(std::remove_if(m_selected_pieces.begin(), m_selected_pieces.end(), [&](const SelectedPiece &s) {
                                    const auto file = files.find({ s.object, s.part });
                                    if (file == files.end() || file->second.in_plan)
                                        return false;
                                    m_shape_files.insert(file->second.file);
                                    return true;
                                }),
                                m_selected_pieces.end());
        m_cut_files.erase(std::remove_if(m_cut_files.begin(), m_cut_files.end(), [&](const CutFile &f) { return before.count(f.name) > 0 && !m_record.files.count(f.name); }), m_cut_files.end());
    }

    // Pieces that the record has under the name of another mesh file. To name them says that they get this one.
    void ask_about_other_files()
    {
        for (CutFile &file : m_cut_files) {
            if (!m_owners->is_recorded_elsewhere(file.name))
                continue;
            // From now on they are recorded with the link, as the app does it, and nobody asks again.
            if (const int link = link_of_record(file.name); link >= 0)
                file.record_as = m_links.id(link);
            if (!m_by_name.count(file.name) || file.certain)
                continue;
            m_elsewhere.insert(file.name);
            m_findings.add("cut-record-other-file", "the pieces are recorded as pieces of another mesh file; nobody has said yet that they get this one",
                           Json{ { "file", CutRecord::name_of(file.name) }, { "mesh_file", m_source_of.at(file.path)->name } }, m_policy.unsure == "ask" ? "ask" : "");
        }
        if (m_policy.unsure == "skip")
            m_cut_files.erase(std::remove_if(m_cut_files.begin(), m_cut_files.end(), [this](const CutFile &file) { return m_elsewhere.count(file.name) > 0; }), m_cut_files.end());
    }

    // Which files does this call bring to a copy of the part that was never cut, too?
    void note_whole_copies()
    {
        std::map<MeshKey, std::string> given;
        for (const MeshChange &c : m_changes)
            given.emplace(c.key, c.source_path);
        std::set<std::pair<int, std::string>> whole; // link, or -1, and file
        for (const Object &o : m_project.objects())
            for (const Part &part : o.parts)
                if (const auto at = given.find(part.mesh); at != given.end())
                    whole.emplace(m_links.find(part), at->second);
        for (CutFile &file : m_cut_files) {
            file.link       = link_of_record(file.name);
            file.whole_copy = whole.count({ file.link, file.path }) > 0;
        }
    }

    // Makes the cuts again and adds the pieces to the changes.
    void refresh_pieces()
    {
        ask_about_other_files();
        leave_links_with_shared_mesh();
        find_pieces_by_shape();
        leave_cuts_with_shared_mesh();
        if (m_record.present && !m_record.readable)
            m_findings.add("cut-record-unreadable", "the record of the cuts is damaged or was written by a newer version");
        else if (refuse_shared_cuts())
            m_cuts.refused = true;
        else if (note_whole_copies(); !m_cut_files.empty())
            m_cuts = refresh_cuts(m_path, m_project, m_record, m_links.managed() ? m_links.dump() : std::string(), m_cut_files, m_unrecorded_splits, m_unrecorded, cut_answers(), m_policy, m_findings);
        else
            cut_answers(); // throws when there are any
        for (const std::string &file : m_elsewhere)
            if (m_policy.unsure == "skip")
                m_cuts.skipped.emplace(file, SkippedCut{ "cut-record-other-file" });
            else
                for (CutSummary &solid : m_cuts.solids)
                    if (solid.file == file)
                        solid.doubts.push_back("cut-record-other-file");
        m_shape_files.insert(m_cuts.only_shape.begin(), m_cuts.only_shape.end());
        const auto &skipped = m_cuts.skipped;
        m_cut_files.erase(std::remove_if(m_cut_files.begin(), m_cut_files.end(), [&](const CutFile &file) { return skipped.count(file.name) > 0; }), m_cut_files.end());
        m_selected_pieces.erase(std::remove_if(m_selected_pieces.begin(), m_selected_pieces.end(), [&](const SelectedPiece &s) { return skipped.count(s.file) > 0; }), m_selected_pieces.end());

        // The parts of a link stay together, or the project would have two versions of it. The app does the same.
        std::set<MeshKey> left;
        for (const auto &[file, why] : skipped)
            if (const int link = link_of_record(file); link >= 0)
                for (const Object &o : m_project.objects())
                    for (const Part &part : o.parts)
                        if (m_links.find(part) == link)
                            left.insert(part.mesh);
        m_changes.erase(std::remove_if(m_changes.begin(), m_changes.end(), [&left](const MeshChange &c) { return !c.cut && left.count(c.key); }), m_changes.end());

        // Only for parts that get their body now.
        for (const CutPiece &piece : m_cuts.pieces)
            if (const auto by = m_split_matched.find({ piece.object, piece.part }); by != m_split_matched.end()) {
                Json ref          = part_ref(object(piece.object), piece.part);
                ref["matched_by"] = by->second;
                m_findings.add(by->second == "number" ? "split-by-number" : "split-by-place",
                               std::string("the part was split off from its mesh file, which has several equal bodies; ") +
                                   (by->second == "number" ? "only the number in its name says which one it is" : by->second == "place" ? "its place in the object says which one it is" : "the place of its object on the plate says which one it is"),
                               ref);
            }

        std::set<MeshKey> keys;
        for (const CutPiece &piece : m_cuts.pieces)
            keys.insert(object(piece.object).parts[piece.part].mesh);
        // Found as a piece, even though neither its guid nor its object say so.
        m_changes.erase(std::remove_if(m_changes.begin(), m_changes.end(), [&keys](const MeshChange &c) { return keys.count(c.key) > 0; }), m_changes.end());
        for (const CutPiece &piece : m_cuts.pieces) {
            const MeshKey &key = object(piece.object).parts[piece.part].mesh;
            if (!keys.erase(key))
                continue; // a copy
            MeshChange change;
            change.key        = key;
            change.source     = &piece.mesh;
            change.cut        = &piece;
            change.old_mesh   = m_project.mesh(key);
            change.old_its    = to_its(change.old_mesh);
            change.write_mesh = true;
            change.shift      = piece.shift;
            change.new_center = piece.mesh.center;
            change.old_center = piece.mesh.center - piece.shift;
            change.old_center_from = "record of the cut";
            m_changes.push_back(std::move(change));
        }
        for (MeshChange &change : m_changes) {
            for (size_t o = 0; o < m_project.objects().size(); ++o)
                for (size_t p = 0; p < object(o).parts.size(); ++p)
                    if (object(o).parts[p].mesh == change.key) {
                        change.parts.emplace_back(o, p);
                        if (object(o).nested)
                            m_findings.add("nested-part", "the part is inside of nested components", part_ref(object(o), p));
                        const CutPiece *piece = piece_at(o, p);
                        if (change.cut ? !piece || piece->xml != change.cut->xml || !piece->shift.isApprox(change.cut->shift, 1e-9) : object(o).is_cut())
                            throw Error("a piece of a cut shares its mesh with another part: " + object(o).parts[p].name);
                    }
            if (change.parts.size() > 1)
                check_shared_mesh(change);
            if (change.cut)
                check_paint(change);
        }
        if (m_cuts.refused || m_cuts.asks || (m_record.present && !m_record.readable))
            return; // there are no pieces to look at
        for (const SelectedPiece &s : m_selected_pieces) {
            if (m_cuts.kept.count({ s.object, s.part }))
                continue; // a finding has said why
            if (m_cuts.equal_bodies.count({ s.object, s.part }))
                m_split_why[{ s.object, s.part }] = "equal-bodies";
            if (const auto why = m_split_why.find({ s.object, s.part }); why != m_split_why.end() && why->second == "equal-bodies") {
                if (s.asked || m_changes.empty())
                    m_findings.add("split-part", split_text(split_ref(s.object, s.part)), split_ref(s.object, s.part));
                else
                    leave_split(s.object, s.part);
                continue;
            }
            const auto solid = std::find_if(m_cuts.solids.begin(), m_cuts.solids.end(), [&s](const CutSummary &c) { return c.file == s.file; });
            if (solid != m_cuts.solids.end() && solid->details["size_after"].is_null()) {
                m_findings.add("cut-piece-empty", "the changed part could not be matched to the cut part, so there is nothing to cut", part_ref(object(s.object), s.part));
                continue;
            }
            if (const bool reproduced = !m_cuts.not_reproduced.count({ s.object, s.part }); !piece_at(s.object, s.part) && !(m_cuts.unchanged && reproduced))
                m_findings.add(s.marked ? "cut-part" : "old-mesh-differs", !s.marked ? "the old mesh file is not what this part was made from, and the part is no piece of it either" : reproduced ? "the part was cut, and the project does not say how; give the old mesh file" : "the part was cut, and it could not be matched to this old mesh file", part_ref(object(s.object), s.part));
        }
        forget_left_files();
    }

    // A file whose pieces all stay as they are is not the one that they are made from now. So its link and the mesh that the
    // project keeps for it stay, too: the next update needs them. Recorded parts of it that are not in the plan have the new
    // shape already, and then the file is theirs.
    void forget_left_files()
    {
        std::set<std::string> recorded;
        for (const Object &object : m_project.objects())
            for (const Part &part : object.parts)
                if (const auto known = m_record.file_of_guid.find(part.uuid); known != m_record.file_of_guid.end())
                    recorded.insert(known->second);
        const auto is_left = [this, &recorded](const CutFile &file) {
            if (recorded.count(file.name) || std::any_of(m_cuts.solids.begin(), m_cuts.solids.end(), [&file](const CutSummary &solid) { return solid.file == file.name; }))
                return false;
            bool any = m_shape_files.count(file.name) > 0;
            for (const SelectedPiece &s : m_selected_pieces)
                if (s.file == file.name) {
                    if (!m_split_left.count({ s.object, s.part }))
                        return false;
                    any = true;
                }
            return any;
        };
        for (const CutFile &file : m_cut_files)
            if (is_left(file))
                m_left_files.insert(file.name);
        m_cut_files.erase(std::remove_if(m_cut_files.begin(), m_cut_files.end(), [this](const CutFile &file) { return m_left_files.count(file.name) > 0; }), m_cut_files.end());
    }

    const CutPiece *piece_at(size_t o, size_t p) const
    {
        for (const CutPiece &piece : m_cuts.pieces)
            if (piece.object == o && piece.part == p)
                return &piece;
        return nullptr;
    }

    void check_paint(const MeshChange &c)
    {
        const Json        ref   = part_ref(object(c.parts.front().first), c.parts.front().second);
        const PaintCount &paint = c.old_mesh.paint;
        if (paint.any())
            m_findings.add(m_policy.paint == "keep" ? "paint-moved" : "paint-dropped", m_policy.paint == "keep" ? "the paint was put on the nearest surface of the new mesh" : "the paint on this part is lost", ref);
        if (paint.face_property)
            m_findings.add("face-properties-dropped", "the face properties of this part are lost", ref);
    }

    const Part &part_of(const MeshChange &c) const { return object(c.parts.front().first).parts[c.parts.front().second]; }

    Json moved_json(int link, const std::string &file, const Vec3d &by, bool cut, const std::vector<std::pair<size_t, size_t>> &parts) const
    {
        Json refs = Json::array();
        for (const auto &[o, p] : parts)
            refs.push_back(part_ref(object(o), p));
        return Json{ { "link", link < 0 ? Json() : Json(m_links.id(link)) },
                     { "mesh_file", file },
                     { "cut", cut },
                     { "by", to_json(by) },
                     { "parts", refs },
                     { "stay", cut ? "The cut stays at its place in the CAD file, so it goes through another place of the part." : "The part stays where it is on the plate." },
                     { "follow", cut ? "The cut moves along with the part, so it goes through the same place of the part as before." : "The part moves on the plate as it did in the CAD file." } };
    }

    static constexpr const char *ChoiceKeys[] = { "status", "level", "parts", "objects", "dropped_connectors", "cuts", "skipped", "new_parts", "added", "findings" };

    Json link_and_file(const std::string &recorded) const
    {
        int link = link_of_record(recorded);
        for (const Object &o : m_project.objects()) // or by the parts, when the file had another name then
            for (const Part &part : o.parts)
                if (const auto piece = m_record.file_of_guid.find(part.uuid); link < 0 && piece != m_record.file_of_guid.end() && piece->second == recorded)
                    if (const int named = m_links.find(part); !m_owners->is_other_file(recorded, named))
                        link = named;
        return Json{ { "link", link < 0 ? Json() : Json(m_links.id(link)) }, { "mesh_file", link < 0 || m_links.mesh_file(link).empty() ? CutRecord::name_of(recorded) : m_links.mesh_file(link) } };
    }

    Json cut_json(const CutSummary &solid) const
    {
        Json out       = link_and_file(solid.file);
        out["reasons"] = solid.doubts;
        out["parts"]   = Json::array();
        for (const auto &[o, p] : solid.pieces) {
            out["parts"].push_back(part_ref(object(o), p));
            if (solid.by_shape.count({ o, p }))
                out["parts"].back()["by"] = "shape";
        }
        out.update(solid.details);
        return out;
    }

    // The question, and what each answer would do. Every answer gets a full plan, so it can also turn out to be refused.
    Json decision() const
    {
        if (m_moved.empty() && m_cuts.moved.empty()) {
            Json unsure = Json::array();
            for (const CutSummary &solid : m_cuts.solids)
                if (!solid.doubts.empty())
                    unsure.push_back(cut_json(solid));
            add_undecided_names(unsure);
            Json out{ { "about", "unsure" }, { "option", "--when-unsure" }, { "unsure", unsure }, { "choices", Json::object() } };
            for (const char *choice : { "apply", "skip" })
                out["choices"][choice] = plan_of(choice, &Policy::unsure);
            return out;
        }
        Json moved = m_moved;
        for (const MovedCut &cut : m_cuts.moved) {
            const int link = link_of_record(cut.file);
            moved.push_back(moved_json(link, link < 0 || m_links.mesh_file(link).empty() ? CutRecord::name_of(cut.file) : m_links.mesh_file(link), cut.by, true, cut.pieces));
        }
        Json out{ { "about", "moved" }, { "option", "--when-moved" }, { "moved", moved }, { "choices", Json::object() } };
        for (const char *choice : { "stay", "follow" })
            out["choices"][choice] = plan_of(choice, &Policy::moved);
        return out;
    }

    Json plan_of(const std::string &choice, std::string Policy::*answer) const
    {
        UpdateOptions options = m_options;
        // One question at a time. The plan shows what the next one is about, too.
        if (options.policy.unsure == "ask")
            options.policy.unsure = "apply";
        options.policy.*answer = choice;
        options.dry_run        = true;
        auto &same_parts = options.same_parts;
        same_parts.erase(std::remove_if(same_parts.begin(), same_parts.end(), [this](const auto &a) { return m_cuts.outdated.count(a.first) > 0; }), same_parts.end());
        auto &same_names = options.same_names;
        same_names.erase(std::remove_if(same_names.begin(), same_names.end(), [this](const SameNameAnswer &a) { return m_outdated_names.count(m_links.find_key(a.link)) > 0; }), same_names.end());
        Updater updater(m_path, options);
        updater.m_is_choice = true;
        const Json plan     = updater.run();
        Json       out      = Json::object();
        for (const char *key : ChoiceKeys)
            out[key] = plan.at(key);
        return out;
    }

    // One body of a mesh that has several. The names say so, unless the part is all of a mesh file that is known.
    bool is_split_off(const MeshChange &c, const std::optional<Vec3d> &stored) const
    {
        const Part             &part = part_of(c);
        std::vector<const SourceMesh *> olds;
        for (size_t i = 0; i < m_old_sources.size(); ++i)
            if (selects(m_options.old_meshes[i], m_old_sources[i], object(c.parts.front().first), c.parts.front().second))
                olds.push_back(&m_old_sources[i]);
        // Not a body of the new file: a part can get a second body next to an unchanged first one.
        if (m_looks.center_of(c.key, c.old_its, *c.source, stored))
            return false;
        for (const SourceMesh *file : olds)
            if (m_looks.center_of(c.key, c.old_its, *file, stored))
                return false;
        if (center_in_project(m_project, m_links, part, c.old_its, stored, m_looks))
            return false;
        for (const SourceMesh *file : olds)
            if (!m_looks.bodies_in(c.key, c.old_its, *file).bodies.empty())
                return true;
        for (const std::string &entry : kept_entries(m_project, m_links, part))
            if (!m_looks.bodies_in(c.key, c.old_its, m_project.kept_mesh(entry)).bodies.empty())
                return true;
        return !m_split_parents.of(part).empty();
    }

    // Finds out where the old mesh was in its file, and from that how far the new one has to move.
    void find_center(MeshChange &c)
    {
        const Part &part = part_of(c);
        const Json  ref  = part_ref(object(c.parts.front().first), c.parts.front().second);
        const auto  with = [&ref](Json more) { Json out = ref; out.update(more); return out; };
        c.old_mesh       = m_project.mesh(c.key);
        c.old_its        = to_its(c.old_mesh);
        if (c.old_its.indices.empty())
            throw Error("the part has an empty mesh: " + part.name);

        const std::optional<Vec3d> stored = stored_center(part);
        const SourceMesh          &source = *c.source;
        std::optional<Vec3d>       center;
        if (is_split_off(c, stored)) {
            const Json why = split_ref(c.parts.front().first, c.parts.front().second);
            m_findings.add("split-part", split_text(why) + ask_for_file(why) + "; the whole mesh would be wrong", why);
            if (m_findings.refuses("split-part"))
                return;
        }
        for (size_t i = 0; i < m_old_sources.size() && !center; ++i)
            if (const SourceMesh &old = m_old_sources[i]; selects(m_options.old_meshes[i], old, object(c.parts.front().first), c.parts.front().second)) {
                center = m_looks.center_of(c.key, c.old_its, old, stored);
                // The same update a second time is fine: the project has the new mesh already.
                if (!center && m_looks.center_of(c.key, c.old_its, source, stored))
                    continue;
                if (!center)
                    m_findings.add("old-mesh-differs", "the old mesh file is not what this part was made from", ref);
                c.old_center_from = "old mesh file";
            }
        if (!center && c.old_center_from.empty())
            if (const std::optional<KeptCenter> kept = center_in_project(m_project, m_links, part, c.old_its, stored, m_looks)) {
                center            = kept->center;
                c.old_center_from = "mesh file in the project";
            }

        // Where do the vertices of the old mesh appear in the new one?
        std::vector<Vec3d> guesses{ Vec3d::Zero(), box_of(source.its).center() - box_of(c.old_its).center() };
        if (stored)
            guesses.push_back(*stored - source.center);
        if (center)
            guesses.push_back(*center - source.center);
        const std::vector<Displacement> places = displacements(c.old_its, source.its, guesses, m_policy.mesh_tolerance, &m_looks.count_change(c.old_its, source));
        const auto share_at = [&places](const Vec3d &by) {
            for (const Displacement &d : places)
                if ((d.by - by).cwiseAbs().maxCoeff() < 0.02)
                    return d.share;
            return 0.;
        };
        const double best   = places.empty() ? 0. : places.front().share;
        double       second = 0.;
        for (const Displacement &d : places)
            if ((d.by - places.front().by).cwiseAbs().maxCoeff() >= 0.05) {
                second = d.share;
                break;
            }
        // An edit can move one side of a part against the other. Then both places have support, and the one that is on
        // record is right even when the other side is larger. A wrong position has next to none.
        const auto refuted = [&](double share) { return share < best - m_policy.vote_margin / 2 && (share < m_policy.split_share || best > 1. - m_policy.vote_margin); };
        const bool unique = best >= m_policy.vote_share && best >= second + m_policy.vote_margin;

        if (!center && stored) {
            const double share = share_at(*stored - source.center);
            if (share >= m_policy.confirm_share && !refuted(share)) {
                center            = stored;
                c.old_center_from = "position in the project, confirmed by the new mesh";
            }
        }
        if (!center) {
            const Json details = with(Json{ { "stored_offset", stored ? to_json(*stored) : Json() },
                                            { "geometry_offset", places.empty() ? Json() : to_json(Vec3d(places.front().by + source.center)) },
                                            { "share", best },
                                            { "next_share", second } });
            if (m_policy.old_center == "stored" && stored) {
                center            = stored;
                c.old_center_from = "position in the project, not confirmed";
            } else if (unique && (m_policy.old_center == "geometry" || !stored)) {
                center            = places.front().by + source.center;
                c.old_center_from = "comparison with the new mesh";
                m_findings.add("center-from-geometry", "the old position in the file was found by comparing the meshes; a move inside the file would go unnoticed, and so would a cut in the app", details);
            } else {
                m_findings.add("center-unverified", "cannot tell where the old mesh was in its file, so the part could end up in another place; give the old mesh file", details);
                // Go on for the sake of the other findings.
                center            = stored ? *stored : Vec3d(places.empty() ? source.center : Vec3d(places.front().by + source.center));
                c.old_center_from = "unknown";
            }
        }
        c.old_center = *center;

        // Whether the part as a whole was moved inside its file.
        const Vec3d expected = c.old_center - source.center;
        // The same rules as for parts that were cut and as in the app.
        indexed_triangle_set old_place = c.old_its;
        for (stl_vertex &v : old_place.vertices)
            v = (v.cast<double>() + expected).cast<float>();
        Recut::Options options           = options_of(m_policy);
        options.same_part                = true; // a part that was only stretched a little is no other part, whoever says so
        const Recut::SourceChange change = Recut::compare_source(old_place, source.its, options);
        if (const std::optional<Vec3d> &moved = change.moved) {
            // Among the vertices is a more exact value.
            const Vec3d exact = places.empty() ? *moved : Vec3d(places.front().by - expected);
            const Vec3d by    = (exact - *moved).cwiseAbs().maxCoeff() < 0.05 ? exact : *moved;
            m_findings.add("moved-in-file", m_policy.moved == "stay" ? "the part was moved inside its file, or got thicker on both sides; it stays where it is on the plate" : m_policy.moved == "follow" ? "the part was moved inside its file, or got thicker on both sides, and moves on the plate too" : "the part was moved inside its file, or got thicker on both sides",
                           with(Json{ { "by", to_json(by) }, { "share", best } }), m_policy.moved == "ask" ? "ask" : "");
            if (m_policy.moved == "ask")
                m_moved.push_back(moved_json(link_of(c), source.name, by, false, c.parts));
            if (m_policy.moved == "stay")
                c.old_center += by;
        }

        // The same shape keeps its mesh, its paint and its triangle order.
        std::vector<Vec3d> same_places{ c.old_center - source.center, box_of(source.its).center() - box_of(c.old_its).center() };
        for (const Vec3d &by : same_places)
            if (!c.same_shape && m_looks.is_at(c.key, c.old_its, source, by)) {
                c.same_shape = true;
                c.new_center = source.center + by;
            }
        c.write_mesh = !c.same_shape || m_options.rewrite_unchanged;
        if (c.write_mesh)
            c.new_center = source.center;
        c.shift = c.new_center - c.old_center;
        if (c.same_shape && !c.write_mesh && c.shift.cwiseAbs().maxCoeff() <= m_policy.mesh_tolerance)
            c.shift = Vec3d::Zero();
        c.write_center = stored && (*stored - c.new_center).cwiseAbs().maxCoeff() > m_policy.mesh_tolerance;
        if (c.same_shape)
            return;

        // A smaller change, SurfaceChanged, says something about a cut, and there is none.
        const double fit = change.fit;
        if (change.reason == Recut::Reason::LargeChange)
            m_findings.add("different-part", c.certain ? "much of the part changed" : "the new mesh does not look like a new version of the old one; name the part with --part guid:<guid> if it is one",
                           with(Json{ { "fit", fit }, { "size_before", to_json(box_of(c.old_its).size()) }, { "size_after", to_json(box_of(source.its).size()) } }),
                           c.certain && !m_policy.levels.count("different-part") ? "warn" : "");
        c.fit = fit;
        const double old_volume = std::abs(fingerprint(c.old_its).volume), new_volume = std::abs(source.volume);
        if (std::abs(new_volume - old_volume) > m_policy.volume_change * old_volume)
            m_findings.add("volume-changed", "the volume changed a lot", with(Json{ { "old", old_volume }, { "new", new_volume } }));
        if (source.open_edges > its_num_open_edges(c.old_its))
            m_findings.add("open-edges", "the new mesh is not closed", with(Json{ { "open_edges", source.open_edges } }));
        check_paint(c);
    }

    // New transforms for everything that hangs on the changed parts.
    void place_objects()
    {
        std::map<size_t, std::vector<std::pair<size_t, const MeshChange *>>> by_object;
        for (const MeshChange &c : m_changes)
            if (c.changed())
                for (const auto &[o, p] : c.parts)
                    by_object[o].emplace_back(p, &c);
        for (const DroppedConnector &d : m_cuts.dropped)
            by_object[d.object];
        for (const AddedBody &a : m_cuts.added)
            by_object[a.object];
        m_before = describe(m_project);
        m_after  = m_before;
        for (const Object &obj : m_project.objects()) {
            m_instances.emplace_back();
            for (const Instance &i : obj.instances)
                m_instances.back().push_back(i.transform);
        }

        for (const auto &[o, changes] : by_object) {
            const Object &obj = object(o);
            if (!obj.config)
                throw Error("an object has no settings: " + obj.name);
            std::map<size_t, Vec3d> part_shift; // in the frame of the object
            for (const auto &[p, c] : changes)
                part_shift[p] = obj.parts[p].transform.linear() * c->shift;
            // The loader moves the offset of a single part to the copies of the object, so put it there right away.
            // Otherwise the assembly view, which has places of its own, would lose it.
            const bool               single    = obj.parts.size() == 1;
            Vec3d                    frame     = single && !part_shift.empty() ? part_shift.begin()->second : Vec3d(Vec3d::Zero());
            std::vector<Transform3d> parts;
            std::vector<size_t>      left;
            for (size_t p = 0; p < obj.parts.size(); ++p) {
                parts.push_back(obj.parts[p].transform);
                if (!single && part_shift.count(p))
                    parts.back().translation() += part_shift[p];
                if (!is_dropped(o, p))
                    left.push_back(p);
            }
            // They lie where they do in the file, seen from their neighbour before it changed.
            std::vector<AddedPart> added;
            for (const AddedBody &a : m_cuts.added)
                if (a.object == o)
                    added.push_back({ &a, obj.parts.at(a.next_to).transform * a.relative });
            if (single && !added.empty())
                throw Error("a new body has no object to go to: " + obj.name);
            if (!single && left.size() == 1 && added.empty()) {
                frame = parts[left.front()].translation();
                parts[left.front()].translation().setZero();
            }
            std::vector<Transform3d> instances;
            for (const Instance &i : obj.instances) {
                instances.push_back(i.transform);
                instances.back().translation() += i.transform.linear() * frame;
            }

            Json   heights = Json::array();
            double old_height = 0, new_height = 0;
            for (size_t i = 0; i < instances.size(); ++i) {
                std::vector<BoundingBoxf3> &boxes = m_after.boxes[o][i];
                for (const auto &[p, c] : changes)
                    boxes[p] = box_of(c->write_mesh ? c->source->its : c->old_its, instances[i] * parts[p]);
                for (size_t p = 0; p < boxes.size(); ++p)
                    if (is_dropped(o, p))
                        boxes[p] = BoundingBoxf3();
                for (const AddedPart &a : added)
                    boxes.push_back(box_of(a.body->mesh.its, instances[i] * a.transform));
                const auto [low_before, high_before] = heights_of(obj, m_before.boxes[o][i]);
                const auto [low_after, high_after]   = heights_of(obj, boxes);
                double raise                         = 0;
                if (m_policy.bed == "keep" && std::abs(low_before) <= m_policy.bed_tolerance && std::abs(low_after - low_before) > 1e-6)
                    raise = low_before - low_after;
                instances[i].translation().z() += raise;
                for (BoundingBoxf3 &box : boxes)
                    if (box.defined)
                        box.translate(Vec3d(0, 0, raise));
                heights.push_back(raise);
                old_height = high_before - low_before;
                new_height = high_after - low_after;
            }
            for (const auto &[p, c] : changes)
                if (c->write_mesh)
                    m_after.triangles[o][p] = c->source->its.indices.size();
            for (const AddedPart &a : added)
                m_after.triangles[o].push_back(a.body->mesh.its.indices.size());
            m_added_parts.insert(m_added_parts.end(), added.begin(), added.end());

            m_instances[o] = instances;
            // Root model: places of the parts.
            for (size_t p = 0; p < parts.size(); ++p)
                if (is_dropped(o, p))
                    m_root_edits.replace(obj.parts[p].component->whole, "");
                else if (!single && parts[p].translation() != obj.parts[p].transform.translation())
                    set_attribute(m_root_edits, m_project.root_text(), *obj.parts[p].component, "transform", matrix_to_3mf(parts[p]));

            edit_config(o, changes, part_shift, frame);
            if (left.size() < parts.size())
                drop_parts(o, left);
            move_brim_ears(o, changes, frame);
            const bool height_changed = std::abs(new_height - old_height) > 1e-3;
            if (height_changed && has_position("Metadata/layer_heights_profile.txt", o))
                m_findings.add("layer-heights", "the object has variable layer heights, which the app ignores after a change of height", object_ref(obj));
            if (height_changed && has_layer_ranges(o))
                m_findings.add("layer-ranges", "the object has settings for height ranges, which stay at the old heights", object_ref(obj));

            m_raised[o] = heights;
        }
        if (m_brim_ears) {
            std::vector<std::string> lines;
            for (size_t i = 0; i < m_brim_ears->lines.size(); ++i)
                if (m_brim_ears->without_ears.count(i) == 0)
                    lines.push_back(m_brim_ears->lines[i]);
            m_zip.replace[real_name("Metadata/brim_ear_points.txt")] = boost::join(lines, "\n");
        }
        if (m_cut_information && !m_cut_information->edits.empty())
            m_zip.replace[real_name(CutInformationEntry)] = m_cut_information->edits.apply(m_cut_information->text);
    }

    // Once it is clear where everything is.
    void write_places()
    {
        for (size_t o = 0; o < m_instances.size(); ++o)
            for (size_t i = 0; i < m_instances[o].size(); ++i)
                if (const Instance &old = object(o).instances[i]; !m_instances[o][i].isApprox(old.transform, 0))
                    set_attribute(m_root_edits, m_project.root_text(), *old.item, "transform", matrix_to_3mf(m_instances[o][i]));
        for (const auto &[o, heights] : m_raised) {
            Json boxes_before = Json::array(), boxes_after = Json::array();
            for (size_t i = 0; i < m_instances[o].size(); ++i) {
                boxes_before.push_back(to_json(object_box(object(o), m_before.boxes[o][i])));
                boxes_after.push_back(to_json(object_box(object(o), m_after.boxes[o][i])));
            }
            m_objects_json.push_back(Json{ { "object_id", object(o).id }, { "name", object(o).name }, { "raised", heights }, { "world_before", boxes_before }, { "world_after", boxes_after } });
        }
    }

    // ---- New objects ----

    void load_additions()
    {
        if (m_options.additions.empty())
            return;
        m_new = load_new_objects(m_options.additions, m_options.one_object, m_findings);
        for (const NewObject &added : m_new)
            for (const NewObject::Solid &solid : added.parts) {
                const std::string &name = solid.source.name;
                const int          link = m_links.find_file(name);
                bool               used = std::any_of(m_record.files.begin(), m_record.files.end(), [&](const std::string &key) { const std::string file = CutRecord::name_of(key); return boost::algorithm::iequals(file, name) || (link >= 0 && file == m_links.id(link)); });
                for (const Object &o : m_project.objects())
                    for (const Part &part : o.parts)
                        used |= is_source_of(name, part) || boost::algorithm::iequals(m_split_parents.of(part), name) || (link >= 0 && m_links.find(part) == link);
                if (used)
                    throw Error("the project has a part from " + name + " already; copies are made in the app, and a new mesh for it goes in with --part");
            }
    }

    static BoundingBoxf flat(const BoundingBoxf3 &box, const Vec2d &origin) { return { Vec2d(box.min.head<2>() - origin), Vec2d(box.max.head<2>() - origin) }; }
    static bool         touches(const BoundingBoxf &a, const BoundingBoxf &b) { return a.min.x() < b.max.x() && b.min.x() < a.max.x() && a.min.y() < b.max.y() && b.min.y() < a.max.y(); }

    // Puts the new objects on free space, and on new plates when there is none.
    void place_additions()
    {
        if (m_new.empty())
            return;
        const int count = std::max(1, int(m_project.plates().size()));
        m_grid          = read_plate_grid(m_project.zip().read(ProjectSettingsEntry), count);
        if (!m_grid)
            throw Error("the project has no printable area");
        const PlateGrid    was = *m_grid;
        const BoundingBoxf area(was.min, Vec2d(was.min + was.size));

        std::vector<std::vector<BoundingBoxf>> occupied{ size_t(count) };
        for (size_t p = 0; p < m_project.plates().size(); ++p)
            for (const Setting &s : m_project.plates()[p].settings)
                if (s.key == "locked" && (s.value == "true" || s.value == "1"))
                    occupied[p].push_back(area);
        for (size_t o = 0; o < m_instances.size(); ++o)
            for (const std::vector<BoundingBoxf3> &boxes : m_after.boxes[o])
                for (int p = 0; p < count; ++p)
                    if (const BoundingBoxf box = flat(object_box(object(o), boxes), was.origin(p)); touches(box, area))
                        occupied[size_t(p)].push_back(box);

        std::vector<Vec3d>             sizes;
        std::vector<const NewObject *> copies;
        for (const NewObject &added : m_new) {
            sizes.insert(sizes.end(), size_t(added.copies), added.box.size());
            copies.insert(copies.end(), size_t(added.copies), &added);
        }
        m_places = place_on_plates(sizes, was, occupied, m_policy.spacing);
        for (const Place &place : m_places)
            m_grid->count = std::max(m_grid->count, place.plate + 1);
        for (size_t i = 0; i < m_places.size(); ++i)
            if (m_places[i].plate < 0) {
                m_findings.add("too-large", "the part does not fit on the plate", Json{ { "name", copies[i]->name }, { "size", to_json(sizes[i]) } });
                m_places[i] = { m_grid->count++, was.min }; // when the policy allows it
            }
        if (m_grid->count > count)
            rearrange(was, area);
        add_expected(m_after, m_new, m_places, *m_grid);
    }

    // The number of plates decides where each of them is, and what is on a plate goes with it.
    void rearrange(const PlateGrid &was, const BoundingBoxf &area)
    {
        bool moved = false;
        for (size_t o = 0; o < m_instances.size(); ++o)
            for (size_t i = 0; i < m_instances[o].size(); ++i) {
                const int                   plate = object(o).instances[i].plate;
                std::vector<BoundingBoxf3> &boxes = m_after.boxes[o][i];
                const BoundingBoxf3         box   = object_box(object(o), boxes);
                Vec2d                       by    = Vec2d::Zero();
                if (plate > 0)
                    by = m_grid->origin(plate - 1) - was.origin(plate - 1);
                else if (touches(flat(box, was.origin_of_loose()), area))
                    by = m_grid->origin_of_loose() - was.origin_of_loose();
                if (by != Vec2d::Zero()) {
                    const Vec3d shift(by.x(), by.y(), 0.);
                    m_instances[o][i].translation() += shift;
                    for (BoundingBoxf3 &b : boxes)
                        if (b.defined)
                            b.translate(shift);
                    moved = true;
                }
                if (plate > 0)
                    continue;
                const auto on_a_plate = [&](const PlateGrid &grid, const BoundingBoxf3 &at) {
                    for (int p = 0; p < grid.count; ++p)
                        if (touches(flat(at, grid.origin(p)), area))
                            return true;
                    return false;
                };
                if (on_a_plate(*m_grid, object_box(object(o), boxes)) && !on_a_plate(was, box))
                    m_findings.add("loose-object", "the object was on no plate, and now there is one below it", with_instance(o, i));
            }
        if (moved)
            m_findings.add("plates-moved", "with one more plate the app arranges the plates in another way, and the objects moved along with theirs", Json{ { "plates", m_grid->count } });
    }

    void find_ids()
    {
        if (const XmlElement *resources = m_project.root().child("resources"))
            for (const XmlElement *o : resources->all("object"))
                m_ids.id = std::max(m_ids.id, std::atoi(o->value("id").c_str()) + 1);
        for (const Object &o : m_project.objects()) {
            for (const Part &part : o.parts)
                m_ids.id = std::max(m_ids.id, part.id + 1);
            for (const Instance &i : o.instances)
                m_ids.identify = std::max(m_ids.identify, i.identify + 1);
        }
    }

    bool is_taken(const std::string &entry) const { return m_project.zip().has(entry) || m_zip.add.count(entry) > 0; }

    // New parts at the end of their objects, as the app would add them.
    void write_added_parts()
    {
        const std::string &root_text = m_project.root_text(), &config_text = m_project.config_text();
        std::map<std::string, MeshKey> meshes; // by guid
        std::map<size_t, int>          count;
        for (const AddedPart &added : m_added_parts) {
            const AddedBody  &body       = *added.body;
            const Object     &obj        = object(body.object);
            const Part       &next_to    = obj.parts.at(body.next_to);
            const XmlElement *components = obj.element ? obj.element->child("components") : nullptr;
            if (!components || obj.nested || !next_to.config)
                throw Error("cannot add a part to " + obj.name);
            auto mesh = meshes.find(body.guid);
            if (mesh == meshes.end()) {
                MeshKey key{ {}, m_ids.id++ };
                do
                    key.entry = "3D/Objects/object_" + std::to_string(m_ids.entry++) + ".model";
                while (is_taken(key.entry));
                m_zip.add[key.entry] = mesh_model(key.id, mesh_to_xml(body.mesh.its));
                m_relationships += relationship(key.entry, body.guid);
                mesh = meshes.emplace(body.guid, key).first;
            }
            const std::string id = std::to_string(mesh->second.id);
            append_to(m_root_edits, root_text, *components, "    <component p:path=\"/" + mesh->second.entry + "\" objectid=\"" + id + "\" p:UUID=\"" + new_uuid() + "\" transform=\"" + matrix_to_3mf(added.transform) + "\"/>\n");

            std::string rows = "    <part id=\"" + id + "\" subtype=\"" + xml_escape(next_to.type) + "\" uuid=\"" + xml_escape(body.guid) + "\">\n      <metadata key=\"name\" value=\"" + xml_escape(body.name) +
                               "\"/>\n      <metadata key=\"matrix\" value=\"" + matrix_to_config(added.transform) + "\"/>\n";
            for (const Setting &s : next_to.settings)
                if (s.key != "name" && s.key != "matrix" && s.key.rfind("source_", 0) != 0)
                    rows += "      <metadata key=\"" + xml_escape(s.key) + "\" value=\"" + xml_escape(s.value) + "\"/>\n";
            const std::string triangles = std::to_string(body.mesh.its.indices.size());
            append_to(m_config_edits, config_text, *obj.config, rows + "      <mesh_stat face_count=\"" + triangles + "\" edges_fixed=\"0\" degenerate_facets=\"0\" facets_removed=\"0\" facets_reversed=\"0\" backwards_edges=\"0\"/>\n    </part>\n");

            const size_t dropped  = size_t(std::count_if(m_cuts.dropped.begin(), m_cuts.dropped.end(), [&body](const DroppedConnector &d) { return d.object == body.object; }));
            const size_t position = obj.parts.size() - dropped + size_t(count[body.object]++);
            // The assembly view can have a place for each part. Without one, the part would stand apart from its neighbour there.
            if (const XmlElement *assemble = m_project.config().child("assemble"))
                for (const XmlElement *item : assemble->all("assemble_item"))
                    if (std::atoi(item->value("object_id").c_str()) == obj.id && item->attribute("volume_id") && std::atoi(item->value("volume_id").c_str()) == int(body.next_to))
                        append_to(m_config_edits, config_text, *assemble, "   <assemble_item object_id=\"" + std::to_string(obj.id) + "\" volume_id=\"" + std::to_string(position) + "\" transform=\"" +
                                                                              matrix_to_3mf(matrix_from_3mf(item->value("transform")) * body.relative) + "\"/>\n  ");
            m_new_parts.push_back(Json{ { "object_id", obj.id }, { "part", position }, { "name", body.name }, { "guid", body.guid }, { "next_to", next_to.uuid }, { "mesh_entry", mesh->second.entry },
                                        { "triangles", body.mesh.its.indices.size() }, { "center", to_json(body.mesh.center) }, { "size", to_json(box_of(body.mesh.its).size()) } });
        }
    }

    // After both kinds of new meshes.
    void write_relationships()
    {
        if (m_relationships.empty())
            return;
        if (!m_project.root().attribute("xmlns:p")) { // the meshes are in the model itself
            set_attribute(m_root_edits, m_project.root_text(), m_project.root(), "xmlns:p", "http://schemas.microsoft.com/3dmanufacturing/production/2015/06");
            const std::string required = m_project.root().value("requiredextensions");
            set_attribute(m_root_edits, m_project.root_text(), m_project.root(), "requiredextensions", required.empty() ? "p" : required + " p");
        }
        static const std::string Rels = "3D/_rels/3dmodel.model.rels";
        if (m_project.zip().has(Rels)) {
            const std::string rels = m_project.zip().read(Rels);
            TextEdits         edits;
            append_to(edits, rels, *parse_entry(Rels, rels), m_relationships);
            m_zip.replace[real_name(Rels)] = edits.apply(rels);
        } else
            m_zip.add[Rels] = RelsHead + m_relationships + "</Relationships>\n";
    }

    // Returns the plates from 1 that get something.
    std::set<int> write_additions()
    {
        const std::string &root_text = m_project.root_text(), &config_text = m_project.config_text();
        const XmlElement  *resources = m_project.root().child("resources"), *build = m_project.root().child("build");
        if (!resources || !build)
            throw Error("the model has no resources or no build section");
        const NewObjectsText text = write_new_objects(m_new, m_places, *m_grid, m_ids, [this](const std::string &entry) { return is_taken(entry); });
        for (const auto &[name, data] : text.entries)
            m_zip.add[name] = data;
        append_to(m_root_edits, root_text, *resources, text.resources);
        append_to(m_root_edits, root_text, *build, text.build);
        m_relationships += text.relationships;

        const auto plates = m_project.config().all("plate");
        if (plates.empty())
            append_to(m_config_edits, config_text, m_project.config(), text.config);
        else
            m_config_edits.insert(plates.front()->whole.begin, boost::trim_left_copy(text.config) + "  ");
        std::set<int> out;
        std::string   added;
        for (int p = 0; p < m_grid->count; ++p) {
            const auto        rows = text.instances.find(p);
            const std::string list = rows == text.instances.end() ? std::string() : rows->second;
            if (!list.empty())
                out.insert(p + 1);
            const auto plate = std::find_if(plates.begin(), plates.end(), [p](const XmlElement *e) {
                const XmlElement *id = metadata_row(*e, "plater_id");
                return id && std::atoi(id->value("value").c_str()) == p + 1;
            });
            if (plate == plates.end())
                added += new_plate(p + 1, plate_settings_of(m_project), list);
            else if (!list.empty())
                append_to(m_config_edits, config_text, **plate, boost::trim_left_copy(list) + "  ");
        }
        if (!added.empty() && !plates.empty())
            m_config_edits.insert(plates.back()->whole.end, "\n" + boost::trim_right_copy(added));
        else if (!added.empty())
            append_to(m_config_edits, config_text, m_project.config(), added);
        return out;
    }

    std::pair<double, double> heights_of(const Object &obj, const std::vector<BoundingBoxf3> &boxes) const
    {
        const BoundingBoxf3 box = object_box(obj, boxes);
        return { box.min.z(), box.max.z() };
    }

    // Also of a new part, which comes after the old ones.
    const std::string &type_of(const Object &obj, size_t part) const
    {
        if (part < obj.parts.size())
            return obj.parts[part].type;
        size_t n = part - obj.parts.size();
        for (const AddedBody &a : m_cuts.added)
            if (&object(a.object) == &obj && n-- == 0)
                return obj.parts.at(a.next_to).type;
        throw Error("a part is missing in " + obj.name);
    }

    // Of the parts that are printed.
    BoundingBoxf3 object_box(const Object &obj, const std::vector<BoundingBoxf3> &boxes) const
    {
        BoundingBoxf3 out;
        for (size_t p = 0; p < boxes.size(); ++p)
            if (type_of(obj, p) == "normal_part" && boxes[p].defined)
                out.merge(boxes[p]);
        if (!out.defined)
            for (const BoundingBoxf3 &box : boxes)
                if (box.defined)
                    out.merge(box);
        return out;
    }

    bool is_dropped(size_t o, size_t p) const
    {
        return std::any_of(m_cuts.dropped.begin(), m_cuts.dropped.end(), [&](const DroppedConnector &d) { return d.object == o && d.part == p; });
    }

    bool has_added(size_t o) const
    {
        return std::any_of(m_cuts.added.begin(), m_cuts.added.end(), [o](const AddedBody &a) { return a.object == o; });
    }

    // Takes the settings of parts out that are no longer in the object, and counts the others anew.
    void drop_parts(size_t o, const std::vector<size_t> &left)
    {
        const Object &obj = object(o);
        for (size_t p = 0; p < obj.parts.size(); ++p) {
            const XmlElement *config = obj.parts[p].config;
            if (config && is_dropped(o, p) && std::none_of(left.begin(), left.end(), [&](size_t l) { return obj.parts[l].config == config; }) && m_edited_blocks.insert(config).second)
                m_config_edits.replace(config->whole, "");
        }
        // The loader forgets the filament of a part that is alone.
        if (const Setting *own = left.size() == 1 && !has_added(o) ? obj.parts[left.front()].setting("extruder") : nullptr; own && std::atoi(own->value.c_str()) > 0)
            set_rows(m_config_edits, m_project.config_text(), *obj.config, { { "extruder", own->value } });

        if (!m_project.zip().has(CutInformationEntry))
            return;
        if (!m_cut_information) { // once, as many objects can lose parts
            m_cut_information.emplace();
            m_cut_information->text = text_of(CutInformationEntry);
            m_cut_information->root = parse_entry(CutInformationEntry, m_cut_information->text);
            for (const XmlElement *item : m_cut_information->root->all("object"))
                m_cut_information->of_object[std::atoi(item->value("id").c_str())].push_back(item);
        }
        for (const XmlElement *item : m_cut_information->of_object[int(o + 1)])
            if (const XmlElement *list = item->child("connectors"))
                for (const XmlElement *connector : list->all("connector"))
                    renumber(m_cut_information->edits, m_cut_information->text, *connector, left);
    }

    // For an element that belongs to the part at the position in its attribute volume_id.
    static void renumber(TextEdits &edits, const std::string &text, const XmlElement &element, const std::vector<size_t> &left)
    {
        const size_t old = size_t(std::atoi(element.value("volume_id").c_str()));
        const auto   now = std::find(left.begin(), left.end(), old);
        if (now == left.end())
            edits.replace(element.whole, "");
        else if (size_t(now - left.begin()) != old)
            set_attribute(edits, text, element, "volume_id", std::to_string(now - left.begin()));
    }

    // `frame`: by how much the origin of the object moved, in its own frame.
    void edit_config(size_t position, const std::vector<std::pair<size_t, const MeshChange *>> &changes, const std::map<size_t, Vec3d> &part_shift, const Vec3d &frame)
    {
        const Object      &obj    = object(position);
        const bool         single = obj.parts.size() == 1;
        std::vector<size_t> left;
        for (size_t p = 0; p < obj.parts.size(); ++p)
            if (!is_dropped(position, p))
                left.push_back(p);
        const std::string &text  = m_project.config_text();
        long               delta = 0;
        for (const auto &[p, c] : changes) {
            const Part &part = obj.parts[p];
            if (!part.config)
                throw Error("a part has no settings: " + obj.name);
            std::vector<std::pair<std::string, std::string>> rows;
            // Nothing reads this one back, but it should not contradict the rest.
            if (const Setting *matrix = part.setting("matrix"); matrix && !single) {
                Transform3d m = matrix_from_config(matrix->value);
                m.translation() += part_shift.at(p);
                rows.emplace_back("matrix", matrix_to_config(m));
            }
            // A piece has no file of its own. The app does not store where it is either, unless it does have one.
            if (c->cut) {
                if (piece_at(size_t(&obj - m_project.objects().data()), p)->guid != part.uuid && m_edited_guids.insert(part.config).second)
                    set_attribute(m_config_edits, text, *part.config, "uuid", piece_at(size_t(&obj - m_project.objects().data()), p)->guid);
            } else if (!c->same_shape || !part.setting("source_file") || part.setting("source_file")->value != c->source->name) {
                rows.emplace_back("source_file", c->source->name);
                rows.emplace_back("source_object_id", "0");
                rows.emplace_back("source_volume_id", "0");
            }
            const char *keys[] = { "source_offset_x", "source_offset_y", "source_offset_z" };
            for (int axis = 0; axis < 3 && (!c->cut || part.setting(keys[0])); ++axis)
                rows.emplace_back(keys[axis], number_text(c->new_center[axis]));
            // Two parts can share one block, when it was found by id.
            if (m_edited_blocks.insert(part.config).second)
                set_rows(m_config_edits, text, *part.config, rows);
            if (c->write_mesh) {
                delta += long(c->source->its.indices.size()) - long(c->old_its.indices.size());
                if (const XmlElement *stat = part.config->child("mesh_stat"); stat && m_edited_blocks.insert(stat).second)
                    for (const XmlAttribute &a : stat->attributes)
                        m_config_edits.replace(a.value_span, a.name == "face_count" ? std::to_string(c->source->its.indices.size()) : "0");
            }
        }
        for (size_t p = 0; p < obj.parts.size(); ++p)
            if (is_dropped(position, p))
                delta -= long(m_before.triangles[position][p]);
        for (const AddedBody &a : m_cuts.added)
            if (a.object == position)
                delta += long(a.mesh.its.indices.size());
        if (delta != 0)
            for (const XmlElement *m : obj.config->all("metadata"))
                if (const XmlAttribute *count = m->attribute("face_count"))
                    m_config_edits.replace(count->value_span, std::to_string(std::atol(count->value.c_str()) + delta));

        // The assembly view has its own places for copies and, in new versions, for parts.
        if (!m_assembled) {
            m_assembled.emplace();
            if (const XmlElement *assemble = m_project.config().child("assemble"))
                for (const XmlElement *item : assemble->all("assemble_item"))
                    (*m_assembled)[std::atoi(item->value("object_id").c_str())].push_back(item);
        }
        const auto assembled = m_assembled->find(obj.id);
        if (assembled == m_assembled->end())
            return;
        std::map<int, const MeshChange *> change_of;
        for (const auto &[p, c] : changes)
            change_of[int(p)] = c;
        std::set<int> placed_parts;
        for (const XmlElement *item : assembled->second)
            if (item->attribute("volume_id"))
                placed_parts.insert(std::atoi(item->value("volume_id").c_str()));
        for (const XmlElement *item : assembled->second) {
            Transform3d m  = matrix_from_3mf(item->value("transform"));
            Vec3d       by = Vec3d::Zero();
            if (item->attribute("volume_id")) {
                if (const auto change = change_of.find(std::atoi(item->value("volume_id").c_str())); change != change_of.end())
                    by = m.linear() * change->second->shift;
                if (left.size() < obj.parts.size())
                    renumber(m_config_edits, text, *item, left);
                if (is_dropped(position, size_t(std::atoi(item->value("volume_id").c_str()))))
                    continue;
            } else if (placed_parts.empty())
                by = m.linear() * frame;
            if (by != Vec3d::Zero()) {
                m.translation() += by;
                set_attribute(m_config_edits, text, *item, "transform", matrix_to_3mf(m));
            }
        }
    }

    std::string text_of(const std::string &entry) const { return m_project.zip().has(entry) ? m_project.zip().read(entry) : std::string(); }

    // These files say "object_id=<position from 1>|..." in each line. Each one is read once, as many objects can change.
    bool has_position(const std::string &entry, size_t position)
    {
        const auto [it, inserted] = m_positions.try_emplace(entry);
        if (inserted) {
            static const std::string Key  = "object_id=";
            const std::string        text = text_of(entry);
            for (size_t at = text.find(Key); at != std::string::npos; at = text.find(Key, at)) {
                at += Key.size();
                const size_t end = text.find_first_not_of("0123456789", at);
                if (end != std::string::npos && end > at && end - at < 10 && text[end] == '|' && text[at] != '0')
                    it->second.insert(size_t(std::atol(text.substr(at, end - at).c_str())));
            }
        }
        return it->second.count(position + 1) > 0;
    }

    bool has_layer_ranges(size_t position)
    {
        static const std::string Ranges = "Metadata/layer_config_ranges.xml";
        if (!m_layer_ranges) {
            std::set<int> found;
            if (const std::string text = text_of(Ranges); !text.empty()) {
                const auto root = parse_entry(Ranges, text);
                for (const XmlElement *o : root->all("object"))
                    found.insert(std::atoi(o->value("id").c_str()));
            }
            m_layer_ranges = std::move(found);
        }
        return m_layer_ranges->count(int(position + 1)) > 0;
    }

    // Ears stay at the same CAD point. They are in the frame of a part or, in old files, of the object.
    void move_brim_ears(size_t position, const std::vector<std::pair<size_t, const MeshChange *>> &changes, const Vec3d &frame)
    {
        static const std::string Entry = "Metadata/brim_ear_points.txt";
        if (!has_position(Entry, position))
            return;
        if (!m_brim_ears) {
            m_brim_ears.emplace();
            const std::string text = text_of(Entry);
            boost::split(m_brim_ears->lines, text, boost::is_any_of("\n"));
            m_brim_ears->columns = brim_ear_line(m_brim_ears->lines.front()).start == "brim_points_format_version=1" ? 5 : 4;
            for (size_t i = 0; i < m_brim_ears->lines.size(); ++i)
                if (const std::string &line = m_brim_ears->lines[i]; line.rfind("object_id=", 0) == 0)
                    m_brim_ears->of_object[std::string(brim_ear_line(line).start)].push_back(i);
        }
        const size_t      columns = m_brim_ears->columns;
        const std::string start   = "object_id=" + std::to_string(position + 1) + "|";
        std::vector<int>  dropped; // the number of a part in the file can be any
        for (const DroppedConnector &d : m_cuts.dropped)
            if (d.object == position)
                dropped.push_back(int(d.part));
        std::sort(dropped.begin(), dropped.end());
        dropped.erase(std::unique(dropped.begin(), dropped.end()), dropped.end());
        std::map<int, const MeshChange *> change_of;
        for (const auto &[p, c] : changes)
            change_of[int(p)] = c;
        for (const size_t number : m_brim_ears->of_object[start]) {
            std::string             &line = m_brim_ears->lines[number];
            std::vector<std::string> values;
            const std::string        row(brim_ear_line(line).values), end = line.substr(start.size() + row.size());
            boost::split(values, row, boost::is_any_of(" "));
            std::vector<std::string> kept;
            for (size_t i = 0; i + columns <= values.size(); i += columns) {
                const int volume = columns == 5 ? std::atoi(values[i + 4].c_str()) : -1;
                Vec3d     by     = Vec3d::Zero();
                const auto lower = std::lower_bound(dropped.begin(), dropped.end(), volume);
                const int  gone  = int(lower - dropped.begin());
                if (lower != dropped.end() && *lower == volume)
                    continue;
                if (gone > 0)
                    values[i + 4] = std::to_string(volume - gone);
                if (volume < 0)
                    by = frame;
                if (const auto change = change_of.find(volume); change != change_of.end())
                    by = change->second->shift;
                for (size_t axis = 0; axis < 3; ++axis)
                    if (by[int(axis)] != 0.) {
                        char number[64];
                        std::snprintf(number, sizeof(number), "%f", std::atof(values[i + axis].c_str()) - by[int(axis)]);
                        values[i + axis] = number;
                    }
                kept.insert(kept.end(), values.begin() + long(i), values.begin() + long(i + columns));
            }
            line = start + boost::join(kept, " ") + end;
            if (kept.empty()) // they were all on connectors that are gone
                m_brim_ears->without_ears.insert(number);
        }
        m_findings.add("brim-ears", "the brim ears stay at their place, which may not be at the edge of the part any more", object_ref(object(position)));
    }

    void check_plates()
    {
        const std::optional<PlateGrid> grid = read_plate_grid(m_project.zip().read(ProjectSettingsEntry), int(m_project.plates().size()));
        struct Copy
        {
            size_t        object, instance;
            BoundingBoxf3 before, after;
        };
        std::vector<Copy> copies;
        for (size_t o = 0; o < m_project.objects().size(); ++o)
            for (size_t i = 0; i < object(o).instances.size(); ++i)
                copies.push_back({ o, i, object_box(object(o), m_before.boxes[o][i]), object_box(object(o), m_after.boxes[o][i]) });
        // Objects that touch, like the two halves of a straight cut, do not overlap, whichever way their numbers are rounded.
        const auto overlap = [](const BoundingBoxf3 &a, const BoundingBoxf3 &b) {
            constexpr double Touch = 0.01; // mm
            return a.min.x() + Touch < b.max.x() && b.min.x() + Touch < a.max.x() && a.min.y() + Touch < b.max.y() && b.min.y() + Touch < a.max.y();
        };
        constexpr size_t MaxOverlaps = 100; // findings, as 10000 copies are 50 million pairs
        size_t           overlaps    = 0;
        for (size_t a = 0; a < copies.size(); ++a) {
            const Copy &copy = copies[a];
            const int   plate = object(copy.object).instances[copy.instance].plate;
            if (grid && plate > 0 && grid->contains(plate - 1, copy.before) && !grid->contains(plate - 1, copy.after))
                m_findings.add("off-plate", "the object is not completely on its plate any more", with_instance(copy.object, copy.instance));
            for (size_t b = a + 1; b < copies.size(); ++b)
                if (!overlap(copy.before, copies[b].before) && overlap(copy.after, copies[b].after) && ++overlaps <= MaxOverlaps)
                    m_findings.add("overlap", "the boxes around two objects overlap now",
                                   Json{ { "first", with_instance(copy.object, copy.instance) }, { "second", with_instance(copies[b].object, copies[b].instance) } });
        }
        if (const size_t more = overlaps > MaxOverlaps ? overlaps - MaxOverlaps : 0; more > 0)
            m_findings.add_to_last("overlap", ". " + std::to_string(more) + (more == 1 ? " more pair overlaps" : " more pairs overlap") + " now, too");
    }

    Json with_instance(size_t o, size_t instance) const
    {
        Json out        = object_ref(object(o));
        out["instance"] = instance;
        return out;
    }

    void write_entries()
    {
        // Meshes, several of them can be in one entry.
        std::map<std::string, std::pair<std::shared_ptr<const std::string>, TextEdits>> entries;
        std::set<int> plates;
        for (const MeshChange &c : m_changes) {
            if (!c.changed())
                continue;
            for (const auto &[o, p] : c.parts)
                for (const Instance &i : object(o).instances)
                    plates.insert(i.plate);
            if (!c.cut && m_policy.embed_sources && link_of(c) < 0 && !m_options.extras.auxiliaries.count(SourcesFolder.substr(12) + c.source->name))
                embed_source(c.source->name, c.source_path);
            if (!c.write_mesh)
                continue;
            Span              whole, content;
            const auto        text    = m_project.mesh_entry_text(c.key, whole, content);
            std::string       new_xml = c.cut ? c.cut->xml : c.old_mesh.paint.any() && m_policy.paint == "keep" ?
                                            mesh_to_xml_with_paint(c.source->its, c.old_mesh, read_paint(std::string_view(*text).substr(content.begin, content.size())), c.old_center - c.new_center, part_of(c).name) :
                                            mesh_to_xml(c.source->its);
            if (c.key.entry == m_project.root_entry())
                m_root_edits.replace(content, std::move(new_xml));
            else {
                auto &entry = entries[c.key.entry];
                entry.first = text;
                entry.second.replace(content, std::move(new_xml));
            }
        }
        for (const auto &[key, count] : dropped_meshes()) {
            if (count < m_project.users(key))
                continue;
            Span              whole, content;
            const auto        text = m_project.mesh_entry_text(key, whole, content);
            if (key.entry == m_project.root_entry())
                m_root_edits.replace(whole, "");
            else {
                entries[key.entry].first = text;
                entries[key.entry].second.replace(whole, "");
            }
        }
        for (const auto &[name, entry] : entries)
            m_zip.replace[real_name(name)] = entry.second.apply(*entry.first);

        for (const AddedBody &a : m_cuts.added)
            for (const Instance &i : object(a.object).instances)
                plates.insert(i.plate);
        give_guids();
        for (const auto &[config, guid] : m_new_guids)
            if (m_edited_guids.insert(config).second)
                set_attribute(m_config_edits, m_project.config_text(), *config, "uuid", guid);
        find_ids();
        write_added_parts();
        if (!m_new.empty())
            plates.merge(write_additions());
        write_relationships();
        remove_gcode(plates);
        Extras given = m_options.extras;
        update_links(given);
        Extras cut_record;
        cut_record.metadata    = m_cuts.metadata;
        cut_record.auxiliaries = m_cuts.auxiliaries;
        for (const Extras *extras : { static_cast<const Extras *>(&cut_record), static_cast<const Extras *>(&given) })
            extras->add_metadata(m_project.root_text(), m_project.root(), m_root_edits);
        cut_record.add_to(m_zip);
        m_zip.remove.insert(m_zip.remove.end(), m_cuts.removed.begin(), m_cuts.removed.end());
        for (const std::string &other : m_other_spellings)
            if (std::find(m_zip.remove.begin(), m_zip.remove.end(), other) == m_zip.remove.end())
                m_zip.remove.push_back(other);
        given.add_to(m_zip);
        if (!m_root_edits.empty())
            m_zip.replace[real_name(m_project.root_entry())] = m_root_edits.apply(m_project.root_text());
        if (!m_config_edits.empty())
            m_zip.replace[real_name(ModelSettingsEntry)] = m_config_edits.apply(m_project.config_text());
        for (const int plate : plates)
            if (m_project.zip().has("Metadata/plate_" + std::to_string(plate) + ".png"))
                m_findings.add("stale-thumbnails", "the pictures show the old part until the project is saved in the app", Json{ { "plate", plate } });
    }

    // What the project has already. Link data can have other line breaks and another order.
    void drop_same_entries()
    {
        const auto drop = [this](std::map<std::string, std::string> &entries) {
            for (auto it = entries.begin(); it != entries.end();) {
                bool same = m_project.zip().has(it->first) && real_name(it->first) == it->first;
                // Nobody may have looked at the length of the old one yet, only at that of the link data.
                if (same && it->first != LinkDataEntry)
                    same = m_project.zip().size(it->first) == it->second.size();
                if (same) {
                    const std::string before = m_project.zip().read(it->first);
                    same                     = before == it->second;
                    if (!same && it->first == LinkDataEntry) {
                        const Json a = parse_json(before), b = parse_json(it->second);
                        same = !a.is_discarded() && !b.is_discarded() && nlohmann::json(a) == nlohmann::json(b); // in any order
                    }
                }
                it = same ? entries.erase(it) : std::next(it);
            }
        };
        drop(m_zip.replace);
        drop(m_zip.add);
    }

    std::map<MeshKey, size_t> dropped_meshes() const
    {
        std::map<MeshKey, size_t> out;
        for (const DroppedConnector &d : m_cuts.dropped)
            ++out[object(d.object).parts[d.part].mesh];
        return out;
    }

    int link_of(const MeshChange &c) const
    {
        for (const auto &[o, p] : c.parts)
            if (const int link = m_links.find(object(o).parts[p]); link >= 0)
                return link;
        return -1;
    }

    // The new mesh file that this call brings the link to.
    std::string file_of(int link) const
    {
        if (link >= 0) {
            for (const MeshChange &c : m_changes)
                if (!c.cut && link_of(c) == link)
                    return c.source_path;
            for (const CutFile &file : m_cut_files)
                if (link_of_record(file.name) == link)
                    return file.path;
        }
        return {};
    }
    bool is_updated(int link) const { return !file_of(link).empty(); }

    bool is_changed_for(int link, const MeshKey &mesh) const
    {
        for (const MeshChange &c : m_changes)
            if (!c.cut && c.key == mesh && link_of(c) == link)
                return true;
        return false;
    }

    // A project from an older app has parts without a guid. One that belongs to a link whose data is written gets one here,
    // or the link would know it by its name only. The same parts as in update_links(), but no pieces of a cut.
    void give_guids()
    {
        if (!m_links.managed())
            return;
        std::set<int>     updated;
        std::set<MeshKey> meshes;
        for (const MeshChange &c : m_changes)
            if (const int link = c.cut ? -1 : link_of(c); link >= 0) {
                updated.insert(link);
                meshes.insert(c.key);
            }
        for (const CutFile &file : m_cut_files)
            if (const int link = link_of_record(file.name); link >= 0)
                updated.insert(link);
        if (updated.empty())
            return;
        for (size_t o = 0; o < m_project.objects().size(); ++o)
            for (size_t p = 0; p < object(o).parts.size(); ++p) {
                const Part &part = object(o).parts[p];
                if (part.config && part.uuid.empty() && part.type == "normal_part" && !piece_at(o, p) && !is_piece(o, p) && (meshes.count(part.mesh) || updated.count(m_links.find(part))) && !pieces_by_shape().count({ o, p }))
                    new_guid_for(part);
            }
    }

    // Brings the link data in line with what is written, for each link whose mesh file was given.
    void update_links(Extras &extras)
    {
        LinkData   links = m_links;
        const bool added = link_new_objects(m_new, links, m_options.extras, m_policy.embed_sources, m_options.extras.link_data.empty(), "patch", m_zip);
        if (!m_links.managed())
            return;
        const bool                 from_caller = !m_options.extras.link_data.empty();
        bool                       restored = false;
        std::map<int, std::string> files; // link -> mesh file
        std::set<int>              changed;
        for (const MeshChange &c : m_changes)
            if (const int link = link_of(c); link >= 0 && !c.cut) {
                files[link] = c.source_path;
                if (c.write_mesh || c.shift != Vec3d::Zero())
                    changed.insert(link);
            }
        for (const CutFile &file : m_cut_files) {
            if (const int link = link_of_record(file.name); link >= 0) {
                files[link] = file.path;
                if (!m_cuts.pieces.empty())
                    changed.insert(link);
            }
        }
        std::set<std::string> not_updated = m_left_files;
        for (const int link : m_left_links)
            not_updated.insert(m_links.id(link));
        for (const auto &[file, skipped] : m_cuts.skipped)
            not_updated.insert(file);
        for (const Named &n : m_same_names)
            if (n.is.undecided && m_called_links.count(n.is.link) && !is_updated(n.is.link))
                not_updated.insert(m_links.id(n.is.link));
        if (from_caller && !not_updated.empty()) {
            const LinkData before = links_of(m_project.zip());
            for (const std::string &file : not_updated)
                if (const int link = link_of_record(file, links); link >= 0 && (!m_left_files.count(file) || !is_updated(link))) {
                    links.restore(link, before);
                    restored = true;
                }
        }
        std::set<int>    replaced; // links whose old mesh file nothing needs any more
        std::map<std::string, int> link_of_guid; // of the pieces, with the ids that they get
        for (size_t o = 0; o < m_project.objects().size(); ++o)
            for (size_t p = 0; p < object(o).parts.size(); ++p) {
                const Part     &part  = object(o).parts[p];
                const CutPiece *piece = piece_at(o, p);
                const auto      known = m_record.file_of_guid.find(part.uuid);
                const auto      found = std::find_if(m_selected_pieces.begin(), m_selected_pieces.end(), [o = o, p = p](const SelectedPiece &s) { return s.object == o && s.part == p; });
                if (known != m_record.file_of_guid.end() || found != m_selected_pieces.end())
                    link_of_guid[piece ? piece->guid : guid_of(part)] = m_owners->link_of_piece(part.uuid, known != m_record.file_of_guid.end() ? known->second : found->file, m_links);
            }
        for (const AddedBody &added : m_cuts.added)
            if (const auto of = link_of_guid.find(piece_at(added.object, added.next_to) ? piece_at(added.object, added.next_to)->guid : guid_of(object(added.object).parts[added.next_to])); of != link_of_guid.end())
                link_of_guid[added.guid] = of->second;
        const auto       journal = m_cuts.metadata.empty() ? m_record : parse_cut_record(m_cuts.metadata.begin()->second);
        for (const auto &[link, path] : files) {
            const SourceMesh  source = load_source(path);
            std::string       entry  = m_links.source_entry(link);
            if (m_policy.embed_sources)
                m_zip.add[entry = m_links.new_source_entry(link)] = read_file(path);
            else if (changed.count(link))
                entry.clear(); // it would be the old mesh
            if (m_policy.embed_sources || changed.count(link))
                replaced.insert(link);
            links.set_applied(link, triangle_set(path), source.center, entry, "patch", !from_caller && changed.count(link) > 0);

            std::vector<LinkData::PartRef> parts;
            std::set<std::string>          guids;
            for (size_t o = 0; o < m_project.objects().size(); ++o)
                for (size_t p = 0; p < object(o).parts.size(); ++p) {
                    const Part     &part  = object(o).parts[p];
                    const CutPiece *piece = piece_at(o, p);
                    guids.insert(piece ? piece->guid : guid_of(part));
                    const bool      whole = !piece && !m_record.file_of_guid.count(part.uuid) && part.type == "normal_part";
                    // One that looks like a piece is no part of the link before somebody says so. That it has the name says nothing.
                    if (whole && (m_links.find(part) == link || is_changed_for(link, part.mesh)) && (m_links.find_bound(part.uuid) >= 0 || !pieces_by_shape().count({ o, p })))
                        parts.push_back({ guid_of(part), part.name });
                }
            for (const AddedBody &added : m_cuts.added)
                guids.insert(added.guid);
            links.bind(link, parts);
            Json pieces = Json::array();
            for (const RecordedPiece &piece : journal.pieces)
                if (guids.count(piece.guid) && link_of_guid.count(piece.guid) && link_of_guid.at(piece.guid) == link)
                    pieces.push_back(Json{ { "guid", piece.guid }, { "journal_op", piece.op }, { "output", piece.output } });
            links.bind_pieces(link, pieces);
            Json left = Json::array();
            if (const auto at = m_left_pieces.find(link); at != m_left_pieces.end())
                for (const auto &[o, p] : at->second)
                    left.push_back(Json{ { "guid", guid_of(object(o).parts[p]) }, { "name", object(o).parts[p].name } });
            links.set_left(link, left);
        }
        for (const Named &n : m_same_names)
            if (n.taken && !files.count(n.is.link))
                if (n.is.file.empty())
                    links.add_guid(n.is.link, guid_of(part_of(n))); // it was left alone with the others
                else
                    for (const RecordedPiece &piece : m_record.pieces)
                        if (piece.guid == part_of(n).uuid)
                            links.add_piece(n.is.link, Json{ { "guid", piece.guid }, { "journal_op", piece.op }, { "output", piece.output } });
        if (!files.empty() || added || restored || m_inherited || learned())
            extras.link_data = links.dump();
        remove_old_sources(links, replaced);
        if (from_caller && !links.project_id().empty())
            extras.metadata.emplace(ProjectIdName, links.project_id()); // unless it was given
    }

    // A project has one mesh file for each link, the one that the present shape was made from. Parts without a link have
    // theirs under its own name, which no link knows. So can a part that got its link later, until this one is updated.
    void remove_old_sources(const LinkData &links, const std::set<int> &replaced)
    {
        std::set<std::string> needed; // in lower case
        const auto            need = [&needed](const std::string &entry) { needed.insert(boost::algorithm::to_lower_copy(entry)); };
        for (int i = 0; i < links.count(); ++i)
            need(links.source_entry(i));
        for (const auto &added : m_zip.add)
            need(added.first);
        for (const auto &given : m_options.extras.auxiliaries)
            need("Auxiliaries/" + given.first);
        for (const RecordedPiece &piece : m_record.pieces)
            if (const int link = link_of_record(piece.file, links); link < 0 || !replaced.count(link)) // the link can have no file yet
                need(SourcesFolder + CutRecord::name_of(piece.file));
        for (const Object &o : m_project.objects())
            for (const Part &part : o.parts)
                if (const int link = links.find(part); link < 0 || !replaced.count(link)) { // see is_source_of()
                    need(SourcesFolder + part.name);
                    if (const Setting *source = part.setting("source_file"))
                        need(SourcesFolder + source->value);
                }
        for (const std::string &entry : m_project.zip().names())
            if (entry.size() > SourcesFolder.size() && boost::algorithm::istarts_with(entry, SourcesFolder) && entry.back() != '/' && !needed.count(boost::algorithm::to_lower_copy(entry)))
                m_zip.remove.push_back(entry);
    }

    // For a part without a link. The name can differ from the one in the archive in upper and lower case, and then the old
    // file must not stay beside the new one.
    void embed_source(const std::string &name, const std::string &path)
    {
        const std::string entry = real_name(SourcesFolder + name);
        m_zip.add[entry]        = read_file(path);
        for (const std::string &other : m_project.zip().names())
            if (other != entry && boost::algorithm::iequals(other, entry))
                m_other_spellings.push_back(other);
    }

    // As it is spelled in the archive.
    std::string real_name(const std::string &name) const
    {
        const int entry = m_project.zip().find(name);
        return entry < 0 ? name : m_project.zip().names()[size_t(entry)];
    }

    void remove_gcode(const std::set<int> &plates)
    {
        std::vector<std::string> removed;
        for (const int plate : plates) {
            const std::string gcode = "Metadata/plate_" + std::to_string(plate) + ".gcode";
            bool              any   = false;
            for (const std::string &entry : { gcode, gcode + ".md5" })
                if (m_project.zip().has(entry)) {
                    removed.push_back(real_name(entry));
                    any = true;
                }
            if (!any)
                continue;
            m_findings.add("stale-gcode", "the sliced result of this plate was removed", Json{ { "plate", plate } });
            for (const XmlElement *p : m_project.config().all("plate"))
                if (const XmlElement *id = metadata_row(*p, "plater_id"); id && std::atoi(id->value("value").c_str()) == plate)
                    if (const XmlElement *file = metadata_row(*p, "gcode_file"))
                        set_attribute(m_config_edits, m_project.config_text(), *file, "value", "");
        }
        static const std::string Rels = "Metadata/_rels/model_settings.config.rels";
        if (!removed.empty() && m_project.zip().has(Rels)) {
            const std::string text = m_project.zip().read(Rels);
            const auto        root = parse_entry(Rels, text);
            TextEdits         edits;
            for (const XmlElement *r : root->all("Relationship"))
                for (const std::string &entry : removed)
                    if (r->value("Target") == "/" + entry)
                        edits.replace(r->whole, "");
            if (!edits.empty())
                m_zip.replace[real_name(Rels)] = edits.apply(text);
        }
        m_zip.remove = removed;
    }

    Json parts_json() const
    {
        Json out = Json::array();
        for (const MeshChange &c : m_changes) {
            Json parts = Json::array();
            for (const auto &[o, p] : c.parts)
                parts.push_back(Json{ { "object_id", object(o).id }, { "part", p }, { "name", object(o).parts[p].name }, { "guid", object(o).parts[p].uuid } });
            out.push_back(Json{ { "mesh_file", c.source->name },
                                { "action", !c.changed() ? "unchanged" : c.cut ? "cut" : c.write_mesh ? "replace" : c.shift != Vec3d::Zero() ? "move" : "record" },
                                { "used_by", parts },
                                { "triangles_before", c.old_its.indices.size() },
                                { "triangles_after", c.write_mesh ? c.source->its.indices.size() : c.old_its.indices.size() },
                                { "old_center", to_json(c.old_center) },
                                { "old_center_from", c.old_center_from },
                                { "new_center", to_json(c.new_center) },
                                { "shift", to_json(c.shift) },
                                { "size_before", to_json(box_of(c.old_its).size()) },
                                { "size_after", to_json(box_of(c.write_mesh ? c.source->its : c.old_its).size()) },
                                { "fit", c.cut ? Json() : Json(c.fit) } });
            if (c.cut)
                out.back()["cut"] = c.cut->report;
        }
        return out;
    }

    Expected without_dropped(Expected out) const
    {
        for (size_t o = 0; o < out.triangles.size(); ++o)
            for (size_t p = out.triangles[o].size(); p-- > 0;)
                if (is_dropped(o, p)) {
                    out.triangles[o].erase(out.triangles[o].begin() + long(p));
                    for (auto &boxes : out.boxes[o])
                        boxes.erase(boxes.begin() + long(p));
                }
        return out;
    }

    Json entries_json() const
    {
        Json out{ { "replaced", Json::array() }, { "added", Json::array() }, { "removed", m_zip.remove } };
        for (const auto &[name, data] : m_zip.replace)
            out["replaced"].push_back(name);
        for (const auto &[name, data] : m_zip.add)
            out[m_project.zip().has(name) ? "replaced" : "added"].push_back(name);
        return out;
    }

    SaveTarget target() const { return { m_path, m_options.output, m_hash, m_options.backup_folder, m_policy.keep_backups, m_options.temp_folders, m_options.before_replace }; }

    void save(Json &out)
    {
        save_project(
            target(),
            [this](const std::string &finished) {
                rewrite_zip(m_project.zip(), finished, m_zip);
                if (m_after.boxes.empty())
                    m_after = describe(m_project);
                verify_with_loader(finished, without_dropped(m_after));
                if (!m_cuts.pieces.empty())
                    verify_cuts(finished, m_record, m_cut_files, m_policy);
            },
            out);
    }

    const std::string    m_path;
    const UpdateOptions &m_options;
    const Policy        &m_policy;
    const std::string    m_hash;
    const Project        m_project;
    const SplitParents   m_split_parents{ m_project };
    mutable MeshLooks    m_looks{ m_project, m_policy.mesh_tolerance };
    Findings             m_findings;
    CutRecord            m_record; // see find_owners() for its keys
    LinkData             m_links; // of the caller, or else of the project
    bool                 m_inherited = false; // see LinkData::inherit_source_entries()

    std::vector<SourceMesh>      m_sources, m_old_sources;
    std::map<std::string, const SourceMesh *> m_source_of; // by the path
    std::vector<MeshChange>      m_changes;
    struct SelectedPiece
    {
        size_t object, part;
        bool   marked; // the project says that it is a piece
        bool   asked;  // by guid, place or name, and not with all parts of the file
        std::string file; // in the record
        std::string path; // the new mesh file
        bool        certain = false; // see is_certain()
    };
    std::vector<SelectedPiece>   m_selected_pieces;
    std::set<PartAt>             m_selected; // parts in one piece that the call is about, without the others that have the same mesh
    std::vector<CutFile>         m_cut_files;
    std::map<int, std::vector<PartAt>> m_left_pieces; // link -> see note_left_pieces()
    std::set<std::string>        m_left_files; // by name in the record, see forget_left_files()
    std::map<std::pair<size_t, size_t>, std::string> m_split_pieces; // without a record, also those that nobody named -> file for the record
    std::map<std::pair<size_t, size_t>, std::string> m_split_why;
    bool                                             m_is_choice = false; // a plan for one of the answers in decision()
    std::map<std::pair<size_t, size_t>, std::string> m_split_matched; // see SplitSearch
    std::set<std::pair<size_t, size_t>>              m_split_undecided; // others of the same split were found
    std::set<std::pair<size_t, size_t>>              m_split_left;      // it was reported
    std::vector<UnrecordedPiece> m_unrecorded;
    std::set<std::string>        m_too_large; // files in the record for which that was said
    std::map<std::string, std::shared_ptr<const indexed_triangle_set>> m_old_as_exported; // by the path
    size_t                       m_old_loads = 0; // for tests
    std::vector<UnrecordedSplit> m_unrecorded_splits;
    std::set<int>                m_left_links; // see leave_links_with_shared_mesh()
    std::vector<std::string>     m_left_alone; // the same for parts without a link: their new mesh files
    mutable std::optional<PartsByShape> m_by_shape; // see pieces_by_shape()
    PartsByShape                 m_like_pieces; // of the parts that have the name of a link, see decide_same_names()
    std::set<std::string>        m_shape_files; // in the record, of parts that only look like pieces and are left, see find_pieces_by_shape()
    std::unique_ptr<LoadedProject> m_loaded; // only while parts are selected
    CutRefresh                   m_cuts;
    Expected                     m_before, m_after;
    TextEdits                    m_root_edits, m_config_edits;
    struct BrimEars
    {
        std::vector<std::string>                   lines;
        size_t                                     columns = 0;
        std::map<std::string, std::vector<size_t>> of_object; // by the start of the line
        std::set<size_t>                           without_ears; // lines that go
    };
    struct CutInformation
    {
        std::string                                    text;
        std::unique_ptr<XmlElement>                    root;
        TextEdits                                      edits;
        std::map<int, std::vector<const XmlElement *>> of_object; // by its position from 1
    };
    std::optional<CutInformation>           m_cut_information;
    std::map<std::string, std::set<size_t>> m_positions;    // by the entry, see has_position()
    std::optional<std::set<int>>            m_layer_ranges; // positions, too
    std::optional<BrimEars>                 m_brim_ears;
    std::set<const XmlElement *> m_edited_blocks, m_edited_guids;
    std::optional<std::map<int, std::vector<const XmlElement *>>> m_assembled; // the places in the assembly view, by the id of the object
    ZipChanges                   m_zip;
    std::vector<Named>           m_same_names;
    std::map<PartAt, size_t>     m_named_at; // where they are in that list
    std::vector<OfAnotherLink> m_of_other_links; // parts with the name of a mesh file of this call
    std::set<std::pair<PartAt, std::string>> m_passed_by; // the same ones, with the name of the mesh file
    std::optional<Owners>        m_owners; // see find_owners()
    std::map<std::string, std::vector<PartAt>> m_parts_of_cut; // see parts_of_cuts()
    std::set<std::string>                      m_by_name, m_elsewhere; // see ask_about_other_files()
    std::set<std::string>                      m_called_cuts;  // names in the record that the call is about, also of cuts that it skips
    std::map<int, std::string>   m_called_links;   // links that this call has a new mesh for -> its file
    std::set<int>                m_open_links;     // with a question about a name that this call puts off
    std::set<int>                m_outdated_names; // links with an answer to another question than the one there is now
    std::map<const XmlElement *, std::string> m_new_guids; // of parts without one
    std::vector<std::string>     m_other_spellings; // of files that get a new version
    Json                         m_moved = Json::array(); // what somebody has to decide
    bool                         m_refused_either_way = false;
    std::vector<std::vector<Transform3d>> m_instances; // object, copy: where it will be
    std::map<size_t, Json>       m_raised; // object -> for each copy
    Json                         m_objects_json = Json::array();
    std::vector<NewObject>       m_new;
    std::vector<Place>           m_places; // for each copy of them
    struct AddedPart
    {
        const AddedBody *body;
        Transform3d      transform; // in the object
    };
    std::vector<AddedPart>       m_added_parts;
    Json                         m_new_parts = Json::array();
    NewIds                       m_ids;
    std::string                  m_relationships; // of the root model to new meshes
    std::optional<PlateGrid>     m_grid;   // with the new plates
};

} // namespace

Json update(const std::string &path, const UpdateOptions &options) { return Updater(path, options).run(); }

} // namespace Onslicer
