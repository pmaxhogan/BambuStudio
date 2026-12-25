#include "ForkSettings.hpp"

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>

namespace Slic3r { namespace Onslicer {

namespace fs = boost::filesystem;
using nlohmann::json;

namespace {

// Discarded when the file is there but is not a JSON object.
json read(const fs::path &file)
{
    boost::system::error_code ec;
    if (!fs::exists(file, ec))
        return json::object();
    fs::ifstream in(file, std::ios::binary);
    json         all = json::parse(in, nullptr, false);
    return all.is_object() ? all : json(json::value_t::discarded);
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
