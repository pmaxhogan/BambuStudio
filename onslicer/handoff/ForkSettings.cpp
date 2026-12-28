#include "ForkSettings.hpp"

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>

#include "libslic3r/onslicer/Json.hpp"

#include <iterator>
#include <mutex>
#include <set>
#include <string>

namespace Slic3r { namespace Onslicer {

namespace fs = boost::filesystem;
using nlohmann::json;

namespace {

// Once for each file: the settings are read again and again.
void log_refused(const fs::path &file)
{
    static std::mutex            mutex;
    static std::set<std::string> logged;
    const std::lock_guard<std::mutex> lock(mutex);
    if (logged.insert(file.string()).second)
        BOOST_LOG_TRIVIAL(error) << "onslicer: settings.json is no JSON object, too deep or too long. The defaults are used.";
}

// Discarded when the file is there but is not a JSON object, too deep or too long.
json read(const fs::path &file)
{
    boost::system::error_code ec;
    if (!fs::exists(file, ec))
        return json::object();
    json all(json::value_t::discarded);
    if (const auto size = fs::file_size(file, ec); !ec && size <= Recut::MaxJsonBytes) {
        fs::ifstream in(file, std::ios::binary);
        all = Recut::parse_json(std::string(std::istreambuf_iterator<char>(in), {}));
    }
    if (all.is_object())
        return all;
    log_refused(file);
    return json(json::value_t::discarded);
}

} // namespace

ForkSettings::ForkSettings(const fs::path &data_dir) : m_file(data_dir / "onslicer" / "settings.json") {}

json ForkSettings::get(const std::string &section) const
{
    const json all = read(m_file);
    const auto it  = all.is_object() ? all.find(section) : all.end();
    return all.is_object() && it != all.end() && it->is_object() ? *it : json::object();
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
    json all = read(m_file);
    if (all.is_discarded()) {
        fs::path broken = m_file;
        fs::rename(m_file, broken += ".broken", ec);
        if (ec) return false; // else it would be overwritten
        all = json::object();
    }
    if (!all[section].is_object())
        all[section] = json::object();
    all[section][key] = value;

    const fs::path temp = m_file.parent_path() / fs::unique_path("settings-%%%%%%%%.tmp");
    {
        fs::ofstream out(temp, std::ios::binary);
        out << all.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
        out.close();
        if (!out) {
            fs::remove(temp, ec);
            return false;
        }
    }
    fs::rename(temp, m_file, ec); // replaces the old file on Windows too
    if (!ec)
        return true;
    boost::system::error_code ignored;
    fs::remove(temp, ignored);
    return false;
}

}} // namespace Slic3r::Onslicer
