#ifndef ONSLICER_LOCAL_HTTP_HPP
#define ONSLICER_LOCAL_HTTP_HPP

#include <chrono>
#include <string>

namespace Onslicer {

// One request to a server on 127.0.0.1. Returns the HTTP status, or 0 when there was no answer in time.
// Without a token there is no Authorization header. challenge: see "health" in onslicer/bridge/protocol.json.
// Separate from Slic3r::Http, which adds the headers for the Bambu cloud to every request.
int local_http(unsigned short port, const std::string &method, const std::string &target, const std::string &token,
               const std::string &json_body, std::chrono::milliseconds timeout, std::string &reply, const std::string &challenge = {});

} // namespace Onslicer

#endif
