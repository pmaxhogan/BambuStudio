#include "CutRecipe.hpp"

#include "../AABBTreeIndirect.hpp"
#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../Geometry.hpp"
#include "../TriangleMesh.hpp"
#include "../TriangleMeshSlicer.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <cmath>
#include <limits>
#include <random>
#include <set>
#include <unordered_map>

#include <Eigen/Geometry>
#include <nlohmann/json.hpp>

namespace Slic3r { namespace CutRecipe {

using Geometry::rotation_transform;
using Geometry::Transformation;
using Geometry::translation_transform;

static constexpr float  PlaneSnap  = 0.0015f; // mm, see clip()
static constexpr double PlaneNudge = 0.01;    // mm, see run_cut_checked()

// ---- Mesh measurements ---------------------------------------------------------------------

double mesh_volume(const indexed_triangle_set &its)
{
    double v = 0.;
    for (const stl_triangle_vertex_indices &f : its.indices) {
        const Vec3d a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
        v += a.dot(b.cross(c)) / 6.;
    }
    return v;
}

static double face_area(const indexed_triangle_set &its, const stl_triangle_vertex_indices &f)
{
    const Vec3d a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
    return 0.5 * (b - a).cross(c - a).norm();
}

double mesh_area(const indexed_triangle_set &its)
{
    double area = 0.;
    for (const stl_triangle_vertex_indices &f : its.indices)
        area += face_area(its, f);
    return area;
}

static BoundingBoxf3 used_bounding_box(const indexed_triangle_set &its)
{
    BoundingBoxf3 bb;
    for (const stl_triangle_vertex_indices &f : its.indices)
        for (int i = 0; i < 3; ++i)
            bb.merge(Vec3d(its.vertices[f[i]].cast<double>()));
    return bb;
}

Fingerprint fingerprint(const indexed_triangle_set &its)
{
    Fingerprint fp;
    fp.facets = its.indices.size();
    if (its.indices.empty())
        return fp;
    Vec3d first = Vec3d::Zero();
    for (const stl_triangle_vertex_indices &f : its.indices) {
        const Vec3d  a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
        const double v = a.dot(b.cross(c)) / 6.;
        fp.volume += v;
        first += v * (a + b + c) / 4.;
        for (int i = 0; i < 3; ++i)
            fp.second_moments[i] += v / 10. * (a[i] * a[i] + b[i] * b[i] + c[i] * c[i] + a[i] * b[i] + b[i] * c[i] + c[i] * a[i]);
    }
    fp.area = mesh_area(its);
    if (std::abs(fp.volume) > 1e-12)
        fp.centroid = first / fp.volume;
    const BoundingBoxf3 bb = used_bounding_box(its);
    fp.bb_min = bb.min;
    fp.bb_max = bb.max;
    return fp;
}

static bool close_rel(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance * std::max({ std::abs(a), std::abs(b), 1e-9 }); }
static bool close_abs(const Vec3d &a, const Vec3d &b, double tolerance) { return (a - b).cwiseAbs().maxCoeff() <= tolerance; }

bool same_shape(const Fingerprint &a, const Fingerprint &b)
{
    return a.facets == b.facets && close_rel(a.volume, b.volume, 1e-5) && close_rel(a.area, b.area, 1e-5) &&
           close_abs(a.bb_min, b.bb_min, 1e-3) && close_abs(a.bb_max, b.bb_max, 1e-3) && close_abs(a.centroid, b.centroid, 1e-3) &&
           close_rel(a.second_moments.x(), b.second_moments.x(), 1e-4) && close_rel(a.second_moments.y(), b.second_moments.y(), 1e-4) &&
           close_rel(a.second_moments.z(), b.second_moments.z(), 1e-4);
}

bool rigid_move(const Fingerprint &a, const Fingerprint &b)
{
    // Tessellation may differ, so the facet count is not used.
    const Vec3d shift = b.centroid - a.centroid;
    return shift.norm() > 1e-2 && close_rel(a.volume, b.volume, 1e-4) && close_rel(a.area, b.area, 1e-4) &&
           close_abs(a.bb_min + shift, b.bb_min, 1e-2) && close_abs(a.bb_max + shift, b.bb_max, 1e-2);
}

using Tree = AABBTreeIndirect::Tree<3, float>;

static Tree build_tree(const indexed_triangle_set &its)
{
    return AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(its.vertices, its.indices);
}

static double distance_to(const indexed_triangle_set &its, const Tree &tree, const Vec3d &p)
{
    size_t idx = 0;
    Vec3d  hit = Vec3d::Zero();
    return std::sqrt(std::max(0., AABBTreeIndirect::squared_distance_to_indexed_triangle_set(its.vertices, its.indices, tree, p, idx, hit)));
}

Deviation compare(const indexed_triangle_set &a, const indexed_triangle_set &b)
{
    Deviation out;
    if (a.indices.empty() || b.indices.empty()) {
        out.max_dev = out.volume_rel = a.indices.empty() == b.indices.empty() ? 0. : std::numeric_limits<double>::infinity();
        return out;
    }
    auto one_way = [](const indexed_triangle_set &from, const indexed_triangle_set &to) {
        const Tree        tree = build_tree(to);
        std::vector<char> used(from.vertices.size(), 0);
        double            dev = 0.;
        for (const stl_triangle_vertex_indices &f : from.indices) {
            Vec3d center = Vec3d::Zero();
            for (int i = 0; i < 3; ++i) {
                used[f[i]] = 1;
                center += from.vertices[f[i]].cast<double>() / 3.;
            }
            dev = std::max(dev, distance_to(to, tree, center));
        }
        for (size_t i = 0; i < used.size(); ++i)
            if (used[i])
                dev = std::max(dev, distance_to(to, tree, from.vertices[i].cast<double>()));
        return dev;
    };
    out.max_dev = std::max(one_way(a, b), one_way(b, a));
    const double va = mesh_volume(a), vb = mesh_volume(b);
    out.volume_rel  = std::abs(va - vb) / std::max({ std::abs(va), std::abs(vb), 1e-9 });
    return out;
}

// ---- Journal text --------------------------------------------------------------------------

using json = nlohmann::json;

static json to_j(const Vec3d &v) { return json::array({ v.x(), v.y(), v.z() }); }
static json to_j(const Transform3d &t)
{
    json out = json::array();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            out.push_back(t.matrix()(r, c));
    return out;
}
static Vec3d vec_from(const json &j) { return Vec3d(j.at(0).get<double>(), j.at(1).get<double>(), j.at(2).get<double>()); }
static Transform3d trafo_from(const json &j)
{
    if (j.size() != 12)
        throw std::runtime_error("cut recipe: matrix size");
    Transform3d t = Transform3d::Identity();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            t.matrix()(r, c) = j.at(size_t(r * 4 + c)).get<double>();
    return t;
}

static constexpr ModelObjectCutAttribute AllAttributes[] = {
    ModelObjectCutAttribute::KeepUpper,       ModelObjectCutAttribute::KeepLower,       ModelObjectCutAttribute::FlipUpper,
    ModelObjectCutAttribute::FlipLower,       ModelObjectCutAttribute::PlaceOnCutUpper, ModelObjectCutAttribute::PlaceOnCutLower,
    ModelObjectCutAttribute::CreateDowels,    ModelObjectCutAttribute::CutToParts,      ModelObjectCutAttribute::InvalidateCutInfo };

static bool is_rigid(const Transform3d &t)
{
    const Matrix3d m = t.linear();
    return (m * m.transpose() - Matrix3d::Identity()).cwiseAbs().maxCoeff() < 1e-6 && m.determinant() > 0.;
}

std::string to_json(const Journal &journal)
{
    json ops = json::array();
    for (const Op &op : journal.ops) {
        json attributes = json::array(), inputs = json::array(), outputs = json::array(), connectors = json::array();
        for (ModelObjectCutAttribute a : AllAttributes) {
            ModelObjectCutAttributes set = op.attributes;
            if (set.has(a))
                attributes.push_back(int(a));
        }
        for (const Input &in : op.inputs)
            inputs.push_back({ { "source", in.source }, { "op", in.op }, { "output", in.output }, { "X", to_j(in.X) } });
        for (const Output &out : op.outputs) {
            json gens = json::array();
            for (const Generation &g : out.gens)
                gens.push_back({ { "c", to_j(g.c) }, { "facets", g.fp.facets }, { "volume", g.fp.volume }, { "area", g.fp.area }, { "min", to_j(g.fp.bb_min) },
                                 { "max", to_j(g.fp.bb_max) }, { "centroid", to_j(g.fp.centroid) }, { "moments", to_j(g.fp.second_moments) } });
            outputs.push_back({ { "input", out.input }, { "upper", out.upper }, { "guid", out.guid }, { "object_name", out.object_name }, { "gens", gens } });
        }
        for (const ConnectorDef &c : op.connectors)
            connectors.push_back({ { "type", c.type }, { "style", c.style }, { "shape", c.shape }, { "pos", to_j(c.pos) }, { "radius", c.radius }, { "height", c.height },
                                   { "radius_tolerance", c.radius_tolerance }, { "height_tolerance", c.height_tolerance }, { "snap_space", c.snap_space }, { "snap_bulge", c.snap_bulge } });
        json j = { { "mode", op.mode == Mode::Groove ? "groove" : "planar" }, { "attributes", attributes }, { "I0", to_j(op.I0) }, { "C", to_j(op.C) },
                   { "inputs", inputs }, { "outputs", outputs }, { "connectors", connectors } };
        if (op.mode == Mode::Groove) {
            j["rotation"] = to_j(op.rotation_m);
            j["groove"]   = { { "depth", op.groove.depth }, { "width", op.groove.width }, { "flaps_angle", op.groove.flaps_angle }, { "angle", op.groove.angle },
                              { "depth_tolerance", op.groove.depth_tolerance }, { "width_tolerance", op.groove.width_tolerance } };
        }
        ops.push_back(std::move(j));
    }
    // These three can only occur inside JSON strings, where the \u form means the same.
    std::string out;
    for (char ch : json({ { "schema", journal.schema }, { "ops", ops } }).dump(-1, ' ', true)) {
        switch (ch) {
        case '&': out += "\\u0026"; break;
        case '<': out += "\\u003c"; break;
        case '>': out += "\\u003e"; break;
        default: out += ch;
        }
    }
    return out;
}

std::optional<Journal> from_json(const std::string &text)
{
    try {
        const json root = json::parse(text);
        Journal    journal;
        journal.schema = root.at("schema").get<int>();
        if (journal.schema < 1 || journal.schema > Journal::CurrentSchema)
            return std::nullopt;
        for (const json &j : root.at("ops")) {
            Op op;
            op.mode = j.at("mode").get<std::string>() == "groove" ? Mode::Groove : Mode::Planar;
            for (const json &a : j.at("attributes")) {
                const int bit = a.get<int>();
                for (ModelObjectCutAttribute known : AllAttributes)
                    if (int(known) == bit)
                        op.attributes = op.attributes | known;
            }
            op.I0 = trafo_from(j.at("I0"));
            op.C  = trafo_from(j.at("C"));
            if (!is_rigid(op.C))
                return std::nullopt;
            const int op_idx = int(journal.ops.size());
            for (const json &i : j.at("inputs")) {
                Input in { i.at("source").get<std::string>(), i.at("op").get<int>(), i.at("output").get<int>(), trafo_from(i.at("X")) };
                // An input may only refer to an output of an earlier op.
                if (in.op >= op_idx || (in.op >= 0 && (in.output < 0 || in.output >= int(journal.ops[in.op].outputs.size()))))
                    return std::nullopt;
                op.inputs.push_back(std::move(in));
            }
            for (const json &o : j.at("outputs")) {
                Output out;
                out.input       = o.at("input").get<int>();
                out.upper       = o.at("upper").get<bool>();
                out.guid        = o.at("guid").get<std::string>();
                out.object_name = o.at("object_name").get<std::string>();
                if (out.input < 0 || out.input >= int(op.inputs.size()) || o.at("gens").empty())
                    return std::nullopt;
                for (const json &g : o.at("gens")) {
                    Generation gen;
                    gen.c                 = vec_from(g.at("c"));
                    gen.fp.facets         = g.at("facets").get<size_t>();
                    gen.fp.volume         = g.at("volume").get<double>();
                    gen.fp.area           = g.at("area").get<double>();
                    gen.fp.bb_min         = vec_from(g.at("min"));
                    gen.fp.bb_max         = vec_from(g.at("max"));
                    gen.fp.centroid       = vec_from(g.at("centroid"));
                    gen.fp.second_moments = vec_from(g.at("moments"));
                    out.gens.push_back(gen);
                }
                op.outputs.push_back(std::move(out));
            }
            for (const json &c : j.at("connectors")) {
                ConnectorDef def;
                def.type             = c.at("type").get<int>();
                def.style            = c.at("style").get<int>();
                def.shape            = c.at("shape").get<int>();
                def.pos              = vec_from(c.at("pos"));
                def.radius           = c.at("radius").get<double>();
                def.height           = c.at("height").get<double>();
                def.radius_tolerance = c.at("radius_tolerance").get<double>();
                def.height_tolerance = c.at("height_tolerance").get<double>();
                def.snap_space       = c.at("snap_space").get<double>();
                def.snap_bulge       = c.at("snap_bulge").get<double>();
                op.connectors.push_back(def);
            }
            if (op.mode == Mode::Groove) {
                op.rotation_m               = trafo_from(j.at("rotation"));
                const json &g               = j.at("groove");
                op.groove.depth             = g.at("depth").get<float>();
                op.groove.width             = g.at("width").get<float>();
                op.groove.flaps_angle       = g.at("flaps_angle").get<float>();
                op.groove.angle             = g.at("angle").get<float>();
                op.groove.depth_tolerance   = g.at("depth_tolerance").get<float>();
                op.groove.width_tolerance   = g.at("width_tolerance").get<float>();
            }
            journal.ops.push_back(std::move(op));
        }
        return journal;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

// ---- Mechanism A: replay -------------------------------------------------------------------

static bool is_solid(const ModelVolume &v) { return v.is_model_part() && !v.cut_info.is_connector && !v.mesh().empty(); }

// `object` holds exactly one solid and one instance without offset.
static std::vector<ReplayedPiece> run_cut(const Op &op, const ModelObject &object)
{
    const ModelObjectCutAttributes both = ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower;
    Cut                            cut(&object, 0, op.C, both);
    const ModelObjectPtrs &        results = op.mode == Mode::Groove ? cut.perform_with_groove(op.groove, op.rotation_m) : cut.perform_with_plane();

    std::vector<ReplayedPiece> pieces;
    for (const ModelObject *result : results)
        for (const ModelVolume *v : result->volumes)
            if (is_solid(*v)) {
                ReplayedPiece piece;
                // An empty half is dropped from the results, so the position in the list says nothing.
                piece.upper = result->name.size() >= 2 && result->name.compare(result->name.size() - 2, 2, "_A") == 0;
                piece.mesh  = v->mesh();
                // Not taken from the volume matrix: deleting the second to last volume of an object
                // (the groove merge does) moves that matrix into the instances.
                piece.c     = v->source.mesh_offset;
                pieces.push_back(std::move(piece));
            }
    return pieces;
}

bool caps_are_sound(const indexed_triangle_set &source, double scale, const std::vector<const indexed_triangle_set *> &halves)
{
    if (its_num_open_edges(source) > 0)
        return true; // nothing to compare with
    double volume = 0.;
    for (const indexed_triangle_set *half : halves) {
        if (its_num_open_edges(*half) > 0)
            return false;
        volume += mesh_volume(*half);
    }
    // Open edges are not enough: a doubled cap can be closed and still have the wrong volume.
    return close_rel(volume, std::abs(scale) * std::abs(mesh_volume(source)), 1e-4);
}

// The upstream cut transforms the mesh itself, so its vertices cannot be snapped to the plane first.
// The only way out is to look at the result and to move the plane away from the face. That is a poor fix:
// moved to the wrong side, the cut keeps a 0.01 mm film of the feature behind the face.
static std::vector<ReplayedPiece> run_cut_checked(const Op &op, const ModelObject &object)
{
    std::vector<ReplayedPiece> first = run_cut(op, object);
    if (op.mode != Mode::Planar)
        return first;
    const ModelVolume &source = *object.volumes.front();
    const double       scale  = (op.I0 * source.get_matrix()).linear().determinant();
    auto               sound  = [&](const std::vector<ReplayedPiece> &pieces) {
        std::vector<const indexed_triangle_set *> halves;
        for (const ReplayedPiece &p : pieces)
            halves.push_back(&p.mesh.its);
        return caps_are_sound(source.mesh().its, scale, halves);
    };
    if (sound(first))
        return first;
    for (double by : { PlaneNudge, -PlaneNudge }) {
        Op moved = op;
        moved.C  = op.C * translation_transform(by * Vec3d::UnitZ());
        std::vector<ReplayedPiece> pieces = run_cut(moved, object);
        if (sound(pieces))
            return pieces;
    }
    return first;
}

static ModelObject *make_temp_object(Model &model, const Op &op)
{
    ModelObject *object = model.add_object();
    object->name        = "piece";
    object->add_instance()->set_transformation(Transformation(op.I0));
    return object;
}

std::vector<ReplayedPiece> replay_input(const Op &op, const Input &input, const indexed_triangle_set &mesh)
{
    if (mesh.indices.empty())
        return {};
    Model        model;
    ModelObject *object = make_temp_object(model, op);
    ModelVolume *volume = object->add_volume(TriangleMesh(mesh)); // centered by upstream
    volume->set_transformation(input.X * translation_transform(volume->source.mesh_offset));
    return run_cut_checked(op, *object);
}

// Same, for a piece that already is centered.
static std::vector<ReplayedPiece> replay_centered(const Op &op, const Transform3d &V, const TriangleMesh &mesh, bool checked)
{
    Model        model;
    ModelObject *object = make_temp_object(model, op);
    ModelVolume *volume = object->add_volume(mesh, false);
    volume->set_transformation(V);
    return checked ? run_cut_checked(op, *object) : run_cut(op, *object);
}

static int find_output(const Op &op, int input, bool upper)
{
    for (size_t i = 0; i < op.outputs.size(); ++i)
        if (op.outputs[i].input == input && op.outputs[i].upper == upper)
            return int(i);
    return -1;
}

Pieces replay(const Journal &journal, const Sources &sources)
{
    Pieces out;
    for (size_t op_idx = 0; op_idx < journal.ops.size(); ++op_idx) {
        const Op &op = journal.ops[op_idx];
        for (size_t in_idx = 0; in_idx < op.inputs.size(); ++in_idx) {
            const Input &              in = op.inputs[in_idx];
            std::vector<ReplayedPiece> pieces;
            if (in.op < 0) {
                if (auto it = sources.find(in.source); it != sources.end())
                    pieces = replay_input(op, in, it->second);
            } else if (auto it = out.find({ in.op, in.output }); it != out.end())
                pieces = replay_centered(op, in.X * translation_transform(it->second.c), it->second.mesh, true);
            for (ReplayedPiece &piece : pieces)
                if (int output = find_output(op, int(in_idx), piece.upper); output >= 0)
                    out[{ int(op_idx), output }] = std::move(piece);
        }
    }
    return out;
}

// ---- Recording -----------------------------------------------------------------------------

namespace {
// Points by grid cell, for "is there a vertex here".
class PointGrid
{
public:
    explicit PointGrid(const std::vector<Vec3d> &points, double cell) : m_cell(cell)
    {
        for (const Vec3d &p : points)
            m_map[key(p, 0, 0, 0)].push_back(p);
    }
    const Vec3d *find(const Vec3d &p, double limit) const
    {
        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y)
                for (int z = -1; z <= 1; ++z)
                    if (auto it = m_map.find(key(p, x, y, z)); it != m_map.end())
                        for (const Vec3d &q : it->second)
                            if ((q - p).squaredNorm() <= limit * limit)
                                return &q;
        return nullptr;
    }
private:
    std::array<int64_t, 3> key(const Vec3d &p, int x, int y, int z) const
    {
        return { int64_t(std::floor(p.x() / m_cell)) + x, int64_t(std::floor(p.y() / m_cell)) + y, int64_t(std::floor(p.z() / m_cell)) + z };
    }
    double                                              m_cell;
    std::map<std::array<int64_t, 3>, std::vector<Vec3d>> m_map;
};

std::vector<Vec3d> points_of(const indexed_triangle_set &its)
{
    std::vector<char> used(its.vertices.size(), 0);
    for (const auto &f : its.indices)
        used[f[0]] = used[f[1]] = used[f[2]] = 1;
    std::vector<Vec3d> out;
    for (size_t i = 0; i < used.size(); ++i)
        if (used[i])
            out.push_back(its.vertices[i].cast<double>());
    return out;
}

Transform3d frame_of(const Vec3d &a, const Vec3d &b, const Vec3d &c)
{
    Transform3d t = Transform3d::Identity();
    const Vec3d x = (b - a).normalized(), z = (b - a).cross(c - a).normalized();
    t.linear().col(0) = x;
    t.linear().col(1) = z.cross(x);
    t.linear().col(2) = z;
    t.translation()   = a;
    return t;
}
} // namespace

std::optional<Vec3d> shift_from_file(const indexed_triangle_set &mesh, const indexed_triangle_set &file)
{
    constexpr double   Same = 1e-4; // mm; import and project file change vertices by float noise only
    const BoundingBoxf3 a = used_bounding_box(mesh), b = used_bounding_box(file);
    if (mesh.indices.size() != file.indices.size() || !a.defined || !b.defined || (a.size() - b.size()).cwiseAbs().maxCoeff() > Same)
        return {};
    const Vec3d              shift = b.center() - a.center();
    const std::vector<Vec3d> points = points_of(mesh);
    const PointGrid          grid(points_of(file), 0.5);
    for (const Vec3d &p : points)
        if (!grid.find(p + shift, Same))
            return {};
    return shift;
}

int record(Journal &journal, const ModelObject &before, const CutCall &call, const ModelObjectPtrs &pieces, const Sources &sources)
{
    if (!is_rigid(call.C))
        return -1;
    Op op;
    op.mode       = call.groove ? Mode::Groove : Mode::Planar;
    op.attributes = call.attributes;
    op.I0         = before.instances[call.instance]->get_transformation().get_matrix_no_offset();
    op.C          = call.C;
    op.rotation_m = call.rotation_m;
    if (call.groove)
        op.groove = *call.groove;
    op.connectors = call.connectors;

    std::set<const ModelVolume *> claimed;
    size_t                        solids = 0;
    for (const ModelObject *object : pieces)
        for (const ModelVolume *v : object->volumes)
            solids += is_solid(*v);

    for (const ModelVolume *v : before.volumes) {
        if (!is_solid(*v))
            continue;
        Input       input;
        const Match match = resolve(journal, *v);
        if (match.found()) {
            input.op     = match.op;
            input.output = match.output;
            input.X      = v->get_matrix() * translation_transform(-journal.ops[match.op].outputs[match.output].gens[match.generation].c);
        } else {
            const auto file = sources.find(v->name);
            const auto shift = file == sources.end() ? std::nullopt : shift_from_file(v->mesh().its, file->second);
            if (!shift)
                return -1;
            input.source = v->name;
            input.X      = v->get_matrix() * translation_transform(-*shift);
        }
        op.inputs.push_back(input);

        for (const ReplayedPiece &piece : replay_centered(op, v->get_matrix(), v->mesh(), false)) {
            const Fingerprint fp = fingerprint(piece.mesh.its);
            for (const ModelObject *object : pieces) {
                const ModelVolume *live = nullptr;
                for (const ModelVolume *candidate : object->volumes)
                    if (is_solid(*candidate) && claimed.count(candidate) == 0 && close_abs(candidate->source.mesh_offset, piece.c, 1e-3) &&
                        same_shape(fingerprint(candidate->mesh().its), fp)) {
                        live = candidate;
                        break;
                    }
                if (live) {
                    claimed.insert(live);
                    op.outputs.push_back({ int(op.inputs.size()) - 1, piece.upper, live->ensure_part_guid(), object->name, { { piece.c, fp } } });
                    break;
                }
            }
        }
    }
    if (claimed.size() != solids || solids == 0)
        return -1;
    journal.ops.push_back(std::move(op));
    return int(journal.ops.size()) - 1;
}

// ---- Mechanism B: view of the source -------------------------------------------------------

struct PlaneStep { Transform3d matrix; bool upper; };

// The cells of one side. Mirrors the sequence of plane cuts in Cut::perform_with_groove().
static std::vector<std::vector<PlaneStep>> side_cells(const Op &op, bool upper)
{
    if (op.mode == Mode::Planar)
        return { { { op.C, upper } } };

    const Groove &g          = op.groove;
    const double  half_depth = 0.5 * double(g.depth);
    const double  side       = 0.5 * double(g.width + g.depth / std::tan(g.flaps_angle));
    const double  side_tol   = side - 0.5 * double(g.width_tolerance);
    auto shifted = [&op](const Vec3d &v) { return Transform3d(translation_transform(op.rotation_m * v) * op.C); };
    const Transform3d rot1 = rotation_transform(Vec3d(0, -g.flaps_angle, -g.angle));
    const Transform3d rot2 = rotation_transform(Vec3d(0, g.flaps_angle, g.angle));
    const Transform3d top = shifted(half_depth * Vec3d::UnitZ()), bottom = shifted(-half_depth * Vec3d::UnitZ());
    const Transform3d left = shifted(-side * Vec3d::UnitX()) * rot1, right = shifted(side * Vec3d::UnitX()) * rot2;
    if (upper)
        return { { { top, true } },
                 { { top, false }, { bottom, true }, { left, false }, { right, false }, { shifted(-(half_depth - double(g.depth_tolerance)) * Vec3d::UnitZ()), true },
                   { shifted(-side_tol * Vec3d::UnitX()) * rot1, false }, { shifted(side_tol * Vec3d::UnitX()) * rot2, false } } };
    return { { { top, false }, { bottom, false } },
             { { top, false }, { bottom, true }, { left, true } },
             { { top, false }, { bottom, true }, { left, false }, { right, true } } };
}

// Plane z = 0 of `matrix`, with x_plane = matrix^-1 * M * x_cad.
static HalfSpace to_half_space(const PlaneStep &step, const Transform3d &M)
{
    const Transform3d t = step.matrix.inverse() * M;
    const Vec3d       n = t.linear().row(2).transpose();
    const double      l = n.norm();
    return { n / l, -t.translation().z() / l, step.upper };
}

View derive_view(const Journal &journal, int op_idx, int output)
{
    const Op &   op    = journal.ops[op_idx];
    const Input &input = op.inputs[op.outputs[output].input];
    View         view;
    if (input.op < 0) {
        view.source = input.source;
        view.cells  = { Cell() };
        view.M      = op.I0 * input.X;
    } else {
        view   = derive_view(journal, input.op, input.output);
        view.M = op.I0 * input.X * view.M;
    }
    std::vector<Cell> cells;
    for (const Cell &parent : view.cells)
        for (const std::vector<PlaneStep> &steps : side_cells(op, op.outputs[output].upper)) {
            Cell cell = parent;
            for (const PlaneStep &step : steps)
                cell.push_back(to_half_space(step, view.M));
            cells.push_back(std::move(cell));
        }
    view.cells = std::move(cells);
    return view;
}

static Transform3d plane_frame(const HalfSpace &h)
{
    // Maps CAD to a frame where the plane is z = 0 and its normal is +z.
    Transform3d t = Transform3d::Identity();
    t.linear()        = Eigen::Quaterniond::FromTwoVectors(h.n, Vec3d::UnitZ()).toRotationMatrix();
    t.translation()   = Vec3d(0., 0., -h.d);
    return t;
}

indexed_triangle_set clip(const indexed_triangle_set &mesh, const Cell &cell)
{
    indexed_triangle_set current = mesh;
    for (const HalfSpace &h : cell) {
        if (current.indices.empty())
            break;
        const Transform3d frame = plane_frame(h);
        its_transform(current, frame);
        // cut_mesh() returns doubled or missing caps when a face lies next to the plane but not on it
        // (0 < |z| < about 0.001 mm). Exactly on the plane it works.
        for (stl_vertex &v : current.vertices)
            if (std::abs(v.z()) < PlaneSnap)
                v.z() = 0.f;
        indexed_triangle_set kept;
        cut_mesh(current, 0.f, h.upper ? &kept : nullptr, h.upper ? nullptr : &kept);
        its_transform(kept, frame.inverse());
        current = std::move(kept);
    }
    return current;
}

indexed_triangle_set apply_view(const View &view, const indexed_triangle_set &source)
{
    indexed_triangle_set out;
    for (const Cell &cell : view.cells)
        its_merge(out, clip(source, cell));
    its_transform(out, view.M);
    if (view.M.linear().determinant() < 0.)
        its_flip_triangles(out);
    return out;
}

// ---- Inference for pieces without a record -------------------------------------------------

std::optional<Inferred> infer_view(const indexed_triangle_set &piece, const indexed_triangle_set &source)
{
    constexpr double Near = 0.005; // mm, vertex on vertex
    if (piece.indices.empty() || source.indices.empty())
        return {};
    auto corner = [](const indexed_triangle_set &its, size_t f, int i) { return Vec3d(its.vertices[its.indices[f][i % 3]].cast<double>()); };
    // Triangles by their longest edge, rotated so that this edge comes first.
    auto longest = [&corner](const indexed_triangle_set &its, size_t f) {
        int best = 0;
        for (int i = 1; i < 3; ++i)
            if ((corner(its, f, i + 1) - corner(its, f, i)).norm() > (corner(its, f, best + 1) - corner(its, f, best)).norm() + 1e-6)
                best = i;
        return best;
    };
    struct Edge { double length; size_t face; int first; };
    std::vector<Edge> edges;
    for (size_t f = 0; f < source.indices.size(); ++f)
        for (int i = 0; i < 3; ++i) // every rotation, so that ties in length do not matter
            edges.push_back({ (corner(source, f, i + 1) - corner(source, f, i)).norm(), f, i });
    std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) { return a.length < b.length; });

