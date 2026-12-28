#ifndef onslicer_process_DiskFile_hpp_
#define onslicer_process_DiskFile_hpp_

// Small files that must not be there in part, also when the computer stops in the middle: the fork's settings and the text
// beside the app. Only this header, so that programs without the rest of the app can use it.

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Slic3r { namespace Onslicer {

// An open file, or on macOS and Linux an open folder. False when that failed. True also for a disk that never can.
inline bool flush_to_disk(int file)
{
#ifdef _WIN32
    // Not _commit(): its documentation does not say where the system's error is after it.
    if (FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(file)))) return true;
    const DWORD error = GetLastError();
    return error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED; // this disk never can. That must not stop all writing.
#else
#ifdef __APPLE__
    if (fcntl(file, F_FULLFSYNC) == 0) return true; // fsync() may leave it in the disk's own memory. Not every disk format has this.
#endif
    return fsync(file) == 0 || errno == EINVAL || errno == ENOTSUP; // the last two: this disk never can. That must not stop all writing.
#endif
}

// What is called to flush. For tests, which put something else there.
inline std::function<bool(int)> &disk_flush()
{
    static std::function<bool(int)> flush = flush_to_disk;
    return flush;
}

// For the log: what the system said last.
inline std::string system_error_text()
{
#ifdef _WIN32
    return "error " + std::to_string(GetLastError());
#else
    return std::generic_category().message(errno);
#endif
}

enum class Written
{
    No,
    InPlace, // all of it is in its place, but it may be lost when the computer stops now
    OnDisk,  // as far as this disk can
};

// Writes the file itself, not in one step. After No there may be a part of it. `as_text`: with the line ends of the system.
// `why` is set when it is not OnDisk.
inline Written write_and_flush(const std::filesystem::path &file, const std::string &text, bool as_text, std::string *why = nullptr)
{
#ifdef _WIN32
    const std::unique_ptr<FILE, int (*)(FILE *)> out(_wfopen(file.c_str(), as_text ? L"w" : L"wb"), std::fclose);
    const int                                    number = out ? _fileno(out.get()) : -1;
#else
    const std::unique_ptr<FILE, int (*)(FILE *)> out(std::fopen(file.c_str(), as_text ? "w" : "wb"), std::fclose);
    const int                                    number = out ? fileno(out.get()) : -1;
#endif
    if (!out || std::fwrite(text.data(), 1, text.size(), out.get()) != text.size() || std::fflush(out.get()) != 0) {
        if (why) *why = "a new file cannot be written: " + std::generic_category().message(errno);
        return Written::No;
    }
    if (disk_flush()(number)) return Written::OnDisk;
    if (why) *why = "the new file cannot be flushed to the disk: " + system_error_text();
    return Written::InPlace;
}

// Writes `part`, a name in the same folder, and puts it into the place of `file` in one step when it is on the disk, as far
// as this disk can. After No, `file` is as it was, `part` is gone, and `why` says why.
inline Written replace_file(const std::filesystem::path &file, const std::filesystem::path &part, const std::string &text, bool as_text = false, std::string *why = nullptr)
{
    Written written = Written::No;
    if (write_and_flush(part, text, as_text, why) == Written::OnDisk) {
#ifdef _WIN32
        // Another program, such as a virus scanner, may have the new file open for a moment.
        for (int i = 0; i <= 10 && written == Written::No; ++i) {
            if (i > 0) Sleep(100);
            if (MoveFileExW(part.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) written = Written::OnDisk;
        }
#else
        if (std::rename(part.c_str(), file.c_str()) == 0) {
            const int folder = open(file.parent_path().c_str(), O_RDONLY);
            written          = folder >= 0 && disk_flush()(folder) ? Written::OnDisk : Written::InPlace;
            if (folder >= 0) close(folder);
        }
#endif
        if (why && written == Written::No) *why = "the new file cannot take the place of the old one: " + system_error_text();
    }
    std::error_code ec;
    if (written == Written::No) std::filesystem::remove(part, ec);
    return written;
}

}} // namespace Slic3r::Onslicer

#endif // onslicer_process_DiskFile_hpp_
