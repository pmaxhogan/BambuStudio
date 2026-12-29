#ifndef slic3r_test_equal_parts_hpp_
#define slic3r_test_equal_parts_hpp_

// A project with parts of the same shape from several files.
#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutReload.hpp"

#include <nlohmann/json.hpp>

namespace RecutTest {

namespace CR = Slic3r::Recut;
using CR::LinkStatus;
using json = nlohmann::json;

inline indexed_triangle_set block(double x = 40., double z = 20.) { return box({ 5., 5., 0. }, { 5. + x, 35., z }) - moved(its_make_cylinder(3., 60., PI / 16.), Vec3d(15., 22., -10.)); }
const Vec3d          Away(70., 0., 0.); // where an equal body can be in its file

// One part each: '1' comes from a.stl, '2' from b.stl, 'P' from p.stl without a link, 'Y' has another shape.
struct Parts
{
    Project                                     project;
    std::string                                 links;
    std::map<char, std::string>                 guid;
    std::map<char, indexed_triangle_set>        mesh;
    std::map<std::string, indexed_triangle_set> disk;

    static std::string file_of(char c) { return c == '1' ? "a.stl" : c == '2' ? "b.stl" : c == 'P' ? "p.stl" : "y.stl"; }
    static std::string link_of(char c) { return c == '1' ? "l_a" : "l_b"; }

    static indexed_triangle_set other_shape() { return box({ 0., 0., 0. }, { 33., 30., 17. }); }

    // One text for each object. `away`: the second of two equal parts is at another place in its file.
    Parts(const std::vector<std::string> &objects, bool away) : Parts(objects, block(), away ? moved(block(), Away) : block()) {}
    // `first`: what is in a.stl. `second`: what is in b.stl and in p.stl.
    Parts(const std::vector<std::string> &objects, const indexed_triangle_set &first, const indexed_triangle_set &second)
    {
        for (const std::string &names : objects)
            for (char c : names)
                mesh[c] = c == 'Y' ? other_shape() : c == '1' ? first : second;
        std::map<char, ModelObject *> made;
        for (const auto &[c, its] : mesh)
            made[c] = add(c);
        for (const std::string &names : objects)
            for (size_t i = 1; i < names.size(); ++i) {
                ModelVolume *v = made[names[0]]->add_volume(*made[names[i]]->volumes.front());
                v->set_offset(v->get_offset() + Vec3d(0., 60. * double(i), 0.));
                v->set_part_guid(guid[names[i]]);
                project.model.delete_object(made[names[i]]);
            }
    }

    // Imports the part as an object of its own, and links it when it has a link.
    ModelObject *add(char c)
    {
        ModelObject *object = project.import(file_of(c), { mesh.at(c) });
        ModelVolume &v      = *object->volumes.front();
        project.files.erase(v.name);
        project.files[file_of(c)]    = mesh.at(c);
        v.name = v.source.input_file = file_of(c);
        guid[c]                      = v.ensure_part_guid();
        if (c == '1' || c == '2') {
            const json  entry = { { "id", link_of(c) }, { "mesh_file", file_of(c) }, { "applied", { { "mid", "m1" } } } };
            std::string error;
            std::optional<CR::Journal> followed;
            const bool  ok = CR::set_link(project.model, project.recipe.journal, links, entry.dump(), { project.model.objects.size() - 1 }, "p_1", error, {}, &followed);
            INFO(error);
            REQUIRE(ok);
            if (followed)
                project.recipe.journal = *followed;
            name_links();
        }
        return object;
    }

    // As load_recipe() does it before each step of the program. After a change in `links` by hand it has to be called again.
    void name_links() { CR::name_links(project.recipe.journal, links); }

    const ModelVolume *find(char c) const
    {
        for (const ModelObject *o : project.model.objects)
            for (const ModelVolume *v : o->volumes)
                if (v->part_guid() == guid.at(c))
                    return v;
        return nullptr;
    }
    ModelObject *object_of(char c) const
    {
        for (ModelObject *o : project.model.objects)
            for (const ModelVolume *v : o->volumes)
                if (v->part_guid() == guid.at(c))
                    return o;
        return nullptr;
    }
    BoundingBoxf3 place(char c) const // in the scene
    {
        const ModelVolume *  v   = find(c);
        indexed_triangle_set its = v->mesh().its;
        its_transform(its, v->get_object()->instances.front()->get_matrix() * v->get_matrix());
        return bounding_box(its);
    }
    // The first corner of a part. It stays where it is when the part grows away from it.
    Vec3d corner(char c) const { return place(c).min; }
    CR::LinkResult update(char c, const indexed_triangle_set &fresh)
    {
        const std::string path = "/new/" + file_of(c);
        disk[path]             = fresh;
        const auto read        = [this](const std::string &p) { return disk.count(p) ? std::optional<indexed_triangle_set>(disk.at(p)) : std::nullopt; };
        std::set<ObjectID> changed;
        const auto out = CR::apply_links(project.model, project.recipe, links, CR::plan_links(project.model, project.recipe, links, { { link_of(c), path, "" } }, {}, read), changed);
        REQUIRE(out.size() == 1);
        return out.front();
    }
    // The recorded solid that a part comes from.
    std::string recorded_file(char c) const
    {
        const CR::Match match = CR::resolve(project.recipe.journal, *find(c));
        return match.op < 0 ? "no record" : project.recipe.journal.solids[CR::root_solid(project.recipe.journal, match.op, match.output)].file;
    }
};

// As the program does it: with the files of the parts in this object only.
inline std::vector<ModelObject *> cut(Parts &p, ModelObject *object)
{
    p.name_links();
    CR::CutCall call;
    call.C          = plane_at(Vec3d(0., 0., 8.), rotation_to(Vec3d::UnitZ()));
    call.attributes = Attrs(Attr::KeepUpper) | Attr::KeepLower;
    const CR::SourceFiles all = p.project.files;
    p.project.files.clear();
    for (const ModelVolume *v : object->volumes)
        p.project.files[v->source.input_file] = all.at(v->source.input_file);
    int        op  = -1;
    const auto out = p.project.cut(object, call, op);
    p.project.files = all;
    REQUIRE(op >= 0);
    REQUIRE(p.project.recorded.can_refresh);
    REQUIRE(out.size() == 2);
    return out;
}

} // namespace RecutTest

#endif
