#ifndef onslicer_process_Guard_hpp_
#define onslicer_process_Guard_hpp_

// For the outermost place of the fork's handlers and threads: whatever goes wrong in there is logged and told, and goes
// no further.

#include <boost/log/trivial.hpp>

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

}} // namespace Slic3r::Onslicer

#endif // onslicer_process_Guard_hpp_
