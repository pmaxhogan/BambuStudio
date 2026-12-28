#include "SettingsFolder.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/nowide/fstream.hpp>

#include "WholeFile.hpp"
#include "libslic3r/onslicer/Json.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <vector>
#endif

// The one switch between a settings folder of the fork's own and settings shared with the stock app.
// The user's choice in the preferences comes first: share_with_stock() below. On a test folder (ONSLICER_SETTINGS_ROOT)
// ONSLICER_SETTINGS=own|shared comes before both.
#ifndef ONSLICER_SETTINGS_DEFAULT
#define ONSLICER_SETTINGS_DEFAULT Own
#endif

namespace Onslicer {

namespace fs = boost::filesystem;
using json   = nlohmann::json;

static const char *const OWN_FOLDER_NAME = "Onslicer";
static const char *const CONF_NAME       = "BambuStudio.conf"; // SLIC3R_APP_KEY ".conf", in both folders
static const char *const PRESETS_NAME    = "user";             // PRESET_USER_DIR
static const char *const PARKED_NAME     = "user.own";
static const char *const DEFAULT_PRESETS = "default";          // DEFAULT_USER_FOLDER_NAME

static std::string s_shared_preset_folder;

SettingsMode parse_settings_mode(const char *value, SettingsMode default_mode)
{
    if (value == nullptr || *value == 0)
        return default_mode;
    return std::string(value) == "shared" ? SettingsMode::Shared : SettingsMode::Own;
}

SettingsFolders settings_folders(const fs::path &upstream_default, const std::string &root)
{
    const fs::path parent = root.empty() ? upstream_default.parent_path() : fs::path(root);
    return { parent / OWN_FOLDER_NAME, parent / upstream_default.filename() };
}

// ---- links ----

#ifdef _WIN32

bool is_link(const fs::path &path)
{
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

static bool remove_link(const fs::path &path) { return ::RemoveDirectoryW(path.c_str()) != 0; }

// A junction, because a symbolic link needs administrator rights or developer mode.
static bool make_link(const fs::path &target, const fs::path &link)
{
    struct MountPoint
    {
        DWORD  tag;
        WORD   data_length;
        WORD   reserved;
        WORD   substitute_offset;
        WORD   substitute_length;
        WORD   print_offset;
        WORD   print_length;
        WCHAR  path[1];
    };
    const std::wstring print      = fs::absolute(target).make_preferred().wstring();
    const std::wstring substitute = L"\\??\\" + print;
    const size_t       path_bytes = (substitute.size() + 1 + print.size() + 1) * sizeof(WCHAR);
    const size_t       head_bytes = offsetof(MountPoint, path);
    if (head_bytes + path_bytes > MAXIMUM_REPARSE_DATA_BUFFER_SIZE || !::CreateDirectoryW(link.c_str(), nullptr))
        return false;

    std::vector<char> buffer(head_bytes + path_bytes, 0);
    auto             *data   = reinterpret_cast<MountPoint *>(buffer.data());
    data->tag                = IO_REPARSE_TAG_MOUNT_POINT;
    data->data_length        = WORD(buffer.size() - offsetof(MountPoint, substitute_offset));
    data->substitute_length  = WORD(substitute.size() * sizeof(WCHAR));
    data->print_offset       = WORD(data->substitute_length + sizeof(WCHAR));
    data->print_length       = WORD(print.size() * sizeof(WCHAR));
    std::memcpy(data->path, substitute.c_str(), data->substitute_length);
    std::memcpy(reinterpret_cast<char *>(data->path) + data->print_offset, print.c_str(), data->print_length);

    HANDLE handle = ::CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    DWORD  returned = 0;
    const bool ok = handle != INVALID_HANDLE_VALUE &&
                    ::DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), DWORD(buffer.size()), nullptr, 0, &returned, nullptr) != 0;
    if (handle != INVALID_HANDLE_VALUE)
        ::CloseHandle(handle);
    if (!ok)
        ::RemoveDirectoryW(link.c_str());
    return ok;
}

