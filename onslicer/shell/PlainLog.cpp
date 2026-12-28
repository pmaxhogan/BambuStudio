#include "PlainLog.hpp"

#include <algorithm>
#include <cctype>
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
};

// Never deleted: the last line is written while the program's other objects go away.
static PlainLog &the_log()
{
    static PlainLog *log = new PlainLog;
    return *log;
}

static bool is_separator(char c) { return c == '/' || c == '\\'; }

std::string without_names(std::string text, std::string home)
{
    // Both kinds of separators, and on Windows also small and capital letters, mean the same folder.
    const auto same = [](char a, char b) {
#ifdef _WIN32
        return (is_separator(a) && is_separator(b)) || std::tolower((unsigned char) a) == std::tolower((unsigned char) b);
#else
        return a == b;
#endif
    };
    while (!home.empty() && is_separator(home.back()))
        home.pop_back();
    for (auto at = text.begin(); !home.empty() && (at = std::search(at, text.end(), home.begin(), home.end(), same)) != text.end();) {
        const size_t begin = size_t(at - text.begin()), end = begin + home.size();
        // Not the folder of somebody whose name only begins the same.
        const bool   whole = end == text.size() || is_separator(text[end]) || std::strchr("\"' :;,)]", text[end]) != nullptr;
        if (whole)
            text.replace(begin, home.size(), "~");
        at = text.begin() + begin + 1;
    }
    for (const char *user : { "/user/", "\\user\\" })
        for (size_t at = 0; (at = text.find(user, at)) != std::string::npos;) {
            at += std::strlen(user);
            size_t end = at;
            while (end < text.size() && text[end] >= '0' && text[end] <= '9')
                ++end;
            if (end > at)
                text.replace(at, end - at, "*");
        }
    return text;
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

void plain_log(const std::string &text)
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
    log.file << head << without_names(text, home_folder()) << '\n' << std::flush;
}

void open_plain_log(const fs::path &folder)
{
    PlainLog &log = the_log();
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        if (log.file.is_open())
            log.file.close();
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
