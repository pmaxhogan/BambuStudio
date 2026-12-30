#include "Policy.hpp"

using namespace Slic3r;

namespace Onslicer {

static std::string one_of(const std::string &name, const Json &value, const std::vector<std::string> &allowed)
{
    if (value.is_string())
        for (const std::string &a : allowed)
            if (a == value.get<std::string>())
                return a;
    std::string list;
    for (const std::string &a : allowed)
        list += (list.empty() ? "" : ", ") + a;
    throw Error("policy " + name + " must be one of: " + list);
}

static double number(const std::string &name, const Json &value)
{
    if (!value.is_number() || value.get<double>() < 0.)
        throw Error("policy " + name + " must be a number that is not negative");
    return value.get<double>();
}

void Policy::apply(const Json &values)
{
    if (!values.is_object())
        throw Error("the policy must be a JSON object");
    for (const auto &[name, value] : values.items()) {
        if (name == "paint")
            paint = one_of(name, value, { "drop", "keep" });
        else if (name == "bed")
            bed = one_of(name, value, { "keep", "leave" });
        else if (name == "moved")
            moved = one_of(name, value, { "ask", "follow", "stay" });
        else if (name == "unsure")
            unsure = one_of(name, value, { "ask", "apply", "skip" });
        else if (name == "old_center")
            old_center = one_of(name, value, { "refuse", "stored", "geometry" });
        else if (name == "embed_sources") {
            if (!value.is_boolean())
                throw Error("policy embed_sources must be true or false");
            embed_sources = value.get<bool>();
        } else if (name == "mesh_tolerance")
            mesh_tolerance = number(name, value);
        else if (name == "bed_tolerance")
            bed_tolerance = number(name, value);
        else if (name == "confirm_share")
            confirm_share = number(name, value);
        else if (name == "split_share")
            split_share = number(name, value);
        else if (name == "vote_share")
            vote_share = number(name, value);
        else if (name == "vote_margin")
            vote_margin = number(name, value);
        else if (name == "grown_share")
            grown_share = number(name, value);
        else if (name == "min_fit")
            min_fit = number(name, value);
        else if (name == "clear_change")
            clear_change = number(name, value);
        else if (name == "volume_change")
            volume_change = number(name, value);
        else if (name == "spacing")
            spacing = number(name, value);
        else if (name == "cut_new_bodies")
            cut_new_bodies = one_of(name, value, { "auto", "keep", "drop" });
        else if (name == "cut_pair_bodies") {
            if (!value.is_boolean())
                throw Error("policy cut_pair_bodies must be true or false");
            cut_pair_bodies = value.get<bool>();
        } else if (name == "cut_section_overlap")
            cut_section_overlap = number(name, value);
        else if (name == "cut_surface_change")
            cut_surface_change = number(name, value);
        else if (name == "cut_surface_distance")
            cut_surface_distance = number(name, value);
        else if (name == "cut_connector_clearance")
            cut_connector_clearance = number(name, value);
        else if (name == "keep_backups")
            keep_backups = int(number(name, value));
        else if (name == "levels") {
            if (!value.is_object())
                throw Error("policy levels must be an object");
            for (const auto &[code, level] : value.items()) {
                if (!Findings::default_levels().count(code))
                    throw Error("there is no finding " + code);
                levels[code] = one_of("levels." + code, level, { "info", "warn", "refuse" });
                if (code == "project-open" && levels[code] != "refuse")
                    throw Error("an open project is never changed, project-open has to stay at refuse");
                for (const Recut::Reason reason : cut_reasons())
                    if (cut_code(reason) == code && !Recut::can_override(reason) && levels[code] != "refuse")
                        throw Error("there is no way to go on after " + code + ", it has to stay at refuse");
            }
        } else
            throw Error("there is no policy " + name);
    }
}

void Policy::apply(const std::string &name, const std::string &value)
{
    // Numbers and booleans as they are, everything else is text.
    Json parsed = parse_json(value);
    if (parsed.is_discarded() || parsed.is_structured())
        parsed = value;
    if (name.rfind("levels.", 0) == 0)
        apply(Json{ { "levels", { { name.substr(7), parsed } } } });
    else
        apply(Json{ { name, parsed } });
}

Json Policy::to_json() const
{
    Json out{ { "paint", paint },
              { "bed", bed },
              { "moved", moved },
              { "unsure", unsure },
              { "old_center", old_center },
              { "embed_sources", embed_sources },
              { "mesh_tolerance", mesh_tolerance },
              { "bed_tolerance", bed_tolerance },
              { "confirm_share", confirm_share },
              { "split_share", split_share },
              { "vote_share", vote_share },
              { "vote_margin", vote_margin },
              { "grown_share", grown_share },
              { "min_fit", min_fit },
              { "clear_change", clear_change },
              { "volume_change", volume_change },
              { "spacing", spacing },
              { "cut_new_bodies", cut_new_bodies },
              { "cut_pair_bodies", cut_pair_bodies },
              { "cut_section_overlap", cut_section_overlap },
              { "cut_surface_change", cut_surface_change },
              { "cut_surface_distance", cut_surface_distance },
              { "cut_connector_clearance", cut_connector_clearance },
              { "keep_backups", keep_backups },
              { "levels", Json::object() } };
    for (const auto &[code, level] : Findings::default_levels()) {
        const auto set      = levels.find(code);
        out["levels"][code] = set == levels.end() ? level : set->second;
    }
    return out;
}

const std::map<std::string, std::string> &Findings::default_levels()
{
    static const std::map<std::string, std::string> levels = [] {
        std::map<std::string, std::string> out{
            { "project-open", "refuse" },         // a running Bambu Studio has the project open
            { "cut-part", "refuse" },             // a piece of a cut whose cut is not known
            { "cut-record-unreadable", "refuse" },
            { "cut-skipped", "warn" },            // the answer was not to touch this part
            { "connectors-unchecked", "warn" },   // of a cut that was read off the pieces
            { "split-part", "refuse" },           // a body of a mesh that was split, which would become the whole mesh
            { "converted-unit", "refuse" },       // the app has made the part larger or smaller than its mesh file
            { "cut-record-other-file", "warn" },  // its pieces were cut from a file with another name; somebody has decided
            { "same-name-not-linked", "warn" },   // it is named and stays as it is
            { "same-name-other-shape", "warn" },  // the same, when nobody has said whether it is the linked part
            { "split-part-left", "warn" },        // the same, but it was not asked for and stays as it is
            { "split-by-place", "info" },         // several bodies are equal, and the place of the part tells which one it is
            { "split-by-number", "warn" },        // several bodies are equal, and only the number in the name of the part tells which one it is
            { "nested-part", "refuse" },          // components of components
            { "old-mesh-differs", "refuse" },     // the old mesh file is not the mesh in the project
            { "center-unverified", "refuse" },    // see Policy::old_center
            { "center-from-geometry", "warn" },   // the old position was found by comparing the meshes
            { "different-part", "refuse" },       // another part, a turned export or another unit; warn when the part is named by guid
            { "moved-in-file", "info" },          // see Policy::moved; somebody has decided
            { "volume-changed", "warn" },         // by more than Policy::volume_change
            { "paint-dropped", "warn" },
            { "paint-moved", "warn" },            // paint was put on the nearest surface, which is not exact
            { "face-properties-dropped", "info" },
            { "open-edges", "warn" },             // the new mesh has more holes than the old one
            { "shared-mesh", "info" },            // copies of the part change with it
            { "layer-heights", "warn" },          // variable layer heights are ignored after a change of height
            { "layer-ranges", "warn" },           // height ranges stay at the old heights
            { "brim-ears", "warn" },              // ears stay at their place, which may be off the new part
            { "settings-incomplete", "warn" },    // see check_settings()
            { "off-plate", "warn" },              // a part left the plate
            { "overlap", "warn" },                // boxes of two objects overlap that did not before
            { "plates-moved", "info" },
            { "loose-object", "warn" },           // was on no plate, and a new plate is there now
            { "too-large", "refuse" },            // a new part does not fit on any plate
            { "stale-gcode", "info" },            // sliced results were removed
            { "stale-thumbnails", "info" },       // pictures show the old part until the next save
        };
        for (const Recut::Reason reason : cut_reasons()) {
            const Recut::Level level = Recut::default_level(reason);
            out[cut_code(reason)]    = level == Recut::Level::Refuse ? "refuse" : level == Recut::Level::Warn ? "warn" : "info";
        }
        out[cut_code(Recut::Reason::PartMoved)] = "info"; // like moved-in-file
        // See Policy::unsure; somebody has decided.
        for (const Recut::Reason reason : { Recut::Reason::LargeChange, Recut::Reason::InferredAmbiguous, Recut::Reason::BodyReplaced, Recut::Reason::OlderPlace, Recut::Reason::FoundByShape })
            out[cut_code(reason)] = "warn";
        return out;
    }();
    return levels;
}

const std::vector<Recut::Reason> &cut_reasons()
{
    using R = Recut::Reason;
    static const std::vector<R> reasons{ R::ContourCut,      R::SelfCheckFailed, R::AnchorNotSupported, R::AnchorUndecided, R::InferredCut,     R::InferredAmbiguous, R::ReadingChosen, R::StockCutBroken,  R::AnotherPart, R::LargeChange, R::SurfaceChanged,
                                         R::PartMoved,       R::PartGrew,        R::NewBodies,       R::BodyMissing,        R::BodyNotFound,    R::SourceNotClosed, R::OldSourceMissing, R::PieceEdited,      R::PieceAmbiguous,  R::PieceMissing,   R::PartIdsLost,
                                         R::PieceEmpty,      R::PieceNotClosed,  R::SectionOutline,     R::SectionChanged,  R::ShellCount,      R::VolumeChanged,     R::ConnectorSticksOut, R::ConnectorNearEdge,
                                         R::InferredSplit,   R::BodyGone,        R::BodyDivided,     R::BodiesMerged,       R::BodyAmbiguous,   R::BodyMoved,       R::BodyAdded,         R::BodyLeftOut,
                                         R::BodyReplaced,    R::OlderPlace,       R::TooLarge,          R::FoundByShape };
    return reasons;
}

std::string cut_code(Recut::Reason reason) { return std::string("cut-") + Recut::to_string(reason); }

std::string Findings::level_of(const std::string &code, const Policy &policy)
{
    const auto set = policy.levels.find(code);
    return set != policy.levels.end() ? set->second : default_levels().at(code);
}

void check_settings(const std::string &project_settings, Findings &findings)
{
    const Json settings = parse_json(project_settings);
    Json       missing  = Json::array();
    for (const char *key : { "printer_settings_id", "print_settings_id", "filament_settings_id", "filament_diameter", "nozzle_diameter", "printable_height" }) {
        const auto value = settings.is_object() ? settings.find(key) : settings.end();
        if (!settings.is_object() || value == settings.end() || value->is_null() || (value->is_array() && value->empty()))
            missing.push_back(key);
    }
    if (!missing.empty())
        findings.add("settings-incomplete", "the project lacks print settings that a complete project has", Json{ { "missing", missing } });
}

bool Findings::refuses(const std::string &code) const { return level_of(code, m_policy) == "refuse"; }

std::string Findings::level() const { return m_refused ? "refuse" : m_asks ? "ask" : m_warned ? "warn" : "silent"; }

void Findings::add(const std::string &code, const std::string &text, Json details, std::string level)
{
    if (level.empty())
        level = level_of(code, m_policy);
    Json entry{ { "code", code }, { "level", level }, { "text", text } };
    entry.update(details);
    m_refused |= level == "refuse";
    m_asks |= level == "ask";
    m_warned |= level == "warn";
    m_list.push_back(std::move(entry));
}

void Findings::add_to_last(const std::string &code, const std::string &text)
{
    for (auto last = m_list.rbegin(); last != m_list.rend(); ++last)
        if ((*last)["code"] == code) {
            (*last)["text"] = (*last)["text"].get<std::string>() + text;
            return;
        }
}

Json to_json(const Slic3r::Vec3d &v) { return Json::array({ v.x(), v.y(), v.z() }); }

Json to_json(const Slic3r::Transform3d &m)
{
    Json out = Json::array();
    for (int r = 0; r < 3; ++r)
        out.push_back(Json::array({ m(r, 0), m(r, 1), m(r, 2), m(r, 3) }));
    return out;
}

Json to_json(const Slic3r::BoundingBoxf3 &box) { return Json{ { "min", to_json(box.min) }, { "max", to_json(box.max) } }; }

std::string dump(const Json &json) { return json.dump(2, ' ', false, Json::error_handler_t::replace); }

} // namespace Onslicer
