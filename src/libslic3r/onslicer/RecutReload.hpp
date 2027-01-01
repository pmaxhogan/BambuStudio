#ifndef slic3r_onslicer_RecutReload_hpp_
#define slic3r_onslicer_RecutReload_hpp_

// What a program needs around record_cut() and plan_refresh(): reading source files and naming them, finding the
// pieces among some volumes, and what to say or ask. No GUI types, so that tests reach all of it.

#include "Recut.hpp"

namespace Slic3r { namespace Recut {

// ---- Files ---------------------------------------------------------------------------------

struct MeshSettings                          // for STEP files; the ones of the import dialog
{
    double linear_deflection { 0.003 };
    double angle_deflection { 0.5 };
    bool   split_compound { false };
};
// All solids of a file in one mesh, where the file has them. Empty when there is nothing to read.
std::optional<indexed_triangle_set> read_source(const std::string &path, const MeshSettings &settings = {});

// The name under which a recipe knows a file: without folders, as they are nobody's business in a shared project.
// Empty for something that is no source: a project file, or nothing.
std::string source_name(const std::string &path);
// Two files with the same name in one project get "part.stl" and "part.stl~2".
std::string file_name_of(const std::string &source); // back to "part.stl"
std::string file_name_of(const Journal &journal, const std::string &source); // also when `source` is the id of a link
// Fills Journal::link_files from link.json, for solids that have the id of a link as their file, and what it says about
// whole parts. load_recipe() calls it. `auxiliaries`: folder of the project's auxiliary files; may be empty.
void name_links(Journal &journal, const std::string &link_data, const std::string &auxiliaries = {});

struct SourcePath
{
    std::string path;                        // in full; empty: not found
    bool        beside { false };            // in the folder of the project
    bool        accepted { false };          // the user has said Yes to this path for this project, see accept_path()
};
// Where to read a source from. The folder of the project always wins: `remembered`, a full path that this computer
// used for this project before, may belong to the original of a project that was copied. Names without a folder are
// not looked up, as that would depend on where the program was started. When the project has two sources of the same
// file name, the folder cannot hold both, so there the remembered path comes first.
SourcePath find_source_file(const std::string &project_file, const std::string &source, const std::string &remembered = {}, const Journal &journal = {});
// Where to read a part from while it is cut, given its ModelVolume::source::input_file. The full path comes first, as
// the part was read from there, but only if this program opened that file, now or, by `known`, earlier. Any other path
// comes from a project, and a cut does not say that it opens files: of that only the name counts, beside the project.
std::string file_of_part(const std::string &input_file, const std::string &project_file, const std::map<std::string, std::string> &known = {});
// The paths that this computer remembers, for example in the settings of the app. They are not in the project, where
// they would be nobody's business. By project and part: two projects can start from the same file and go separate ways.
struct PathMemory
{
    std::function<std::string(const std::string &key)>                    get; // empty: nothing is known
    std::function<void(const std::string &key, const std::string &path)>  set;
};
// For the named solids of the recipe. A path is remembered when a cut was recorded with it, and when the user picked it
// and the reload was done or found nothing to do. After that the project does not ask for it again.
void remember_path(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path);
// The user saw this path in a question and said Yes, and the reload was done: question() does not bring it up again,
// report() names it instead. For another path, or another project, there is a question again. It lives on this computer
// only: nothing in a project can say that a path was accepted.
void accept_path(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path);
bool is_accepted(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path);
// The one that is remembered for a solid, or nothing.
std::string remembered_path(const PathMemory &memory, const Journal &journal, int solid);
// find_source_file() with the path that is remembered for these solids. When it finds nothing, the user has to be asked.
SourcePath find_source_file(const PathMemory &memory, const std::string &project_file, const Journal &journal, const std::string &source, const std::vector<int> &solids);
// For CutSources::named. This path only tells a file from another one of the same name, for sources_at_cut(). It comes from the
// project, so nobody may read it, and known_paths() does not have it.
void remember_named(const PathMemory &memory, const Journal &journal, const std::vector<int> &solids, const std::string &path);
std::map<std::string, std::string> named_paths(const PathMemory &memory, const Journal &journal); // by the name of the source
// All sources of the recipe that can be found without asking, by name. For sources_at_cut() and file_of_part().
std::map<std::string, std::string> known_paths(const PathMemory &memory, const std::string &project_file, const Journal &journal);
bool       is_beside(const std::string &project_file, const std::string &path);
bool       is_full_path_of_file(const std::string &path);

// For record_cut(). When a file is gone, or no longer holds the mesh that is about to be cut, the mesh itself is
// taken, moved back to where the file had it.
//   find_file  gives the full path for ModelVolume::source::input_file, or nothing, see file_of_part(). Without it no file is read.
//   known      full paths of sources that the recipe has already, by name: see known_paths()
//   journal    what name_links() put there tells which parts are linked
//   named      see named_paths()
// Parts that name one full path come from one file, however they spell it. Two full paths are two files, also when none is found
// or one file beside the project stands in for both.
CutSources sources_at_cut(const ModelObject &before, const std::function<std::string(const std::string &)> &find_file = {},
                          const std::map<std::string, std::string> &known = {}, const MeshSettings &settings = {}, const Journal *journal = nullptr,
                          const std::map<std::string, std::string> &named = {});

// For a message right after a cut or split that was not recorded: what "Reload from disk" will do with the pieces, and
// why. Empty when it was recorded, and for a part that was made in the program, as nobody expects it there. `from`: the
// parts that were cut or split, or the object as it was given to record_cut().
std::string cannot_reload(const std::string &why);
std::string not_recorded(const std::vector<const ModelVolume *> &from, const std::vector<RecordResult> &results);
std::string not_recorded(const ModelObject &before, const std::vector<RecordResult> &results);

// ---- Pieces --------------------------------------------------------------------------------

// Quick enough for a menu, needs no solids. May say yes to a volume that only has as many facets as a piece.
bool may_be_piece(const Journal &journal, const ModelVolume &volume);

struct PiecesFound
{
    std::vector<const ModelVolume *>        volumes; // those that are pieces, also when they were edited since
    std::map<std::string, std::vector<int>> solids;  // to be refreshed, by source name; that name can be empty
    std::map<std::string, std::vector<const ModelVolume *>> parts; // the pieces of each source name
};
// Measures each volume once.
PiecesFound find_pieces(const Journal &journal, const std::vector<const ModelVolume *> &volumes);
// RefreshEntry::whole_copy for a reload of `path`: is one of the selected parts whole and from this file, so that the normal reload
// brings it there, too? It looks for the file where the normal reload does. When the user would have to pick it, the answer is no.
bool        has_whole_copy(const Journal &journal, const std::vector<const ModelVolume *> &selected, const std::string &path);
// Known to the record, also when it was changed or cannot be told from another one. After "split to objects" only the
// parts without this need record_split().
bool        is_recorded(const Journal &journal, const ModelVolume &volume);

// ---- Pieces without a record ---------------------------------------------------------------

// Cut or split by a program that records nothing, or in a project that did not know the file. The user picks the file.
//
// Quick enough for a menu. A part that was opened with a project, and has the name of the project instead of its own file.
// That says nothing about how it was made: only adopt_old_pieces() finds that out.
bool lacks_file(const ModelVolume &volume);
// After a cut or split that was not recorded, the pieces have no file at all. This gives the solid ones a name with which
// lacks_file() is true: the project that the part came from, as saving and opening would do, or a name made from that of
// its own file. `from`: the parts that were cut or split. A cut names its pieces after them. Nothing for the pieces of a
// part that was made in the program, and of one converted from another unit, as they do not fit into its file.
void keep_origin(const std::vector<const ModelVolume *> &from, const std::vector<ModelVolume *> &pieces);
void keep_origin(const ModelObject &before, const std::vector<ModelVolume *> &pieces);

struct OldPieces
{
    std::string                      source;  // the name of the file in the recipe
    std::string                      file;    // the same for the user
    std::vector<ModelVolume *>       found;   // in the recipe now
    std::vector<const ModelVolume *> missing; // selected, or of the same cut or name as the others, but not worked out
    std::vector<const ModelVolume *> equal;   // to several bodies of the file, see SplitParts::unsure
    // Not empty: ask. A file that has grown since looks as if a piece had been cut where the part ended before. What tells
    // it from a real cut is the piece on the other side, but the user may have deleted that.
    std::string                      doubt;
    std::string                      question; // the last line of that: Yes is right, No changes nothing
    std::vector<ModelVolume *>       marked;  // that got a guid
    bool                             full { false }; // the record has no room for them, so nothing was found
};
// Works out how the selected parts were made from this file, and the other parts of the project that lack a file, too:
// the pieces of a part change together. Changes nothing when none of the selected ones is from the file.
//   path, file   what the user picked, and what read_source() gave for it
//   known        see known_paths()
//   link_data    see read_link_file(). Parts of a link go into the record under the name of its mesh, whatever the name
//                of the picked file is: the link finds them by that.
OldPieces   adopt_old_pieces(Model &model, Recipe &recipe, const std::vector<const ModelVolume *> &selected, const std::string &path, const indexed_triangle_set &file,
                             const std::map<std::string, std::string> &known = {}, const Options &options = {}, const std::string &link_data = {});
// When the user gives up after that. The recipe is a copy of the caller.
void        take_back(const OldPieces &old);
std::string describe(const OldPieces &old);

// ---- What to tell the user -----------------------------------------------------------------

enum class Ask {
    Nothing,       // no piece comes from these files
    Unchanged,     // tell that nothing changed; the text names copies that are still old
    Stays,         // nothing to do for the pieces: show the text, which names the copies that stay, and go on with the parts that were never cut
    Apply,         // go ahead
    Confirm,       // show the text and ask
    Choose,        // the part moved in its file: plan with KeepPlane and with FollowPart, show choice(), and ask which
    Reading,       // an old cut can be read in several ways: show reading_choice(), then use_reading(), and plan again
    Replace,       // a new body may be a piece whose body is gone: show the text and ask whether it is the same part
    Shape,         // only the shape says that parts are pieces: show the text and ask. After a Yes confirm_shapes(), and plan again
    Arrange,       // parts stand as in an older version of the file: show the text and question, and tell left_where_it_is() after a No
    Override,      // refused or in doubt, but the user may insist
    Refuse         // show the text
};
struct Question
{
    Ask         ask { Ask::Nothing };
    std::string text;                        // plain English, several lines
    std::string question;                    // Arrange: what to ask below it
};
// With `files`, by source name, a file from outside of the project's folder is named with its path and never applied
// without a question.
using UsedFiles = std::map<std::string, SourcePath>;
Question    question(const RefreshPlan &plan, const Recipe &recipe, const UsedFiles &files = {});
// Is Reason::OlderPlace all that the plan asks about?
bool        asks_for_place(const RefreshPlan &plan);
// Reason::FoundByShape. The question; what a No does when the parts have a link, before the user answers; and what is said after
// it. `others`: other parts of the file are updated.
std::string shape_question(const RefreshPlan &plan, const Recipe &recipe);
std::string shape_no(const RefreshPlan &plan, const Recipe &recipe, bool others);
std::string shape_left(const RefreshPlan &plan, const Recipe &recipe, bool others);
// For the page, and after a No.
std::string may_be_moved(const RefreshPlan &plan);
std::string left_where_it_is(const RefreshPlan &plan, const Recipe &recipe);
// What both alternatives of Ask::Choose lead to.
struct Choice
{
    std::string moved;                       // "part.stl: The part seems to have moved by 5.0 mm in its CAD file.", and the files
    std::string keep, follow;                // warnings and pieces before and after
    bool        possible { true };           // false: neither of them can be done
};
Choice      choice(const RefreshPlan &keep, const RefreshPlan &follow, const Recipe &recipe, const UsedFiles &files = {});
// What the user picks from at Ask::Reading: the readings of one part. The next part, if any, is asked about after that.
struct ReadingChoice
{
    std::string about;                                    // "bar.stl: The cut was not recorded, and ..."
    std::vector<std::pair<size_t, std::string>> readings; // index in plan.readings and what it means; the one in use first
    bool        likely { false };                         // the first one probably is right
};
// Empty when there is nothing to pick, or when one of the readings cannot be chosen (see Reading::M).
ReadingChoice reading_choice(const RefreshPlan &plan, const Recipe &recipe);
// Lets what a plan refused or asked about pass as a warning, after the user insisted. Plan again with the result. The
// question whether a moved part keeps its cut is not answered by that. With Level::Ask only what was asked passes: for
// the plan of choice() that the user took, as its text says those things too.
Options     overridden(Options options, const RefreshPlan &plan, Level highest = Level::Refuse);
// The findings of one level, each line once.
std::vector<std::string> lines_of(const RefreshPlan &plan, const Recipe &recipe, Level level);
// Paint is carried over by position. When a part moved in its file, surface can be too far from where it had its paint, whatever
// the user answers about the move. Nobody measures that, so this only says that it may be. Empty without parts; one without a
// name is "a part".
std::string paint_may_be_missing(const std::vector<std::string> &parts);
// The painted pieces of the plan to which this applies, each name once.
std::vector<std::string> painted_and_moved(const RefreshPlan &plan);
// What stays as it is, although it looks like a piece: one line for each part.
std::vector<std::string> left_lines(const RefreshPlan &plan, const Recipe &recipe);
// "Reloaded bracket.stl: 2 pieces updated." With the lines of left_lines() and that of paint_may_be_missing() when `left` is set.
std::string report(const RefreshPlan &plan, const Recipe &recipe, const UsedFiles &files = {}, bool left = true);

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_RecutReload_hpp_
