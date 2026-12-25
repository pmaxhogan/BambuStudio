#include "Handoff.hpp"

#include <boost/filesystem/operations.hpp>

#include <algorithm>
#include <cctype>

namespace Slic3r { namespace Onslicer {

namespace fs = boost::filesystem;

namespace {

const char  FOLDER_NAME[]   = "onslicer-handoff";
const size_t MAX_NAME_BYTES = 160;

char lower(char c) { return char(std::tolower((unsigned char) c)); }

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](char c) { return lower(c); });
    return s;
}

bool contains(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }

bool ends_with(const std::string &text, const std::string &end)
{
    return text.size() >= end.size() && lower(text.substr(text.size() - end.size())) == lower(end);
}

// Both file systems the app runs on ignore case by default.
bool same_path(std::string a, std::string b)
{
    for (std::string *s : { &a, &b }) {
        std::replace(s->begin(), s->end(), '\\', '/');
        while (s->size() > 1 && s->back() == '/') s->pop_back();
        *s = lower(*s);
    }
    return a == b;
}

} // namespace

std::string to_string(Target target)
{
    switch (target) {
    case Target::Studio: return "studio";
    case Target::Connect: return "connect";
    default: return "ask";
    }
}

Target target_from_string(std::string_view text) { return text == "studio" ? Target::Studio : text == "connect" ? Target::Connect : Target::Ask; }

const char *display_name(Target target)
{
    switch (target) {
    case Target::Studio: return "Bambu Studio";
    case Target::Connect: return "Bambu Connect";
    default: return "...";
    }
}

std::optional<std::string> pick_studio(const std::vector<StudioCandidate> &candidates, const std::string &own_path)
{
    const StudioCandidate *best = nullptr;
    auto installed = [](const std::string &path) { return contains(lower(path), "/applications/") || contains(lower(path), ":\\program files"); };
    for (const StudioCandidate &c : candidates) {
        if (!c.official || c.path.empty() || same_path(c.path, own_path) || c.path.rfind("/Volumes/", 0) == 0 || contains(c.path, "/.Trash/"))
            continue;
        if (best == nullptr || (installed(c.path) && !installed(best->path)))
            best = &c;
    }
    return best ? std::optional<std::string>(best->path) : std::nullopt;
}

std::string encode_uri_component(std::string_view text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string       out;
    for (const char ch : text) {
        const unsigned char c = (unsigned char) ch;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c != 0 && std::string_view("-_.!~*'()").find(ch) != std::string_view::npos))
            out += ch;
        else
            (((out += '%') += hex[c >> 4])) += hex[c & 15];
    }
    return out;
}

std::string connect_import_url(const std::string &file, const std::string &name)
{
    return "bambu-connect://import-file?path=" + encode_uri_component(file) + "&name=" + encode_uri_component(name) + "&version=1.0.0";
}

Command open_command(Platform platform, Target target, const std::string &app, const std::string &file, const std::string &name)
{
    const std::string what = target == Target::Connect ? connect_import_url(file, name) : file;
    if (platform == Platform::MacOS)
        return { "/usr/bin/open", { "-a", app, what } };
    return { target == Target::Connect ? std::string() : app, { what } };
}

std::string file_name_for(const std::string &project_name, const std::string &extension)
{
    std::string name = project_name;
    if (ends_with(name, extension))
        name.resize(name.size() - extension.size());
    for (char &c : name)
        if ((unsigned char) c < 32 || c == 127 || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos)
            c = '_';
    if (name.size() + extension.size() > MAX_NAME_BYTES) {
        size_t size = MAX_NAME_BYTES - extension.size();
        while (size > 0 && ((unsigned char) name[size] & 0xC0) == 0x80) --size; // not inside a UTF-8 character
        name.resize(size);
    }
    // Windows drops dots and spaces at the end.
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    name.erase(0, name.find_first_not_of(' ') == std::string::npos ? name.size() : name.find_first_not_of(' '));
    if (name.empty())
        name = "project";
    const std::string stem = lower(name.substr(0, name.find('.')));
    const bool numbered = stem.size() == 4 && (stem.rfind("com", 0) == 0 || stem.rfind("lpt", 0) == 0) && std::isdigit((unsigned char) stem[3]);
    if (numbered || stem == "con" || stem == "prn" || stem == "aux" || stem == "nul")
        name.insert(0, "_");
    return name + extension;
}

fs::path make_handoff_folder(const fs::path &temp, std::time_t now)
{
    const fs::path root = temp / FOLDER_NAME;
    fs::create_directories(root);
    for (int n = 0;; ++n) {
        const fs::path folder = root / (std::to_string((long long) now) + "-" + std::to_string(n));
        if (fs::create_directory(folder)) // false: it was there already
            return folder;
    }
}

void prune_handoff_folders(const fs::path &temp, std::time_t now, int days)
{
    boost::system::error_code ec;
    std::vector<fs::path>     old;
    for (fs::directory_iterator it(temp / FOLDER_NAME, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        const size_t      dash = name.find('-');
        if (dash == 0 || dash > 15 || dash == std::string::npos || !std::all_of(name.begin(), name.begin() + dash, [](char c) { return c >= '0' && c <= '9'; }))
            continue;
        if (std::stoll(name.substr(0, dash)) < (long long) now - 24LL * 60 * 60 * days)
            old.push_back(it->path());
    }
    for (const fs::path &folder : old)
        fs::remove_all(folder, ec);
}

std::optional<std::string> find_target(const System &system, Target target, const std::string &configured)
{
    // A path that was set by hand is the only choice. If it is wrong, nothing else is opened in its place.
    if (target != Target::Ask && !configured.empty())
        return !same_path(configured, system.own_path) && system.exists(configured) ? std::optional<std::string>(configured) : std::nullopt;
    switch (target) {
    case Target::Studio: return pick_studio(system.studio_candidates(), system.own_path);
    case Target::Connect: return system.connect_app();
    default: return std::nullopt;
    }
}

bool open_in_target(const System &system, Target target, const std::string &app, const std::string &file, const std::string &name, std::string &error)
{
    if (target == Target::Ask || app.empty()) {
        error = "no target";
        return false;
    }
    if (!system.exists(file)) {
        error = "the file does not exist";
        return false;
    }
    return system.run(open_command(system.platform, target, app, file, name), error);
}

}} // namespace Slic3r::Onslicer
