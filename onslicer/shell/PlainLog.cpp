#include "PlainLog.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/nowide/cstdlib.hpp>

#include "onslicer/process/Guard.hpp"

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace Onslicer {

namespace fs = boost::filesystem;

struct PlainLog
{
    std::mutex   mutex;
    fs::ofstream file;
    std::string  home;
};

// Never deleted: the last line is written while the program's other objects go away.
static PlainLog &the_log()
{
    static PlainLog *log = new PlainLog;
    return *log;
}

static bool is_separator(char c) { return c == '/' || c == '\\'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
static bool in_name(char c) { return is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'z') || c == '_' || c == '-' || (unsigned char) c > 127; }

// Whether text has word at this place, in any capitals and with any separators. On Linux that can mean another folder, and
// then a name too many is taken out.
static bool has_at(const std::string &text, size_t at, const std::string &word)
{
    if (word.size() > text.size() - at)
        return false;
    for (size_t i = 0; i < word.size(); ++i)
        if (lower(text[at + i]) != lower(word[i]) && !(is_separator(text[at + i]) && is_separator(word[i])))
            return false;
    return true;
}

// The name of the folder in front of the entry that begins here is word.
static bool is_in(const std::string &text, size_t entry, const std::string &word)
{
    size_t end = entry;
    while (end > 0 && is_separator(text[end - 1]))
        --end;
    return end < entry && end > word.size() && is_separator(text[end - word.size() - 1]) && has_at(text, end - word.size(), word);
}

static bool is_letter(char c) { return in_name(c) && !is_digit(c) && c != '_' && c != '-'; }

// Where the mail address ends whose "@" is here. The place of the "@" when there is no name of a server behind it: that has a
// full stop with two letters behind it, and "part@0.2mm.3mf" has not.
static size_t end_of_address(const std::string &text, size_t at)
{
    size_t end = at + 1, dot = 0;
    for (; end < text.size() && ((in_name(text[end]) && text[end] != '_') || text[end] == '.'); ++end)
        if (text[end] == '.' && end > at + 1 && end + 2 < text.size() && is_letter(text[end + 1]) && is_letter(text[end + 2]))
            dot = end;
    while (end > at + 1 && text[end - 1] == '.') // of the sentence
        --end;
    return dot == 0 ? at : end;
}

std::string without_names(const std::string &text, std::string home)
{
    while (!home.empty() && is_separator(home.back()))
        home.pop_back();
    // One pass that only appends, because nobody knows how long the text of an error can get.
    std::string out;
    out.reserve(text.size());
    for (size_t at = 0; at < text.size();) {
        if (!home.empty() && has_at(text, at, home)) {
            const size_t end = at + home.size();
            // Not the folder of somebody whose name only begins the same. A full stop can end a sentence or go on with a name.
            const size_t next = end < text.size() && text[end] == '.' ? end + 1 : end;
            if (next >= text.size() || !in_name(text[next])) {
                out += '~';
                at = end;
                continue;
            }
        }
        if (at > 0 && is_separator(text[at - 1]) && !is_separator(text[at])) {
            size_t     end   = at;
            const bool media = is_in(text, at, "media");
            if (media || is_in(text, at, "users") || is_in(text, at, "home")) // whoever it is, and however it is spelled
                while (end < text.size() && !is_separator(text[end]) && std::strchr("\"<>|?*:\r\n", text[end]) == nullptr)
                    ++end;
            else if (is_in(text, at, "user"))
                while (end < text.size() && is_digit(text[end]))
                    ++end;
            // People have folders called "Media", so there a name is only taken out when it is that of a folder. After a space
            // the separator begins another path.
            if (media && (end == text.size() || !is_separator(text[end]) || text[end - 1] == ' '))
                end = at;
            if (end > at) {
                out += '*';
                at = end;
                continue;
            }
        }
        if (text[at] == '@') {
            // The folder of a cloud drive has the address of its account in its name.
            const auto   in_address = [](char c) { return in_name(c) || c == '.' || c == '+' || c == '%'; };
            const size_t end        = end_of_address(text, at);
            if (end > at && !out.empty() && in_address(out.back())) {
                while (!out.empty() && in_address(out.back()))
                    out.pop_back();
                out += '*';
                at = end;
                continue;
            }
        }
        out += text[at++];
    }
    return out;
}

static std::string home_folder()
{
#ifdef _WIN32
    const char *home = boost::nowide::getenv("USERPROFILE");
#else
    const char *home = boost::nowide::getenv("HOME");
#endif
    return home == nullptr ? std::string() : std::string(home);
}

static void write_line(const std::string &text)
{
    PlainLog                   &log = the_log();
    std::lock_guard<std::mutex> lock(log.mutex);
    if (!log.file.is_open())
        return;
    const auto        now    = std::chrono::system_clock::now();
    const std::time_t second = std::chrono::system_clock::to_time_t(now);
    const int         milli  = int(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    std::tm           time   = {};
#ifdef _WIN32
    localtime_s(&time, &second);
    const int pid = _getpid();
#else
    localtime_r(&second, &time);
    const int pid = int(getpid());
#endif
    char head[64];
    const size_t size = std::strftime(head, sizeof(head), "%Y-%m-%d %H:%M:%S", &time);
    std::snprintf(head + size, sizeof(head) - size, ".%03d [%d] ", milli, pid);
    log.file << head << without_names(text, log.home) << '\n' << std::flush;
}

void plain_log(const std::string &text) noexcept
{
    Slic3r::Onslicer::guarded("a line in the fork's log", [&] { write_line(text); });
}

void open_plain_log(const fs::path &folder)
{
    PlainLog &log = the_log();
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        if (log.file.is_open())
            log.file.close();
        log.home = home_folder(); // here and not at each line, because a line can come from any thread
        boost::system::error_code ec;
        const fs::path            path = folder / "onslicer-app.log";
        fs::create_directories(folder, ec);
        const auto size = fs::file_size(path, ec);
        if (!ec && size > 512 * 1024)
            fs::rename(path, folder / "onslicer-app.old.log", ec);
        log.file.open(path, std::ios::app | std::ios::binary);
    }
    Slic3r::Onslicer::last_words = [](const char *why) { plain_log(std::string("something failed while a window was open: ") + why + ". The app ends."); };
    static const bool at_exit = [] { return std::atexit([] { plain_log("the program ends"); }) == 0; }();
    (void) at_exit;
}

} // namespace Onslicer
