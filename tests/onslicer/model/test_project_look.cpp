#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/onslicer/ProjectLook.hpp"

using namespace Slic3r;
using Onslicer::look_at_project;

TEST_CASE("A look at the project sees what was added to it", "[look]")
{
    const std::string links = R"({"schema":"onslicer.link/1","links":[]})";
    Model             model;
    for (int i = 0; i < 2; ++i) {
        ModelObject *object = model.add_object();
        object->add_volume(TriangleMesh(its_make_cube(10., 10., 10.)));
        object->add_instance();
    }
    const std::string before = look_at_project(model, links);
    CHECK(look_at_project(model, links) == before);

    SECTION("a new object") { model.add_object(*model.objects.front()); }
    SECTION("a part in an object that was there") { model.objects.front()->add_volume(TriangleMesh(its_make_cube(5., 5., 5.))); }
    SECTION("a copy of an object that was there") { model.objects.back()->add_instance(); }
    SECTION("a part in place of another one")
    {
        model.objects.front()->add_volume(TriangleMesh(its_make_cube(5., 5., 5.)));
        model.objects.front()->delete_volume(0);
    }
    SECTION("an object less") { model.delete_object(size_t(1)); }
    CHECK(look_at_project(model, links) != before);
}

TEST_CASE("A look at the project sees other link data", "[look]")
{
    Model model;
    CHECK(look_at_project(model, std::string("a")) != look_at_project(model, std::string("b")));
    CHECK(look_at_project(model, std::string()) != look_at_project(model, {}));
}

TEST_CASE("A project that was put back looks as before", "[look]")
{
    Model model;
    model.add_object()->add_volume(TriangleMesh(its_make_cube(10., 10., 10.)));
    model.objects.front()->add_instance();
    const std::string before = look_at_project(model, {});
    const Model       kept(model); // keeps the ids, as the steps of undo do
    model.objects.front()->add_volume(TriangleMesh(its_make_cube(5., 5., 5.)));
    model.add_object(*model.objects.front());
    REQUIRE(look_at_project(model, {}) != before);
    model = kept;
    CHECK(look_at_project(model, {}) == before);
}
