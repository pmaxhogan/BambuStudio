#ifndef slic3r_test_recut_utils_hpp_
#define slic3r_test_recut_utils_hpp_

#include <catch2/catch.hpp>

#include "libslic3r/onslicer/Json.hpp"
#include "libslic3r/onslicer/Copies.hpp"
#include "libslic3r/onslicer/RecutDetail.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/MeshBoolean.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>

namespace RecutTest {

// A name for a new folder
inline boost::filesystem::path test_folder()
{
    // Removed at the end of the program: some models write to their folder until then.
    struct Root
    {
        boost::filesystem::path path { boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("onslicer-tests-%%%%%%%%") };
        Root() { boost::filesystem::create_directories(path); }
        ~Root() { boost::system::error_code ec; boost::filesystem::remove_all(path, ec); }
    };
    static Root root;
    return root.path / boost::filesystem::unique_path("%%%%%%%%");
}

// RECUT_MANY_SEEDS=20: twenty times as many random cases.
inline int many_seeds() { const char *n = std::getenv("RECUT_MANY_SEEDS"); return n ? std::max(1, std::atoi(n)) : 1; }

using namespace Slic3r;
using Attr  = ModelObjectCutAttribute;
using Attrs = ModelObjectCutAttributes;

// ---- Random numbers. Own mapping, so that a seed gives the same case with every standard library.
struct Rng
{
    std::mt19937_64 engine;
    // vec() draws z first. The first run on Windows did that, with a compiler that works out arguments from right to
    // left, and so found cases that the other order does not have.
    bool backwards { false };
    explicit Rng(uint64_t seed, bool backwards = false) : engine(seed), backwards(backwards) {}
    double uniform(double lo, double hi) { return lo + (hi - lo) * double(engine() >> 11) / 9007199254740992.; }
    int    index(int n) { return int(engine() % uint64_t(n)); }
    bool   chance(double p) { return uniform(0., 1.) < p; }
    // Never draw twice in the arguments of one call, or on both sides of an operator: compilers differ in the order.
    Vec3d vec(const Vec3d &lo, const Vec3d &hi) { return draw(lo, hi, backwards); }
    Vec3d scales(double lo, double hi) { return draw(Vec3d::Constant(lo), Vec3d::Constant(hi), false); }
    Vec3d draw(const Vec3d &lo, const Vec3d &hi, bool from_z)
    {
        Vec3d out;
        for (int k = 0; k < 3; ++k) {
            const int i = from_z ? 2 - k : k;
            out[i]      = lo[i] < hi[i] ? uniform(lo[i], hi[i]) : lo[i];
        }
        return out;
    }
    Transform3d rotation()
    {
        const Vec3d axis = vec(-Vec3d::Ones(), Vec3d::Ones()) + Vec3d(1e-3, 0., 0.);
        Transform3d t = Transform3d::Identity();
        t.linear() = Eigen::AngleAxisd(uniform(-PI, PI), axis.normalized()).toRotationMatrix();
        return t;
    }
};

// ---- Meshes in the CAD frame. All are made in code.
inline indexed_triangle_set moved(indexed_triangle_set its, const Vec3d &by)
{
    for (stl_vertex &v : its.vertices)
        v = (v.cast<double>() + by).cast<float>();
    return its;
}
inline indexed_triangle_set box(const Vec3d &min, const Vec3d &max)
{
    const Vec3d s = max - min;
    return moved(its_make_cube(s.x(), s.y(), s.z()), min);
}
inline indexed_triangle_set operator+(indexed_triangle_set a, const indexed_triangle_set &b) { MeshBoolean::cgal::plus(a, b); return a; }
inline indexed_triangle_set operator-(indexed_triangle_set a, const indexed_triangle_set &b) { MeshBoolean::cgal::minus(a, b); return a; }

// Several bodies in one mesh, as they are, touching or not.
inline indexed_triangle_set together(indexed_triangle_set a, const indexed_triangle_set &b) { its_merge(a, b); its_merge_vertices(a); return a; }

// 60 x 40 x 30 bracket with a leg, a boss and a through hole. Not symmetric in any axis.
inline indexed_triangle_set bracket()
{
    indexed_triangle_set part = box({ 10., 5., 0. }, { 70., 45., 12. }) + box({ 10., 5., 6. }, { 22., 45., 30. });
    part = part + moved(its_make_cylinder(5., 10., PI / 24.), Vec3d(50., 30., 8.));
    return part - moved(its_make_cylinder(3., 40., PI / 18.), Vec3d(35., 18., -5.));
}

inline indexed_triangle_set make_shape(int kind)
{
    switch (kind % 5) {
    case 0: return box({ 0., 0., 0. }, { 40., 30., 20. });
    case 1: return moved(its_make_cylinder(14., 35., PI / 30.), Vec3d(-20., 8., 3.));
    case 2: return moved(its_make_sphere(17., PI / 20.), Vec3d(5., 100., 40.));
    case 3: return bracket();
    default: return box({ -30., -20., 5. }, { 30., 20., 35. }) - box({ -10., -30., 15. }, { 10., 30., 50. });
    }
}

// ---- Matrices
inline Transform3d plane_at(const Vec3d &point, const Transform3d &rotation) { return Geometry::translation_transform(point) * rotation; }
inline Transform3d rotation_to(const Vec3d &normal)
{
    Transform3d t = Transform3d::Identity();
    t.linear() = Eigen::Quaterniond::FromTwoVectors(Vec3d::UnitZ(), normal).toRotationMatrix();
    return t;
}
inline Transform3d scaling(const Vec3d &s)
{
    Transform3d t = Transform3d::Identity();
    t.linear() = s.asDiagonal();
    return t;
}
inline Transform3d without_offset(Transform3d t) { t.translation().setZero(); return t; }

using Recut::is_solid;

inline std::vector<Vec3d> mapped_vertices(const indexed_triangle_set &its, const Transform3d &t)
{
    std::vector<char> used(its.vertices.size(), 0);
    for (const auto &f : its.indices)
        used[f[0]] = used[f[1]] = used[f[2]] = 1;
    std::vector<Vec3d> out;
    for (size_t i = 0; i < used.size(); ++i)
        if (used[i])
            out.emplace_back(t * its.vertices[i].cast<double>());
    return out;
}

// Nearest vertex lookup over a sorted x coordinate.
struct PointSet
{
    std::vector<Vec3d> points;
    explicit PointSet(std::vector<Vec3d> p) : points(std::move(p))
    {
        std::sort(points.begin(), points.end(), [](const Vec3d &a, const Vec3d &b) { return a.x() < b.x(); });
    }
    double distance(const Vec3d &p) const
    {
        double best = std::numeric_limits<double>::infinity();
        auto   mid  = std::lower_bound(points.begin(), points.end(), p.x(), [](const Vec3d &a, double x) { return a.x() < x; });
        for (auto it = mid; it != points.end() && it->x() - p.x() < best; ++it)
            best = std::min(best, (*it - p).norm());
        for (auto it = mid; it != points.begin() && p.x() - std::prev(it)->x() < best; --it)
            best = std::min(best, (*std::prev(it) - p).norm());
        return best;
    }
};

// Largest distance from a vertex of one mesh to the nearest vertex of the other, both ways.
inline double vertex_set_deviation(const indexed_triangle_set &a, const indexed_triangle_set &b)
{
    const std::vector<Vec3d> pa = mapped_vertices(a, Transform3d::Identity()), pb = mapped_vertices(b, Transform3d::Identity());
    if (pa.empty() || pb.empty())
        return pa.empty() == pb.empty() ? 0. : std::numeric_limits<double>::infinity();
    const PointSet sa(pa), sb(pb);
    double         dev = 0.;
    for (const Vec3d &p : pa) dev = std::max(dev, sb.distance(p));
    for (const Vec3d &p : pb) dev = std::max(dev, sa.distance(p));
    return dev;
}

// What the program does to a part that it copied: the copy gets an id of its own, and the program notes what it is a copy
// of. Not `noted`: an older version made the copy, so only its shape says what it is.
inline std::string copied(const ModelVolume &from, ModelVolume &copy, bool noted = true)
{
    copy.ensure_part_guid(true);
    if (noted)
        Recut::note_copy(from, copy);
    return copy.part_guid();
}

// ---- A project: live objects, the journal, and the source files.
struct Project
{
    Model              model;
    Recut::Recipe      recipe;
    Recut::SourceFiles files;
    Recut::RecordResult recorded; // of the last cut

