#include "recut_utils.hpp"

#include "libslic3r/onslicer/RecutStore.hpp"
#include "libslic3r/TriangleSelector.hpp"

using namespace RecutTest;
namespace CR = Slic3r::Recut;

// Which plates have to be sliced again after undo or redo.

namespace {

ModelObject &add_box(Model &model, const Vec3d &size, const Vec3d &at)
{
    ModelObject &object = *model.add_object();
    object.add_volume(TriangleMesh(box(-size / 2., size / 2.)));
    object.add_instance()->set_offset(at);
    return object;
}

struct Plates
{
    Model              model;
    std::set<ObjectID> printed;                               // the copies in the G-code of plate 1
    std::set<std::pair<int, int>> on_plate { { 0, 0 }, { 1, 0 } }; // the third object is on another plate
    Plates()
    {
        printed.insert(add_box(model, Vec3d(10., 20., 30.), Vec3d(50., 50., 15.)).instances[0]->id());
        printed.insert(add_box(model, Vec3d(20., 20., 10.), Vec3d(90., 50., 5.)).instances[0]->id());
        add_box(model, Vec3d(5., 5., 5.), Vec3d(350., 50., 2.5));
    }
    bool same(const Model &sliced) const { return CR::is_as_sliced(sliced, printed, model, on_plate); }
};

} // namespace

TEST_CASE("A plate stays sliced as long as its own parts are the same", "[recut][undo]")
{
    Plates      plates;
    const Model sliced = plates.model; // the ids stay, as in Print
    Model &     model  = plates.model;
    ModelObject &first = *model.objects[0];
    ModelVolume &part  = *first.volumes[0];
    REQUIRE(sliced.objects[0]->id() == first.id());
    REQUIRE(plates.same(sliced));

    SECTION("the mesh is another copy with the same content, as after undo")
    {
        part.set_mesh(TriangleMesh(part.mesh().its));
        CHECK(part.mesh_ptr() != sliced.objects[0]->volumes[0]->mesh_ptr());
        CHECK(plates.same(sliced));
    }
    SECTION("another shape in a box of the same size")
    {
        indexed_triangle_set its = part.mesh().its;
        its.vertices.front() *= 0.5f;
        part.set_mesh(TriangleMesh(its));
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("the part is at another place in its object")
    {
        part.set_offset(Vec3d(0., 0., 1.));
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("the object is at another place")
    {
        first.instances[0]->set_offset(Vec3d(51., 50., 15.));
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("the paint of a part")
    {
        TriangleSelector painter(part.mesh());
        painter.set_facet(0, EnforcerBlockerType::ENFORCER);
        for (FacetsAnnotation *paint : { &part.supported_facets, &part.seam_facets, &part.mmu_segmentation_facets, &part.fuzzy_skin_facets }) {
            paint->set(painter);
            CHECK_FALSE(plates.same(sliced));
            CHECK(plates.same(Model(model)));
            paint->reset();
            CHECK(plates.same(sliced));
        }
    }
    SECTION("a setting of the part, the object or some of its layers")
    {
        part.config.set("wall_loops", 7);
        CHECK_FALSE(plates.same(sliced));
        part.config.erase("wall_loops");
        CHECK(plates.same(sliced));
        first.config.set("wall_loops", 7);
        CHECK_FALSE(plates.same(sliced));
        first.config.erase("wall_loops");
        CHECK(plates.same(sliced));
        first.layer_config_ranges[{ 1., 2. }].set("wall_loops", 7);
        CHECK_FALSE(plates.same(sliced));
        first.layer_config_ranges.clear();
        CHECK(plates.same(sliced));
        first.layer_height_profile.set({ 0., 0.2, 30., 0.1 });
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("an instance is not printed any more")
    {
        first.instances[0]->printable = false;
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("a modifier became a part")
    {
        part.set_type(ModelVolumeType::PARAMETER_MODIFIER);
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("the object has one part more")
    {
        first.add_volume(TriangleMesh(box(Vec3d::Zero(), Vec3d::Ones())));
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("a printed object is gone")
    {
        model.delete_object(size_t(1));
        plates.on_plate = { { 0, 0 } };
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("a printed object is on another plate now")
    {
        plates.on_plate = { { 0, 0 } };
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("an object that was not there")
    {
        add_box(model, Vec3d(3., 3., 3.), Vec3d(20., 20., 1.5));
        plates.on_plate.insert({ 3, 0 });
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("a second instance")
    {
        first.add_instance()->set_offset(Vec3d(10., 10., 15.));
        plates.on_plate.insert({ 0, 1 });
        CHECK_FALSE(plates.same(sliced));
    }
    SECTION("one copy fewer")
    {
        first.add_instance()->set_offset(Vec3d(10., 10., 15.));
        const Model both = model;
        plates.printed.insert(first.instances[1]->id());
        plates.on_plate.insert({ 0, 1 });
        REQUIRE(plates.same(both));
        plates.on_plate.erase({ 0, 1 }); // it is on another plate
        CHECK_FALSE(plates.same(both));
        first.delete_instance(1);
        CHECK_FALSE(plates.same(both));
    }
    SECTION("a copy that was not printable is not in the G-code")
    {
        ModelInstance &second = *model.objects[1]->instances[0];
        second.printable      = false;
        const Model without   = model;
        plates.printed.erase(second.id());
        CHECK(plates.same(without));
        second.printable = true;
        CHECK_FALSE(plates.same(without));
    }
    SECTION("the plate is at another place on the screen")
    {
        const Vec2d stride(120., 130.);
        const auto  same = [&] { return CR::is_as_sliced(sliced, plates.printed, model, plates.on_plate, stride); };
        CHECK(same());
        for (size_t i : { 0, 1 })
            model.objects[i]->instances[0]->set_offset(model.objects[i]->instances[0]->get_offset() + Vec3d(120., -260., 0.));
        CHECK(same());
        CHECK_FALSE(plates.same(sliced)); // without the size of the plates nobody knows
        // One of them moved on it.
        first.instances[0]->set_offset(first.instances[0]->get_offset() + Vec3d(1., 0., 0.));
        CHECK_FALSE(same());
        first.instances[0]->set_offset(first.instances[0]->get_offset() + Vec3d(119., 0., 0.)); // now one plate further than the other
        CHECK_FALSE(same());
    }
    SECTION("the settings and paint of a blocker do not count, those of a modifier do")
    {
        ModelVolume &blocker = *first.add_volume(TriangleMesh(box(Vec3d::Zero(), Vec3d::Ones())));
        for (const ModelVolumeType type : { ModelVolumeType::SUPPORT_BLOCKER, ModelVolumeType::SUPPORT_ENFORCER, ModelVolumeType::NEGATIVE_VOLUME, ModelVolumeType::PARAMETER_MODIFIER }) {
            blocker.set_type(type);
            const Model with = model;
            blocker.config.set("extruder", 3);
            CHECK(plates.same(with) == (type != ModelVolumeType::PARAMETER_MODIFIER));
            blocker.config.erase("extruder");
        }
    }
    SECTION("a change on another plate does not count")
    {
        model.objects[2]->volumes[0]->set_mesh(TriangleMesh(box(Vec3d::Zero(), Vec3d::Ones())));
        CHECK(plates.same(sliced));
        add_box(model, Vec3d(3., 3., 3.), Vec3d(320., 20., 1.5));
        CHECK(plates.same(sliced));
    }
    SECTION("nothing is known about a plate that was not sliced since the project was opened")
    {
        plates.printed.clear();
        CHECK(plates.same(Model()));
    }
}
