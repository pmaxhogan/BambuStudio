#include "Policy.hpp"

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
        else if (name == "keep_backups")
            keep_backups = int(number(name, value));
        else if (name == "levels") {
            if (!value.is_object())
                throw Error("policy levels must be an object");
            for (const auto &[code, level] : value.items()) {
                if (!Findings::default_levels().count(code))
                    throw Error("there is no finding " + code);
                levels[code] = one_of("levels." + code, level, { "info", "warn", "refuse" });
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
    static const std::map<std::string, std::string> levels{
        { "project-open", "refuse" },         // a running Bambu Studio has the project open
        { "cut-part", "refuse" },             // the object was cut; its pieces need the cut to be made again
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
    return levels;
}

void Findings::add(const std::string &code, const std::string &text, Json details)
{
    const auto        set   = m_policy.levels.find(code);
    const std::string level = set != m_policy.levels.end() ? set->second : default_levels().at(code);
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
