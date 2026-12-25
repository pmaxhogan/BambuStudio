#include "TemplateFile.hpp"

#include <exception>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI_App.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

namespace fs = boost::filesystem;

std::string save_template(const std::string &path)
{
    boost::system::error_code ec;
    if (!fs::is_directory(fs::path(path).parent_path(), ec))
        return "The folder does not exist.";

    PresetBundle         &presets = *wxGetApp().preset_bundle;
    if (presets.printers.get_selected_preset().is_default)
        return "Choose a printer first."; // else the project would be for a printer that does not exist
    std::vector<Preset *> project_presets;
    PlateDataPtrs         plates;
    bool                  saved = false;
    try {
        DynamicPrintConfig config = presets.full_config_for_3mf();
        // As in Plater::export_3mf: with one nozzle diameter, the file stores that one for every filament.
        if (!multi_nozzle_diameter_mode_enabled(presets.project_config)) {
            const double diameter = primary_nozzle_diameter(config);
            auto        *map      = config.option<ConfigOptionStrings>("filament_diameter_map", true);
            if (diameter > 0.)
                map->values.assign(map->values.size(), format_diameter_to_str(diameter));
        }
        project_presets = presets.get_current_project_embedded_presets();
        plates.push_back(new PlateData());
        plates.back()->plate_index = 0;

        Model       model;
        StoreParams params;
        params.path            = path.c_str();
        params.model           = &model;
        params.config          = &config;
        params.project_presets = project_presets;
        params.plate_data_list = plates;
        params.strategy        = SaveStrategy::Silence | SaveStrategy::SkipAuxiliary | SaveStrategy::SplitModel | SaveStrategy::Zip64;
        saved                  = store_bbs_3mf(params);
    } catch (const std::exception &problem) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: template not saved: " << problem.what();
    }
    for (Preset *preset : project_presets) // copies, owned by the caller
        delete preset;
    release_PlateData_list(plates);
    return saved ? std::string() : "The template could not be saved.";
}

}}} // namespace Slic3r::GUI::Onslicer
