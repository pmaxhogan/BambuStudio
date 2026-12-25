#include "Shell.hpp"

#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdlib.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Notebook.hpp"

#include "OnshapePanel.hpp"
#include "onslicer/shell/SettingsFolder.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

static bool s_normal_folder = false;

std::string settings_folder(const std::string &upstream_default)
{
    s_normal_folder = boost::nowide::getenv("ONSLICER_SETTINGS_ROOT") == nullptr;
    return ::Onslicer::prepare_settings_folder(upstream_default);
}

bool uses_normal_settings_folder() { return s_normal_folder; }

bool select_shared_presets(GUI_App &app)
{
    const std::string &folder = ::Onslicer::shared_preset_folder();
    if (folder.empty())
        return false;
    BOOST_LOG_TRIVIAL(info) << "onslicer: using the presets shared with the stock app";
    app.app_config->set("preset_folder", folder);
    app.preset_bundle->update_user_presets_directory(folder);
    return true;
}

bool presets_are_shared() { return !::Onslicer::shared_preset_folder().empty(); }

void add_onshape_tab(Notebook *tabs)
{
    if (!wxGetApp().is_editor())
        return;
    tabs->AddPage(new OnshapePanel(tabs), OnshapePanel::TITLE, std::string("tab_onshape_active"), std::string("tab_onshape_active"), false);
}

}}} // namespace Slic3r::GUI::Onslicer
