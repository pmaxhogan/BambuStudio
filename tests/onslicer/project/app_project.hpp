// Projects that the code of the app writes.
#ifndef ONSLICER_TEST_APP_PROJECT_HPP
#define ONSLICER_TEST_APP_PROJECT_HPP

#include "fixtures.hpp"

#include "onslicer/LinkData.hpp"
#include "onslicer/Verify.hpp"

#include <catch2/catch.hpp>

#include "libslic3r/onslicer/RecutLinks.hpp"
#include "libslic3r/onslicer/RecutStore.hpp"

#include "../recut/recut_utils.hpp"

namespace RT = RecutTest;

namespace Fixtures {

// As the app does.
inline std::string save(Model &model, const std::string &path)
{
    DynamicPrintConfig config;
    config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    config.set_key_value("printer_settings_id", new ConfigOptionString("Test Printer"));
    config.set_key_value("print_settings_id", new ConfigOptionString("Test Process"));
    config.set_key_value("filament_settings_id", new ConfigOptionStrings({ "Test Filament", "Test Filament" }));
    config.set_key_value("filament_colour", new ConfigOptionStrings({ "#00AE42", "#FFFFFF" }));
    config.set_key_value("filament_diameter", new ConfigOptionFloats({ 1.75, 1.75 }));
    config.set_key_value("filament_is_support", new ConfigOptionBools({ false, false }));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({ 0., 140., 140., 0. }));
    config.set_key_value("nozzle_diameter", new ConfigOptionFloatsNullable({ 0.4 }));
    config.set_key_value("printable_height", new ConfigOptionFloat(200.));
    config.set_key_value("printable_area", new ConfigOptionPoints({ { 0, 0 }, { 200, 0 }, { 200, 200 }, { 0, 200 } }));
    StoreParams params;
    params.path     = path.c_str();
    params.model    = &model;
    params.config   = &config;
    params.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::ShareMesh;
    REQUIRE(store_bbs_3mf(params));
    model.set_backup_path("detach"); // or a thread in the background deletes the folder together with TempFolder
    return path;
}

// Link data with the links "l_0", "l_1" and so on.
inline std::string links_of(const std::vector<std::string> &files, const std::string &sig)
{
    Json links = Json::array();
    for (const std::string &file : files)
        links.push_back(Json{ { "id", "l_" + std::to_string(links.size()) }, { "mesh_file", file }, { "applied", { { "sig", sig } } } });
    return Json{ { "schema", "onslicer.link/1" }, { "project_id", "p_1" }, { "links", links } }.dump();
}

// Gives the project one link with the mesh file that its parts were made from, as after an export by Onslicer.
inline void add_link(const std::string &project, const std::string &file, const std::string &old_mesh)
{
    std::map<std::string, std::string> entries = contents(project);
    Json                               links   = Json::parse(links_of(std::vector<std::string>{ file }, "e:1"));
    links["links"][0]["applied"]["src_entry"]  = "Auxiliaries/Onshape/src/l_0.stl";
    entries["Auxiliaries/Onshape/src/l_0.stl"] = read_file(old_mesh);
    entries[LinkDataEntry]                     = links.dump();
    write_zip(project, entries);
}

// "Update" of that link in the app, with the user's wish to go on in spite of doubts, but without an answer to what only the
// user can tell. Then the user saves the project. Returns what the app said.
inline Recut::LinkResult update_in_app(const std::string &project, const std::string &mesh, const std::string &saved, const std::string &entry = {})
{
    LoadedProject     app(project);
    Recut::Recipe     recipe;
    Recut::load_recipe(app.model, recipe);
    std::string       links       = Recut::read_link_file(app.model).value();
    const std::string auxiliaries = app.model.get_auxiliary_file_temp_path();
    const std::vector<Recut::LinkUpdate> updates{ { "l_0", mesh, entry } };
    const Recut::Recipe                  known  = recipe;
    const std::vector<ModelVolume *>     marked = Recut::record_link_splits(app.model, recipe, links, updates, auxiliaries);
    const auto read  = [](const std::string &path) -> std::optional<indexed_triangle_set> { return load_mesh_file(path).its; };
    const auto plans = Recut::plan_links(app.model, recipe, links, updates, { Recut::WhenMoved::Stay, Recut::WhenUnsure::Apply }, read, auxiliaries);
    const bool stores = Recut::stores_recipe(plans, known.journal, recipe.journal);
    if (!stores) {
        recipe = known;
        for (ModelVolume *volume : marked)
            volume->set_part_guid("");
    }
    std::set<ObjectID>      changed;
    const Recut::LinkResult out = Recut::apply_links(app.model, recipe, links, plans, changed, auxiliaries).at(0);
    if (stores)
        REQUIRE(Recut::save_recipe(app.model, recipe).ok);
    Recut::write_link_file(app.model, links);
    save(app.model, saved);
    return out;
}

} // namespace Fixtures

#endif
