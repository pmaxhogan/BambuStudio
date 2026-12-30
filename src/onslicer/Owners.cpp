#include "Owners.hpp"

#include "Splits.hpp"

#include "libslic3r/onslicer/RecutDetail.hpp" // is_piece_name()
#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp" // file_name_of()
#include "libslic3r/onslicer/RecutStore.hpp"

#include <boost/algorithm/string/predicate.hpp>

#include <algorithm>

namespace Onslicer {

using namespace Slic3r;

// A piece of a cut, or a body that was split off, that the record does not have.
static bool is_without_record(const Object &object, const Part &part, const std::string &file, const SplitParents &parents)
{
    const auto is_numbered = [&file](const std::string &name) { // as "Split" names the bodies
        const size_t at = file.size() + 1;
        return !file.empty() && name.size() > at && name[at - 1] == '_' && boost::algorithm::istarts_with(name, file) && name.find_first_not_of("0123456789", at) == std::string::npos;
    };
    return object.is_cut() || is_named_as_piece(object, part) || Recut::is_piece_name(object.name, file) || is_numbered(object.name) || !parents.of(part).empty();
}
// What is the link's own is listed here. A verdict that nobody has thought of is none of it: then somebody has to say whose the part is.
Ownership ownership_of(const Recut::LinkPart &p)
{
    using Recut::Verdict;
    if (p.known)
        return Ownership::Own;
    switch (p.verdict) {
    case Verdict::Written:
    case Verdict::UpToDate:
    case Verdict::Waits: return Ownership::Own;
    case Verdict::Asked:
        // Questions that come after the one about the name.
        for (const char *code : { "moved", "unsure", Recut::RecordOtherFile, Recut::CutReadingUndecided, Recut::BodyUndecided })
            if (p.code == code)
                return Ownership::Own;
        return Ownership::Asked;
    case Verdict::Refused: return Ownership::Asked; // before anybody has asked
    case Verdict::Left:
    case Verdict::None: break;
    }
    return Ownership::Other;
}
// The tool takes an old mesh file for what has no record, and can drop paint. The last two have findings of their own, for each part.
static bool can_go_on(const Recut::LinkPlan &plan)
{
    const std::string &code = plan.result.code;
    if (code == Recut::to_string(Recut::Reason::TooLarge)) // the kept mesh was not taken apart, so nobody has looked whose the parts are
        return false;
    for (const char *other : { Recut::CutNotRecorded, Recut::SplitNotRecorded, Recut::SplitEqualBodies, Recut::PaintTooDeep, Recut::RecordShared, "converted-unit" })
        if (code == other)
            return true;
    // What the link knows is refused, or not, by the plan of the tool.
    return std::all_of(plan.parts.begin(), plan.parts.end(), [](const Recut::LinkPart &p) { return p.known || p.verdict != Recut::Verdict::Refused; });
}
// Its own name or that of its source file, also with something after it: "a.stl_1", "a.stl~2", "a.stl.3mf".
static bool has_name_of(const ModelVolume &volume, const std::string &file)
{
    const std::string &source = volume.source.input_file; // can be a full path, also one of another system
    return !file.empty() && (boost::algorithm::istarts_with(volume.name, file) || boost::algorithm::istarts_with(source.substr(source.find_last_of("/\\") + 1), file));
}
static std::string finding_code(const std::string &code) { return Findings::default_levels().count("cut-" + code) ? "cut-" + code : code; }
static bool is_converted(const ModelVolume &volume) { return volume.source.is_converted_from_inches || volume.source.is_converted_from_meters; }

Owners::Owners(const std::string &path, const Project &project, CutRecord &record, LinkData &links, const std::map<int, const SourceMesh *> &new_meshes, const std::map<int, std::string> &old_files, const Recut::Options &options, bool asks)
{
    std::map<int, std::set<int>> own, asked; // by the solid
    std::set<int>                elsewhere;
    std::set<std::string>        changed; // copies that are no pieces any more
    std::map<int, SameName>      about;   // by the link
    if (asks && links.count() > 0) {
        m_loaded = load_checked(path, project);
        Recut::Recipe recipe;
        if (Recut::load_recipe(m_loaded->model, recipe) == Recut::LoadStatus::Unreadable)
            recipe = {};
        const SplitParents         parents(project);
        std::vector<ModelVolume *> splits;
        const std::string          text = links.dump();
        // Without a new mesh the plan only says whose the parts are.
        std::vector<Recut::LinkUpdate>            updates;
        std::map<std::string, const SourceMesh *> meshes; // by the path
        for (int link = 0; link < links.count(); ++link) {
            const auto mesh = new_meshes.find(link);
            updates.push_back({ links.id(link), mesh == new_meshes.end() ? std::string() : links.id(link) + "/" + mesh->second->name, {}, {} });
            if (const auto old = old_files.find(link); old != old_files.end())
                updates.back().old_file = old->second;
            if (mesh != new_meshes.end())
                meshes.emplace(updates.back().file, mesh->second);
        }
        const auto read = [&meshes](const std::string &file) {
            const auto mesh = meshes.find(file);
            if (mesh == meshes.end())
                return std::optional<indexed_triangle_set>();
            std::optional<indexed_triangle_set> as_exported = mesh->second->its;
            for (stl_vertex &v : as_exported->vertices)
                v = (v.cast<double>() + mesh->second->center).cast<float>();
            return as_exported;
        };
        const std::string auxiliaries = m_loaded->model.get_auxiliary_file_temp_path();
        // As the app does before each update. A split that the mesh of the link proves is no question then. Only this look at the project knows it.
        if (!meshes.empty()) {
            const std::vector<ModelVolume *> marked = Recut::record_link_splits(m_loaded->model, recipe, text, updates, auxiliaries, options);
            splits.assign(marked.begin(), marked.end());
        }
        // Whose a part is does not depend on the answers to other questions, but a refusal can. The others are asked later, by the tool.
        const Recut::WhenMoved moved = options.moved_part == Recut::MovedPart::FollowPart ? Recut::WhenMoved::Follow : options.moved_part == Recut::MovedPart::KeepPlane ? Recut::WhenMoved::Stay : Recut::WhenMoved::Ask;
        const auto plan_with = [&](Recut::WhenMoved when) { return Recut::plan_links(m_loaded->model, recipe, text, updates, { when, Recut::WhenUnsure::Apply }, read, auxiliaries, options); };
        std::vector<Recut::LinkPlan> plans = plan_with(moved);
        const auto is_refused = [](const Recut::LinkPlan &plan) { return plan.result.status == Recut::LinkStatus::Refused && !can_go_on(plan); };
        // While nobody has said whether the cut moves along, one of the two answers can still do. Then that plan counts.
        if (moved == Recut::WhenMoved::Ask && std::any_of(plans.begin(), plans.end(), is_refused))
            for (const Recut::WhenMoved answer : { Recut::WhenMoved::Stay, Recut::WhenMoved::Follow }) {
                std::vector<Recut::LinkPlan> with = plan_with(answer);
                for (size_t i = 0; i < plans.size(); ++i)
                    if (is_refused(plans[i]) && !is_refused(with[i]))
                        plans[i] = std::move(with[i]);
            }
        const auto is_own = [](const Recut::LinkPart &p) { return ownership_of(p) == Ownership::Own; };
        std::set<const Part *> owned, doubted;
        for (const Recut::LinkPlan &plan : plans)
            for (const Recut::LinkPart &p : plan.parts)
                if (p.solid < 0 && ownership_of(p) != Ownership::Other)
                    (is_own(p) ? owned : doubted).insert(&project.objects().at(p.at.object).parts.at(p.at.volume));
        for (const Recut::LinkPlan &plan : plans) {
            elsewhere.insert(plan.adopted.begin(), plan.adopted.end());
            const int  link     = links.find_key(plan.update.link);
            if (new_meshes.count(link)) {
                if (plan.result.status == Recut::LinkStatus::Failed)
                    throw Error(plan.result.message);
                if (is_refused(plan))
                    m_refused[link] = { finding_code(plan.result.code), plan.result.message };
            }
            const bool bound    = std::any_of(plan.parts.begin(), plan.parts.end(), [](const Recut::LinkPart &p) { return p.known; });
            const bool compared = project.zip().has(links.source_entry(link)) || std::any_of(plan.parts.begin(), plan.parts.end(), [](const Recut::LinkPart &p) { return p.known && p.solid < 0; });
            for (const Recut::LinkPart &p : plan.parts) {
                const bool is_asked = ownership_of(p) == Ownership::Asked;
                // Somebody can have said No to it, too. When only its object has the name, it has a name of its own.
                if (p.verdict == Recut::Verdict::Left && (p.code == Recut::SameName || p.code == Recut::NotThis) && (p.solid >= 0 || has_name_of(*m_loaded->model.objects[p.at.object]->volumes[p.at.volume], links.mesh_file(link))))
                    m_only_name[{ p.at.object, p.at.volume }] = link;
                if (p.solid >= 0 && record.key_of_solid.count(p.solid)) {
                    if (is_asked)
                        about[link] = { 0, 0, link, true, compared, bound, false, {} };
                    if (is_own(p) || is_asked)
                        (is_asked ? asked : own)[p.solid].insert(link);
                    continue;
                }
                const Object &object = project.objects().at(p.at.object);
                const Part   &part   = object.parts.at(p.at.volume);
                // A piece or a body without a record needs its old mesh file, and that proves whose it is.
                const bool needs_old_file = is_without_record(object, part, links.mesh_file(link), parents);
                if (const bool converted = is_converted(*m_loaded->model.objects[p.at.object]->volumes[p.at.volume]); p.verdict == Recut::Verdict::Refused && (converted || (needs_old_file && parents.of(part).empty())))
                    m_refusals[{ p.at.object, p.at.volume }] = converted ? "converted-unit" : p.code;
                if (is_own(p)) {
                    links.assign(part, link);
                    if (!p.known && p.verdict == Recut::Verdict::UpToDate && links.lists_a_part(link))
                        m_same_names.push_back({ p.at.object, p.at.volume, link, false, compared, bound, true, {} });
                    continue;
                }
                if (owned.count(&part) || (!is_asked && doubted.count(&part))) // of another link, or a question about that one
                    continue;
                if (p.code == Recut::ChangedCopy)
                    changed.insert(part.uuid);
                // Those are looked at by the tool: with an old mesh file, or as parts that only look like pieces. All others are not the link's.
                if (!is_asked && p.code != Recut::SplitNotRecorded && p.code != Recut::SameShape)
                    links.leave_out(part);
                if ((!is_asked && p.code != Recut::SameName) || (p.verdict == Recut::Verdict::Refused && (needs_old_file || m_refusals.count({ p.at.object, p.at.volume }))))
                    continue;
                links.leave_out(part);
                m_same_names.push_back({ p.at.object, p.at.volume, link, is_asked, compared, bound, false, {} });
            }
        }
        // What another link has, or asks about, is said by that one.
        for (const Recut::LinkPlan &plan : plans)
            for (const Recut::LinkPart &p : plan.parts)
                if (ownership_of(p) != Ownership::Other)
                    m_only_name.erase({ p.at.object, p.at.volume });
        for (ModelVolume *volume : splits) // the ones that got an id
            volume->set_part_guid({});
    }
    record.pieces.erase(std::remove_if(record.pieces.begin(), record.pieces.end(), [&changed](const RecordedPiece &piece) { return changed.count(piece.guid) > 0; }), record.pieces.end());
    std::map<int, std::pair<std::set<int>, std::set<int>>> groups;
    for (const auto &[solid, file] : record.key_of_solid)
        groups[solid] = { own[solid], asked[solid] };
    record.split_names(groups);
    for (const auto &[solid, file] : record.key_of_solid) {
        m_own[file].insert(own[solid].begin(), own[solid].end());
        m_asked[file].insert(asked[solid].begin(), asked[solid].end());
        if (elsewhere.count(solid) && !own[solid].empty())
            m_elsewhere.insert(file);
    }
    for (size_t o = 0; o < project.objects().size(); ++o)
        for (size_t p = 0; p < project.objects()[o].parts.size(); ++p)
            if (const auto recorded = record.file_of_guid.find(project.objects()[o].parts[p].uuid); recorded != record.file_of_guid.end() && m_files.insert(recorded->second).second)
                for (const int link : asked_by(recorded->second)) {
                    m_same_names.push_back(about.at(link));
                    m_same_names.back().object = o;
                    m_same_names.back().part   = p;
                    m_same_names.back().file   = recorded->second;
                }
    std::sort(m_same_names.begin(), m_same_names.end(), [](const SameName &a, const SameName &b) { return std::tie(a.object, a.part, a.link) < std::tie(b.object, b.part, b.link); });
}

int Owners::link_of(const std::string &file, const LinkData &names) const
{
    const std::set<int> &links = links_of(file);
    if (!links.empty())
        return links.size() == 1 ? *links.begin() : -1;
    const int link = names.find_key(file);
    return link >= 0 && has_pieces(file) && names.id(link) != file ? -1 : link;
}

int Owners::claimed_by(const std::string &file, const LinkData &names) const
{
    if (!links_of(file).empty())
        return *links_of(file).begin();
    return link_of(file, names);
}

int Owners::link_of_piece(const std::string &guid, const std::string &file, const LinkData &links) const
{
    const int bound = links.find_bound(guid);
    if (bound >= 0)
        return bound;
    const int link = link_of(file, links);
    return links.is_not_this(link, guid) ? -1 : link;
}

} // namespace Onslicer
