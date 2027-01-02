#ifndef onslicer_handoff_ForkSettings_hpp_
#define onslicer_handoff_ForkSettings_hpp_

// Settings that only this fork has: <data_dir>/onslicer/settings.json. They are not in BambuStudio.conf, because the
// official app shares that file and rewrites it with what it knew when it started.
// Each part of the fork has one top-level key. A write keeps everything else that is in the file.

#include <nlohmann/json.hpp>

#include <boost/filesystem/path.hpp>

#include <functional>
#include <string>

namespace Slic3r { namespace Onslicer {

class ForkSettings
{
public:
    // `data_dir` is Slic3r::data_dir().
    explicit ForkSettings(const boost::filesystem::path &data_dir);

    // An empty object when there is no file, no such key, or the file cannot be read.
    nlohmann::json get(const std::string &section) const;
    std::string    get(const std::string &section, const std::string &key, const std::string &fallback) const;
    // true or false. Anything else reads as the fallback.
    bool           flag(const std::string &section, const std::string &key, bool fallback) const;

    // Reads the file, changes one value and replaces the file in one step. A file that is not JSON is kept as
    // settings.json.broken, the next one as settings.json.broken-2. False when nothing was written, also when the file is
    // there and cannot be read.
    bool set(const std::string &section, const std::string &key, const nlohmann::json &value) const;

    const boost::filesystem::path &file() const { return m_file; }

private:
    boost::filesystem::path m_file;
};

// A file that cannot be read is read a second time: it can be the very moment in which another copy of the app puts a new
// one in its place. This is what runs in between, a short wait. For tests, which put something else there.
std::function<void()> &before_second_read();

}} // namespace Slic3r::Onslicer

#endif // onslicer_handoff_ForkSettings_hpp_
