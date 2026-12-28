#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/onslicer/ProjectLook.hpp"

#include <optional>
#include <string>

using namespace Slic3r;
using Onslicer::look_at_project;
using Onslicer::ProjectLook;

static const std::optional<bool> SAME = true, OTHER = false, NOT_KNOWN;
static std::optional<bool> same(const ProjectLook &a, const ProjectLook &b) { return Onslicer::is_same_project(a, b); }

TEST_CASE("A look at the project sees what was added to it", "[look]")
{
    const std::string links = R"({"schema":"onslicer.link/1","links":[]})";
    Model             model;
    for (int i = 0; i < 2; ++i) {
        ModelObject *object = model.add_object();
        object->add_volume(TriangleMesh(its_make_cube(10., 10., 10.)));
        object->add_instance();
    }
    const ProjectLook before = look_at_project(model, links, true);
    CHECK((same(look_at_project(model, links, true), before) == SAME));

    SECTION("a new object") { model.add_object(*model.objects.front()); }
    SECTION("a part in an object that was there") { model.objects.front()->add_volume(TriangleMesh(its_make_cube(5., 5., 5.))); }
    SECTION("a copy of an object that was there") { model.objects.back()->add_instance(); }
    SECTION("a part in place of another one")
    {
        model.objects.front()->add_volume(TriangleMesh(its_make_cube(5., 5., 5.)));
        model.objects.front()->delete_volume(0);
    }
    SECTION("an object less") { model.delete_object(size_t(1)); }
    CHECK((same(look_at_project(model, links, true), before) == OTHER));
}

TEST_CASE("A look at the project sees other link data", "[look]")
{
    Model model;
    CHECK((same(look_at_project(model, std::string("a"), true), look_at_project(model, std::string("b"), true)) == OTHER));
    CHECK((same(look_at_project(model, std::string(), true), look_at_project(model, {}, true)) == OTHER));
}

TEST_CASE("Nobody knows whether the link data is as before when it cannot be read", "[look]")
{
    Model model;
    model.add_object();
    const ProjectLook before = look_at_project(model, std::string("a"), true);
    CHECK((same(look_at_project(model, std::string(), false), before) == NOT_KNOWN));
    CHECK((same(before, look_at_project(model, std::string(), false)) == NOT_KNOWN));
    model.add_object();
    CHECK((same(look_at_project(model, std::string(), false), before) == OTHER)); // the rest says it
}

TEST_CASE("A project that was put back looks as before", "[look]")
{
    Model model;
    model.add_object()->add_volume(TriangleMesh(its_make_cube(10., 10., 10.)));
    model.objects.front()->add_instance();
    const ProjectLook before = look_at_project(model, {}, true);
    const Model       kept(model); // keeps the ids, as the steps of undo do
    model.objects.front()->add_volume(TriangleMesh(its_make_cube(5., 5., 5.)));
    model.add_object(*model.objects.front());
    REQUIRE((same(look_at_project(model, {}, true), before) == OTHER));
    model = kept;
    CHECK((same(look_at_project(model, {}, true), before) == SAME));
}