#else

bool is_link(const fs::path &path)
{
    boost::system::error_code ec;
    return fs::is_symlink(fs::symlink_status(path, ec));
}

static bool remove_link(const fs::path &path)
{
    boost::system::error_code ec;
    return fs::remove(path, ec);
}

static bool make_link(const fs::path &target, const fs::path &link)
{
    boost::system::error_code ec;
    fs::create_directory_symlink(fs::absolute(target), link, ec);
    return !ec;
}

#endif

LinkResult link_presets(const SettingsFolders &folders)
{
    const fs::path            link   = folders.own / PRESETS_NAME;
    const fs::path            target = folders.stock / PRESETS_NAME;
    const fs::path            parked = folders.own / PARKED_NAME;
    boost::system::error_code ec;

    if (!fs::is_directory(target, ec)) {
        if (is_link(link))
            unlink_presets(folders);
        return LinkResult::NoStockPresets;
    }
    if (is_link(link)) {
        if (fs::equivalent(link, target, ec) && !ec)
            return LinkResult::Linked;
        if (!remove_link(link))
            return LinkResult::Failed;
    } else if (fs::exists(link, ec)) {
        if (fs::exists(parked, ec)) // two sets of own presets: do not choose between them
            return LinkResult::Failed;
        fs::rename(link, parked, ec);
        if (ec)
            return LinkResult::Failed;
    }
    if (make_link(target, link))
        return LinkResult::Linked;
    if (fs::exists(parked, ec))
        fs::rename(parked, link, ec);
    return LinkResult::Failed;
}

void unlink_presets(const SettingsFolders &folders)
{
    const fs::path            link   = folders.own / PRESETS_NAME;
    const fs::path            parked = folders.own / PARKED_NAME;
    boost::system::error_code ec;
    if (is_link(link))
        remove_link(link);
    if (!fs::exists(fs::symlink_status(link, ec)) && fs::exists(parked, ec))
        fs::rename(parked, link, ec);
}

// ---- app settings ----

static bool is_private(const std::string &section, const std::string &key)
{
    // Sections that make sense in one app only.
    static const std::set<std::string> sections = { "header", "recent_projects", "upgrade",
        // Belongs to one app. The fork asks for its own.
        "access_code", "user_access_code", "ip_address" };
    static const std::set<std::string> app_keys = {
        "version",               // decides whether upstream code deletes its plugin folder
        "last_backup_path",      // the live backup of a running stock app: the fork would offer to restore or delete it
        "slicer_uuid",           // identifies one installation to the cloud
        "installed_networking",  // these two are about the plugin folder, which is not shared
        "update_network_plugin",
        "preset_folder",         // follows the sign-in, see shared_preset_folder()
        "sync_user_preset",      // see import_settings()
        "cloud_version", "cloud_software_url", "skip_version",
        "enable_webview_devtools", "internal_developer_mode", // for developers
        "single_instance", "window_mainframe", "window_layout"
    };
    if (sections.count(section) != 0)
        return true;
    return section == "app" && (app_keys.count(key) != 0 || boost::starts_with(key, "associate_") ||
                                boost::starts_with(key, "helio_api_")); // key of another web service
}

// FNV-1a, 64 bit. Only to notice a change without keeping a second copy of the settings on disk.
static std::string fingerprint(const std::string &text)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const char c : text)
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    std::ostringstream out;
    out << std::hex << hash;
    return out.str();
}

void import_settings(json &own, const json &stock, std::map<std::string, std::string> &seen)
{
    const auto is_new = [&seen](const std::string &name, const json &value) {
        std::string  now  = fingerprint(value.dump(-1, ' ', false, json::error_handler_t::replace));
        std::string &last = seen[name];
        if (last == now)
            return false;
        last = std::move(now);
        return true;
    };

    if (!own.is_object())
        own = json::object();
    for (auto section = stock.begin(); section != stock.end(); ++section) {
        if (is_private(section.key(), {}))
            continue;
        if (!section->is_object()) {
            if (is_new(section.key(), *section))
                own[section.key()] = *section;
            continue;
        }
        for (auto item = section->begin(); item != section->end(); ++item)
            if (!is_private(section.key(), item.key()) && is_new(section.key() + "/" + item.key(), *item))
                own[section.key()][item.key()] = *item;
    }
    // The stock app keeps the shared presets in step with the cloud. Two apps doing that with the same files at
    // the same time can upload a new preset twice. The user can still turn it on in the fork.
    if (!own["app"].contains("sync_user_preset"))
        own["app"]["sync_user_preset"] = false;
}

