#ifndef ONSLICER_UPDATE_HPP
#define ONSLICER_UPDATE_HPP

#include "MeshLooks.hpp"
#include "Policy.hpp"

namespace Onslicer {

// Things that both a new and an updated project can get.
struct Extras
{
    std::string                        link_data;   // JSON text, goes to LinkDataEntry
    std::map<std::string, std::string> metadata;    // of the model
    std::map<std::string, std::string> auxiliaries; // path below Auxiliaries/ -> content

    bool empty() const { return link_data.empty() && metadata.empty() && auxiliaries.empty(); }
    // Throws when something in here would not survive a save by the app.
    void check() const;
    void add_to(ZipChanges &changes) const;                                              // all but the metadata
    void add_metadata(const std::string &text, const XmlElement &root, TextEdits &edits) const; // root model
};

struct Replacement
{
    std::string mesh_file;
    // Empty = the parts with the name of the file. Else a part name, "guid:<guid>" or "part:<object id>/<index>".
    // "cut:<name>" = the pieces that were cut from the file with this name in the record of the cuts.
    std::string part;
};

struct NewPart
{
    std::string mesh_file;
    int         copies = 1;
};

// A part that only has the name of a linked part is that part.
struct SameNameAnswer
{
    std::string link, id; // of the part, from the question
};

struct UpdateOptions
{
    std::vector<Replacement> replacements;
    std::vector<Replacement> old_meshes; // what the parts were made from
    // Link, or mesh file of a part without one -> whether its new bodies are the parts that are gone: "no", or the id of the
    // question for a yes.
    std::vector<std::pair<std::string, std::string>> same_parts;
    std::vector<std::pair<std::string, int>> readings; // link, or mesh file of a part without one -> the number of the reading of its old cut
    std::vector<SameNameAnswer> same_names;
    std::vector<NewPart>     additions;  // new objects
    std::string              one_object; // the name of the one that all additions become parts of; empty = one object each
    Extras                   extras;
    Policy                   policy;
    std::vector<std::string> temp_folders; // where to look for open projects
    std::string              output;       // empty = in place, with a backup
    std::string              backup_folder;
    bool                     dry_run = false;
    bool                     rewrite_unchanged = false; // write parts whose shape did not change too; for tests
    std::function<void()>    before_replace; // called when the new file is about to take the place of the old one; for tests
    MeshLooks::Counts       *looks = nullptr; // counts what was done to tell parts apart; for tests
};

// There are parts with the name of the mesh file, and the findings say why they are not meant.
struct NoPartError : Error
{
    NoPartError(const std::string &text, const Json &findings) : Error(text), findings(findings) {}
    Json findings;
};

// Puts new meshes into a project. Every CAD point that did not change keeps its place on the plate, and every
// archive entry that has nothing to do with the changed parts keeps its bytes. The result has a "status":
// "unchanged", "planned" (dry run), "written", "refused" (see "findings"), "project-open" or "needs-decision" (see
// "decision"). "level" is the highest level of the findings.
Json update(const std::string &path, const UpdateOptions &options);

} // namespace Onslicer

#endif
