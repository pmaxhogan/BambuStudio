// Downloads for the updater, with a client of its own: only its own headers, and a limit for the size.
#include "Update.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <exception>
#include <fstream>
#include <memory>
#include <mutex>

namespace Slic3r { namespace Onslicer {

namespace fs = std::filesystem;

namespace {

struct Transfer
{
    std::function<bool(const char *, size_t)> sink; // false: stop
    Progress                                  progress;
    uint64_t                                  total{0}; // for the progress
    bool                                      refused{false};
    long                                      status{0};
    std::exception_ptr                        thrown; // by on_data() or on_progress(). It must not run through curl.
};

size_t on_data(char *data, size_t size, size_t count, void *user)
{
    Transfer &t = *static_cast<Transfer *>(user);
    try {
        if (t.sink(data, size * count))
            return size * count;
    } catch (...) {
        t.thrown = std::current_exception();
    }
    t.refused = true;
    return 0;
}

int on_progress(void *user, curl_off_t, curl_off_t now, curl_off_t, curl_off_t)
{
    Transfer &t = *static_cast<Transfer *>(user);
    try {
        return t.progress && !t.progress(uint64_t(now), t.total) ? 1 : 0;
    } catch (...) {
        t.thrown = std::current_exception();
        return 1;
    }
}

bool transfer(const Feed &feed, const std::string &url, uint64_t limit, Transfer &t, std::string &error)
{
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    std::unique_ptr<CURL, void (*)(CURL *)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) {
        error = "no connection could be prepared";
        return false;
    }
    char       message[CURL_ERROR_SIZE] = "";
    const long protocols                = feed.allow_http ? CURLPROTO_HTTP | CURLPROTO_HTTPS : CURLPROTO_HTTPS;
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    // Also for redirects: GitHub sends downloads on to another server.
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS, protocols);
    curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS, protocols);
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "onslicer-updater");
    curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, message);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 100L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXFILESIZE_LARGE, curl_off_t(limit));
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &t);
    // The updater uses the certificates of the system.
#ifdef _WIN32
    curl_easy_setopt(curl.get(), CURLOPT_SSL_OPTIONS, long(CURLSSLOPT_NATIVE_CA));
#elif defined(__APPLE__)
    curl_easy_setopt(curl.get(), CURLOPT_CAINFO, "/etc/ssl/cert.pem");
    curl_easy_setopt(curl.get(), CURLOPT_CAPATH, nullptr);
#endif
    const CURLcode code = curl_easy_perform(curl.get());
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &t.status);
    if (t.thrown) std::rethrow_exception(t.thrown);
    if (code == CURLE_OK)
        return true;
    if (code == CURLE_ABORTED_BY_CALLBACK)
        error = "cancelled";
    else if (t.refused || code == CURLE_FILESIZE_EXCEEDED)
        error = "the server sent more than expected";
    else
        error = message[0] ? message : curl_easy_strerror(code);
    return false;
}

} // namespace

bool fetch_text(const Feed &feed, const std::string &url, size_t limit, std::string &out, std::string &error, const Progress &progress, long *http_status)
{
    out.clear();
    Transfer t;
    t.progress = progress;
    t.sink = [&](const char *data, size_t size) {
        if (out.size() + size > limit) return false;
        out.append(data, size);
        return true;
    };
    const bool ok = transfer(feed, url, limit, t, error);
    if (http_status) *http_status = t.status;
    return ok;
}

bool download(const Feed &feed, const Release &release, const fs::path &file, const Progress &progress, std::string &error)
{
    fs::path part = file;
    part += ".part";
    std::error_code ec;
    fs::remove(file, ec);

    std::unique_ptr<EVP_MD_CTX, void (*)(EVP_MD_CTX *)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    bool ok = hash && EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) == 1;
    if (!ok) error = "no checksum could be prepared";
    uint64_t size = 0;
    if (ok) {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        bool          written = bool(out);
        Transfer      t;
        t.progress = progress;
        t.total    = release.size;
        t.sink     = [&](const char *data, size_t n) {
            if (size + n > release.size) return false;
            size += n;
            written = written && out.write(data, std::streamsize(n)) && EVP_DigestUpdate(hash.get(), data, n) == 1;
            return written;
        };
        ok = transfer(feed, release.package_url, release.size, t, error);
        out.close();
        if (!written || !out) {
            ok    = false;
            error = "the disk is full or cannot be written";
        }
    }
    if (ok) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int  length = 0;
        std::string   hex;
        if (EVP_DigestFinal_ex(hash.get(), digest, &length) == 1)
            for (unsigned int i = 0; i < length; ++i) {
                hex += "0123456789abcdef"[digest[i] >> 4];
                hex += "0123456789abcdef"[digest[i] & 15];
            }
        ok = size == release.size && hex == release.sha256;
        if (!ok) error = "the download is damaged: its size or checksum is not the one of the release";
    }
    if (ok) {
        fs::rename(part, file, ec);
        ok = !ec;
        if (ec) error = ec.message();
    }
    if (!ok) fs::remove(part, ec);
    return ok;
}

}} // namespace Slic3r::Onslicer
