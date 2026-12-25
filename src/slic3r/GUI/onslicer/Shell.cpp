#include "Shell.hpp"

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdlib.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/onslicer/SharedPresets.hpp"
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
    const std::string folder = ::Onslicer::prepare_settings_folder(upstream_default);
    Slic3r::Onslicer::set_presets_shared(::Onslicer::presets_are_linked());
    return folder;
}

bool uses_normal_settings_folder() { return s_normal_folder; }

const char *test_script() { return s_normal_folder ? nullptr : boost::nowide::getenv("ONSLICER_BRIDGE_SCRIPT"); }

#ifdef __APPLE__
// After a crash macOS asks whether to open the windows again, before any code of the app runs. Not in a test.
static const bool s_no_question_after_crash = [] {
    if (boost::nowide::getenv("ONSLICER_BRIDGE_SCRIPT") != nullptr)
        CFPreferencesSetAppValue(CFSTR("ApplePersistenceIgnoreState"), kCFBooleanTrue, kCFPreferencesCurrentApplication);
    return true;
}();
#endif

// Nobody is there to answer in a test: do not offer to restore the last project, and do not ask to save this one.
static void answer_questions_of_a_test(GUI_App &app)
{
    if (test_script() == nullptr)
        return;
#ifdef __APPLE__
    // Only for this start: it would be stored for the installed app as well.
    CFPreferencesSetAppValue(CFSTR("ApplePersistenceIgnoreState"), nullptr, kCFPreferencesCurrentApplication);
#endif
    app.app_config->set("app", "last_backup_path", "");
    app.app_config->set("save_project_choise", "no");
}

bool select_shared_presets(GUI_App &app)
{
    answer_questions_of_a_test(app);
    const std::string &folder = ::Onslicer::shared_preset_folder();
    if (folder.empty())
        return false;
    BOOST_LOG_TRIVIAL(info) << "onslicer: using the presets shared with the stock app";
    app.app_config->set("preset_folder", folder);
    app.preset_bundle->update_user_presets_directory(folder);
    return true;
}

bool presets_are_shared() { return Slic3r::Onslicer::presets_shared(); }

void add_onshape_tab(Notebook *tabs)
{
    if (!wxGetApp().is_editor())
        return;
    tabs->AddPage(new OnshapePanel(tabs), OnshapePanel::TITLE, std::string("tab_onshape_active"), std::string("tab_onshape_active"), false);
}

}}} // namespace Slic3r::GUI::Onslicer
