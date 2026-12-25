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
            moved = one_of(name, value, { "follow", "stay" });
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
        else if (name == "min_fit")
            min_fit = number(name, value);
        else if (name == "volume_change")
            volume_change = number(name, value);
        else if (name == "spacing")
            spacing = number(name, value);
        else if (name == "cut_plane")
            cut_plane = one_of(name, value, { "keep", "follow" });
        else if (name == "cut_connectors")
            cut_connectors = one_of(name, value, { "keep", "refuse" });
        else if (name == "cut_new_bodies")
            cut_new_bodies = one_of(name, value, { "auto", "keep", "drop" });
        else if (name == "cut_section_overlap")
            cut_section_overlap = number(name, value);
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
    Json parsed = Json::parse(value, nullptr, false);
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
              { "old_center", old_center },
              { "embed_sources", embed_sources },
              { "mesh_tolerance", mesh_tolerance },
              { "bed_tolerance", bed_tolerance },
              { "confirm_share", confirm_share },
              { "split_share", split_share },
              { "vote_share", vote_share },
              { "vote_margin", vote_margin },
              { "min_fit", min_fit },
              { "volume_change", volume_change },
              { "spacing", spacing },
              { "cut_plane", cut_plane },
              { "cut_connectors", cut_connectors },
              { "cut_new_bodies", cut_new_bodies },
              { "cut_section_overlap", cut_section_overlap },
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
            { "nested-part", "refuse" },          // components of components
            { "old-mesh-differs", "refuse" },     // the old mesh file is not the mesh in the project
            { "center-unverified", "refuse" },    // see Policy::old_center
            { "center-from-geometry", "warn" },   // the old position was found by comparing the meshes
            { "different-part", "refuse" },       // another part, a turned export or another unit
            { "moved-in-file", "warn" },          // see Policy::moved
            { "volume-changed", "warn" },         // by more than Policy::volume_change
            { "paint-dropped", "warn" },
            { "paint-moved", "warn" },            // paint was put on the nearest surface, which is not exact
            { "face-properties-dropped", "info" },
            { "open-edges", "warn" },             // the new mesh has more holes than the old one
            { "shared-mesh", "info" },            // copies of the part change with it
            { "layer-heights", "warn" },          // variable layer heights are ignored after a change of height
            { "layer-ranges", "warn" },           // height ranges stay at the old heights
            { "brim-ears", "warn" },              // ears stay at their place, which may be off the new part
            { "off-plate", "warn" },              // a part left the plate
            { "overlap", "warn" },                // boxes of two objects overlap that did not before
            { "too-large", "refuse" },            // a new part does not fit on any plate
            { "stale-gcode", "info" },            // sliced results were removed
            { "stale-thumbnails", "info" },       // pictures show the old part until the next save
        };
        for (const Recut::Reason reason : cut_reasons()) {
            const Recut::Level level = Recut::default_level(reason);
            out[cut_code(reason)]    = level == Recut::Level::Refuse ? "refuse" : level == Recut::Level::Warn ? "warn" : "info";
        }
        return out;
    }();
    return levels;
}

const std::vector<Recut::Reason> &cut_reasons()
{
    using R = Recut::Reason;
    static const std::vector<R> reasons{ R::ContourCut,      R::SelfCheckFailed, R::AnchorNotSupported, R::AnchorUndecided, R::InferredCut,     R::InferredAmbiguous, R::StockCutBroken,  R::AnotherPart,
                                         R::PartMoved,       R::NewBodies,       R::BodyMissing,        R::SourceNotClosed, R::OldSourceMissing, R::PieceEdited,      R::PieceAmbiguous,  R::PieceMissing,
                                         R::PieceEmpty,      R::PieceNotClosed,  R::SectionOutline,     R::SectionChanged,  R::ShellCount,      R::VolumeChanged,     R::ConnectorSticksOut, R::ConnectorNearEdge,
                                         R::ConnectorRelocate };
    return reasons;
}

std::string cut_code(Recut::Reason reason) { return std::string("cut-") + Recut::to_string(reason); }

std::string cut_text(Recut::Reason reason)
{
    using R = Recut::Reason;
    switch (reason) {
    case R::ContourCut: return "a cut by contour with parts moved to the other side can not be repeated";
    case R::SelfCheckFailed: return "the record of the cut did not reproduce the pieces when it was made";
    case R::AnchorNotSupported: return "this kind of anchor for the cut plane is not supported";
    case R::AnchorUndecided: return "the cut plane stayed at its place in the file; somebody should confirm that";
    case R::InferredCut: return "the cut was not recorded but read off the piece";
    case R::InferredAmbiguous: return "the piece fits its old mesh in several poses";
    case R::StockCutBroken: return "the old piece had open edges or a wrong volume from the cut in the app; this repairs it";
    case R::AnotherPart: return "the new mesh does not look like a new version of the one that was cut";
    case R::PartMoved: return "the part was moved inside its file";
    case R::NewBodies: return "the file has bodies that it did not have before";
    case R::BodyMissing: return "a body that was cut is not in the file any more";
    case R::SourceNotClosed: return "the new mesh is not closed";
    case R::OldSourceMissing: return "the project lost the mesh that was cut; the pieces are compared instead";
    case R::PieceEdited: return "a piece was edited after the cut";
    case R::PieceAmbiguous: return "several recorded pieces look like this one";
    case R::PieceMissing: return "a recorded piece is not in the project any more";
    case R::PieceEmpty: return "nothing of the new mesh is left on this side of the cut";
    case R::PieceNotClosed: return "the new piece is not closed";
    case R::SectionOutline: return "the cut face has another number of outlines or holes";
    case R::SectionChanged: return "the cut face covers another area";
    case R::ShellCount: return "the piece has another number of separate bodies";
    case R::VolumeChanged: return "the volume of the piece changed a lot";
    case R::ConnectorSticksOut: return "a connector sticks out of the new piece";
    case R::ConnectorNearEdge: return "a connector is close to the edge of the cut face";
    case R::ConnectorRelocate: return "moving connectors is not supported";
    default: return Recut::to_string(reason);
    }
}

void Findings::add(const std::string &code, const std::string &text, Json details, std::string level)
{
    if (level.empty()) {
        const auto set = m_policy.levels.find(code);
        level          = set != m_policy.levels.end() ? set->second : default_levels().at(code);
    }
    Json              entry{ { "code", code }, { "level", level }, { "text", text } };
    entry.update(details);
    m_refused |= level == "refuse";
    m_list.push_back(std::move(entry));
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