    // The largest triangles give the best poses. Those with few twins on the source are tried first.
    std::vector<size_t> order(piece.indices.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return face_area(piece, piece.indices[a]) > face_area(piece, piece.indices[b]); });
    order.resize(std::min<size_t>(order.size(), 2000));
    struct Seed { size_t face; int first; std::vector<Edge> twins; };
    std::vector<Seed> seeds;
    for (size_t f : order) {
        Seed        seed { f, longest(piece, f), {} };
        const Vec3d a = corner(piece, f, seed.first), b = corner(piece, f, seed.first + 1), c = corner(piece, f, seed.first + 2);
        const double ab = (b - a).norm(), bc = (c - b).norm(), ca = (a - c).norm();
        for (auto it = std::lower_bound(edges.begin(), edges.end(), ab - 1e-3, [](const Edge &e, double l) { return e.length < l; }); it != edges.end() && it->length < ab + 1e-3; ++it) {
            const Vec3d p = corner(source, it->face, it->first), q = corner(source, it->face, it->first + 1), r = corner(source, it->face, it->first + 2);
            if (std::abs((r - q).norm() - bc) < 1e-3 && std::abs((p - r).norm() - ca) < 1e-3)
                seed.twins.push_back(*it);
        }
        if (!seed.twins.empty())
            seeds.push_back(std::move(seed));
    }
    std::stable_sort(seeds.begin(), seeds.end(), [](const Seed &a, const Seed &b) { return a.twins.size() < b.twins.size(); });