    // Like an import: the mesh is centered and source.mesh_offset holds the shift.
    ModelObject *import(const std::string &name, const std::vector<indexed_triangle_set> &solids)
    {
        ModelObject *object = model.add_object();
        object->name = name;
        for (size_t i = 0; i < solids.size(); ++i) {
            ModelVolume *v = object->add_volume(TriangleMesh(solids[i]));
            // Each part has a file of its own, also when several are in one object.
            v->name        = name + "#" + std::to_string(i) + ".stl";
            v->source.input_file = v->name;
            files[v->name] = solids[i];
        }
        object->add_instance();
        return object;
    }

    // What sources_at_cut() would give. With one file in `files` the parts come from it, whatever name they have.
    Recut::CutSources sources_of(const ModelObject &object) const
    {
        Recut::CutSources out(files);
        for (const ModelVolume *v : object.volumes)
            if (const std::string &file = v->source.input_file; files.size() == 1 && !file.empty())
                out.names[file] = files.begin()->first;
        return out;
    }

    // Runs the upstream cut and replaces the object with the results, as
    // Plater::apply_cut_object_to_model() does. `op` receives the index of the recorded cut.
    std::vector<ModelObject *> cut(ModelObject *object, const Recut::CutCall &call, int &op)
    {
        Cut cut(object, call.instance, call.C, call.attributes);
        cut.set_offset_for_two_part = true;
        const ModelObjectPtrs &results = call.groove ? cut.perform_with_groove(*call.groove, call.rotation_m) : cut.perform_with_plane();
        ModelObjectPtrs live;
        for (const ModelObject *r : results)
            live.push_back(model.add_object(*r));
        recorded = Recut::record_cut(recipe, *object, call, live, sources_of(*object));
        op       = recorded.op;
        model.delete_object(object);
        return live;
    }

