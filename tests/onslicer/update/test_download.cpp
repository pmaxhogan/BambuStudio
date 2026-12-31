#include <catch2/catch.hpp>

#include "test_utils.hpp"

#include "onslicer/update/FileList.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <curl/curl.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <openssl/x509v3.h>

#include <atomic>
#include <map>
#include <memory>
#include <sstream>
#include <thread>

using namespace Slic3r::Onslicer;
using boost::asio::ip::tcp;
namespace fs = std::filesystem;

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

// Answers every https request on 127.0.0.1 with "secret". Its certificate is for this address and valid today, but nobody
// vouches for it.
class SelfSignedServer
{
public:
    SelfSignedServer() : m_acceptor(m_io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0))
    {
        EVP_PKEY     *key = nullptr;
        EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
        REQUIRE(EVP_PKEY_keygen_init(ctx) == 1);
        REQUIRE(EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_secp384r1) == 1);
        REQUIRE(EVP_PKEY_CTX_set_ec_param_enc(ctx, OPENSSL_EC_NAMED_CURVE) == 1);
        REQUIRE(EVP_PKEY_keygen(ctx, &key) == 1);
        X509 *certificate = X509_new();
        X509_set_version(certificate, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1);
        X509_gmtime_adj(X509_getm_notBefore(certificate), -3600);
        X509_gmtime_adj(X509_getm_notAfter(certificate), 3600);
        X509_set_pubkey(certificate, key);
        X509_NAME *name = X509_NAME_new();
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("127.0.0.1"), -1, -1, 0);
        X509_set_subject_name(certificate, name);
        X509_set_issuer_name(certificate, name);
        X509_EXTENSION *address = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, "IP:127.0.0.1");
        REQUIRE(address != nullptr);
        X509_add_ext(certificate, address, -1);
        REQUIRE(X509_sign(certificate, key, EVP_sha384()) > 0);
        REQUIRE(SSL_CTX_use_certificate(m_tls.native_handle(), certificate) == 1);
        REQUIRE(SSL_CTX_use_PrivateKey(m_tls.native_handle(), key) == 1);
        X509_EXTENSION_free(address);
        X509_NAME_free(name);
        X509_free(certificate);
        EVP_PKEY_free(key);
        EVP_PKEY_CTX_free(ctx);
        m_thread = std::thread([this] { run(); });
    }
    ~SelfSignedServer()
    {
        m_stop = true;
        boost::system::error_code ec;
        tcp::socket               wake(m_io);
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_thread.join();
    }
    std::string url() const { return "https://127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port()) + "/"; }

private:
    void run()
    {
        while (true) {
            boost::system::error_code              ec;
            boost::asio::ssl::stream<tcp::socket> stream(m_io, m_tls);
            m_acceptor.accept(stream.next_layer(), ec);
            if (m_stop) return;
            stream.handshake(boost::asio::ssl::stream_base::server, ec);
            if (ec) continue;
            boost::asio::streambuf request;
            boost::asio::read_until(stream, request, "\r\n\r\n", ec);
            boost::asio::write(stream, boost::asio::buffer(std::string("HTTP/1.1 200 OK\r\nContent-Length: 6\r\nConnection: close\r\n\r\nsecret")), ec);
            stream.shutdown(ec);
        }
    }

    boost::asio::io_context   m_io;
    boost::asio::ssl::context m_tls{ boost::asio::ssl::context::tls_server };
    tcp::acceptor             m_acceptor;
    std::atomic<bool>         m_stop{ false };
    std::thread               m_thread;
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

#ifdef _WIN32
const char HELPER_PLACE[] = "onslicer-updater.exe", PROGRAM_PLACE[] = "bambu-studio.exe";
#elif defined(__APPLE__)
const char HELPER_PLACE[] = "Contents/MacOS/onslicer-updater", PROGRAM_PLACE[] = "Contents/MacOS/BambuStudio";
#else
const char HELPER_PLACE[] = "onslicer-updater", PROGRAM_PLACE[] = "bambu-studio";
#endif

// An installed app and the package of its next version, which the user stops while it is made ready.
struct Stopped
{
    TempFolder     temp;
    Server         server;
    const fs::path app = temp.path / "App", state = state_folder(app), source = temp.path / "source", next = source / "New.app";
    std::string    error;
    double         seconds{ 0. }; // that prepare_update() took

    Stopped()
    {
        fs::create_directories(file_list_in(app).parent_path());
        write_file(app / HELPER_PLACE, "program");
        REQUIRE(write_file_list(app, error));
        fs::create_directories((next / HELPER_PLACE).parent_path());
        fs::copy_file(path_from_utf8(ONSLICER_HELPER), next / HELPER_PLACE); // read only, not started
    }
    // Packs `next`. False when there is a plan all the same.
    bool prepare(const std::function<bool()> &goes_on)
    {
        pack_app(source, "New.app", temp.path / "package.zip");
        const std::string data = read_file(temp.path / "package.zip");
        fs::remove_all(source);
        fs::remove(temp.path / "package.zip");
        server.answers["/a.zip"] = ok(data);
        Release release = release_of(server, data);
        release.build   = ONSLICER_TEST_HELPER_BUILD;
        temp.begin      = std::chrono::steady_clock::now(); // the package took its time, and nothing ran
        const bool planned = prepare_update({ server.base() + "/m", server.base() + "/", true }, release, app, [&](uint64_t, uint64_t) { return goes_on(); }, error).has_value();
        seconds            = std::chrono::duration<double>(std::chrono::steady_clock::now() - temp.begin).count();
        return !planned;
    }
};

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

TEST_CASE("An update that is stopped while it is unpacked ends soon and leaves nothing", "[update][download][stop]")
{
    // The No comes with the first question after the tool was started, so the tool has hardly begun then. When this computer
    // was so busy that the tool was done all the same, the round says nothing about the stop, and there is another one. After
    // the tool was ended there is one more question, and the file is still there: it is not complete then, either.
    const uint64_t size = 100'000'000; // nearly nothing in the package
    bool           obeyed = false;
    for (int round = 0; round < 3 && !obeyed; ++round) {
        CAPTURE(round);
        Stopped        update;
        const fs::path into = update.state / "next" / "new", large = fs::path("New.app") / "resources" / "large.bin";
        write_file(update.source / large, "");
        fs::resize_file(update.source / large, size);
        std::optional<std::chrono::steady_clock::time_point> stopped;
        int                                                  looks = 0, complete = 0;
        CHECK(update.prepare([&] {
            std::error_code ec;
            if (!fs::exists(into, ec)) return !stopped; // it is still loaded
            ++looks;
            if (fs::file_size(into / large, ec) == size) ++complete;
            if (!stopped) stopped = std::chrono::steady_clock::now();
            return false;
        }));
        obeyed = looks > 1 && complete == 0;
        CAPTURE(looks, complete);
        REQUIRE(stopped);
        CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - *stopped).count() < 20.); // with the removal, also on a slow computer
        INFO(update.error);
        CHECK(update.error.empty());
        CHECK_FALSE(fs::exists(update.state));
    }
    CHECK(obeyed); // it did not wait for the end
}