    const std::vector<Vec3d> piece_points = points_of(piece), source_points = points_of(source);
    const PointGrid          grid(source_points, 0.5);
    std::vector<Vec3d>       sample;
    for (size_t i = 0; i < piece_points.size(); i += std::max<size_t>(1, piece_points.size() / 500))
        sample.push_back(piece_points[i]);
    auto share = [&grid](const std::vector<Vec3d> &points, const Transform3d &to_cad, double limit) {
        size_t n = 0;
        for (const Vec3d &p : points)
            n += grid.find(to_cad * p, limit) != nullptr;
        return double(n) / double(points.size());
    };
    struct Pose { Transform3d to_cad; double matched; };
    std::vector<Pose> poses;
    int               tried = 0;
    for (const Seed &seed : seeds) {
        const Transform3d from = frame_of(corner(piece, seed.face, seed.first), corner(piece, seed.face, seed.first + 1), corner(piece, seed.face, seed.first + 2));
        for (const Edge &e : seed.twins) {
            if (++tried > 5000)
                break;
            const Transform3d to_cad  = frame_of(corner(source, e.face, e.first), corner(source, e.face, e.first + 1), corner(source, e.face, e.first + 2)) * from.inverse();
            const double      matched = share(sample, to_cad, 0.05);
            // Three points always fit. A deeply cut piece keeps few others, and a wrong pose fails to reproduce anyway.
            if (matched * double(sample.size()) >= 6.)
                poses.push_back({ to_cad, matched });
        }
    }
    if (poses.empty())
        return {};
    std::stable_sort(poses.begin(), poses.end(), [](const Pose &a, const Pose &b) { return a.matched > b.matched; });
    Inferred out;
    std::vector<Transform3d> distinct;
    const Vec3d              far = piece_points.front();
    for (const Pose &p : poses)
        if (p.matched > poses.front().matched - 0.01 &&
            std::none_of(distinct.begin(), distinct.end(), [&](const Transform3d &t) { return (t.linear() - p.to_cad.linear()).cwiseAbs().maxCoeff() < 1e-2 && (t * far - p.to_cad * far).norm() < 0.1; }))
            distinct.push_back(p.to_cad);
    out.poses = int(distinct.size());

