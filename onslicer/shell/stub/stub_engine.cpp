// Stands in for the Onshape engine in tests, and in the app until the real one is there.
// Follows onslicer/bridge/protocol.json. The first argument may name a way to misbehave.

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <process.h>
#define onslicer_getpid _getpid
#else
#include <unistd.h>
#define onslicer_getpid getpid
#endif

#include <boost/asio/io_context.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#ifdef _WIN32
#include <windows.h>
#endif

#include "onslicer/shell/EngineHost.hpp"

namespace beast = boost::beast;
namespace http  = beast::http;
using tcp       = boost::asio::ip::tcp;

static const char *const PAGE = R"page(<!doctype html>
<html><head><meta charset="utf-8"><title>Onshape</title><style>
:root { color-scheme: light dark; font: 14px system-ui, sans-serif }
body { margin: 2rem; max-width: 46rem } button { margin: .25rem .25rem .25rem 0 } pre { white-space: pre-wrap }
</style></head><body>
<h1>Onshape</h1>
<p>Placeholder page. It tries out the connection between this tab and the app.</p>
<p><input id="path" size="60" placeholder="Absolute path of a project file"></p>
<p>
<button onclick="send('host.openProject', {path: path.value})">Open project</button>
<button onclick="send('host.notify', {level: 'info', title: 'Test', text: 'Hello from the tab'})">Notify</button>
<button onclick="setTimeout(() => send('host.focus', {}), 3000)">Focus in 3 s</button>
<button onclick="send('host.updatesAvailable', {count: 2, projects: []})">2 updates</button>
<button onclick="send('host.updatesAvailable', {count: 0, projects: []})">No updates</button>
</p>
<pre id="log"></pre>
<script>
const token = new URLSearchParams(location.hash.slice(1)).get('token');
const path = document.getElementById('path'), log = document.getElementById('log');
const say = text => { log.textContent = text + '\n' + log.textContent; };
let next = 1;
function send(type, payload) { window.wx.postMessage(JSON.stringify({v: 1, id: 'p' + next++, type, payload})); }
const api = (path, body) => fetch(path, {method: body ? 'POST' : 'GET', body, headers: {Authorization: 'Bearer ' + token}});
window.onslicerHost = { receive(message) { say(JSON.stringify(message)); api('/api/stub/log', JSON.stringify(message)); } };
api('/api/health').then(r => r.json()).then(async h => {
  say('engine ' + h.version);
  send('host.ready', {});
  for (const m of await (await api('/api/stub/messages')).json()) send(m.type, m.payload);
}).catch(e => say(String(e)));
</script></body></html>)page";

