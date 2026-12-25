#include "Save.hpp"

#include "Files.hpp"
#include "OpenProjects.hpp"

#include <boost/filesystem.hpp>

namespace fs = boost::filesystem;

namespace Onslicer {

void SaveTarget::check_paths() const { check_paths_to_write(output.empty() ? fs::canonical(project).string() : output, output.empty(), backup_folder); }

void save_project(const SaveTarget &to, const std::function<void(const std::string &)> &make, Json &out)
{
    const bool        in_place = to.output.empty();
    const std::string target   = in_place ? fs::canonical(to.project).string() : to.output;
    if (!in_place && fs::exists(target))
        throw Error("the output file exists already");
    remove_leftovers(target, to.backup_folder);
    const std::string finished = temporary_name(target);
    try {
        make(finished);
        const std::string hash = sha256(read_file(finished));
        if (in_place) {
            // The check at the start may be some seconds old.
            if (!open_in(to.project, to.temp_folders).empty())
                throw ProjectOpenError();
            SaveOptions options;
            options.before_replace = to.before_replace;
            options.backup_folder  = to.backup_folder;
            options.keep_backups   = to.keep_backups;
            out["backup"]          = replace_project(finished, target, to.sha256, options);
        } else
            place_new_project(finished, target);
        out["output"]       = target;
        out["sha256_after"] = hash;
        out["status"]       = "written";
    } catch (...) {
        boost::system::error_code ec;
        fs::remove(finished, ec);
        throw;
    }
}

} // namespace Onslicer