    // One triangle fixes the pose only roughly at the far end of the part; all shared vertices do better.
    Transform3d to_cad = poses.front().to_cad;
    for (double limit : { 0.05, 0.02 }) {
        std::vector<std::pair<Vec3d, Vec3d>> pairs;
        for (const Vec3d &p : piece_points)
            if (const Vec3d *q = grid.find(to_cad * p, limit))
                pairs.emplace_back(p, *q);
        if (pairs.size() < 4)
            return {};
        Eigen::Matrix3Xd from(3, pairs.size()), to(3, pairs.size());
        for (size_t i = 0; i < pairs.size(); ++i) {
            from.col(i) = pairs[i].first;
            to.col(i)   = pairs[i].second;
        }
        to_cad.matrix() = Eigen::umeyama(from, to, false);
    }
    out.matched = share(piece_points, to_cad, Near);
    out.view.M  = to_cad.inverse();

    // Cut faces: triangles inside the source. Coplanar ones make one plane.
    indexed_triangle_set in_cad = piece;
    its_transform(in_cad, to_cad);
    const Tree tree = build_tree(source);
    struct Plane { Vec3d n; double d; double area; };
    std::vector<Plane> planes;
    for (size_t f = 0; f < in_cad.indices.size(); ++f) {
        const Vec3d  a = corner(in_cad, f, 0), b = corner(in_cad, f, 1), c = corner(in_cad, f, 2);
        const Vec3d  cross = (b - a).cross(c - a);
        const double area  = 0.5 * cross.norm();
        // The normal of a sliver is noise.
        if (area < 1e-3 || 2. * area / std::max({ (b - a).norm(), (c - b).norm(), (a - c).norm() }) < 0.02 || distance_to(source, tree, (a + b + c) / 3.) < 0.02)
            continue;
        const Vec3d n    = cross.normalized();
        const double d   = n.dot((a + b + c) / 3.);
        auto        same = std::find_if(planes.begin(), planes.end(), [&](const Plane &p) { return p.n.dot(n) > 0.99999 && std::abs(p.n.dot((a + b + c) / 3.) - p.d) < 0.02; });
        if (same == planes.end())
            planes.push_back({ n, d, area });
        else {
            // The largest triangle defines the plane best, so a running mean by area is used.
            const double total = same->area + area;
            same->n            = (same->n * same->area + n * area).normalized();
            same->d            = (same->d * same->area + d * area) / total;
            same->area         = total;
        }
    }
    Cell cell;
    for (const Plane &p : planes)
        if (p.area > 0.5)
            cell.push_back({ p.n, p.d, false }); // the normal points out of the piece
    out.view.cells = { cell };
    return out;
}