int main(int argc, char **argv)
{
    const std::string mode = argc > 1 ? argv[1] : "serve";
    std::string       token;
    if (!std::getline(std::cin, token) || token.size() != 64)
        return 2;
    std::cerr << "stub engine started, mode " << mode << std::endl;
    if (mode == "die")
        return 3;

    // The engine ends when the app does.
    std::thread([mode] {
        std::string line;
        while (std::getline(std::cin, line)) {}
        if (mode != "ignore-eof")
            std::_Exit(0);
    }).detach();
    if (mode == "silent")
        std::this_thread::sleep_for(std::chrono::hours(1));
    if (mode == "endless") // no line end, as fast as it can
        while (true)
            std::cout << std::string(4096, 'x') << std::flush;
    if (mode == "closed") {
#ifdef _WIN32
        CloseHandle(GetStdHandle(STD_OUTPUT_HANDLE));
#else
        close(1);
#endif
        std::this_thread::sleep_for(std::chrono::hours(1));
    }
    if (mode == "garbage") {
        std::cout << "hello" << std::endl;
        std::this_thread::sleep_for(std::chrono::hours(1));
    }

    boost::asio::io_context context;
    tcp::acceptor           acceptor(context, { boost::asio::ip::address_v4::loopback(), 0 });
    std::cout << "{\"protocol\":" << (mode == "other-protocol" ? 99 : 1) << std::flush;
    if (mode == "two-pieces")
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::cout << ",\"port\":" << acceptor.local_endpoint().port() << (mode == "old" ? "" : ",\"proof\":true,\"dataDir\":\"/stub/data\"")
              << ",\"version\":\"stub\"}" << std::endl;
    std::atomic<bool> chat_done{ false };
    if (mode == "chatty") // far more than fits into a pipe
        std::thread([&chat_done] {
            for (int i = 0; i < 20000; ++i)
                std::cout << "this line should not be here\n";
            std::cout.flush();
            chat_done = true;
        }).detach();

    std::string project; // the open one, as the app told it
    while (true) {
        beast::error_code                 error;
        tcp::socket                       socket(context);
        beast::flat_buffer                buffer;
        http::request<http::string_body>  request;
        http::response<http::string_body> reply;
        acceptor.accept(socket, error);
        if (error)
            continue;
        http::read(socket, buffer, request, error);
        if (error)
            continue;
        const std::string target(request.target());
        const bool        allowed = request[http::field::authorization] == "Bearer " + token;
        if (mode == "impostor" && allowed)
            std::cerr << "got the token" << std::endl;
        reply.version(request.version());
        reply.keep_alive(false);
        reply.set(http::field::content_type, "application/json");
        if (target == "/" || target.rfind("/?", 0) == 0) {
            reply.set(http::field::content_type, "text/html; charset=utf-8");
            reply.body() = PAGE;
        } else if (target == "/api/health" && !request["X-Onslicer-Challenge"].empty()) {
            const std::string key = mode == "impostor" ? std::string(64, '0') : token; // that one did not get it
            reply.body() = "{\"ok\":true,\"protocol\":1,\"proof\":\"" + Onslicer::engine_proof(key, std::string(request["X-Onslicer-Challenge"])) + "\"}";
        } else if (!allowed) {
            reply.result(http::status::unauthorized);
            reply.body() = "{}";
        } else if (target == "/api/health")
            reply.body() = "{\"ok\":true,\"protocol\":1,\"version\":\"stub\",\"pid\":" + std::to_string(onslicer_getpid()) + "}";
        else if (target == "/api/host/web-check" && request.method() == http::verb::post)
            reply.body() = request.body();
        else if (target == "/api/host/open-project" && request.method() == http::verb::post) {
            project      = request.body();
            std::cerr << "project " << project << std::endl;
            reply.body() = "{}";
        } else if (target == "/api/host/status" && mode != "old") {
            // Finds one newer part as soon as a project with a file is open, or one for each link with a part, once it is told the links.
            // With ONSLICER_STUB_FRONT=<n> it wants to be shown from the n-th answer on.
            static int   answers = 0;
            const char * from    = std::getenv("ONSLICER_STUB_FRONT");
            const std::string front = from != nullptr && ++answers >= std::atoi(from) ? ",\"toFront\":1" : ",\"toFront\":0";
            const size_t start = project.find("\"path\":\"");
            const size_t end   = start == std::string::npos ? start : project.find('"', start + 8);
            const auto times = [](const std::string &text, const char *what) {
                int count = 0;
                for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
                    ++count;
                return count;
            };
            const size_t without = project.find("\"withoutPart\":");
            const int    found   = without == std::string::npos ? 1 : times(project, "\"id\":\"") - times(project.substr(without), "\"l_");
            const std::string count = std::to_string(found);
            reply.body()       = (end == std::string::npos || found == 0 ? "{\"updatesAvailable\":0,\"perProject\":[]" :
                                                             "{\"updatesAvailable\":" + count + ",\"perProject\":[{" + project.substr(start, end - start + 1) + ",\"count\":" + count + "}]") + front + "}";
        } else if (target == "/api/stub/messages") {
            // For tests without a hand on the mouse: a JSON list of {type, payload} that the page sends by itself.
            const char *messages = std::getenv("ONSLICER_STUB_MESSAGES");
            reply.body()         = messages == nullptr ? "[]" : messages;
            std::cerr << "page is shown by " << request[http::field::user_agent] << std::endl;
        } else if (target == "/api/stub/log") {
            std::cerr << "page got " << request.body() << std::endl;
            reply.body() = "{}";
        } else if (target == "/chat-done")
            reply.result(chat_done ? http::status::ok : http::status::accepted);
        else if (target == "/crash")
            std::_Exit(4);
        else {
            reply.result(http::status::not_found);
            reply.body() = "{}";
        }
        reply.prepare_payload();
        http::write(socket, reply, error);
        socket.shutdown(tcp::socket::shutdown_send, error);
    }
}
