#include "Files.hpp"

#include "Zip.hpp"

#include <algorithm>
#include <array>
#include <boost/filesystem.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <openssl/sha.h>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX // or there is no std::max
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = boost::filesystem;

namespace Onslicer {

std::string read_file(const std::string &path)
{
    boost::nowide::ifstream in(path, std::ios::binary);
    if (!in) {
        check_path(path);
        throw Error("cannot read " + path);
    }
    std::string out{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    if (in.bad())
        throw Error("cannot read " + path);
    return out;
}

void write_file(const std::string &path, const std::string &content)
{
    boost::nowide::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), std::streamsize(content.size()));
    out.close();
    if (!out)
        throw Error("cannot write " + path);
}

std::string sha256(const std::string &content)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest;
    SHA256(reinterpret_cast<const unsigned char *>(content.data()), content.size(), digest.data());
    std::string out;
    for (const unsigned char byte : digest) {
        out += "0123456789abcdef"[byte >> 4];
        out += "0123456789abcdef"[byte & 15];
    }
    return out;
}

static const char *const TempFolderPattern = "onslicer-%%%%-%%%%-%%%%-%%%%";
static const char *const FinishedPattern   = ".%%%%%%%%.onslicer-tmp";
static const char *const StampPattern      = "########T######Z-##"; // of a backup, before its extension

// "%" is a hexadecimal digit, "#" a decimal one, and the rest stands for itself.
static bool matches(const std::string &text, const std::string &pattern)
{
    return text.size() == pattern.size() && std::equal(text.begin(), text.end(), pattern.begin(), [](char c, char p) {
               const bool digit = c >= '0' && c <= '9';
               return p == '#' ? digit : p == '%' ? digit || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') : c == p;
           });
}
static bool matches(const std::string &text, const std::string &start, const std::string &pattern)
{
    return text.compare(0, start.size(), start) == 0 && matches(text.substr(std::min(start.size(), text.size())), pattern);
}

TempFolder::TempFolder()
{
    const fs::path path = fs::temp_directory_path() / fs::unique_path(TempFolderPattern);
    if (!fs::create_directory(path))
        throw Error("cannot create a temporary folder");
    fs::permissions(path, fs::owner_all);
    m_path = path.string();
}

TempFolder::~TempFolder()
{
    boost::system::error_code ec;
    fs::remove_all(m_path, ec);
}

std::string temporary_name(const std::string &project)
{
    const fs::path path(project);
    return (path.parent_path() / ("." + path.stem().string() + fs::unique_path(FinishedPattern).string())).string();
}

// In UTF-16 units, which is what Windows counts: two for each character with four bytes in UTF-8, one for all others.
static size_t utf16_length(const std::string &text)
{
    size_t out = 0;
    for (const char c : text)
        out += (c & 0xC0) == 0x80 ? 0 : (c & 0xF8) == 0xF0 ? 2 : 1;
    return out;
}
static size_t length_of(const fs::path &path) { return utf16_length(fs::absolute(path).string()); }

static std::string too_long(const char *what, size_t length, size_t limit)
{
    return std::string(what) + " has " + std::to_string(length) + " characters, and Windows allows " + std::to_string(limit);
}

void check_path(const std::string &path, size_t limit)
{
    if (path.rfind("\\\\?\\", 0) == 0)
        return; // this form has no limit
    if (const size_t length = length_of(path); limit != 0 && length > limit)
        throw Error(too_long("the path of a file", length, limit) + ": move it to a folder with a shorter path");
}

void check_paths_to_write(const std::string &project, bool in_place, const std::string &backup_folder, size_t limit)
{
    if (limit == 0 || project.rfind("\\\\?\\", 0) == 0)
        return;
    check_path(project, limit);
    if (const size_t length = length_of(temporary_name(project)); length > limit)
        throw Error(too_long("the path of the temporary file beside the project", length, limit) + ": move the project to a folder with a shorter path");
    if (!in_place)
        return;
    const fs::path target(project);
    const fs::path folder = backup_folder.empty() ? target.parent_path() / ".onslicer" / "backups" : fs::path(backup_folder);
    // <stem>.20260102T030405Z-00.3mf, see also backup_prefix(). And a folder must leave room for a name of 12 characters.
    const size_t length = std::max(length_of(folder) + 1 + utf16_length(target.stem().string()) + (backup_folder.empty() ? 24 : 33), length_of(folder) + 12);
    if (length > limit)
        throw Error(too_long("the path of the backup", length, limit) + ": give a folder with a shorter path as --backup-dir, or move the project");
}