// ---- Putting a new mesh into a live piece --------------------------------------------------

ModelVolume *swap_volume(ModelObject &object, size_t volume_idx, const ReplayedPiece &piece, const Vec3d &c_old)
{
    ModelVolume *old_volume = object.volumes[volume_idx];
    ModelVolume *new_volume = object.add_volume(piece.mesh, false);
    new_volume->name        = old_volume->name;
    new_volume->config.assign_config(old_volume->config);
    new_volume->set_type(old_volume->type());
    new_volume->set_material_id(old_volume->material_id());
    new_volume->cut_info           = old_volume->cut_info;
    new_volume->source             = old_volume->source;
    new_volume->source.mesh_offset = piece.c;
    new_volume->set_part_guid(old_volume->part_guid());
    new_volume->set_transformation(old_volume->get_matrix() * translation_transform(piece.c - c_old));
    std::swap(object.volumes[volume_idx], object.volumes.back());
    object.delete_volume(object.volumes.size() - 1);
    return object.volumes[volume_idx];
}

Vec3d refresh_volume(ModelVolume &volume, indexed_triangle_set mesh_out, const Vec3d &c_old)
{
    // Paint is mapped by position, so the new mesh has to be in the frame of the old one first.
    its_translate(mesh_out, Vec3f((-c_old).cast<float>()));
    volume.set_mesh_keep_paint(TriangleMesh(std::move(mesh_out)));

    // Upstream leaves the rest to the caller. center_geometry_after_creation() cannot do it: it adds
    // the shift to the volume offset without applying the rotation and scale of the volume.
    const Vec3d  shift = volume.mesh().bounding_box().center();
    TriangleMesh centered(volume.mesh());
    centered.translate((-shift).cast<float>());
    volume.set_mesh(std::move(centered));
    volume.set_transformation(volume.get_matrix() * translation_transform(shift));
    volume.source.mesh_offset = c_old + shift;
    volume.calculate_convex_hull();
    volume.invalidate_convex_hull_2d();
    volume.set_new_unique_id();
    volume.get_object()->invalidate_bounding_box();
    return volume.source.mesh_offset;
}

