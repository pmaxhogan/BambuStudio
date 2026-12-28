#ifndef ONSLICER_POLICY_HPP
#define ONSLICER_POLICY_HPP

#include "Project.hpp"

#include "libslic3r/onslicer/Json.hpp"
#include "libslic3r/onslicer/Recut.hpp"

#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace Onslicer {

using Json = nlohmann::ordered_json;

// For all text that comes from a file or the command line. Discarded when it is not JSON, too deep or too long.
inline Json parse_json(const std::string &text) { return Slic3r::Recut::parse_json<Json>(text); }

// Everything that is a matter of taste. A JSON object with the same names sets it; unknown names are errors.
struct Policy
{
    // Paint on a part whose shape changed: "drop", or "keep" = put it on the nearest surface of the new mesh.
    std::string paint = "drop";
    // A part that stood on the plate: "keep" it there, or "leave" its height to the change in the file.
    std::string bed = "keep";
    // A part that was moved as a whole inside its file. A whole part "follow"s on the plate, or it "stay"s where it is.
    // The plane of a cut "follow"s the part, or it "stay"s where it was in the file. "ask" stops with both results.
    std::string moved = "ask";
    // A part that changed so much, or a cut that is so ambiguous, that the cut may end up in the wrong place: "apply" it
    // as well as possible, "skip" the part, or "ask".
    std::string unsure = "ask";
    // What to do when the old position of a part in its file can not be proved, because there is no old mesh file
    // and the position in the project does not fit the new file: "refuse", trust the "stored" position, or take the
    // one that fits the "geometry".
    std::string old_center = "refuse";
    bool        embed_sources = true; // keep a copy of each mesh file in the project

    double mesh_tolerance = 1e-3; // mm, vertices closer than this are the same
    double bed_tolerance  = 0.01; // mm
    double confirm_share  = 0.1;  // share of the old surface that must be found again to confirm the stored position
    double split_share    = 0.25; // the same when another place fits better, because one side of the part was moved
    double vote_share     = 0.5;  // the same to find a position with nothing else to go by
    double vote_margin    = 0.1;  // and by how much it must beat the next best place
    double grown_share    = 0.02; // a part did not move but grew, when this much of its surface across the move stayed
    double min_fit        = 0.7;  // below this it is another part
    double clear_change   = 0.25; // a part that was only stretched, by up to this along each axis, did not change much
    double volume_change  = 0.5;  // relative
    double spacing        = 5;    // mm between new parts, and to the edge of the plate
    // Parts that were cut. min_fit and volume_change count for them too.
    std::string cut_new_bodies = "auto"; // bodies that the file did not have before: "keep", "drop" or "auto"
    // A body of a split that is gone while another one is new may be the same one after a large change, see `unsure`. Off: it
    // never is, so the old part stays and the new body is added.
    bool        cut_pair_bodies         = true;
    double      cut_section_overlap     = 0.8; // of the old and the new cut face
    double      cut_surface_change      = 0.2; // share of the old surface that may change without a warning
    double      cut_surface_distance    = 0.05; // mm, surface that moved more than this has changed
    double      cut_connector_clearance = 3;   // mm to the outline of the cut face

    int    keep_backups   = 5;    // 0 = all

    // Finding code -> "info", "warn" or "refuse".
    std::map<std::string, std::string> levels;

    void apply(const Json &values);
    void apply(const std::string &name, const std::string &value); // from the command line
    Json to_json() const;
};

// Warns when a project lacks print settings that a complete project has.
class Findings;
void check_settings(const std::string &project_settings, Findings &findings);

// Something the caller should know. One that is at level "refuse" stops the change, and so does "ask", which is not a
// level that a policy can set.
class Findings
{
public:
    explicit Findings(const Policy &policy) : m_policy(policy) {}
    void add(const std::string &code, const std::string &text, Json details = Json::object(), std::string level = {}); // empty = by the policy
    void add_to_last(const std::string &code, const std::string &text); // to the text of the last finding with this code
    bool refused() const { return m_refused; }
    bool asks() const { return m_asks; }
    std::string level() const; // the highest: "silent", "warn", "ask" or "refuse"
    bool refuses(const std::string &code) const; // by the policy
    const Json &json() const { return m_list; }

    static const std::map<std::string, std::string> &default_levels();
    static std::string                               level_of(const std::string &code, const Policy &policy);

private:
    const Policy &m_policy;
    Json          m_list    = Json::array();
    bool          m_refused = false, m_asks = false, m_warned = false;
};

// What a plan for a cut part can say. The codes are those of Recut with "cut-" in front.
const std::vector<Slic3r::Recut::Reason> &cut_reasons();
std::string                               cut_code(Slic3r::Recut::Reason reason);

Json        to_json(const Slic3r::Vec3d &v);
Json        to_json(const Slic3r::Transform3d &m); // 3 rows of 4
Json        to_json(const Slic3r::BoundingBoxf3 &box);
std::string dump(const Json &json); // never fails on broken text

} // namespace Onslicer

#endif