// The new content must be on the disk before the rename is, or a power cut can leave an empty project.
static void flush_to_disk(const std::string &path)
{
#ifdef _WIN32
    const HANDLE file = CreateFileW(fs::path(path).wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool   ok   = file != INVALID_HANDLE_VALUE && FlushFileBuffers(file);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
#else
    const int  file = ::open(path.c_str(), O_RDONLY);
    const bool ok   = file >= 0 && ::fsync(file) == 0;
    if (file >= 0)
        ::close(file);
#endif
    if (!ok)
        throw Error("cannot flush " + path);
}

static bool rename_new(const std::string &from, const std::string &to)
{
#ifdef _WIN32
    if (MoveFileExW(fs::path(from).wstring().c_str(), fs::path(to).wstring().c_str(), MOVEFILE_WRITE_THROUGH))
        return true;
    if (const DWORD error = GetLastError(); error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS)
        throw Error("cannot write " + to);
    return false;
#else
    if (::link(from.c_str(), to.c_str()) == 0) {
        ::unlink(from.c_str());
        return true;
    }
    if (errno == EEXIST)
        return false;
    // Not every file system can do that.
    if (fs::exists(to))
        return false;
    fs::rename(from, to);
    return true;
#endif
}

void place_new_project(const std::string &finished, const std::string &output)
{
    flush_to_disk(finished);
    if (!rename_new(finished, output))
        throw Error("the output file exists already");
}

static fs::path backups_of(const fs::path &target, const std::string &backup_folder)
{
    return backup_folder.empty() ? target.parent_path() / ".onslicer" / "backups" : fs::path(backup_folder);
}

// Projects with the same name from several folders can share a folder that the caller gives.
static std::string backup_prefix(const fs::path &target, const std::string &backup_folder)
{
    return target.stem().string() + "." + (backup_folder.empty() ? "" : sha256(target.parent_path().string()).substr(0, 8) + ".");
}

static std::vector<fs::path> entries_of(const fs::path &folder, const std::function<bool(const std::string &)> &is_wanted)
{
    std::vector<fs::path>     out;
    boost::system::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (is_wanted(it->path().filename().string()))
            out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

// A backup has its name only when it is complete. A full disk must not leave something that looks like one.
static std::string write_backup(const fs::path &folder, const std::string &prefix, const std::string &content)
{
    char              stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", std::gmtime(&now));
    // One second can see several updates. The number goes on after the last one, as the names say which backup is older.
    const std::vector<fs::path> same = entries_of(folder, [&](const std::string &name) { return matches(name, prefix + stamp, "-##.3mf"); });
    for (int i = same.empty() ? 0 : std::atoi(same.back().stem().string().substr(prefix.size() + std::strlen(stamp) + 1).c_str()) + 1; i < 100; ++i) {
        const std::string name = (folder / (prefix + stamp + "-" + (i < 10 ? "0" : "") + std::to_string(i))).string(), part = name + ".tmp";
        if (fs::exists(name + ".3mf") || fs::exists(part))
            continue;
        try {
            write_file(part, content);
            flush_to_disk(part);
            if (read_file(part) != content)
                throw Error("cannot write " + part);
            if (rename_new(part, name + ".3mf"))
                return name + ".3mf";
            fs::remove(part);
        } catch (...) {
            boost::system::error_code ec;
            fs::remove(part, ec);
            throw;
        }
    }
    throw Error("there are too many backups of this second in " + folder.string());
}

void remove_leftovers(const std::string &project, const std::string &backup_folder)
{
    const auto remove_old = [](const std::vector<fs::path> &found, fs::file_type type) {
        for (const fs::path &path : found) {
            boost::system::error_code ec;
            const bool                right = fs::symlink_status(path, ec).type() == type;
            const std::time_t         time  = fs::last_write_time(path, ec);
            if (right && !ec && time < std::time(nullptr) - 24 * 3600)
                fs::remove_all(path, ec);
        }
    };
    const fs::path    target(project);
    const std::string prefix = backup_prefix(target, backup_folder);
    remove_old(entries_of(target.parent_path().empty() ? "." : target.parent_path(), [&](const std::string &name) { return matches(name, "." + target.stem().string(), FinishedPattern); }), fs::regular_file);
    remove_old(entries_of(backups_of(target, backup_folder), [&](const std::string &name) { return matches(name, prefix, std::string(StampPattern) + ".tmp"); }), fs::regular_file);
    boost::system::error_code ec;
    if (const fs::path temp = fs::temp_directory_path(ec); !ec)
        remove_old(entries_of(temp, [](const std::string &name) { return matches(name, TempFolderPattern); }), fs::directory_file);
}

std::string replace_project(const std::string &finished, const std::string &project, const std::string &expected_sha256, const SaveOptions &options)
{
    const fs::path target = fs::canonical(project); // a link stays a link
    const fs::path folder = backups_of(target, options.backup_folder);
    fs::create_directories(folder);
    fs::permissions(finished, fs::status(target).permissions());
    flush_to_disk(finished);
    const std::string content = read_file(target.string());
    if (sha256(content) != expected_sha256)
        throw ProjectChangedError();
    const std::string prefix = backup_prefix(target, options.backup_folder);
    const std::string backup = write_backup(folder, prefix, content);
    try {
        if (options.before_replace)
            options.before_replace();
        // To write the backup can take a moment, too.
        if (read_file(target.string()) != content)
            throw ProjectChangedError();
        fs::rename(finished, target);
    } catch (...) {
        // Or failures would push out the backups of real updates.
        boost::system::error_code ec;
        fs::remove(backup, ec);
        throw;
    }

    if (options.keep_backups > 0) {
        const std::vector<fs::path> old = entries_of(folder, [&](const std::string &name) { return matches(name, prefix, std::string(StampPattern) + ".3mf"); });
        boost::system::error_code   ec;
        for (size_t i = 0; i + size_t(options.keep_backups) < old.size(); ++i)
            if (old[i] != backup) // the clock may have been set back
                fs::remove(old[i], ec);
    }
    return backup;
}

} // namespace Onslicer
