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

// The text as it goes into the log. The error of a file has its whole path in it, and people send this log to others. So
// the user's own folder becomes "~". What comes behind "Users" or "home", a folder in "media", a number in "user" and what
// looks like a mail address become "*". The rest of a path stays. The name of a file goes only when it stands directly in
// "Users" or "home", or looks like an address: "icon@2x.png" does, "part@0.2mm.3mf" does not.
std::string without_names(const std::string &text, std::string home);

} // namespace Onslicer

#endif
