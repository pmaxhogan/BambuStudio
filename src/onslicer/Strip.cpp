#include "Strip.hpp"

#include "Files.hpp"
#include "OpenProjects.hpp"
#include "Save.hpp"
#include "Verify.hpp"

#include <algorithm>
#include <boost/algorithm/string.hpp>

namespace Onslicer {

// Whole folders and a prefix, so that what other versions write goes, too.
static bool is_own_entry(std::string name)
{
    std::replace(name.begin(), name.end(), '\\', '/');
    boost::algorithm::to_lower(name);
    return boost::algorithm::starts_with(name, "auxiliaries/onshape/") || boost::algorithm::starts_with(name, "auxiliaries/.recut/");
}
static bool is_own_metadata(const std::string &key) { return boost::algorithm::istarts_with(key, "Onslicer"); }

static std::vector<std::string> own_entries(const ZipReader &zip)
{
    std::vector<std::string> out;
    std::copy_if(zip.names().begin(), zip.names().end(), std::back_inserter(out), is_own_entry);
    return out;
}

Json strip(const std::string &path, const StripOptions &options)
{
    const Policy  policy;
    Findings      findings(policy);
    SaveTarget    target{ path, options.output, sha256(read_file(path)), options.backup_folder, policy.keep_backups, options.temp_folders, options.before_replace };
    const Project project(path);
    Json          out{ { "status", "" }, { "level", "" }, { "schema", "onslicer.strip/1" }, { "path", path }, { "sha256_before", target.sha256 } };

    const std::vector<long> pids = open_in(path, options.temp_folders);
    if (!pids.empty())
        findings.add("project-open", "Bambu Studio has this project open", Json{ { "pids", pids } });

    ZipChanges changes;
    TextEdits  edits;
    changes.remove = own_entries(project.zip());
    Json entries = Json::array(), metadata = Json::array();
    for (const std::string &name : changes.remove)
        entries.push_back(Json{ { "name", name }, { "size", project.zip().size(name) } });
    const std::string &text = project.root_text();
    for (const XmlElement *m : project.root().all("metadata"))
        if (is_own_metadata(m->value("name"))) {
            metadata.push_back(m->value("name"));
            // With the rest of its line.
            Span row = m->whole;
            while (row.begin > 0 && (text[row.begin - 1] == ' ' || text[row.begin - 1] == '\t'))
                --row.begin;
            if (row.begin > 0 && text[row.begin - 1] == '\n')
                --row.begin;
            else
                row.begin = m->whole.begin;
            edits.replace(row, "");
        }
    if (!edits.empty())
        changes.replace[project.root_entry()] = edits.apply(text);
    out["removed"] = Json{ { "entries", entries }, { "metadata", metadata } };

    const bool nothing = entries.empty() && metadata.empty();
    if (!pids.empty())
        out["status"] = "project-open";
    else if (nothing && options.output.empty())
        out["status"] = "unchanged";
    else {
        target.check_paths();
        if (options.dry_run)
            out["status"] = "planned";
        else
            save_project(
                target,
                [&](const std::string &finished) {
                    rewrite_zip(project.zip(), finished, changes);
                    verify_with_loader(finished, describe(project));
                    const Project after(finished);
                    if (!own_entries(after.zip()).empty() || std::any_of(after.metadata().begin(), after.metadata().end(), [](const Setting &m) { return is_own_metadata(m.key); }))
                        throw Error("something of Onslicer would be left in the project");
                },
                out);
    }
    out["level"]    = findings.level();
    out["findings"] = findings.json();
    return out;
}

} // namespace Onslicer
