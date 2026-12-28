#include "Update.hpp"

#include "libslic3r/onslicer/Json.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace Slic3r { namespace Onslicer {

using nlohmann::json;

namespace {

const size_t   MAX_MANIFEST = 256 * 1024;
const size_t   MAX_NOTES    = 8 * 1024;
const uint64_t MAX_PACKAGE  = 4ull << 30;

std::string text(const json &object, const char *key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// "27.2" < "27.10"
bool older(const std::string &a, const std::string &b)
{
    std::istringstream left(a), right(b);
    std::string        x, y;
    while (true) {
        const bool more_a = bool(std::getline(left, x, '.')), more_b = bool(std::getline(right, y, '.'));
        if (!more_a && !more_b) return false;
        const long i = more_a ? std::strtol(x.c_str(), nullptr, 10) : 0, j = more_b ? std::strtol(y.c_str(), nullptr, 10) : 0;
        if (i != j) return i < j;
    }
}

} // namespace

CheckResult read_manifest(const std::string &manifest, const Feed &feed, int current_build, const std::string &platform, const std::string &os)
{
    // It comes from the network: limited in size and depth before anything looks at it.
    const json all = manifest.size() > MAX_MANIFEST ? json(json::value_t::discarded) : Recut::parse_json(manifest);
    if (!all.is_object() || !all.contains("schema") || !all["schema"].is_number_integer() || !all.contains("build") || !all["build"].is_number_integer())
        return { {}, "the release information cannot be read" };
    if (all["schema"].get<int>() != 1)
        return { {}, "the release information has a newer format. Get the new version from the release page once." };
    if (all["build"].get<int64_t>() <= current_build || all["build"].get<int64_t>() > 1'000'000'000)
        return {};
    const auto assets = all.find("assets");
    if (assets == all.end() || !assets->is_object() || !assets->contains(platform) || (*assets)[platform].is_null())
        return {}; // Not built for this computer this time.
    if (const auto min = all.find("min_os"); min != all.end() && min->is_object() && older(os, text(*min, platform.substr(0, platform.find('-')).c_str())))
        return {};

    const json &asset = (*assets)[platform];
    Release     r;
    r.build        = all["build"].get<int>();
    r.version      = text(all, "version");
    r.tag          = text(all, "tag");
    r.published_at = text(all, "published_at");
    r.notes        = text(all, "notes").substr(0, MAX_NOTES);
    r.notes_url    = text(all, "notes_url");
    r.package_url  = asset.is_object() ? text(asset, "url") : std::string();
    r.sha256       = asset.is_object() ? text(asset, "sha256") : std::string();
    std::transform(r.sha256.begin(), r.sha256.end(), r.sha256.begin(), [](char c) { return char(std::tolower((unsigned char) c)); });
    if (asset.is_object() && asset.contains("size") && asset["size"].is_number_unsigned())
        r.size = asset["size"].get<uint64_t>();

    if (r.version.empty() || r.size == 0 || r.size > MAX_PACKAGE || r.sha256.size() != 64 || r.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
        return { {}, "the release information is incomplete" };
    if (r.package_url.rfind(feed.package_prefix, 0) != 0 || r.package_url.find("..") != std::string::npos || r.package_url.find_first_of("\\ \r\n\t@") != std::string::npos)
        return { {}, "the package is not in the releases of this app" };
    if (r.notes_url.rfind("https://", 0) != 0)
        r.notes_url.clear();
    return { r, {} };
}

CheckResult check(const Feed &feed, int current_build, const Progress &progress)
{
    std::string manifest, error;
    long        status = 0;
    if (!fetch_text(feed, feed.manifest_url, MAX_MANIFEST, manifest, error, progress, &status))
        return { {}, status == 404 ? std::string() : error }; // 404: no public release yet
    return read_manifest(manifest, feed, current_build, platform_key(), os_version());
}

}} // namespace Slic3r::Onslicer
