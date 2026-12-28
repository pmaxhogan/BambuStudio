#ifndef onslicer_process_Guard_hpp_
#define onslicer_process_Guard_hpp_

// For the outermost place of the fork's handlers and threads: every exception from in there is logged and told, and goes
// no further. A crash is no exception: it still ends the app.

#include <boost/log/core.hpp>
#include <boost/log/trivial.hpp>

#include <atomic>
#include <exception>
#include <string>
#include <utility>

namespace Slic3r { namespace Onslicer {

inline void log_failure(const char *what, const char *why) noexcept
{
    try {
        BOOST_LOG_TRIVIAL(error) << "onslicer: " << what << " failed: " << why;
    } catch (...) {} // nowhere left to say it
}

// Runs work(). True when it came to its end. If not, the reason is logged and failed(reason) can tell the user what did
// not happen. The objects of work() are gone by then. When failed() goes wrong too, that is logged. For any thread.
template<class Work, class Failed> bool guarded(const char *what, Work &&work, Failed &&failed) noexcept
{
    const auto report = [&](const char *why) noexcept {
        log_failure(what, why);
        try {
            failed(std::string(why));
        } catch (const std::exception &e) {
            log_failure("a message about a failure", e.what());
        } catch (...) {
            log_failure("a message about a failure", "unknown error");
        }
    };
    try {
        std::forward<Work>(work)();
        return true;
    } catch (const std::exception &e) {
        report(e.what());
    } catch (...) {
        report("unknown error");
    }
    return false;
}

// For places where there is nobody to tell.
template<class Work> bool guarded(const char *what, Work &&work) noexcept
{
    return guarded(what, std::forward<Work>(work), [](const std::string &) {});
}

// Gets the reason when window_loop() ends the app. For a log that is written at once.
inline std::atomic<void (*)(const char *)> last_words{ nullptr };

inline void log_the_end(const char *why) noexcept
{
    try {
        BOOST_LOG_TRIVIAL(error) << "onslicer: something failed while a window was open: " << why;
    } catch (...) {}
    try {
        if (const auto say = last_words.load()) say(why);
    } catch (...) {}
    try {
        boost::log::core::get()->flush(); // the line is not in the file yet
    } catch (...) {}
}

// For the one call that waits for the user or lets waiting events run: window_loop([&] { return dialog.ShowModal(); });
// Other work of the app runs in there. An exception of that work would leave the window half closed, and a guard around it
// would go on as if nothing had happened. The app ends here, with a line in the log if the exception comes this far; the
// system may end it before. Make the window before this call: what goes wrong there is for the guard.
template<class Loop> decltype(auto) window_loop(Loop &&loop) noexcept
{
    try {
        return std::forward<Loop>(loop)();
    } catch (const std::exception &e) {
        log_the_end(e.what());
    } catch (...) {
        log_the_end("unknown error");
    }
    std::terminate();
}

}} // namespace Slic3r::Onslicer

#endif // onslicer_process_Guard_hpp_
