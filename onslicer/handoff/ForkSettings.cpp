#include "ForkSettings.hpp"

#include "../process/DiskFile.hpp"

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>

#include "libslic3r/onslicer/Json.hpp"

#include <chrono>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>

namespace Slic3r { namespace Onslicer {

namespace fs = boost::filesystem;
using nlohmann::json;

namespace {

enum class Found { Settings, Damaged, Unreadable };

// Once for each file and reason: the settings are read again and again.
void log_refused(const fs::path &file, Found found)
{
    static std::mutex            mutex;
    static std::set<std::string> logged[2];
    const std::lock_guard<std::mutex> lock(mutex);
    if (logged[found == Found::Damaged].insert(file.string()).second)
        BOOST_LOG_TRIVIAL(error) << (found == Found::Damaged ? "onslicer: settings.json is no JSON object, too deep or too long. The defaults are used." :
                                                               "onslicer: settings.json cannot be opened or read. The defaults are used.");
}

// `all` is always an object, an empty one when there is no file or when it is refused. Damaged: what is in the file is not
// a JSON object, too deep or too long. Unreadable: nobody knows what is in it.
Found look(const fs::path &file, json &all)
{
    all = json::object();
    boost::system::error_code ec;
    const fs::file_type       type = fs::status(file, ec).type();
    if (type == fs::file_not_found) return Found::Settings;
    if (type == fs::status_error) return Found::Unreadable;
    if (type == fs::directory_file) return Found::Damaged;
    fs::ifstream in(file, std::ios::binary | std::ios::ate);
    const std::streamoff size = in ? std::streamoff(in.tellg()) : -1;
    if (size < 0) return Found::Unreadable;
    if (size > std::streamoff(Recut::MaxJsonBytes)) return Found::Damaged;
    std::string text(size_t(size), '\0');
    if (!in.seekg(0) || !in.read(text.data(), size)) return Found::Unreadable;
    json read = Recut::parse_json(text);
    if (!read.is_object()) return Found::Damaged;
    all = std::move(read);
    return Found::Settings;
}

Found read(const fs::path &file, json &all)
{
    Found found = look(file, all);
    if (found == Found::Unreadable) {
        before_second_read()();
        found = look(file, all);
    }
    if (found != Found::Settings) log_refused(file, found);
    return found;
}

// settings.json.broken, or with a number when that one is taken by an earlier file.
fs::path name_for_broken(const fs::path &file)
{
    boost::system::error_code ec;
    fs::path                  broken = file;
    broken += ".broken";
    for (int n = 2; fs::is_regular_file(broken, ec); ++n) {
        broken = file;
        broken += ".broken-" + std::to_string(n);
    }
    return broken;
}

} // namespace

std::function<void()> &before_second_read()
{
    static std::function<void()> wait = [] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); };
    return wait;
}

ForkSettings::ForkSettings(const fs::path &data_dir) : m_file(data_dir / "onslicer" / "settings.json") {}

json ForkSettings::get(const std::string &section) const
{
    json all;
    read(m_file, all);
    const auto it = all.find(section);
    return it != all.end() && it->is_object() ? *it : json::object();
}

std::string ForkSettings::get(const std::string &section, const std::string &key, const std::string &fallback) const
{
    const json values = get(section);
    const auto it     = values.find(key);
    return it != values.end() && it->is_string() ? it->get<std::string>() : fallback;
}

bool ForkSettings::flag(const std::string &section, const std::string &key, bool fallback) const
{
    const json values = get(section);
    const auto it     = values.find(key);
    return it != values.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

bool ForkSettings::set(const std::string &section, const std::string &key, const json &value) const
{
    boost::system::error_code ec;
    fs::create_directories(m_file.parent_path(), ec);
    json        all;
    const Found found = read(m_file, all);
    const auto  not_saved = [&](const std::string &why) {
        BOOST_LOG_TRIVIAL(error) << "onslicer: the setting " << section << "." << key << " was not saved: " << why;
        return false;
    };
    if (found == Found::Unreadable) return not_saved("settings.json cannot be read"); // else its settings would be lost
    if (found == Found::Damaged) {
        const fs::path kept = name_for_broken(m_file);
        fs::rename(m_file, kept, ec);
        if (ec) return not_saved("the damaged settings.json cannot be renamed: " + ec.message()); // else it would be overwritten
        BOOST_LOG_TRIVIAL(warning) << "onslicer: the damaged settings file is kept as " << kept.filename().string();
    }
    if (!all[section].is_object())
        all[section] = json::object();
    all[section][key] = value;

    const fs::path temp = m_file.parent_path() / fs::unique_path("settings-%%%%%%%%.tmp");
    std::string    why;
    if (replace_file(m_file.native(), temp.native(), all.dump(2, ' ', false, json::error_handler_t::replace) + "\n", false, &why) == Written::No)
        return not_saved(why);
    return true;
}

}} // namespace Slic3r::Onslicer
