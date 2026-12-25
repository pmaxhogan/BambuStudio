#include "SharedPresets.hpp"

#include "libslic3r/Preset.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/log/trivial.hpp>

#include <ctime>
#include <mutex>
#include <set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Slic3r { namespace Onslicer {

namespace bfs = boost::filesystem;

static std::mutex            s_mutex;
static std::set<std::string> s_own; // made by the fork in this session. A preset and its .info count as one, by the name of the first

static thread_local int                   s_edits = 0;
static thread_local std::set<std::string> s_copied; // in this edit: the second write must not replace the copy with the new file

bool presets_shared()
{
    const bfs::path user = bfs::path(data_dir()) / PRESET_USER_DIR;
#ifdef _WIN32
    const DWORD attributes = ::GetFileAttributesW(user.c_str()); // a junction is no symbolic link for boost
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    boost::system::error_code ec;
    return bfs::is_symlink(bfs::symlink_status(user, ec));
#endif
}

PresetEdit::PresetEdit() { ++s_edits; }
PresetEdit::~PresetEdit()
{
    if (--s_edits == 0)
        s_copied.clear();
}

static bool is_there(const bfs::path &file)
{
    boost::system::error_code ec;
    return bfs::symlink_status(file, ec).type() != bfs::file_not_found;
}

static bool keep_copy(const bfs::path &json, const bfs::path &info)
{
    boost::system::error_code ec;
    const bfs::path root = bfs::path(data_dir()) / "onslicer" / "replaced-presets";
    const std::string now = std::to_string(std::time(nullptr));
    bfs::path folder;
    int       number = 0;
    do
        folder = root / (now + "-" + std::to_string(++number)) / json.parent_path().filename(); // "filament", ...
    while (is_there(folder));
    bfs::create_directories(folder, ec);
    for (const bfs::path &file : { json, info })
        if (!ec && is_there(file))
            bfs::copy_file(file, folder / file.filename(), ec);
    if (ec)
        BOOST_LOG_TRIVIAL(error) << "onslicer: could not keep a copy of a shared preset: " << ec.message();
    return !ec;
}

bool may_change_preset(const std::string &file)
{
    if (!presets_shared())
        return true;
    // The profiles of the vendors are not shared.
    const bfs::path relative = bfs::path(file).lexically_relative(bfs::path(data_dir()) / PRESET_SYSTEM_DIR);
    if (!relative.empty() && *relative.begin() != "..")
        return true;
    const bfs::path json = bfs::path(file).replace_extension(".json"), info = bfs::path(file).replace_extension(".info");
    const std::string key = json.string();
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_own.count(key) != 0)
        return true;
    if (!is_there(json) && !is_there(info)) {
        s_own.insert(key);
        return true;
    }
    if (s_edits != 0 && (s_copied.count(key) != 0 || keep_copy(json, info))) {
        s_copied.insert(key);
        return true;
    }
    BOOST_LOG_TRIVIAL(warning) << "onslicer: left a shared preset file as it is: " << json.filename().string();
    return false;
}

bfs::path preset_temp_folder(const bfs::path &usual)
{
    if (!presets_shared())
        return usual;
    const bfs::path           folder = bfs::path(data_dir()) / "onslicer" / "preset-temp" / usual.lexically_relative(bfs::path(data_dir()) / PRESET_USER_DIR);
    boost::system::error_code ec;
    bfs::create_directories(folder.parent_path(), ec); // upstream only makes the last one, and tells the user when that fails
    return folder;
}

bool preset_fs::remove(const bfs::path &file) { return may_change_preset(file.string()) && bfs::remove(file); }

}} // namespace Slic3r::Onslicer
