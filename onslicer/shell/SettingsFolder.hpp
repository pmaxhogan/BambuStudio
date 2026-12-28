#ifndef ONSLICER_SETTINGS_FOLDER_HPP
#define ONSLICER_SETTINGS_FOLDER_HPP

// Where the fork keeps its settings, and what it shares with the stock app.
//
// The fork always has a settings folder of its own, next to the stock app's one. In shared mode two things
// come from the stock app:
//   - user presets: <own>/user is a link to <stock>/user, so both apps read and write the same preset files;
//   - app settings: every start copies the settings that changed in the stock app since the last start.
// Everything else is separate in both modes: network plugin, sign-in, system profiles, caches, logs, backups.
// So the fork cannot install, update or remove the stock app's plugin and cannot sign the stock app out: it
// never has a path to those files. Nothing in the stock app's folder is written except user presets, and of those only
// the ones that the user makes, saves or deletes in the fork: src/libslic3r/onslicer/SharedPresets.hpp.

#include <map>
#include <string>

#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

namespace Onslicer {

enum class SettingsMode { Own, Shared };

// "own" and "shared" select a mode. Not set means the compile-time default. Anything else means Own.
SettingsMode parse_settings_mode(const char *value, SettingsMode default_mode);

// What the user chose in the preferences, or default_mode when that is not known. It is a boolean in the fork's own
// settings, <own>/onslicer/settings.json (onslicer/handoff/ForkSettings.hpp), and counts from the next start on.
SettingsMode chosen_settings_mode(const boost::filesystem::path &own, SettingsMode default_mode);
const char  *share_setting_section();
const char  *share_setting_key();

struct SettingsFolders
{
    boost::filesystem::path own;
    boost::filesystem::path stock;
};

// upstream_default is the folder that unchanged upstream code would use: the stock app's one.
// root, when not empty, replaces its parent folder. For tests on a copy.
SettingsFolders settings_folders(const boost::filesystem::path &upstream_default, const std::string &root = {});

enum class LinkResult {
    Linked,          // <own>/user now leads to <stock>/user
    NoStockPresets,  // the stock app has no presets here, nothing was changed
    Failed           // the link could not be made, own presets are back in place
};

// Presets that the fork had of its own are kept in <own>/user.own and come back with unlink_presets().
LinkResult link_presets(const SettingsFolders &folders);
void       unlink_presets(const SettingsFolders &folders);
bool       is_link(const boost::filesystem::path &path);

// Copies into own what changed in stock since the last call. A setting that was changed in the fork stays,
// until the stock app changes the same one. seen holds one fingerprint per setting and is updated.
void import_settings(nlohmann::json &own, const nlohmann::json &stock, std::map<std::string, std::string> &seen);

// The above for the files on disk. Returns false and changes no setting when a file cannot be read or written. Limit: when
// the file with the fingerprints cannot be read, it is made anew, and what was changed in stock before that is never taken over.
bool import_settings_file(const SettingsFolders &folders);

// Name of the folder below <stock>/user that the stock app uses, or empty.
std::string stock_preset_folder(const boost::filesystem::path &stock);

// All of the above, for app start. Never throws. Returns the folder to use.
std::string prepare_settings_folder(const std::string &upstream_default);

// After prepare_settings_folder(): the folder below user/ with the shared presets, or empty when not shared.
const std::string &shared_preset_folder();

// Why the user's wish to share, or not to share, did not come true at this start. The reason is for the log.
struct SharingProblem
{
    enum Kind {
        None,        // it is as the user wants it
        NotShared,   // the fork uses presets and settings of its own
        OnlyPresets, // the presets are shared, the settings were not taken over
        StillLinked, // set up at an earlier start, and that link is still there: the presets are the stock app's
        OldLink,     // not shared, and an old link to somewhere else could not be taken away
        StillShared, // the user has turned it off, but the link is still there: the presets are the stock app's
        ChoiceUnknown,      // the user's choice cannot be read, and nothing is shared
        ChoiceUnknownLinked // the same, but a link is still there: the presets are the stock app's
    } kind = None;
    std::string reason;
};
const SharingProblem &sharing_problem();

} // namespace Onslicer

#endif