// Upstream's Windows build writes a line with a checksum after the JSON of its settings.
enum class AfterJson { Nothing, Checksum };

static bool read_json(const fs::path &file, json &out, AfterJson after)
{
    boost::system::error_code ec;
    if (const auto size = fs::file_size(file, ec); ec || size > Slic3r::Recut::MaxJsonBytes)
        return false;
    boost::nowide::ifstream in(file.string(), std::ios::binary);
    if (!in.is_open())
        return false;
    std::stringstream text;
    text << in.rdbuf();
    std::string all = text.str();
    if (after == AfterJson::Checksum)
        all.resize(all.find_last_of('}') + 1); // empty when there is none
    out = Slic3r::Recut::parse_json(all);
    return out.is_object();
}

static bool write_json(const fs::path &file, const json &value) { return write_whole_file(file, value.dump(4, ' ', false, json::error_handler_t::replace) + "\n"); }

bool import_settings_file(const SettingsFolders &folders)
{
    boost::system::error_code ec;
    const fs::path            own_file  = folders.own / CONF_NAME;
    const fs::path            seen_file = folders.own / "onslicer" / "stock-settings-seen.json";

    json stock, own = json::object(), seen_json;
    if (!read_json(folders.stock / CONF_NAME, stock, AfterJson::Checksum))
        return false;
    // status() and not exists(), which also says no when the system cannot tell. Then nothing is taken over this time.
    if (fs::status(own_file, ec).type() != fs::file_not_found && !read_json(own_file, own, AfterJson::Checksum))
        return false;

    std::map<std::string, std::string> seen;
    const fs::file_type                list = fs::status(seen_file, ec).type();
    if (list == fs::status_error)
        return false;
    if (list != fs::file_not_found && !read_json(seen_file, seen_json, AfterJson::Nothing)) {
        // It is not known which settings are new, and the fork's own values must not be lost. So nothing is taken over, and
        // the next start compares with the settings of today. What was changed in the stock app before is never taken over.
        json not_used = own;
        import_settings(not_used, stock, seen);
        write_json(seen_file, json(seen));
        return false;
    }
    if (seen_json.is_object())
        for (auto item = seen_json.begin(); item != seen_json.end(); ++item)
            if (item->is_string())
                seen[item.key()] = item->get<std::string>();

    const json before = own;
    import_settings(own, stock, seen);
    fs::create_directories(seen_file.parent_path(), ec); // also makes the folder of own_file
    // The list first. Settings that are taken over but not in the list would be taken over again at the next start, over what
    // the user has changed in the fork since. The other way round only a change in the stock app is missed.
    if (!write_json(seen_file, json(seen)))
        return false;
    if (own == before || write_json(own_file, own))
        return true;
    if (seen_json.is_object())
        write_json(seen_file, seen_json);
    else
        fs::remove(seen_file, ec);
    return false;
}

std::string stock_preset_folder(const fs::path &stock)
{
    json conf;
    if (!read_json(stock / CONF_NAME, conf, AfterJson::Checksum) || !conf.contains("app") || !conf["app"].is_object())
        return {};
    std::string name = conf["app"].value("preset_folder", json("")).is_string() ? conf["app"].value("preset_folder", std::string()) : std::string();
    if (name.empty())
        name = DEFAULT_PRESETS;
    boost::system::error_code ec;
    if (name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos || !fs::is_directory(stock / PRESETS_NAME / name, ec))
        return {};
    return name;
}