// ---- Finding the live pieces ---------------------------------------------------------------

Match resolve(const Journal &journal, const ModelVolume &volume)
{
    if (!is_solid(volume))
        return {};
    const Fingerprint fp       = fingerprint(volume.mesh().its);
    auto              shape_of = [&fp](const Output &out) {
        // Newest first: after undo the older generation is the one that fits.
        for (int g = int(out.gens.size()) - 1; g >= 0; --g)
            if (same_shape(out.gens[g].fp, fp))
                return g;
        return -1;
    };

    std::set<std::pair<int, int>> consumed;
    for (const Op &op : journal.ops)
        for (const Input &in : op.inputs)
            if (in.op >= 0)
                consumed.insert({ in.op, in.output });

    std::vector<Match> candidates;
    for (int o = 0; o < int(journal.ops.size()); ++o)
        for (int i = 0; i < int(journal.ops[o].outputs.size()); ++i) {
            const Output &out = journal.ops[o].outputs[i];
            const int     gen = shape_of(out);
            if (!volume.part_guid().empty() && volume.part_guid() == out.guid)
                return { gen >= 0 ? Match::How::Guid : Match::How::Stale, o, i, gen };
            if (gen >= 0 && consumed.count({ o, i }) == 0)
                candidates.push_back({ Match::How::Shape, o, i, gen });
        }
    if (candidates.size() <= 1)
        return candidates.empty() ? Match() : candidates.front();

    auto unique = [&candidates](Match::How how, auto &&predicate) {
        Match found;
        for (const Match &m : candidates)
            if (predicate(m)) {
                if (found.found())
                    return Match();
                found     = m;
                found.how = how;
            }
        return found;
    };
    // A volume read from a 3mf has no shift, and a zero shift must not be mistaken for a real one.
    if (volume.source.mesh_offset != Vec3d::Zero())
        if (Match m = unique(Match::How::MeshOffset, [&](const Match &m) { return close_abs(journal.ops[m.op].outputs[m.output].gens[m.generation].c, volume.source.mesh_offset, 1e-3); }); m.found())
            return m;
    if (const ModelObject *object = volume.get_object())
        if (Match m = unique(Match::How::ObjectName, [&](const Match &m) { return journal.ops[m.op].outputs[m.output].object_name == object->name; }); m.found())
            return m;
    return { Match::How::Ambiguous, -1, -1, -1 };
}

