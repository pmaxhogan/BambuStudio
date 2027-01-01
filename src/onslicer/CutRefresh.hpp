#ifndef ONSLICER_CUT_REFRESH_HPP
#define ONSLICER_CUT_REFRESH_HPP

#include "Geometry.hpp"
#include "Policy.hpp"

#include "libslic3r/onslicer/Recut.hpp"

#include <map>
#include <memory>
#include <set>

namespace Onslicer {

class LoadedProject;

// What a project says about its cuts: which part, by guid, was cut from which mesh file. A file has the name that
// was used when the cut was recorded, for example a file name or a link id.
struct RecordedPiece
{
    std::string guid, file;
    int         op = 0, output = 0; // in the record
    int         solid = -1;         // this one and its file are in CutRecord::key_of_solid
};
// The pieces of different files can have one name in the record, and then they can belong to different links. So everything goes by a key
// for each group of them. It is the name when there is only one group.
struct CutRecord
{
    bool                               present = false, readable = false;
    std::set<std::string>              files;
    std::map<std::string, std::string> file_of_guid;
    std::vector<RecordedPiece>         pieces; // also those that were cut once more, and the copies that the app noted
    std::map<int, std::string>         key_of_solid; // of files with a name

    // Solids of one name that are not in the same group get keys of their own. `groups`: by the solid; all of key_of_solid.
    template<class Group> void split_names(const std::map<int, Group> &groups)
    {
        std::map<std::string, std::map<Group, int>> firsts; // name -> group -> its first solid
        for (const auto &[solid, name] : key_of_solid)
            firsts[name].emplace(groups.at(solid), solid);
        for (auto &[solid, key] : key_of_solid)
            if (const auto &same = firsts.at(key); same.size() > 1)
                key += '\n' + std::to_string(same.at(groups.at(solid)));
        use_keys();
    }
    static std::string       name_of(const std::string &key) { return key.substr(0, key.find('\n')); }
    std::vector<std::string> keys_of(const std::string &name) const;
    void use_keys(); // brings the files and the pieces in line with key_of_solid
};
CutRecord parse_cut_record(const std::string &text);
CutRecord read_cut_record(const Project &project);

Slic3r::Recut::Options options_of(const Policy &policy);

struct CutFile
{
    std::string name; // its key in the record
    std::string path;
    std::string record_as;       // the name that its solids get in the record; empty: they keep theirs
    bool        certain = false; // the caller named the parts by guid, so an unlikely new version is no reason to refuse
    int         link       = -1;    // that its key belongs to
    bool        whole_copy = false; // the call brings a copy of the part that was never cut to this file, see Recut::RefreshEntry
};
// A piece without a record, with the mesh it was cut from. The cut is read off the piece.
struct UnrecordedPiece
{
    size_t               object = 0, part = 0;
    std::string          file; // name for the record
    std::shared_ptr<const indexed_triangle_set> old_mesh; // as exported; many pieces can have one
};

// Parts that the app split off from one mesh file, without a record of it. Bodies can be equal, so it takes all of these
// parts to tell which one is which.
struct UnrecordedSplit
{
    std::string                            file;     // name for the record
    std::shared_ptr<const indexed_triangle_set> old_mesh; // as exported
    std::vector<std::pair<size_t, size_t>> parts;    // object, part; no pieces of a cut
};
struct SplitSearch
{
    std::set<std::pair<size_t, size_t>> found;  // some bodies of the file, and which ones is certain
    // Of these, the ones that have equal bodies next to them, with what told which one it is: "place" in the object, "number"
    // in the name, "object-place" of the object.
    std::map<std::pair<size_t, size_t>, std::string> matched_by;
    std::set<std::pair<size_t, size_t>> unsure; // equal to several, and nothing tells which one
};
// The project as the loader of the app sees it. It is as before afterwards.
SplitSearch find_split(Slic3r::Model &model, const UnrecordedSplit &split, const Policy &policy);
// For a call that changes parts. Throws when Project has other parts, or when a name is too long.
std::unique_ptr<LoadedProject> load_checked(const std::string &path, const Project &project);

// The answer to the question how an old cut is to be read.
struct ChosenReading
{
    std::string file;  // in the record
    int         n = 0; // as in CutSummary::details
};
// The answer to the question whether new bodies are the parts of a split that are gone.
struct SamePart
{
    bool        same = false;
    std::string id;     // a yes is only good for the question with this id, see CutSummary::details
    std::string option; // how the caller calls the file
};
struct CutAnswers
{
    std::vector<ChosenReading>      readings;
    std::map<std::string, SamePart> same_parts; // file in the record -> answer
    std::string                     project;    // hash of the project file, for the ids
};

// A piece after its cut was made again on the new mesh.
struct CutPiece
{
    size_t        object = 0, part = 0;
    SourceMesh    mesh;  // centered; what the project gets
    std::string   xml;   // content of <mesh>, with paint if the policy keeps it
    Slic3r::Vec3d shift = Slic3r::Vec3d::Zero(); // of the center, in the frame of the mesh
    std::string   guid;
    Json          report;
};
// A body that the new mesh file has and the old one did not have, for an object whose parts are the bodies of one split.
// The app puts it at the end of the object, with the settings of one of these parts.
struct AddedBody
{
    size_t              object = 0, next_to = 0; // next_to: the part
    std::string         name, guid;              // the copies of an object have parts with the same guid
    SourceMesh          mesh;                    // centered
    Slic3r::Transform3d relative = Slic3r::Transform3d::Identity(); // to the part before the update
};
// A solid that was moved as a whole inside its file.
struct MovedCut
{
    std::string                            file; // in the record
    Slic3r::Vec3d                          by = Slic3r::Vec3d::Zero();
    std::vector<std::pair<size_t, size_t>> pieces; // object, part
};
// A solid whose pieces are cut again: what somebody needs to see whether the cuts are still in the right place.
struct CutSummary
{
    std::string                            file; // in the record
    std::vector<std::string>               doubts; // finding codes; empty = none
    std::vector<std::pair<size_t, size_t>> pieces; // object, part
    std::set<std::pair<size_t, size_t>>    by_shape; // those of which only the shape says that they are pieces
    Json                                   details; // sizes, fit, planes
};
// The volume of a connector that no longer fits into the cut face.
struct DroppedConnector
{
    size_t object = 0, part = 0; // as in the project before the update
    int    connector = 0;        // number in the cut, from 1
    double sticks_out = 0;       // mm
};
// A solid that stays as it is, because its cut could end up in the wrong place.
struct SkippedCut
{
    std::string reason;                    // finding code
    // As in CutSummary::details; only when nobody can tell which reading is right, or whether it is the same body.
    Json readings = Json::array(), replaced = Json::array();
};
struct CutRefresh
{
    std::vector<DroppedConnector>      dropped;
    std::set<std::string>              outdated; // SamePart::option of answers to another question than the one there is now
    std::vector<MovedCut>              moved;
    std::vector<CutSummary>            solids;
    std::map<std::string, SkippedCut>  skipped; // by file in the record
    std::vector<CutPiece>              pieces; // empty when refused or unchanged
    std::set<std::string>              only_shape; // the files, in the record, with parts that are left because only their shape says that they are pieces
    std::vector<AddedBody>             added;  // in the order of the parts they become
    std::set<std::pair<size_t, size_t>> kept;           // they stay as they are: parts of a split whose body is gone, and copies with a cut that cannot be repeated
    std::set<std::pair<size_t, size_t>> not_reproduced; // unrecorded pieces that do not come from their old mesh
    std::set<std::pair<size_t, size_t>> equal_bodies;   // unrecorded pieces that can come from several bodies of it
    bool                               refused   = false; // the findings say why
    bool                               asks      = false; // see `moved`, or else the doubts in `solids`; what depends on the answer is left out
    bool                               unchanged = false; // at least one of the files has the solid that was cut
    std::map<std::string, std::string> metadata;    // of the model
    std::map<std::string, std::string> auxiliaries; // path below Auxiliaries/ -> content
    std::vector<std::string>           removed;     // entries that the record does not need any more
};
// A part that looks like a recorded piece although the record does not know it. Only the shape says so, and nobody has confirmed it.
struct ByShape
{
    std::string file;            // of that piece, in the record
    bool        in_plan = false; // the plan of the re-cut code asks about it or refuses it: no part of the project is known. Else it is only named.
};
using PartsByShape = std::map<std::pair<size_t, size_t>, ByShape>; // object, part
PartsByShape find_by_shape(LoadedProject &project, const CutRecord &record); // all of them
// Loads the project with the loader of the app, and cuts again in memory. Nothing is written. `link_data`: what the call says about the
// links, which can be more than the project knows; empty: nothing.
CutRefresh refresh_cuts(const std::string &path, const Project &project, const CutRecord &record, const std::string &link_data, const std::vector<CutFile> &files, const std::vector<UnrecordedSplit> &splits, const std::vector<UnrecordedPiece> &unrecorded,
                        const CutAnswers &answers, const Policy &policy, Findings &findings);

// Throws unless a written project has a record that knows these files as current.
void verify_cuts(const std::string &path, const CutRecord &record, const std::vector<CutFile> &files, const Policy &policy);

} // namespace Onslicer

#endif
