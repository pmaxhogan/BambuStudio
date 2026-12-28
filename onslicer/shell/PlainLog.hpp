#ifndef ONSLICER_PLAIN_LOG_HPP
#define ONSLICER_PLAIN_LOG_HPP

// The fork's own log, <settings folder>/log/onslicer-app.log. Upstream encrypts its log for its own support, so nobody
// here can read it. One line per event, with the local time and the process id. For few and important events only.

#include <string>

#include <boost/filesystem/path.hpp>

namespace Onslicer {

// Opens the log. From 512 KB on it starts over, and the old one is kept as onslicer-app.old.log. Also notes when the
// program ends normally, and why when window_loop() of onslicer/process/Guard.hpp ends it.
void open_plain_log(const boost::filesystem::path &folder);
void plain_log(const std::string &text); // from any thread; does nothing before open_plain_log()

} // namespace Onslicer

#endif
