#include "Handoff.hpp"

#include <boost/filesystem/operations.hpp>

#include <algorithm>
#include <cctype>
#include <stdexcept>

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

// Marks that turn the direction of the text around, so that a name reads differently from what it is: U+200E, U+200F,
// U+061C, U+202A to U+202E, U+2066 to U+2069.
void remove_direction_marks(std::string &name)
{
    for (size_t at = 0; at < name.size();) {
        const unsigned char last = at + 2 < name.size() ? (unsigned char) name[at + 2] : 0;
        if (name.compare(at, 2, "\xE2\x80") == 0 && (last == 0x8E || last == 0x8F || (last >= 0xAA && last <= 0xAE)))
            name.erase(at, 3);
        else if (name.compare(at, 2, "\xE2\x81") == 0 && last >= 0xA6 && last <= 0xA9)
            name.erase(at, 3);
        else if (name.compare(at, 2, "\xD8\x9C") == 0)
            name.erase(at, 2);
        else
            ++at;
    }
}

// Names of devices on Windows, with any extension and with spaces before it. The digit may also be a superscript one.
bool is_reserved(const std::string &name)
{
    std::string stem = lower(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (const char *word : { "con", "prn", "aux", "nul", "conin$", "conout$" })
        if (stem == word) return true;
    if (stem.rfind("com", 0) != 0 && stem.rfind("lpt", 0) != 0) return false;
    const std::string digit = stem.substr(3);
    return (digit.size() == 1 && std::isdigit((unsigned char) digit[0])) || digit == "\xC2\xB9" || digit == "\xC2\xB2" || digit == "\xC2\xB3";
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
    case Target::Here: return "here";
    default: return "ask";
    }
}

Target target_from_string(std::string_view text)
{
    for (const Target target : { Target::Studio, Target::Connect, Target::Here })
        if (text == to_string(target)) return target;
    return Target::Ask;
}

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
    // The same limit as for the file: Windows refuses very long URLs.
    const std::string what = target == Target::Connect ? connect_import_url(file, file_name_for(name, {})) : file;
    if (platform == Platform::MacOS)
        return { "/usr/bin/open", { "-a", app, what } };
    return { target == Target::Connect ? std::string() : app, { what } };
}

std::string file_name_for(const std::string &project_name, const std::string &extension)
{
    std::string name = project_name;
    if (ends_with(name, extension))
        name.resize(name.size() - extension.size());
    remove_direction_marks(name);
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
    if (is_reserved(name))
        name.insert(0, "_");
    return name + extension;
}

// Not a link to one: in a temp folder that others can write to, it could lead anywhere.
static bool is_folder(const fs::path &path)
{
    boost::system::error_code ec;
    return fs::symlink_status(path, ec).type() == fs::directory_file;
}

// <10 digits>-<digits>
static bool is_handoff_name(const std::string &name)
{
    return name.size() > 11 && name.size() < 21 && name[10] == '-' && name.find_first_not_of("0123456789") == 10 && name.find_first_not_of("0123456789", 11) == std::string::npos;
}

fs::path make_handoff_folder(const fs::path &temp, std::time_t now)
{
    const fs::path root = temp / FOLDER_NAME;
    fs::create_directories(root);
    if (!is_folder(root))
        throw std::runtime_error(root.string() + " is a link");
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
    if (!is_folder(temp / FOLDER_NAME))
        return;
    for (fs::directory_iterator it(temp / FOLDER_NAME, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (is_handoff_name(name) && std::stoll(name.substr(0, 10)) < (long long) now - 24LL * 60 * 60 * days)
            old.push_back(it->path());
    }
    for (const fs::path &folder : old)
        fs::remove_all(folder, ec);
}

std::optional<std::string> find_target(const System &system, Target target, const std::string &given)
{
    if (target != Target::Studio && target != Target::Connect) return std::nullopt; // no other app
    const std::string configured = given.substr(0, given.find_last_not_of("/\\") + 1);
    // A path that was set by hand is the only choice. If it is wrong, nothing else is opened in its place. An app, not a
    // script or a folder: Windows would run a .cmd file through its shell.
    if (!configured.empty())
        return ends_with(configured, system.platform == Platform::Windows ? ".exe" : ".app") && !same_path(configured, system.own_path) && system.exists(configured) ?
                   std::optional<std::string>(configured) : std::nullopt;
    switch (target) {
    case Target::Studio: return pick_studio(system.studio_candidates(), system.own_path);
    case Target::Connect: return system.connect_app();
    default: return std::nullopt;
    }
}

bool open_in_target(const System &system, Target target, const std::string &app, const std::string &file, const std::string &name, std::string &error, const LateFailure &late, bool *started)
{
    if ((target != Target::Studio && target != Target::Connect) || app.empty()) {
        error = "no target";
        return false;
    }
    if (!system.exists(file)) {
        error = "the file does not exist";
        return false;
    }
    if (!system.run(open_command(system.platform, target, app, file, name), late, error))
        return false;
    if (started) *started = true;
    return true;
}

}} // namespace Slic3r::Onslicer