// ---- Confidence ----------------------------------------------------------------------------

static constexpr double SectionOffset = 0.02; // mm from the plane

double surface_agreement(const indexed_triangle_set &a, const indexed_triangle_set &b, double limit, const Cell &skip)
{
    if (a.indices.empty() || b.indices.empty())
        return 0.;
    std::vector<double> prefix;
    prefix.reserve(a.indices.size());
    double total = 0.;
    for (const stl_triangle_vertex_indices &f : a.indices) {
        const Vec3d center = (a.vertices[f[0]] + a.vertices[f[1]] + a.vertices[f[2]]).cast<double>() / 3.;
        bool        on_cut = false;
        for (const HalfSpace &h : skip) {
            double dev = std::abs(h.n.dot(center) - h.d);
            for (int i = 0; i < 3; ++i)
                dev = std::max(dev, std::abs(h.n.dot(a.vertices[f[i]].cast<double>()) - h.d));
            on_cut |= dev < 2e-3;
        }
        total += on_cut ? 0. : face_area(a, f);
        prefix.push_back(total);
    }
    if (total <= 0.)
        return 0.;
    const Tree       tree = build_tree(b);
    constexpr size_t N    = 4000;
    std::mt19937     rng(1);
    std::uniform_real_distribution<double> uniform(0., 1.);
    size_t hits = 0;
    for (size_t i = 0; i < N; ++i) {
        const double at   = (double(i) + uniform(rng)) / double(N) * total;
        const size_t face = std::min(size_t(std::upper_bound(prefix.begin(), prefix.end(), at) - prefix.begin()), prefix.size() - 1);
        double       u = uniform(rng), v = uniform(rng);
        if (u + v > 1.) { u = 1. - u; v = 1. - v; }
        const Vec3d p0 = a.vertices[a.indices[face][0]].cast<double>(), p1 = a.vertices[a.indices[face][1]].cast<double>(), p2 = a.vertices[a.indices[face][2]].cast<double>();
        hits += distance_to(b, tree, p0 + u * (p1 - p0) + v * (p2 - p0)) <= limit;
    }
    return double(hits) / double(N);
}

Cell faces_in_out(const View &view)
{
    Cell              out;
    const Transform3d inv = view.M.inverse();
    for (const Cell &cell : view.cells)
        for (const HalfSpace &h : cell) {
            // n.x_cad = d with x_cad = inv * x_out
            const Vec3d  n = (h.n.transpose() * inv.linear()).transpose();
            const double d = h.d - h.n.dot(inv.translation()), l = n.norm();
            out.push_back({ n / l, d / l, h.upper });
        }
    return out;
}

static ExPolygons section(const indexed_triangle_set &piece, const Transform3d &C, double z)
{
    MeshSlicingParamsEx params;
    params.trafo = C.inverse();
    return slice_mesh_ex(piece, { float(z) }, params).front();
}

static double unscaled_area(const ExPolygons &p) { return area(p) * SCALING_FACTOR * SCALING_FACTOR; }

PieceSignals piece_signals(const indexed_triangle_set &old_piece, const indexed_triangle_set &new_piece, const Op &op, bool upper, const Cell &faces)
{
    PieceSignals s;
    s.empty = new_piece.indices.empty();
    for (const stl_triangle_vertex_indices &f : old_piece.indices)
        s.sampled_area += face_area(old_piece, f);
    if (s.empty)
        return s;
    s.agreement           = surface_agreement(old_piece, new_piece, 0.05, faces);
    const double volume   = mesh_volume(old_piece);
    s.volume_change       = std::abs(mesh_volume(new_piece) - volume) / std::max(std::abs(volume), 1e-9);
    const double     z    = upper ? SectionOffset : -SectionOffset;
    const ExPolygons so   = section(old_piece, op.C, z), sn = section(new_piece, op.C, z);
    s.section_old         = unscaled_area(so);
    s.section_new         = unscaled_area(sn);
    const double joined   = unscaled_area(union_ex(so, sn));
    s.section_iou         = joined > 1e-6 ? unscaled_area(intersection_ex(so, sn)) / joined : 1.;
    auto holes            = [](const ExPolygons &p) { int n = 0; for (const ExPolygon &e : p) n += int(e.holes.size()); return n; };
    s.contours_old        = int(so.size());
    s.contours_new        = int(sn.size());
    s.holes_old           = holes(so);
    s.holes_new           = holes(sn);
    s.shells_old          = int(its_number_of_patches(old_piece));
    s.shells_new          = int(its_number_of_patches(new_piece));
    s.open_edges_old      = its_num_open_edges(old_piece);
    s.open_edges_new      = its_num_open_edges(new_piece);
    for (const ConnectorDef &c : op.connectors) {
        s.connectors_old.push_back(check_connector(c, op, upper, old_piece));
        s.connectors_new.push_back(check_connector(c, op, upper, new_piece));
    }
    return s;
}

