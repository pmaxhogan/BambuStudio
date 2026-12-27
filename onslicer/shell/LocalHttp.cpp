#include "LocalHttp.hpp"

#include <mutex>

#include <boost/asio/io_context.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "PlainLog.hpp"
#include "Trouble.hpp"

namespace Onslicer {

static int request_to(unsigned short port, const std::string &method, const std::string &target, const std::string &token,
                      const std::string &json_body, std::chrono::milliseconds timeout, std::string &reply, const std::string &challenge, bool &sending)
{
    namespace beast = boost::beast;
    namespace http  = beast::http;
    using tcp       = boost::asio::ip::tcp;

    boost::asio::io_context           context;
    beast::tcp_stream                 stream(context);
    beast::flat_buffer                buffer;
    http::request<http::string_body>  request;
    http::response<http::string_body> response;
    bool                              done = false;

    request.version(11);
    request.method_string(method);
    request.target(target);
    request.set(http::field::host, "127.0.0.1:" + std::to_string(port));
    if (!token.empty())
        request.set(http::field::authorization, "Bearer " + token);
    if (!challenge.empty())
        request.set("X-Onslicer-Challenge", challenge);
    request.set(http::field::connection, "close");
    if (!json_body.empty()) {
        request.set(http::field::content_type, "application/json");
        request.body() = json_body;
    }
    request.prepare_payload();

    stream.expires_after(timeout);
    stream.async_connect(tcp::endpoint(boost::asio::ip::address_v4::loopback(), port), [&](beast::error_code error) {
        if (error)
            return;
        sending = true;
        http::async_write(stream, request, [&](beast::error_code error, size_t) {
            if (error)
                return;
            http::async_read(stream, buffer, response, [&](beast::error_code error, size_t) { done = !error; });
        });
    });
    context.run();
    if (!done)
        return sending ? HTTP_NO_ANSWER : HTTP_NOT_SENT;
    reply = response.body();
    return int(response.result_int());
}

int local_http(unsigned short port, const std::string &method, const std::string &target, const std::string &token,
               const std::string &json_body, std::chrono::milliseconds timeout, std::string &reply, const std::string &challenge)
{
    // The engine is asked two times a second.
    static std::mutex mutex;
    static ToldOnce   told;
    bool              sending = false;
    try {
        const int                   code = request_to(port, method, target, token, json_body, timeout, reply, challenge, sending);
        std::lock_guard<std::mutex> lock(mutex);
        told.works();
        return code;
    } catch (const std::exception &problem) {
        std::lock_guard<std::mutex> lock(mutex);
        if (told.is_new(problem.what()))
            plain_log("no request to the engine: " + std::string(problem.what()));
        return sending ? HTTP_NO_ANSWER : HTTP_NOT_SENT;
    }
}

} // namespace Onslicer
