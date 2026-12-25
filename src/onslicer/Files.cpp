#include "Files.hpp"

#include "Zip.hpp"

#include <algorithm>
#include <array>
#include <boost/filesystem.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>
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

TempFolder::TempFolder()
{
    const fs::path path = fs::temp_directory_path() / fs::unique_path("onslicer-%%%%-%%%%-%%%%-%%%%");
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
    return (path.parent_path() / ("." + path.stem().string() + fs::unique_path(".%%%%%%%%.onslicer-tmp").string())).string();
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
    // <stem>.20260102T030405Z-00.3mf, and a folder must leave room for a name of 12 characters.
    const size_t length = std::max(length_of(folder) + 1 + utf16_length(target.stem().string()) + 24, length_of(folder) + 12);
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

std::string replace_project(const std::string &finished, const std::string &project, const std::string &expected_sha256, const SaveOptions &options)
{
    const fs::path target = fs::canonical(project); // a link stays a link
    const fs::path folder = options.backup_folder.empty() ? target.parent_path() / ".onslicer" / "backups" : fs::path(options.backup_folder);
    fs::create_directories(folder);

    char              stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", std::gmtime(&now));
    const std::string prefix = target.stem().string() + ".";
    // One second can see two updates.
    fs::path backup;
    for (int i = 0; backup.empty() || fs::exists(backup); ++i)
        backup = folder / (prefix + stamp + "-" + (i < 10 ? "0" : "") + std::to_string(i) + ".3mf");

    fs::permissions(finished, fs::status(target).permissions());
    flush_to_disk(finished);
    const std::string content = read_file(target.string());
    if (sha256(content) != expected_sha256)
        throw ProjectChangedError();
    write_file(backup.string(), content);
    flush_to_disk(backup.string());
    if (options.before_replace)
        options.before_replace();
    // To write the backup can take a moment, too.
    if (read_file(target.string()) != content)
        throw ProjectChangedError();
    fs::rename(finished, target);

    if (options.keep_backups > 0) {
        std::vector<fs::path>     old;
        boost::system::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
            if (ec)
                break;
            // Exactly the names made above: <stem>.20260102T030405Z-00.3mf
            const std::string name = it->path().filename().string();
            if (name.size() != prefix.size() + 23 || name.compare(0, prefix.size(), prefix) != 0)
                continue;
            const std::string pattern = "########T######Z-##.3mf";
            bool              match   = true;
            for (size_t i = 0; i < pattern.size(); ++i) {
                const char c = name[prefix.size() + i];
                match &= pattern[i] == '#' ? c >= '0' && c <= '9' : c == pattern[i];
            }
            if (match)
                old.push_back(it->path());
        }
        std::sort(old.begin(), old.end());
        for (size_t i = 0; i + size_t(options.keep_backups) < old.size(); ++i)
            fs::remove(old[i], ec);
    }
    return backup.string();
}

} // namespace Onslicer
