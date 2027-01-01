#ifndef slic3r_onslicer_RecutLinks_hpp_
#define slic3r_onslicer_RecutLinks_hpp_

// New meshes for parts that a project knows by their link to a CAD document, cut or not. The links are in the project
// as Auxiliaries/Onshape/link.json, schema onslicer.link/1. onslicer-cli reads and writes the same fields:
//   links[].id, links[].mesh_file
//   links[].bind.guids          the parts in one piece, by ModelVolume::part_guid()
//   links[].bind.pieces[].guid  the pieces of recorded cuts
//   links[].bind.<other>        kept as it is, also when a new entry takes the place of the old one and does not have it
//   links[].applied.cad_center  center of the mesh in its file
//   links[].applied.src_entry   the mesh file, "Auxiliaries/Onshape/src/<link id>.stl", the only one of this link. Undo
//                               keeps the older ones, see RecutStore.hpp.
// No GUI types, so that tests reach all of it.

#include "RecutReload.hpp"

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace Slic3r { namespace Recut {

// ---- link.json -----------------------------------------------------------------------------

extern const char *const LinkSchema;         // "schema" in link.json
extern const char *const LinkSources;        // the folder of src_entry, below Auxiliaries
constexpr size_t         MaxLinks = 10000;   // with more, link.json counts as a file that cannot be read

// Nothing when there is no file. An empty text when it cannot be opened or is too long; `readable` is false then.
std::optional<std::string> read_link_file(Model &model, bool *readable = nullptr);
// For whoever changes them: `link_data` is empty when the project has none. False with an error when they cannot be read,
// and then nobody may write new ones over them.
bool read_links(Model &model, std::string &link_data, std::string &error);
// Without a text the file is removed. False when it cannot be written.
bool                       write_link_file(Model &model, const std::optional<std::string> &text);

// links[].bind.not_this has the guids of parts of which somebody said that they are not the part of the link, though they
// have its name or the shape of a piece. Such a part is none of the link, whatever else speaks for it. The list is kept when a new entry takes the place of the old
// one (but for the parts that it is bound to), and when "Reload from disk" or "Replace with STL" puts a new volume without a guid in the place of such a part. Make
// one of these before, after everything that adds or deletes other volumes, and call carry() after it. True when
// `link_data` changed. `kept`: false when it had to change and could not, see set_link(). `known`: false when there is link
// data that cannot be read, so nobody can say whether it had to change.
class PartsInPlace
{
public:
    explicit PartsInPlace(const Model &model);
    bool replaced(const Model &model) const; // is any other volume in one of the places?
    bool carry(const Model &model, std::string &link_data, bool *kept = nullptr, bool *known = nullptr) const;
    // "Reload from disk": the new volume is the same part when it comes from a file of the same name. The user can also have
    // picked another file, and then it is another part.
    void hand_on_ids(Model &model) const;

private:
    struct Place { ObjectID object; size_t index; ObjectID volume; std::string guid, file; }; // `file`: its name, without a folder; the name of the part when it names no file
    std::vector<Place> m_places;
};

// "Reload from disk" of recorded pieces. One file, and the recorded solids that get its shapes.
struct ReloadFile
{
    std::string                      key;    // for UsedFiles: the name of the solids, with a number when there are two files of it
    std::string                      name;   // Solid::file
    std::vector<int>                 solids; // of the selected pieces, and those that are known to be of the same file
    std::vector<int>                 unsure; // others with a file of this name, selected or not. Nothing tells whether it is the same file: ask
    std::vector<const ModelVolume *> parts;  // the selected pieces
    std::string                      link {}; // that the solids belong to, when it is one. Two files of it with one path are of one part: RefreshEntry::part
};
// Two solids with a file of one name are bodies of one file, or come from two. Two links, or two paths that this computer
// remembers, tell them apart. The same link, the same path or the same mesh tell that it is one. Each solid is in one place of
// the result. `same_file`: solids of which the user said that they are of one file.
std::vector<ReloadFile> files_of_reload(Model &model, const Journal &journal, const PathMemory &memory, const PiecesFound &found, const std::vector<std::set<int>> &same_file = {});
// The question about `unsure`. After an answer files_of_reload() is called again: after a Yes with all of them in `same_file`,
// after a No with the pieces of the record as name_apart() left it. The path is remembered for all of a file after the reload.
std::string             same_file_question(const Model &model, const Journal &journal, const ReloadFile &file);
// After a No: these solids come from another file of the same name. That is kept in the record: "a.stl~2".
void                    name_apart(Journal &journal, const std::vector<int> &solids);

// For "Reload from disk", which finds a file by its name beside the project. The mesh of a link can be there, too.
struct FileOfParts
{
    std::string                      path;
    std::vector<const ModelVolume *> parts; // that shall get its shape
};
struct WhoseFile
{
    bool                       known { true }; // false when the link data cannot be read, so nobody can say whose file it is
    // The file of a link, and one of the parts does not belong to that: the name of the linked part, for a question. A part
    // whose link is only known by the name of the file belongs to it.
    std::optional<std::string> linked;
};
// For all files of one reload: the links are read once. One for each of `files`.
std::vector<WhoseFile> whose_files(Model &model, const Journal &journal, const std::string &project_file, const std::vector<FileOfParts> &files);

struct LinkedVolume
{
    size_t object { 0 }, volume { 0 };       // indices in the model
    bool   piece { false };                  // of a recorded cut
};
// Parts that were split off, and were recorded with a file of another name, though they belong to `link`: is their body at
// another place in `kept`, the mesh that the project keeps for the link? Then the next update can put them at a wrong
// place. To be asked before that update. A body that the file has several times is not listed.
std::vector<LinkedVolume> recorded_elsewhere(const Model &model, const Journal &journal, const std::string &link_data, const std::string &link, const indexed_triangle_set &kept);

// First by guid, then by the name of the mesh file: a cut in the program gives new guids. While a bound part is left, one
// with a guid of its own needs more than the name: the mesh of a bound part, or of the file that the project keeps for the
// link. `auxiliaries`: folder of the project's auxiliary files, for that file; may be empty.
std::vector<LinkedVolume> find_link(const Model &model, const Journal &journal, const std::string &link_data, const std::string &link, const std::string &auxiliaries = {});
// The same for all links at once, one after the other.
std::vector<LinkedVolume> find_all_links(const Model &model, const Journal &journal, const std::string &link_data, const std::string &auxiliaries = {});

// The ids of the links that an update could do nothing for, because their part is not in the project. Parts that somebody
// split without a record are there, whatever their names, if the project keeps their mesh file. Empty when the links cannot be read. May read mesh files of the project.
std::vector<std::string> links_without_part(const Model &model, const Journal &journal, const std::string &link_data, const std::string &auxiliaries, const Options &options = {});

// The links of the project as they are now, also after undo and redo. It can be asked again and again: what takes long is
// remembered, see RecutRemember.hpp. Everything else is looked up each time.
// The record of a project together with what its links say, as load_recipe() reads it, but without the meshes. Nothing when it
// has none that can be used. Read again only when one of the two texts has changed, as menus ask often. Until the next call.
const Journal *journal_of(Model &model);

struct LinkState
{
    bool                     readable { true }; // false: link.json is there and cannot be read now, is too long, or has too many links. The rest is empty then.
    std::string              links;             // the text of link.json; empty: none
    std::vector<std::string> without_part;      // ids, see links_without_part()
};
LinkState link_state(Model &model, const Journal &journal, const Options &options = {});

// Puts the entry, the JSON text for links[], in place of the one with the same id or adds it, and binds it to the parts
// of these objects that come from its mesh file. `link_data` may be empty; the project gets `project_id` then. False
// with an error: `link_data` and the files are as before, but parts that had no id may have one now. `auxiliaries`:
// folder of the project's auxiliary files, where the mesh file is kept; may be empty. `followed`: the record to store with
// it, when it had to take over the ids of the parts, see follow_ids().
bool set_link(Model &model, const Journal &journal, std::string &link_data, const std::string &entry, const std::vector<size_t> &objects, const std::string &project_id, std::string &error,
              const std::string &auxiliaries = {}, std::optional<Journal> *followed = nullptr);

// An answer that changes no part: the record and link.json, both or none. `ready` is called right before the first of them
// changes, when nothing is expected to fail any more, and not at all when nothing has to be stored or when it fails. So an undo
// step that begins there is never empty.
struct AnswerStored
{
    bool ok { false };
    bool full { false };  // not stored, as the record would not be read any more: Reason::RecordFull
    bool links { false }; // not stored, as link.json cannot be written
};
AnswerStored store_answer(Model &model, const Recipe &recipe, const std::string &link_data, const std::function<void()> &ready = {});

// Reason::FoundByShape, a No: these parts are no pieces of the file of the link, and nobody is asked about them again. Written
// into links[].bind.not_this, and the record knows no part for these pieces any more. False when that cannot be stored: then
// both are as before, but parts that had no id may have one. `full`: true when the record has no room. Plan again after it.
bool leave_by_shape(Model &model, Journal &journal, std::string &link_data, const std::string &link, const RefreshPlan &plan, const std::string &auxiliaries = {}, bool *full = nullptr);

// The same with the files of the project. A project that has no id gets one with its first link. False with an error:
// link.json is as before; the caller takes back the rest. `ids_lost`: true when no part of the project had an id that somebody
// knows, and pieces were found by their shape. The record has their ids then.
bool store_link(Model &model, const Journal &journal, const std::string &entry, const std::vector<size_t> &objects, std::string &error, bool *ids_lost = nullptr);

// ---- Updates -------------------------------------------------------------------------------

struct LinkUpdate
{
    std::string link;                        // links[].id
    std::string file;                        // full path of the new mesh; its name is links[].mesh_file
    std::string entry;                       // JSON text: the complete new entry; empty: the entry stays
    std::string old_file;                    // full path of the mesh from before; may be empty, missing or wrong. Only used
                                             // when the project keeps none, and only where the parts prove that it is right.
    bool        body_is_same { false };      // the user was shown the two sizes of a BodyUndecided and said that it is the same part
};
enum class WhenMoved { Ask, Stay, Follow };  // the whole part moved in CAD: what about its cut, or its place on the plate
enum class WhenUnsure { Ask, Apply, Skip };  // the part changed so much that its cut may not suit it
struct UpdateAnswers
{
    WhenMoved  moved { WhenMoved::Ask };
    WhenUnsure unsure { WhenUnsure::Ask };
};
enum class LinkStatus {
    Updated,
    Unchanged,                               // the project has this mesh already; the entry is still replaced
    NeedsDecision,                           // see LinkResult::decision; nothing of the whole call was done
    Waiting,                                 // not done because another update of the call needs a decision
    Declined,                                // WhenUnsure::Skip, or CutReadingUndecided, or BodyUndecided
    Refused,
    NotFound,
    Failed
};
// LinkResult::code: one recorded solid has the pieces of two links. An update would change both.
constexpr const char *RecordShared = "cut-record-shared";
// The record names a file that no link has. The question is whether that is the part of the link.
constexpr const char *RecordOtherFile = "cut-record-other-file";
// LinkResult::code, Declined: the link knows no part of the project by its id, and nothing tells whether one that has the name
// of its file is its part. See LinkPlan::by_name.
constexpr const char *SameName = "same-name";
// The same, and the part has not the shape that the project keeps for the link.
constexpr const char *SameNameOtherShape = "same-name-other-shape";
// LinkResult::code for a cut that this program did not make, e.g. in the official app. It cannot be made again in the
// open project; onslicer-cli can do it when the project is closed.
constexpr const char *CutNotRecorded = "cut-not-recorded";
// LinkResult::code for a part that was split elsewhere and is not a body of the mesh that the project keeps for the link.
constexpr const char *SplitNotRecorded = "split-not-recorded";
// The same, but the part is equal to several bodies of that mesh, and nothing tells which one it is.
constexpr const char *SplitEqualBodies = "split-equal-bodies";
// Its paint is split into more levels than MaxPaintDepth.
constexpr const char *PaintTooDeep     = "paint-too-deep";
// LinkResult::code, Declined: the old cut of the part can be read in several ways, none is likely, and nobody chose one
// with use_reading(). WhenUnsure::Apply does not choose one.
constexpr const char *CutReadingUndecided = "cut-reading-undecided";
// The same: a body of the part is gone and another one is new, but not where the old one was, see Reason::BodyReplaced.
// Only LinkUpdate::body_is_same makes them one part. The app asks for it when it gets WhenUnsure::Apply.
constexpr const char *BodyUndecided = "cut-body-replaced";

struct LinkResult
{
    std::string              link;
    LinkStatus               status { LinkStatus::Failed };
    std::string              decision;       // NeedsDecision: "moved" or "unsure"
    std::string              message;        // plain English
    std::string              code;           // Refused: CutNotRecorded, RecordShared, SplitNotRecorded, SplitEqualBodies, PaintTooDeep, "converted-unit", or to_string() of a Reason; Failed: "record-not-stored", "record-full" or empty; Declined: CutReadingUndecided, BodyUndecided; NeedsDecision "unsure": BodyUndecided or RecordOtherFile when it is among the reasons
    std::vector<std::string> warnings;
    int                      parts { 0 }, pieces { 0 }; // volumes in one piece, and pieces of cuts
    // NeedsDecision
    bool                     cut { false };
    std::string              stay, follow;             // "moved": what this answer does
    std::vector<double>      size_before, size_after;  // "unsure": mm; no size_after: not found in the new mesh
    double                   stayed { -1. };           // "unsure": share of the old surface that is still there
};

struct PartSwap                              // of a part in one piece
{
    ObjectID object, volume;
    Vec3d    c_old { Vec3d::Zero() };        // the mesh of the volume is around this point of the file
};
// Parts of one shape of which only the name of their file says that they are the part of a link.
struct NameOnly
{
    std::vector<ObjectID> volumes;
    std::string           names, file;       // for the texts
    bool                  other_shape { false }; // than the mesh that the project keeps for the link
};
// What an update does with one part or recorded piece of the project.
enum class Verdict
{
    Written,  // it gets the new mesh
    UpToDate, // it is the link's and has the new mesh already
    Asked,    // the question is about it
    Waits,    // it is the link's, and gets nothing before a question about another part or another link is answered, or as there is no new mesh
    Left,     // another part: it stays as it is, and can be named
    Refused,  // it cannot be updated, or not together with another part of the link
    None      // it has nothing to do with the link
};
// LinkPart::code of parts that stay, beside SameName and SplitNotRecorded.
constexpr const char *NotThis     = "not-this";     // somebody said that it is not the part of the link
constexpr const char *ChangedCopy = "changed-copy"; // of a piece: it has none of the recorded shapes any more
constexpr const char *SameShape   = "same-shape";   // it only has the shape of a piece
constexpr const char *Skipped     = "skipped";      // it is unsure, and WhenUnsure::Skip has answered that
// Of parts that are Refused because the whole update has failed, for example without a file that can be read.
constexpr const char *UpdateFailed = "update-failed";
struct LinkPart
{
    std::string  link;
    LinkedVolume at;
    int          solid { -1 };                // of a recorded piece
    Verdict      verdict { Verdict::None };
    std::string  code;                        // Asked, Waits, Refused: that of the result, or its decision. Left: why, also Reason::BodyGone
    bool         known { false };             // the link lists it or a piece of the same part, or it is of the mesh that the project keeps for it
};
struct LinkPlan
{
    LinkResult            result;            // as it will be when it is applied
    LinkUpdate            update;
    indexed_triangle_set  mesh;
    std::vector<PartSwap> swaps;
    std::set<ObjectID>    others;            // volumes with only the name of the link's part
    NameOnly              by_name;           // SameName, SameNameOtherShape: the parts that the question is about
    bool                  has_refresh { false };
    RefreshPlan           refresh;
    std::vector<RefreshEntry> entries;       // what `refresh` was planned with
    std::set<int>         adopted;           // solids recorded with a file that no link has: they belong to this link from now on
    Options               options;
    // What happens to each part when this and the other plans of the call are applied, in the order of the project; see all_parts() for
    // those that have nothing to do with the link.
    // An open question of another link holds this one back only when that one is NeedsDecision (a part has moved, or something is
    // unsure): no part of the call is Written then. A link that is Declined (SameName, Reason::FoundByShape and the others) waits
    // alone, and what is Written elsewhere is applied. So look at the results of all links to know whether something is open.
    // Applying can still fail, for example without room for the record: apply_links() says so in its result. New bodies and connectors
    // that go are in `refresh`. Parts that another program has split are Refused unless record_link_splits() was called before.
    std::vector<LinkPart> parts;
    std::optional<long long> grows;          // the link data gets at most so many bytes longer; nothing: nobody could read it then
};
// The question, and what is said after a No. Before it, a No does what shape_no() says.
std::string name_question(const NameOnly &parts);
std::string name_no(const NameOnly &parts);
std::string name_left(const NameOnly &parts);
// The parts of a project that have no id. An id that an answer gives to one of them is part of the answer: without it the part can
// count as another one than before. So whoever drops an answer calls take_back(), as long as the project has the same parts.
class NewIds
{
public:
    explicit NewIds(Model &model); // before the first answer
    void take_back() const;

private:
    Model &                       m_model;
    std::set<const ModelVolume *> m_without;
};
// The answer, for good: written into links[].bind.guids or not_this. Parts without an id get one. False when that cannot be
// stored, or for pieces that nothing tells apart: then the text, the record and the ids are as before. `full`: true when the record
// has no room. Plan again after it. `journal`: the record of the project, also when it has nothing;
// the caller stores it with the links. After a Yes about recorded pieces it has their ids, and the link lists them as pieces: else
// parts that were found by their shape would be whole parts from then on. After a No they stay pieces of their own file.
bool answer_name(Model &model, std::string &link_data, const std::string &link, const NameOnly &parts, bool yes, Journal &journal, bool *full = nullptr);
// What was asked in one command. An answer that could not be kept must not bring the same question again and again.
class AskedOnce
{
public:
    // False when one of the parts was in a question of this kind for this link before. `what`: LinkResult::code
    bool is_new(const std::string &link, const std::string &what, const std::vector<ObjectID> &volumes);

private:
    std::set<std::tuple<std::string, std::string, ObjectID>> m_asked;
};
using MeshReader = std::function<std::optional<indexed_triangle_set>(const std::string &path)>;
// Before plan_links(), with the same updates: writes a split that this program did not make into the recipe, a copy of the
// caller, when every part that looks split off is a body of the mesh that the project keeps for the link. No question is
// needed then. Returns the parts that got a guid for it. The caller takes both back when stores_recipe() is false. When it is
// true for another link of the call, the record of a link that was not updated stays, too: it is proven, so it stays true.
std::vector<ModelVolume *> record_link_splits(Model &model, Recipe &recipe, const std::string &link_data, const std::vector<LinkUpdate> &updates, const std::string &auxiliaries, const Options &options = {});

// `auxiliaries`: folder of the project's auxiliary files, for the mesh that a link was made from; may be empty.
// Changes nothing. One plan per update, in their order. When one needs a decision, no other is Updated. An update that the
// link data may have no room for is Failed: without its entry nobody would know later where the new mesh was in its file.
// Here each update is looked at as if it were the only one.
// An update without a file asks what is known without a new mesh: LinkPlan::parts, and the questions and refusals that need none.
// Its result is Waiting then, and apply_links() does nothing with it.
std::vector<LinkPlan> plan_links(const Model &model, const Recipe &recipe, const std::string &link_data, const std::vector<LinkUpdate> &updates, const UpdateAnswers &answers, const MeshReader &read,
                                 const std::string &auxiliaries = {}, const Options &options = {});
// Each solid part of the project once, in its order: those of LinkPlan::parts, and None for all others.
std::vector<LinkPart> all_parts(const Model &model, const LinkPlan &plan);
bool                  changes_model(const std::vector<LinkPlan> &plans);
// Whether apply_links() needs the recipe in the project: for new meshes of pieces, or because a new entry names the parts
// of a split that record_link_splits() has just found. `before`: the journal without that.
bool                  stores_recipe(const std::vector<LinkPlan> &plans, const Journal &before, const Journal &now);

// Does what the plans say to the model, the recipe and the text of link.json, and returns the results. `changed` gets
// the objects with a new mesh. The caller brings the objects down to the bed and stores the recipe and the text. The
// updates before one can have taken its room: then it is Failed, too. So is one of pieces whose record cannot be stored:
// that is done here, before they change. `starts` is called for each other one that changes parts, right before it does.
// The first time the project is as it was before the call, with the record and the mesh files of the links. The text
// changes once, at the end: after an exception it is as before, but parts, the recipe, the record in the model and kept
// mesh files may have changed.
std::vector<LinkResult> apply_links(Model &model, Recipe &recipe, std::string &link_data, std::vector<LinkPlan> plans, std::set<ObjectID> &changed, const std::string &auxiliaries = {},
                                    const std::function<void(const LinkPlan &)> &starts = {});

// The answers of the user, then the plans that were made with them: `recipe` and `link_data` hold the answers, `before` and
// `links_before` the project without them. When no planned update changes a part, the answers are stored first, by themselves. When
// that fails nothing is applied: the results say so, and `recipe`, `link_data` and the ids of the parts are as before. `ids`: from
// before the first answer. `begins` is called once, right
// before the first change of the project, whatever it is.
struct AnswersApplied
{
    std::vector<LinkResult> results;
    AnswerStored            stored;            // of answers that were stored by themselves
    bool                    refused { false }; // they could not be stored
};
AnswersApplied apply_answered(Model &model, Recipe &recipe, std::string &link_data, const Recipe &before, const std::string &links_before, const NewIds &ids, std::vector<LinkPlan> plans, std::set<ObjectID> &changed,
                              const std::string &auxiliaries = {}, const std::function<void()> &begins = {}, const std::function<void(const LinkPlan &)> &starts = {});

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_RecutLinks_hpp_
