#include <catch2/catch.hpp>

#include "test_utils.hpp"

#include <boost/asio.hpp>
#include <openssl/sha.h>

#include <atomic>
#include <map>
#include <sstream>
#include <thread>

using namespace Slic3r::Onslicer;
using boost::asio::ip::tcp;

namespace {

// Answers GET requests on 127.0.0.1 with fixed text, one after the other.
class Server
{
public:
    std::map<std::string, std::string> answers; // path -> the whole answer, header included
    Server() : m_acceptor(m_io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0)), m_thread([this] { run(); }) {}
    ~Server()
    {
        m_stop = true;
        boost::system::error_code ec;
        tcp::socket               wake(m_io);
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_thread.join();
    }
    std::string base() const { return "http://127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port()); }

private:
    void run()
    {
        while (true) {
            boost::system::error_code ec;
            tcp::socket               socket(m_io);
            m_acceptor.accept(socket, ec);
            if (m_stop) return;
            boost::asio::streambuf request;
            boost::asio::read_until(socket, request, "\r\n\r\n", ec);
            std::istream in(&request);
            std::string  method, path;
            in >> method >> path;
            const auto it = answers.find(path);
            boost::asio::write(socket, boost::asio::buffer(it != answers.end() ? it->second : "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"), ec);
            socket.shutdown(tcp::socket::shutdown_both, ec);
        }
    }

    boost::asio::io_context m_io;
    tcp::acceptor           m_acceptor;
    std::atomic<bool>       m_stop{ false };
    std::thread             m_thread;
};

std::string ok(const std::string &body, size_t length) { return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(length) + "\r\nConnection: close\r\n\r\n" + body; }
std::string ok(const std::string &body) { return ok(body, body.size()); }

std::string sha256(const std::string &data)
{
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(data.data()), data.size(), digest);
    std::string out;
    for (const unsigned char c : digest) {
        out += "0123456789abcdef"[c >> 4];
        out += "0123456789abcdef"[c & 15];
    }
    return out;
}

Release release_of(const Server &server, const std::string &data)
{
    Release r;
    r.package_url = server.base() + "/a.zip";
    r.size        = data.size();
    r.sha256      = sha256(data);
    return r;
}

} // namespace

TEST_CASE("A good download is kept", "[update][download]")
{
    TempFolder        temp;
    Server            server;
    const std::string data = random_text(3'000'000);
    server.answers["/a.zip"] = "HTTP/1.1 302 Found\r\nLocation: /elsewhere\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    server.answers["/elsewhere"] = ok(data);
    const Feed  feed{ server.base() + "/m", server.base() + "/", true };
    std::string error;
    uint64_t    last = 0, total = 0;
    REQUIRE(download(feed, release_of(server, data), temp.path / "a.zip", [&](uint64_t d, uint64_t t) { last = d; total = t; return true; }, error));
    CHECK(read_file(temp.path / "a.zip") == data);
    CHECK(last == data.size());
    CHECK(total == data.size());
    CHECK(files_in(temp.path) == 1);
}

TEST_CASE("A bad download leaves nothing behind", "[update][download]")
{
    TempFolder        temp;
    Server            server;
    const std::string data = random_text(400'000);
    const Feed        feed{ server.base() + "/m", server.base() + "/", true };
    Release           release = release_of(server, data);
    Progress          go_on   = [](uint64_t, uint64_t) { return true; };

    SECTION("damaged") { std::string other = data; other[1000] ^= 1; server.answers["/a.zip"] = ok(other); }
    SECTION("cut off") { server.answers["/a.zip"] = ok(data.substr(0, 200'000), data.size()); }
    SECTION("too short") { server.answers["/a.zip"] = ok(data.substr(0, 200'000)); }
    SECTION("too long") { server.answers["/a.zip"] = ok(data + "x"); }
    SECTION("too long, length not said") { server.answers["/a.zip"] = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n" + data + data; }
    SECTION("not there") {}
    SECTION("other protocol") { server.answers["/a.zip"] = "HTTP/1.1 302 Found\r\nLocation: file:///etc/hosts\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; }
    SECTION("cancelled") { server.answers["/a.zip"] = ok(data); go_on = [](uint64_t done, uint64_t) { return done == 0; }; }
    SECTION("nobody answers") { release.package_url = "http://127.0.0.1:1/a.zip"; }

    std::string error;
    write_file(temp.path / "a.zip", "an older file");
    CHECK_FALSE(download(feed, release, temp.path / "a.zip", go_on, error));
    CHECK_FALSE(error.empty());
    CHECK(files_in(temp.path) == 0);
}

TEST_CASE("A release feed does not follow http", "[update][download]")
{
    Server server;
    server.answers["/m"] = ok("{}");
    std::string out, error;
    CHECK_FALSE(fetch_text({ server.base() + "/m", server.base() + "/", false }, server.base() + "/m", 1000, out, error));
    CHECK(out.empty());
    CHECK(fetch_text({ server.base() + "/m", server.base() + "/", true }, server.base() + "/m", 1000, out, error));
    CHECK(out == "{}");
    CHECK_FALSE(fetch_text({ server.base() + "/m", server.base() + "/", true }, server.base() + "/m", 1, out, error));
}

TEST_CASE("The check reads the manifest from the server", "[update][download]")
{
    Server            server;
    const Feed        feed{ server.base() + "/m", server.base() + "/", true };
    const std::string manifest = "{\"schema\":1,\"version\":\"1.2.3.4\",\"build\":7,\"assets\":{\"" + platform_key() + "\":{\"url\":\"" + server.base() + "/a.zip\",\"size\":5,\"sha256\":\"" + std::string(64, '0') + "\"}}}";
    server.answers["/m"] = ok(manifest);
    CHECK(check(feed, 6).release);
    CHECK_FALSE(check(feed, 7).release);
    CHECK(check(feed, 7).error.empty());
    server.answers["/m"] = "HTTP/1.1 500 Oops\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    CHECK_FALSE(check(feed, 6).release);
    CHECK_FALSE(check(feed, 6).error.empty());
    // No public release yet: nothing to offer, and not an error.
    server.answers.clear();
    CHECK_FALSE(check(feed, 6).release);
    CHECK(check(feed, 6).error.empty());
}

// Needs the network, so it is not run by default: onslicer_update_tests "[github]"
TEST_CASE("The certificates of this computer are found", "[.][github]")
{
    std::string out, error;
    const bool  ok = fetch_text(release_feed(), "https://github.com/robots.txt", 100'000, out, error);
    INFO(error);
    CHECK(ok);
    CHECK_FALSE(out.empty());
    CHECK_FALSE(fetch_text(release_feed(), "https://self-signed.badssl.com/", 100'000, out, error));
    WARN(error);
}
