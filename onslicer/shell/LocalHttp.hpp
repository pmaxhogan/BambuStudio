#ifndef ONSLICER_LOCAL_HTTP_HPP
#define ONSLICER_LOCAL_HTTP_HPP

#include <chrono>
#include <string>

namespace Onslicer {

// What local_http() returns when there is no HTTP status.
enum { HTTP_NOT_SENT = 0,   // nobody is there, or no request could be made, such as without a free file number
       HTTP_NO_ANSWER = -1  // no whole answer in time. The other side may have got the request
};

// One request to a server on 127.0.0.1. Returns the HTTP status, or one of the two above. Never throws.
// Without a token there is no Authorization header. challenge: see "health" in onslicer/bridge/protocol.json.
// The fork's own small client: it sends only the headers named here.
int local_http(unsigned short port, const std::string &method, const std::string &target, const std::string &token,
               const std::string &json_body, std::chrono::milliseconds timeout, std::string &reply, const std::string &challenge = {});

} // namespace Onslicer

#endif