    // "Split to parts" of one volume, as ObjectList::split() does.
    std::vector<ModelVolume *> split(ModelObject *object, size_t volume = 0)
    {
        Model        keep;
        ModelObject *before = keep.add_object(*object);
        const size_t n      = object->volumes.size();
        object->volumes[volume]->split(16, 1.f);
        std::vector<ModelVolume *> out(object->volumes.begin() + volume, object->volumes.begin() + volume + 1 + (object->volumes.size() - n));
        recorded = Recut::record_split(recipe, *before->volumes[volume], out, sources_of(*before));
        return out;
    }

    // "Split to objects" of an object with several parts, as Plater::priv::split_object() does.
    std::vector<ModelObject *> split_to_objects(ModelObject *object)
    {
        // Of a copy: the program adds the results to the model of the object.
        Model           copy = model;
        ModelObjectPtrs made;
        copy.objects[size_t(std::find(model.objects.begin(), model.objects.end(), object) - model.objects.begin())]->split(&made);
        // Only the files of the parts in this object, as sources_at_cut() gives them.
        Recut::SourceFiles own;
        for (const ModelVolume *v : object->volumes)
            if (const auto it = files.find(v->source.input_file); it != files.end())
                own.insert(*it);
        std::vector<ModelObject *> out;
        for (size_t i = 0; i < made.size(); ++i) {
            out.push_back(model.add_object(*made[i]));
            if (!Recut::is_recorded(recipe.journal, *out.back()->volumes.front()))
                recorded = Recut::record_split(recipe, *object->volumes[i], { out.back()->volumes.front() }, own);
        }
        model.delete_object(object);
        return out;
    }

    const indexed_triangle_set &solid(int index) const { return recipe.solids.at(recipe.journal.solids[index].versions.back().id); }

    static size_t solids(const std::vector<ModelObject *> &objects)
    {
        size_t n = 0;
        for (const ModelObject *o : objects)
            for (const ModelVolume *v : o->volumes)
                n += is_solid(*v);
        return n;
    }
};

inline Recut::ConnectorDef connector(CutConnectorType type, const Vec3d &pos, double radius, double height, double tolerance)
{
    Recut::ConnectorDef d;
    d.type             = int(type);
    d.style            = int(CutConnectorStyle::Prizm);
    d.shape            = int(CutConnectorShape::Circle);
    d.pos              = pos;
    d.radius           = radius;
    d.height           = height;
    d.radius_tolerance = d.height_tolerance = tolerance;
    return d;
}

struct LivePiece { ModelObject *object; ModelVolume *volume; int op, output; };

// Every live solid that the journal knows, found by guid.
inline std::vector<LivePiece> live_pieces(const Project &project)
{
    std::vector<LivePiece> out;
    for (ModelObject *o : project.model.objects)
        for (ModelVolume *v : o->volumes)
            if (is_solid(*v))
                for (int k = 0; k < int(project.recipe.journal.ops.size()); ++k)
                    for (int i = 0; i < int(project.recipe.journal.ops[k].outputs.size()); ++i)
                        if (project.recipe.journal.ops[k].outputs[i].guid == v->part_guid())
                            out.push_back({ o, v, k, i });
    return out;
}

// Makes the text of a record so long that `room` more bytes can still be read.
inline void almost_full(Recut::Journal &journal, size_t room)
{
    journal.ops.at(0).outputs.at(0).object_name.clear();
    journal.ops.at(0).outputs.at(0).object_name.assign(Recut::MaxJsonBytes - room - Recut::to_json(journal).size(), 'x');
}

} // namespace RecutTest

#endif