TEST_CASE("An update that is stopped while its program is tried ends soon and keeps the files", "[update][download][stop]")
{
    Stopped        update;
    const fs::path marks = marks_in(update.temp.path), program = update.next / PROGRAM_PLACE;
    fs::create_directories(marks);
#ifdef __APPLE__
    write_file(update.next / "Contents" / "Info.plist", "<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>BambuStudio</string><key>CFBundleIdentifier</key><string>test.new</string></dict></plist>");
    write_file(program, "#!/bin/sh\necho runs > '" + marks.string() + "'/$$\nexec /bin/sleep 40\n");
    fs::permissions(program, fs::perms::owner_all);
    // First what is in it: the linker signs programs only for Apple's own processors.
    for (const fs::path &signed_now : { update.next / HELPER_PLACE, update.next }) {
        ChildProcess sign;
        REQUIRE(sign.start({ "/usr/bin/codesign", "--force", "-s", "-", signed_now.string() }, update.error));
        REQUIRE(sign.wait(30.) == 0);
    }
#else
    fs::copy_file(path_from_utf8(ONSLICER_TEST_APP), program);
    write_file(update.next / "what.txt", "ran|" + path_to_utf8(marks) + "\nsleep|40\n");
#endif
    const auto runs = [&] { std::error_code ec; return !fs::is_empty(marks, ec) && !ec; };
    update.temp.stays = true; // until it is known that the program ran and has ended
    CHECK(update.prepare([&] { return !runs(); }));
    INFO(update.error);
    REQUIRE(runs());
    // By its id, which is the name of its mark. On macOS it is a script, and the system names /bin/sleep as its program.
    const long pid   = std::stol(fs::directory_iterator(marks)->path().filename().string());
    const bool ended = comes_true([&] { return !process_is_running(pid); }, 5.) && processes_in(path_to_utf8(update.temp.path)).empty();
    if (ended) update.temp.stays = false;
    CHECK(files_in(marks) == 1);
    CHECK(ended);
    CHECK(update.seconds < 25.); // the program would run for 40
    CHECK(update.error.empty());
    // The system may still look at its file, so that stays until a minute after its end.
    CHECK(fs::exists(update.state / "next" / "new" / "New.app" / PROGRAM_PLACE));
    CHECK(read_file(update.state / "next" / "tried.txt").rfind("ended ", 0) == 0);
    CHECK(was_just_tried(update.state));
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

// Not hidden, it needs no network. With the tag [github] the packaging runs it as well.
TEST_CASE("A server with a certificate that nobody vouches for is refused", "[update][download][github]")
{
    // What the computer does not allow says nothing about the updater. The system picks a free port, so none is taken.
    std::unique_ptr<SelfSignedServer> server;
    try {
        server = std::make_unique<SelfSignedServer>();
    } catch (const std::exception &e) {
        FAIL("inconclusive: this computer did not let the test open a port of its own: " << e.what());
    }
    // The server answers one who does not look at the certificate. Else a dead server would pass for a refused one.
    std::string unchecked;
    CURL       *curl = curl_easy_init();
    REQUIRE(curl != nullptr);
    curl_easy_setopt(curl, CURLOPT_URL, server->url().c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &unchecked);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char *data, size_t size, size_t count, void *out) -> size_t {
        static_cast<std::string *>(out)->append(data, size * count);
        return size * count;
    });
    const CURLcode code = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (unchecked != "secret") FAIL("inconclusive: this computer (firewall, proxy, load) did not let the test reach its own server: " << curl_easy_strerror(code));

    std::string out, error;
    if (fetch_text(release_feed(), server->url(), 100'000, out, error)) FAIL("connected to a server with a bad certificate");
    CHECK(out.empty());
    if (error.find("certificate") == std::string::npos) FAIL("inconclusive: the request ended before the certificate was looked at, probably because of this computer (firewall, proxy, load): " << error);
}

// Needs the network, so it is not run by default: onslicer_update_tests "[github]"
TEST_CASE("The certificates of this computer are found", "[.][github]")
{
    std::string out, error;
    const bool  ok = fetch_text(release_feed(), "https://github.com/robots.txt", 100'000, out, error);
    INFO(error);
    CHECK(ok);
    CHECK_FALSE(out.empty());
}