// ---- app start ----

static const char *const SETTINGS_SECTION = "settings";
static const char *const SHARE_KEY        = "share_with_stock";

const char *share_setting_section() { return SETTINGS_SECTION; }
const char *share_setting_key() { return SHARE_KEY; }

SettingsMode chosen_settings_mode(const fs::path &own, SettingsMode default_mode)
{
    json all;
    if (!read_json(own / "onslicer" / "settings.json", all, AfterJson::Nothing) || !all.contains(SETTINGS_SECTION) || !all[SETTINGS_SECTION].is_object())
        return default_mode;
    const json value = all[SETTINGS_SECTION].value(SHARE_KEY, json());
    return !value.is_boolean() ? default_mode : value.get<bool>() ? SettingsMode::Shared : SettingsMode::Own;
}

// The file is there but makes no sense or cannot be opened, or nobody can say whether it is there.
static bool choice_is_unknown(const fs::path &own)
{
    const fs::path            file = own / "onslicer" / "settings.json";
    boost::system::error_code ec;
    json                      all;
    return fs::status(file, ec).type() != fs::file_not_found && !read_json(file, all, AfterJson::Nothing);
}

static SharingProblem s_problem;

const SharingProblem &sharing_problem() { return s_problem; }

// Returns what did not work.
static std::string share(const SettingsFolders &folders)
{
    switch (link_presets(folders)) {
    case LinkResult::NoStockPresets: return "the stock app has no presets here";
    case LinkResult::Failed: return "the link to the presets could not be made";
    case LinkResult::Linked: break;
    }
    s_shared_preset_folder = stock_preset_folder(folders.stock);
    if (s_shared_preset_folder.empty())
        return "it is not known which presets the stock app uses";
    return import_settings_file(folders) ? std::string() : "the settings could not be read or written";
}

std::string prepare_settings_folder(const std::string &upstream_default)
{
    const char           *root    = boost::nowide::getenv("ONSLICER_SETTINGS_ROOT");
    const SettingsFolders folders = settings_folders(upstream_default, root == nullptr ? std::string() : std::string(root));
    const bool            unknown = choice_is_unknown(folders.own);
    const SettingsMode    chosen  = unknown ? SettingsMode::Own : chosen_settings_mode(folders.own, SettingsMode::ONSLICER_SETTINGS_DEFAULT);
    const SettingsMode    mode    = root == nullptr ? chosen : parse_settings_mode(boost::nowide::getenv("ONSLICER_SETTINGS"), chosen);

    s_shared_preset_folder.clear();
    s_problem = {};
    // The log is not open yet, so the reason is kept for later. The fork starts with what is in its own folder.
    std::string reason;
    try {
        fs::create_directories(folders.own);
        if (mode == SettingsMode::Shared)
            reason = share(folders);
    } catch (const std::exception &problem) {
        reason = problem.what();
    }
    if (s_shared_preset_folder.empty()) // also when it is not known which presets are his: use the fork's own ones
        unlink_presets(folders);
    const fs::path            link = folders.own / PRESETS_NAME;
    boost::system::error_code ec;
    const bool                is_stock = is_link(link) && fs::equivalent(link, folders.stock / PRESETS_NAME, ec);
    if (mode == SettingsMode::Shared && !reason.empty())
        s_problem = { !s_shared_preset_folder.empty() ? SharingProblem::OnlyPresets :
                      !is_link(link) ? SharingProblem::NotShared :
                      is_stock ? SharingProblem::StillLinked : SharingProblem::OldLink, reason };
    else if (mode != SettingsMode::Shared && unknown)
        s_problem = { is_stock ? SharingProblem::ChoiceUnknownLinked : SharingProblem::ChoiceUnknown, "settings.json cannot be read" };
    else if (mode != SettingsMode::Shared && is_stock)
        s_problem = { SharingProblem::StillShared, "the link to the presets could not be taken away" };
    return folders.own.string();
}

const std::string &shared_preset_folder() { return s_shared_preset_folder; }

} // namespace Onslicer