// Distance from the edge of a disk to the outline of the island its center lies in. Negative: it sticks out.
static double disk_clearance(const ExPolygons &section, const Vec2d &center, double radius)
{
    const Point p(scaled(center.x()), scaled(center.y()));
    double      nearest = std::numeric_limits<double>::infinity();
    bool        inside  = false;
    for (const ExPolygon &e : section) {
        const bool here = e.contains(p);
        double     d    = std::numeric_limits<double>::infinity();
        for (const Line &l : e.lines())
            d = std::min(d, unscaled(l.distance_to(p)));
        if (here && !inside)
            nearest = d;
        else if (here == inside)
            nearest = std::min(nearest, d);
        inside |= here;
    }
    return (inside ? nearest : -nearest) - radius;
}

ConnectorCheck check_connector(const ConnectorDef &c, const Op &op, bool upper, const indexed_triangle_set &piece_out)
{
    const Vec3d          in_plane = op.C.inverse() * c.pos;
    const Vec2d          center   = in_plane.head<2>();
    auto                 at       = [&](double depth) { return disk_clearance(section(piece_out, op.C, upper ? depth : -depth), center, c.radius); };
    const double         on_plane = at(SectionOffset);
    ConnectorCheck       check { on_plane, on_plane };
    // A plug stands on the lower piece and reaches into the upper one only; a dowel into both.
    if (upper || c.type == int(CutConnectorType::Dowel)) {
        const double tip = c.height + c.height_tolerance;
        for (double share : { 0.25, 0.5, 0.75, 1. })
            check.along_depth = std::min(check.along_depth, at(share * tip));
    }
    return check;
}

std::optional<Vec3d> frame_shift(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source)
{
    constexpr double Cell = 0.02; // mm
    if (old_source.indices.empty() || new_source.indices.empty())
        return {};
    // Old vertices, drawn by the area around them: a finely tessellated hole must not outvote the rest of the part.
    std::vector<double> prefix;
    double              total = 0.;
    for (const stl_triangle_vertex_indices &f : old_source.indices)
        prefix.push_back(total += face_area(old_source, f));
    std::mt19937                           rng(1);
    std::uniform_real_distribution<double> uniform(0., 1.);
    std::set<int>                          drawn;
    for (int i = 0; i < 400; ++i) {
        const size_t face = std::min(size_t(std::upper_bound(prefix.begin(), prefix.end(), (i + uniform(rng)) / 400. * total) - prefix.begin()), prefix.size() - 1);
        drawn.insert(old_source.indices[face][i % 3]);
    }
    // Every pair of old and new vertex votes for its displacement. The true one gets a vote from each vertex that
    // was not edited; the others are spread out.
    struct Hash { size_t operator()(const std::array<int, 3> &k) const { return size_t(k[0]) * 73856093u ^ size_t(k[1]) * 19349663u ^ size_t(k[2]) * 83492791u; } };
    std::unordered_map<std::array<int, 3>, int, Hash> votes;
    const std::vector<Vec3d>                          now = points_of(new_source);
    for (int v : drawn)
        for (const Vec3d &q : now) {
            const Vec3d d = (q - old_source.vertices[v].cast<double>()) / Cell;
            ++votes[{ int(std::lround(d.x())), int(std::lround(d.y())), int(std::lround(d.z())) }];
        }
    std::vector<std::pair<int, std::array<int, 3>>> ranked;
    for (const auto &[key, n] : votes)
        ranked.emplace_back(n, key);
    const size_t top = std::min<size_t>(ranked.size(), 12);
    std::partial_sort(ranked.begin(), ranked.begin() + top, ranked.end(), std::greater<>());

    auto agreement = [&](const Vec3d &by) {
        indexed_triangle_set at = old_source;
        for (stl_vertex &v : at.vertices)
            v += by.cast<float>();
        return surface_agreement(at, new_source, 0.05);
    };
    const double stayed = agreement(Vec3d::Zero());
    double       best   = 0.;
    Vec3d        shift  = Vec3d::Zero();
    for (size_t i = 0; i < top; ++i) {
        const Vec3d by = Vec3d(ranked[i].second[0], ranked[i].second[1], ranked[i].second[2]) * Cell;
        if (by.norm() < 2.5 * Cell)
            continue;
        if (const double a = agreement(by); a > best) {
            best  = a;
            shift = by;
        }
    }
    return best > 0.6 && best > stayed + 0.05 ? std::optional<Vec3d>(shift) : std::nullopt;
}

double source_fit(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source)
{
    const Fingerprint fp    = fingerprint(old_source);
    const double      limit = 0.02 * (fp.bb_max - fp.bb_min).norm();
    return std::min(surface_agreement(old_source, new_source, limit), surface_agreement(new_source, old_source, limit));
}

Assessment assess(double fit, bool moved, const std::vector<PieceSignals> &pieces, const Limits &limits)
{
    Assessment a;
    auto       raise = [&a](Level level, const char *reason) {
        a.level = std::max(a.level, level);
        if (std::find(a.reasons.begin(), a.reasons.end(), reason) == a.reasons.end())
            a.reasons.emplace_back(reason);
    };
    if (moved)
        raise(Level::Warn, "same shape at another position");
    else if (fit < limits.source_fit)
        raise(Level::Refuse, "another part, frame or unit");
    for (const PieceSignals &p : pieces) {
        if (p.empty) {
            raise(Level::Refuse, "a piece is empty");
            continue;
        }
        if (p.contours_old != p.contours_new || p.holes_old != p.holes_new)
            raise(Level::Warn, "outline or hole count of the cut face changed");
        if (p.shells_old != p.shells_new)
            raise(Level::Warn, "shell count changed");
        if (p.section_iou < limits.section_iou)
            raise(Level::Warn, "cut face changed");
        if (p.volume_change > limits.volume_change)
            raise(Level::Warn, "volume changed");
        if (p.open_edges_new > 0 && p.open_edges_old == 0)
            raise(Level::Warn, "piece is not closed");
        for (size_t i = 0; i < p.connectors_new.size(); ++i) {
            const double was = p.connectors_old[i].along_depth, is = p.connectors_new[i].along_depth;
            if (is < 0. && was >= 0.)
                raise(Level::Warn, "connector sticks out");
            else if (is < limits.connector_clearance && is < was - 0.05)
                raise(Level::Warn, "connector close to the edge");
        }
    }
    return a;
}

}} // namespace Slic3r::CutRecipe
