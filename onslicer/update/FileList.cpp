#include "FileList.hpp"

#include "Swap.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>

namespace Slic3r { namespace Onslicer {

namespace fs = std::filesystem;

namespace {

const char LIST_FILE[] = "onslicer-files.txt";

// What the system or the signing puts there.
bool ignored(const fs::path &name) { return name == "_CodeSignature" || name == ".DS_Store" || name == "Thumbs.db" || name == "desktop.ini"; }

bool files_of(const fs::path &app, std::vector<std::string> &out, std::string &error)
{
    std::error_code ec;
    const fs::path  list = file_list_in(app);
    // Does not follow links.
    for (fs::recursive_directory_iterator it(app, ec), end; !ec && it != end; it.increment(ec)) {
        const bool folder = fs::is_directory(it->symlink_status(ec));
        if (ec) break;
        if (ignored(it->path().filename())) {
            if (folder) it.disable_recursion_pending();
            continue;
        }
        if (folder || it->path() == list) continue;
        std::string name = path_to_utf8(it->path().lexically_relative(app));
#ifdef _WIN32
        std::replace(name.begin(), name.end(), '\\', '/');
#endif
        out.push_back(std::move(name));
    }
    if (ec) {
        error = "the app's folder cannot be read: " + ec.message();
        return false;
    }
    std::sort(out.begin(), out.end());
    return true;
}

} // namespace

fs::path file_list_in(const fs::path &app)
{
#ifdef __APPLE__
    return app / "Contents" / "Resources" / LIST_FILE;
#else
    return app / LIST_FILE;
#endif
}

bool write_file_list(const fs::path &app, std::string &error)
{
    std::vector<std::string> files;
    if (!files_of(app, files, error))
        return false;
    std::ofstream out(file_list_in(app), std::ios::binary | std::ios::trunc);
    for (const std::string &name : files) out << name << '\n';
    out.close();
    if (out && !files.empty()) return true;
    error = files.empty() ? "there are no files" : "the list cannot be written";
    return false;
}

bool compare_with_list(const fs::path &app, std::vector<std::string> &extra, std::vector<std::string> &missing, std::string &error)
{
    std::vector<std::string> listed, files;
    std::ifstream            in(file_list_in(app), std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) listed.push_back(line);
    }
    if (listed.empty()) {
        error = std::string("this version has no list of its files (") + LIST_FILE + ")";
        return false;
    }
    if (!files_of(app, files, error))
        return false;
    std::sort(listed.begin(), listed.end());
    std::set_difference(files.begin(), files.end(), listed.begin(), listed.end(), std::back_inserter(extra));
    std::set_difference(listed.begin(), listed.end(), files.begin(), files.end(), std::back_inserter(missing));
    return true;
}

std::string why_not_replaceable(const fs::path &app)
{
    std::vector<std::string> extra, missing; // a missing file is no reason: the update brings it back
    std::string              error;
    if (!compare_with_list(app, extra, missing, error))
        return error;
    if (extra.empty())
        return {};
    // Upstream's portable mode: settings in this folder next to the program.
    for (const std::string &name : extra)
        if (name.rfind("configuration/", 0) == 0)
            return "this copy keeps its settings in its own folder (portable mode), and an update would take them away. Get the new "
                   "version from the release page and copy the folder \"configuration\" into it.";
    std::string names;
    for (size_t i = 0; i < extra.size() && i < 5; ++i) names += (i ? ", " : "") + extra[i];
    if (extra.size() > 5) names += " and " + std::to_string(extra.size() - 5) + " more";
    return "the app's folder also has files in it that are not part of the app: " + names + ". Move them somewhere else first.";
}

}} // namespace Slic3r::Onslicer
