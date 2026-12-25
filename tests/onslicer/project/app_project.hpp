// Projects that the code of the app writes.
#ifndef ONSLICER_TEST_APP_PROJECT_HPP
#define ONSLICER_TEST_APP_PROJECT_HPP

#include "fixtures.hpp"

#include "onslicer/LinkData.hpp"

#include <catch2/catch.hpp>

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

} // namespace Fixtures

#endif
