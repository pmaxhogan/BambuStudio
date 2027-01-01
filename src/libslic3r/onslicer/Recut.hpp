#ifndef slic3r_onslicer_Recut_hpp_
#define slic3r_onslicer_Recut_hpp_

// Re-applies recorded cuts after the CAD model changed. No GUI types; nothing here shows or asks anything.
//
//   at the cut:   record_cut(), then save_recipe()
//   at a reload:  load_recipe(), plan_refresh(), show the plan if you like, apply_refresh() with save_recipe() in `store`
//   old projects: infer_view(), then adopt_piece()
//
// A piece is a view of its source solid: the solid, clipped by the recorded planes, mapped by one matrix.
// A refresh clips the new solid and puts the mesh into the live volume. The volume keeps its place, settings,
// paint and connectors.
//
// Frames. CAD: coordinates of the source file. OBJ: object frame of the object being cut. OUT(k): object
// frame of the pieces made by cut k; it equals OBJ mapped by the instance matrix without its offset. MESH:
// vertices as stored in a volume, so out = mesh + c, c = centering shift. All lengths are mm.

#include "../CutUtils.hpp"
#include "../Model.hpp"

#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <array>
#include <set>
#include <vector>

namespace Slic3r { namespace Recut {

// ---- Reasons and policy --------------------------------------------------------------------

// Ask: the user has to decide. When the part moved, between two results: plan again with Options::moved_part.
// Otherwise whether to go on: plan again with overridden().
enum class Level { Silent, Warn, Ask, Refuse };

// Why a plan warns or refuses, or a call failed. to_string() gives a stable code for logs and scripts.
enum class Reason {
    // About the call
    SourceNotFound,       // record: no solid of the object is in any of the given files
    PlaneNotRigid,        // record: the cut matrix has scale or skew
    NothingToRefresh,     // no recorded solid comes from the given files
    Unchanged,            // the new file gives the same solid
    PlanOutdated,         // apply: project or recipe changed since the plan was made
    PlanRefused,          // apply: the plan has level Refuse; plan: the entries make no sense
    Canceled,             // apply: the cancel callback returned true; nothing was changed
    RecordNotStored,      // apply: `store` returned false; nothing was changed
    RecordFull,           // record, or storing it: load_recipe() would not read it any more, see within_limits()
    // About the recorded cut
    ContourCut,           // cut by contour with parts moved to the other side
    SelfCheckFailed,      // the record did not reproduce the live pieces
    AnchorNotSupported,   // only Anchor::Absolute is implemented
    AnchorUndecided,      // Anchor::Ask: planned as Absolute, the user has to confirm
    InferredCut,          // the planes were read off the piece, not recorded
    InferredSplit,        // the same for a part that was split off and not cut
    InferredAmbiguous,    // the piece fits its source in several poses; a warning when exactly one of them is likely
    ReadingChosen,        // it did, and the user said which one is right
    StockCutBroken,       // the live piece has open edges or a wrong volume from the stock cut; a refresh repairs it
    // About the new source
    AnotherPart,          // too little of the surface is where it was: other part, frame or unit
    LargeChange,          // instead of AnotherPart when Options::same_part: it is the part, but the cut may no longer suit it
    SurfaceChanged,       // still the same part, but much of its surface is not where it was
    PartMoved,            // the part moved in its file; level Ask as long as Options::moved_part is Ask
    PartGrew,             // looks like a move by `value` mm, but some of it stayed: taken as growth, the cut stays in place
    NewBodies,            // the file has bodies that the old solid did not have
    BodyMissing,          // a body of the old solid is gone
    BodyNotFound,         // none of the bodies of the file can be taken for the old solid, or several can
    SourceNotClosed,      // the new solid has open edges
    TooLarge,             // to repeat its cuts and splits takes more than Options::max_work or max_kept
    OldSourceMissing,     // the recipe lost the old solid; the live pieces are compared instead
    // About one piece
    PieceEdited,          // the live mesh is not the recorded one
    PieceAmbiguous,       // several recorded pieces look like this volume
    PieceMissing,         // a recorded piece is no longer in the project
    PaintTooDeep,         // its paint has more than MaxPaintDepth levels, so it cannot be put on a new mesh, see Options::keeps_paint
    OlderPlace,           // its own place is not known, and it stands to the others as in an older version of the file
    PartIdsLost,          // no part of the project has an id that somebody knows; the record took over those of the parts with the shape of a piece
    FoundByShape,         // only its shape says that it is this piece. Nobody has confirmed it, so nothing is updated without that
    PieceEmpty,           // nothing of the new solid is left on this side
    PieceNotClosed,       // the new piece has open edges although its solid is closed
    SectionOutline,       // the cut face has another number of outlines or holes
    SectionChanged,       // the cut face covers another area
    ShellCount,           // the piece has another number of separate bodies
    VolumeChanged,
    // About the bodies of a part that was split
    BodyGone,             // the body of a piece is no longer there; the piece stays as it is
    BodyDivided,          // it became several bodies; the piece holds all of them
    BodiesMerged,         // the bodies of two pieces became one
    BodyAmbiguous,        // equal bodies moved, and nothing tells which is which
    BodyMoved,            // it moved by `value` mm, others did not
    BodyAdded,            // new bodies became parts next to the others, see RefreshPlan::new_bodies
    BodyLeftOut,          // new bodies are not in the project, as the others are objects of their own
    BodyReplaced,         // the body of a piece is gone and another one is new: maybe the same, see RefreshPlan::replaced
    ConnectorSticksOut,   // it no longer fits into the cut face and is removed from both pieces
    ConnectorNearEdge,
};
const char *to_string(Reason reason);
const char *to_string(Level level);

// When the whole part moved in its file: the plane stays in CAD, or moves along with the part.
enum class MovedPart { Ask, KeepPlane, FollowPart };
// For bodies of the file that the old one did not have. Auto keeps them, unless the part is only recognized without them.
enum class NewBodyPolicy { Auto, Keep, Drop };
// Where a cut plane is when the part changed. Stored with every cut.
enum class Anchor { Absolute, Proportional, Ask };

struct Options
{
    // Limits
    double min_fit { 0.7 };                  // share of the surface that has to be near the other solid
    double fit_distance { 0.02 };            // "near" for min_fit, as share of the part diagonal
    double clear_stretch { 0.25 };           // same_part: only stretched by up to this along X, Y or Z needs no question
    // PROVISIONAL: 0.2 is a first guess, not derived from examples.
    double max_surface_change { 0.2 };       // share of the old surface that may be gone without a warning
    double surface_distance { 0.05 };        // "gone" for max_surface_change
    double min_section_iou { 0.8 };          // overlap of old and new cut face
    double max_volume_change { 0.5 };        // of one piece, relative
    double min_connector_clearance { 3. };   // from connector to the outline of the cut face
    double moved_min_agreement { 0.6 };      // share of the old surface that lies on the new one after the move
    // Enough when none of the faces across the move is where it was. On a thin plate that got thicker on both sides, one of
    // the two large faces and the rim are where a move brings them: more than half.
    double moved_min_share { 0.48 };
    double moved_min_gain { 0.05 };          // and how much better than without a move
    double moved_distance { 0.05 };          // "on" for the two above
    double moved_max_stayed { 0.02 };        // more than this of the faces across the move is where it was: it only grew
    double stayed_distance { 0.01 };         // "where it was" for the above
    // Of one plan, counted in triangles and not in seconds, so that each computer gives the same answer. See PlanWork.
    double max_work { 600e6 };
    double max_kept { 80e6 };
    // Of all plans of one plan_links() together: what they do, and what the finished ones keep.
    double max_work_of_call { 6e9 };
    double max_kept_of_call { 320e6 };
    // Of the faces that look along the move, and of those that look against it, this share has to arrive:
    double moved_min_landed { 0.1 };         // when both ends of the part went the same way
    // When they did not. A part that got thicker on both sides looks like one that moved and got longer at one end, so
    // with 0 the user is asked about both. 0.8: such a part is taken as grown, without a question.
    double moved_clear_landed { 0. };
    // For MoveCertainty: with a small gain, and for a part that was not cut also when its ends did not go the same way.
    double moved_sure_landed { 0.8 };
    double body_min_agreement { 0.5 };       // share of the surface of a body that is on the old solid, to be part of it
    // Tolerances of the geometry
    double plane_snap { 0.0015 };            // vertices this close to a plane are moved onto it, see clip()
    double same_vertex { 1e-4 };             // import and export change vertices by float noise only
    // Behaviour
    // The caller knows that the files hold the same parts as before, e.g. by their link to a CAD document. Then no
    // change is refused for its size. Leave it off for a file that was only found by its name or picked by hand.
    bool            same_part { false };
    MovedPart       moved_part { MovedPart::Ask };
    NewBodyPolicy   new_bodies { NewBodyPolicy::Auto };
    // Off: a body that is new is never taken for one that is gone. The old piece stays, and the new body is added.
    bool            pair_bodies { true };
    // The plan refuses a piece whose paint cannot be put on its new mesh. Off: the caller looks at the paint of
    // RefreshPlan::pieces before apply_refresh(), which refuses it in any case.
    bool            keeps_paint { true };
    // Replaces default_level(). Silent keeps the finding in the plan. The reasons that make a refresh
    // impossible, see can_override(), stay at Refuse.
    std::map<Reason, Level> levels;
    // Called between steps of apply_refresh(). May be empty.
    std::function<bool()>   cancel;
};
Level default_level(Reason reason);
bool  can_override(Reason reason);

// ---- The recipe ----------------------------------------------------------------------------

// CAD files as exported now, not centered, by a name of the caller's choice: a path or a link id. The recipe
// stores that name, so it has to be the same at the cut and at each reload.
using SourceFiles = std::map<std::string, indexed_triangle_set>;

// Tolerant description of a mesh. Not a hash: a project file may move vertices by an ulp.
struct Fingerprint
{
    size_t facets { 0 };
    double volume { 0. };
    double area { 0. };
    Vec3d  bb_min { Vec3d::Zero() };
    Vec3d  bb_max { Vec3d::Zero() };
    Vec3d  centroid { Vec3d::Zero() };       // separates mirrored halves
    Vec3d  second_moments { Vec3d::Zero() }; // integral of x^2, y^2, z^2 over the volume
};

struct SolidVersion
{
    std::string id;                          // key in Recipe::solids
    Vec3d       follow { Vec3d::Zero() };    // the plane was moved along by this much, see MovedPart::FollowPart
};
// One solid that was cut: a whole file, or some of its bodies.
struct Solid
{
    std::string               file;          // key in SourceFiles; empty when it came from no known file
    bool                      whole_file { true }; // false: some bodies of the file; the others were not cut
    std::vector<SolidVersion> versions;      // the last one is current
    // The id of a link with a file of this name that it does not belong to: somebody said so about the part. It only ever keeps
    // the solid out of that link. The answer itself is in links[].bind.not_this. Without a file name: it has the shape of the part
    // of this link, and nothing says that it is that part. Then its pieces are named at each update of the link.
    std::string               not_of {};
};

struct ConnectorDef
{
    int    type { 0 }, style { 0 }, shape { 0 };                  // CutConnectorType, -Style, -Shape
    Vec3d  pos { Vec3d::Zero() };                                 // on the plane, frame of the cut matrix
    double radius { 0. }, height { 0. };
    double radius_tolerance { 0. }, height_tolerance { 0. };      // added to radius and height
    double snap_space { 0. }, snap_bulge { 0. };
};

// One solid that entered the cut.
struct Input
{
    int         solid { -1 };                                     // index in Journal::solids, or -1
    int         op { -1 }, output { -1 };                         // the piece of an earlier cut, or -1
    Transform3d X { Transform3d::Identity() };                    // CAD, or OUT of the earlier cut -> OBJ
    std::string guid {};                                          // of the part that went in. Not in records of older builds
};
struct BodyMark                                                   // finds a body again in the same mesh
{
    Vec3d  center { Vec3d::Zero() };                              // of its bounding box
    double area { 0. };                                           // negative for the surface of a void
    // Tells bodies with the same center and area apart. Not in records of older builds.
    std::optional<double> form;
};
struct Generation
{
    int                   version { 0 };                          // index in Solid::versions
    Vec3d                 c { Vec3d::Zero() };
    Fingerprint           fp;
    // Mode::Split only: the bodies of the input that the piece holds.
    std::vector<BodyMark> bodies;
    bool                  all { false };                          // all of them, whatever they are
    bool                  gone { false };                         // none in this version: the piece shows an older one
};
struct Output
{
    int                     input { -1 };
    bool                    upper { true };
    std::string             guid, object_name;
    std::vector<Generation> gens;                                 // appended by each refresh, never edited
    std::vector<std::string> copies {};                           // guids of the copies that the program noted, see keep_copies()
    bool                    dropped { false };                    // old generations were left out, as the record had no room: see drop_old_states()
    bool                    by_shape { false };                   // the part was found by its shape alone, and nobody has confirmed it
};

enum class Mode {
    Planar,
    Groove,
    // Split to parts or to objects. OUT is the frame of the input, so I0 and C are identity.
    Split,
    Unsupported          // kept so that a refresh refuses with a reason instead of missing the piece
};
struct HalfSpace
{
    Vec3d  n { Vec3d::UnitZ() };             // unit normal, CAD frame
    double d { 0. };
    bool   upper { true };                   // keep n.x >= d, else n.x <= d
};
using Cell = std::vector<HalfSpace>;
// One way to read a piece that nobody recorded: where its part was cut.
struct Reading
{
    Cell   planes;                           // CAD frame
    int    ways { 1 };                       // so many turns of the part give these same planes
    double turn { 0. };                      // degrees between file and piece. 0 is the likely one: a cut turns nothing,
                                             // but the pieces keep how the part was turned on the plate before it
    double matched { 0. };                   // share of the piece vertices that are source vertices
    std::optional<Transform3d> M {};         // CAD to piece. Empty when it needs other bodies of the file, or in a project
                                             // of an older build: it cannot be chosen then
};
// The way without a turn, if it comes first and is the only one. Without it nothing says which reading is right.
bool has_likely(const std::vector<Reading> &readings);

struct Op
{
    Mode                      mode { Mode::Planar };
    Anchor                    anchor { Anchor::Absolute };
    std::vector<Reason>       notes;                              // set when recording, repeated by every plan
    ModelObjectCutAttributes  attributes;                         // informative
    Transform3d               I0 { Transform3d::Identity() };     // instance without offset
    Transform3d               C { Transform3d::Identity() };      // cut matrix, rigid
    Transform3d               rotation_m { Transform3d::Identity() }; // groove only
    Groove                    groove;
    std::vector<Input>        inputs;
    std::vector<Output>       outputs;
    std::vector<ConnectorDef> connectors;
    std::vector<Reading>      readings;                           // of an inferred cut that can be read in several ways
};
struct Journal
{
    static constexpr int CurrentSchema = 1;
    int                schema { CurrentSchema };
    std::vector<Solid> solids;
    std::vector<Op>    ops;
    std::string        id;                                       // random, tells projects apart; copies share it
    // Not stored, see name_links(): onslicer-cli names the solids of a part with a link by the id of the link.
    std::map<std::string, std::string> link_files;
    // Not stored either: what link.json says about whole parts.
    struct Link
    {
        std::string file;                                         // links[].mesh_file
        std::string kept;                                         // full path of the mesh that the project keeps; may be empty
        bool operator==(const Link &other) const { return file == other.file && kept == other.kept; }
    };
    std::map<std::string, Link>                  links;           // by id
    std::map<std::string, std::set<std::string>> bound;           // links by the guid of a part, in lower case
    std::map<std::string, std::set<std::string>> not_this;        // the same for links[].bind.not_this: the part is none of the link
};
// Everything a project stores. `solids` holds the exact meshes that were cut, in CAD coordinates, by content id.
struct Recipe
{
    Journal                                     journal;
    std::map<std::string, indexed_triangle_set> solids;
};

// ASCII only and free of '&', '<' and '>', so that XML escaping never touches it.
std::string            to_json(const Journal &journal);
// Empty when the text is damaged or its schema is newer than this build knows. Fields that a later build of the
// same schema added are ignored; missing ones get their default.
std::optional<Journal> from_json(const std::string &text);

// The journal goes into the model metadata, the solids into a folder of the auxiliary files (SidecarFolder in
// RecutSource.cpp). Both reach the project file only when it is written without SaveStrategy::SkipAuxiliary, and
// come back only with LoadStrategy::LoadAuxiliary.
extern const char *const MetadataKey;            // in ModelInfo::metadata_items
struct SaveResult
{
    bool                     ok { false };
    std::string              metadata_key;        // in Model::model_info->metadata_items
    std::vector<std::string> files;               // written by this call, relative to the auxiliary folder
    bool                     full { false };      // not stored, as load_recipe() would not read it: Reason::RecordFull
};
// Writes only files that are not there yet and removes none. See remove_unneeded_files() in RecutStore.hpp.
// `ready` is called when all that can fail is done, right before the record in the model changes. Not when it fails.
SaveResult save_recipe(Model &model, const Recipe &recipe, const std::function<void()> &ready = {});
// Whether the project has this record already, so that there is nothing to store.
bool       is_stored(const Model &model, const Journal &journal);
enum class LoadStatus { NoRecipe, Loaded, SolidsMissing, Unreadable }; // after Unreadable, do not save over it
LoadStatus load_recipe(Model &model, Recipe &out);
// After Unreadable: a newer version of the app wrote the record. Else it is damaged. The second one is for its text alone.
bool       has_newer_record(const Model &model);
bool       has_newer_record(const std::string &record);
// Parts of one project can be put into another file together with the record: then the meshes of its solids are not in the
// project, and no part has an id that the record or a link knows. load_recipe() finds no record then.
bool is_of_another_project(const Model &model, const Journal &journal);

// ---- Recording -----------------------------------------------------------------------------

// The arguments that were given to Slic3r::Cut.
struct CutCall
{
    int                       instance { 0 };
    Transform3d               C { Transform3d::Identity() };
    ModelObjectCutAttributes  attributes;
    const Groove             *groove { nullptr };                 // perform_with_groove()
    Transform3d               rotation_m { Transform3d::Identity() };
    bool                      by_contour { false };               // perform_by_contour()
    std::vector<ConnectorDef> connectors;
    Anchor                    anchor { Anchor::Absolute };
};

struct RecordResult
{
    int                   op { -1 };              // index in the journal, or -1 when nothing was recorded
    bool                  can_refresh { false };  // false: recorded as Mode::Unsupported, or not at all
    std::vector<Reason>   reasons;
    explicit operator bool() const { return can_refresh; }
};
// The files of the parts that are cut or split, see sources_at_cut().
struct CutSources
{
    SourceFiles                        files;
    std::map<std::string, std::string> paths;     // of the files that exist, by the same names
    std::map<std::string, std::string> named;     // the full path that a part names, whether there is such a file or not
    std::map<std::string, std::string> names;     // those names, by ModelVolume::source::input_file
    CutSources() = default;
    CutSources(SourceFiles files) : files(std::move(files)) {}
    CutSources(std::initializer_list<SourceFiles::value_type> files) : files(files) {}
};
// Each part that goes in is one of these, and nothing else: a recorded piece, by its id or as a noted copy; a part of a
// link, by its id; a part of the file that it names. Another part is taken as it is, and is never updated. When one of
// them says what it is and that cannot be met, as for a piece that was changed since, the whole step is not recorded.
// `before` is the object as it was given to Cut, connectors included. `pieces` are the resulting objects that are
// in the project now. Their volumes get a part guid. The cut is repeated at once and compared with the pieces.
RecordResult record_cut(Recipe &recipe, const ModelObject &before, const CutCall &call, const ModelObjectPtrs &pieces, const CutSources &sources, const Options &options = {});

// After "split to parts", or "split to objects" of one part. `before` is a copy of the volume as it was, `pieces` are
// the volumes that it became and get a part guid. When the parts of an object became objects of their own, each part
// is a call with one piece. Only needed for parts that the recipe does not know: a recorded piece keeps its guid.
RecordResult record_split(Recipe &recipe, const ModelVolume &before, const std::vector<ModelVolume *> &pieces, const CutSources &sources, const Options &options = {});

// An older version of the program saves a project without the ids of the parts. When no part has one that the record or a
// link knows, the pieces are found by their shape. The record takes over the ids that they have now; true when there was one.
// No part changes its id, as the assembly view goes by the ids, but one that has none gets one. To be called before any part
// gets a new id. Second form: right before a cut or a split is recorded. `before` is the object as it was, in the project or a
// copy, and `pieces` are what it became.
bool follow_ids(Model &model, Journal &journal);
bool follow_ids(Model &model, ModelObject &before, const std::vector<ModelVolume *> &pieces, Journal &journal);

// The connectors of an object that is about to be cut, in the form CutCall wants. Call it before
// add_connector_volumes() and before the gizmo prepares them.
std::vector<ConnectorDef> connector_defs(const ModelObject &object);
// What GLGizmoAdvancedCut::apply_connectors_in_model() does: turns connector definitions into volumes that
// Slic3r::Cut distributes. Returns the number of dowels.
int                       add_connector_volumes(ModelObject &object, const std::vector<ConnectorDef> &defs, const Transform3d &C, const std::string &name = "Connector");

// ---- Pieces without a record ---------------------------------------------------------------

struct View
{
    int               solid { -1 };          // index in Journal::solids
    Transform3d       M { Transform3d::Identity() }; // CAD -> OUT of the cut that made the piece
    std::vector<Cell> cells;                 // the piece is the concatenation of all cells
};

// A guess from geometry alone: planar cuts, piece not scaled. A recorded cut always wins over it, and a
// symmetric part can be reproduced by a wrong pose that would cut a changed part in the wrong place.
struct Inferred
{
    View                 view;
    indexed_triangle_set solid;              // the bodies of the file that the piece is made of
    bool                 whole_file { true };
    double               matched { 0. };     // share of the piece vertices that are source vertices
    int                  poses { 0 };        // more than one: the triangles of the part are symmetric, too
    bool                 reproduced { false };
    // Not cut, and only moved: the piece is some bodies of the file, and this is the way back. Then `file` is all of it.
    std::optional<Vec3d> shift;
    indexed_triangle_set file;
    std::vector<Reading> readings;           // all that reproduce the piece, the most likely one first; `view` is that one
    // Other bodies of the file that give the same piece. More than zero: nobody knows which one it was, and adopt_piece()
    // refuses. The count ends at 16.
    int                  equal_bodies { 0 };
};
std::optional<Inferred> infer_view(const indexed_triangle_set &piece, const indexed_triangle_set &file, const Options &options = {});
// Adds an inferred piece to the journal, so that plan_refresh() handles it. Only when `reproduced`, and only when
// the volume is not a recorded piece already. Takes its connectors along. Plans carry Reason::InferredCut or
// InferredSplit, as a warning until the first refresh.
RecordResult            adopt_piece(Recipe &recipe, ModelVolume &volume, const Inferred &inferred, const std::string &file);

// Thrown when something takes more than a limit allows, before it takes it. Its text is that of Reason::TooLarge.
struct TooMuchWork : std::runtime_error
{
    TooMuchWork();
    TooMuchWork(const char *text) : std::runtime_error(text) {}
};
// The same for a mesh that cannot be taken apart, see MaxEdgePairs. It says nothing about the cuts of a part, which may have none.
struct TooManyAtOneEdge : TooMuchWork { TooManyAtOneEdge() : TooMuchWork("The file has too many triangles at one edge to be taken apart.") {} };
// Where bodies share an edge, each pair of a forward and a backward triangle at it is looked at. More than this in one mesh are
// refused with TooManyAtOneEdge, by all that takes a mesh apart. A mesh of 1,000,000 triangles of which each edge has four has 3 million.
constexpr double MaxEdgePairs = 10e6;
// To say whether a painted piece moved in its file, a plan compares this many older versions with the new one, and so many
// triangles of both together. For the others it says that they may have. One takes 0.1 s with 4000 triangles, 0.7 s with 100000.
constexpr size_t MaxMovesCompared         = 8;
constexpr double MaxMovesComparedTriangles = 1e6;

// The bodies of a file, in the order of their first triangles. Points at the same place count as one. Each triangle is in
// one of the bodies, also one without an area. The surface of a hollow is a body of its own.
struct FileBodies
{
    std::vector<indexed_triangle_set> bodies;
    // For each body the first one of those that share edges with it, and with each other. Its own index when none does.
    std::vector<int>                  touching;
    bool                              any_touch() const;
};
FileBodies              bodies_of(const indexed_triangle_set &mesh);

// Parts that were split off without a record. Bodies can be equal, so all parts of the split belong into one call: their
// places to each other in an object tell which is which, then the number in the name, then the places of the objects.
// The number counts only when no two bodies of the file share an edge.
enum class MatchedBy { Recorded, Shape, Place, Number, ObjectPlace };
struct SplitParts
{
    std::vector<ModelVolume *> found;        // in the recipe now
    std::vector<MatchedBy>     by;           // as `found`: what told which body it is
    std::vector<ModelVolume *> other;        // not some of the bodies of this file
    std::vector<ModelVolume *> unsure;       // equal to several bodies, and nothing tells which
    std::vector<ModelVolume *> marked;       // that got a guid; no guid is ever changed, the assembly view goes by it
};
//   file, name   the file as it was when the part was split, and its name in the recipe
// The recipe changes only by what is found. Copies of a part are found, too.
SplitParts              adopt_split(Recipe &recipe, const std::vector<ModelVolume *> &volumes, const indexed_triangle_set &file, const std::string &name, const Options &options = {});

struct RefreshPlan;
// Only the question how old cuts were made, without a new file: `readings` and the findings that go with them. For
// use_reading(), right after adopt_piece().
RefreshPlan             open_readings(const Model &model, const Recipe &recipe, const Options &options = {});

// ---- Refresh -------------------------------------------------------------------------------

struct ConnectorCheck                        // distance to the outline of the section; negative: it sticks out
{
    double on_plane { 0. };
    double along_depth { 0. };               // smallest value from the plane to the tip
};
struct PieceSignals
{
    double agreement { 0. };                 // share of the old surface, cut faces excluded, within 0.05 mm of the new one
    double volume_old { 0. }, volume_new { 0. }, volume_change { 0. };
    double section_iou { 1. };
    double section_old { 0. }, section_new { 0. };
    int    outlines_old { 0 }, outlines_new { 0 };
    int    holes_old { 0 }, holes_new { 0 };
    int    shells_old { 0 }, shells_new { 0 };
    size_t open_edges_old { 0 }, open_edges_new { 0 };
    bool   empty { false };
    std::vector<ConnectorCheck> connectors_old, connectors_new; // in the order of Op::connectors
};

struct Finding
{
    Reason      reason;
    Level       level { Level::Silent };
    int         solid { -1 }, op { -1 }, output { -1 };         // what it is about, or -1
    int         connector { -1 };                               // index in Op::connectors
    double      value { 0. }, limit { 0. };                     // when the reason has a number
    std::string object_name;
    std::string part_name;                                      // when the object holds several pieces, else empty
    Vec3d       from { Vec3d::Zero() }, to { Vec3d::Zero() };   // OlderPlace: middle of the part in the file, in that older version and in the newest recorded one
    bool        unplaced { false };                             // OlderPlace: its own place is none that the record has, and the parts beside it tell nothing
};
// Does it name a copy of the part that stays, see RefreshPlan::staying?
bool is_staying_copy(const Finding &f);
// One live volume. A copied piece has one entry per copy.
struct PiecePlan
{
    ObjectID             object_id, volume_id;
    std::string          object_name, part_name;                // the second as in Finding
    int                  solid { -1 };
    int                  op { -1 }, output { -1 };
    int                  generation { -1 };                     // which one the volume shows now
    Fingerprint          current;                               // of the mesh that will be replaced
    indexed_triangle_set mesh;                                  // the new piece, OUT frame
    PieceSignals         signals;
    Vec3d                body_moved { Vec3d::Zero() };          // OUT frame, see Reason::BodyMoved
    bool                 stay { false };                        // an object of its own does not follow its body
    bool                 paint_moved { false };                 // painted, and the part or its body moved in the file since the version that this volume shows, or may have. Only with Options::keeps_paint
};
// Which bodies the piece of a split has now. Also for pieces that were cut again.
struct SplitPlan
{
    int        op { -1 }, output { -1 };
    Generation gen;                                             // without its version
};
struct ReplacedBody                                             // of a piece, when the user says that it is the same part
{
    int   op { -1 }, output { -1 };
    Vec3d size_old { Vec3d::Zero() }, size_new { Vec3d::Zero() };
    bool  likely { false };                                     // each box holds the middle of the other. No limit from data
};
struct NewBody
{
    int                  op { -1 };                             // the split
    indexed_triangle_set mesh;                                  // OUT frame
    std::vector<BodyMark> bodies;
    std::string          name;
    // A part of the same split, once per copy of the object: the new part is added to its object. None: left out.
    std::vector<std::pair<ObjectID, ObjectID>> next_to;         // object, volume
    int                  output { -1 }, generation { -1 };      // what those volumes show
};
struct SolidPlan
{
    int                  solid { -1 };
    indexed_triangle_set mesh;                                  // the new solid, CAD frame
    double               fit { 1. };
    double               changed { 0. };                        // share of the old surface that is gone
    Vec3d                size_old { Vec3d::Zero() }, size_new { Vec3d::Zero() }; // zero when the old solid is missing
    std::optional<Vec3d> moved;                                 // set when the part moved in its file
    Vec3d                follow { Vec3d::Zero() };
    // The project has this version already, and at least one piece shows it. Only the older pieces are brought to it, without
    // a question and without a new version.
    bool                 catch_up { false };
};
// A connector volume that a refresh removes. All volumes of a connector go together, in every copy of both
// pieces. The dowels that are objects of their own stay.
struct DroppedConnector
{
    ObjectID object_id, volume_id;
    size_t   object { 0 }, volume { 0 };                        // indices in the model that was planned
    size_t   finding { 0 };                                     // index in RefreshPlan::findings
};
// A connector that the project still has, next to the pieces that are refreshed.
struct ConnectorPlan
{
    int         op { -1 }, connector { -1 };
    std::string name;                                           // of its volume, "Connector-1"
    bool        dropped { false };
};
// Reason::InferredAmbiguous: what the question is about. Pieces on both sides of a plane share an entry.
struct PlanReading
{
    int                      solid { -1 };
    Reading                  reading;
    bool                     used { false };                    // applying the plan takes this one
    std::vector<ObjectID>    volumes;                           // that can be read like this
    std::vector<std::string> pieces;                            // the names of their objects
    std::vector<std::pair<int, size_t>> places;                 // op and index in Op::readings, for each volume
};
// A part that has the shape of a recorded piece, and nothing says that it is one. Or a noted copy that was changed since. It
// stays as it is and is named.
struct LeftPart
{
    ObjectID    object_id, volume_id;
    std::string name;                                           // of the part, or of its object when that has no other
    int         solid { -1 };                                   // that it looks like a piece of; one entry for each
    int         op { -1 }, output { -1 };                       // the piece, or -1 when several come into question that will differ
    bool        changed { false };                              // a copy that has none of the recorded shapes
    bool        dropped { false };                              // the same for a piece or a copy, when the record no longer has all of them
};
// A piece that only its shape tells, see Reason::FoundByShape. One for each volume.
struct ShapeOnly
{
    ObjectID    object_id, volume_id;
    std::string name;                                           // as in LeftPart
    int         solid { -1 }, op { -1 }, output { -1 };
};
// What a plan took, in triangles. For a mesh with a million of them, 3 cuts in a row and 6 dowels it is about a tenth of the limits.
struct PlanWork
{
    double done { 0. };                                         // 1 for each that a plane cut looks at, 1/3 in a section of a piece, 3 in a split
    double kept { 0. }, most_kept { 0. };                       // in the meshes of the pieces and bodies, at one time
    size_t moves { 0 };                                         // see MaxMovesCompared
    double moves_triangles { 0. };
};
// A piece of a copy of the part that stays as it is: one cut of this copy cannot be repeated, and another copy can be updated,
// or was never cut.
struct StayingPiece
{
    ObjectID volume_id;
    Reason   reason;                                            // why that cut cannot be repeated
    bool     old;                                               // it does not have the shape of the new file. Then a finding with the level Warn names the copy
};
struct RefreshPlan
{
    Level                  level { Level::Silent };             // highest level of all findings
    std::vector<Finding>   findings;
    std::vector<SolidPlan> solids;                              // empty when nothing changed
    std::vector<PiecePlan> pieces;
    std::vector<ConnectorPlan>    connectors;
    std::vector<DroppedConnector> dropped;
    std::vector<SplitPlan>        splits;
    std::vector<NewBody>          new_bodies;
    std::vector<ReplacedBody>     replaced;                     // one for each finding BodyReplaced
    std::vector<std::array<int, 3>> kept;                       // op, output, generation of pieces whose body is gone
    std::vector<StayingPiece>     staying;
    std::vector<PlanReading>      readings;                     // the most likely one of each solid first
    std::vector<LeftPart>  left;                                // not those that have the new shape already
    std::vector<ShapeOnly> by_shape;
    std::vector<size_t>    without_piece;                       // indexes of entries of which no piece is in the project
    std::map<int, std::string> files;                           // new names for solids, by the caller: apply_refresh() writes them
    std::map<int, std::string> not_of;                          // the same for Solid::not_of
    std::string            journal;                             // the journal this was planned with
    PlanWork               work;
    bool has(Reason reason) const;
    bool can_apply() const { return level < Level::Ask && !pieces.empty(); }
};

// What frame_shift() found can also be growth on both sides, and then only the user knows.
struct MoveCertainty
{
    bool sure { false };   // both ends of the part went the way of the shift, on each axis that it has a part of
    bool enough { false }; // what a part that was not cut needs to count as moved: enough of it arrived, and nothing stayed
};

// The whole part moved in its file, edited or not: the displacement that puts clearly more of the old surface on the
// new one than no displacement does. Nothing for a part that only grew. Also works for parts that were never cut.
// `grew` is set to a displacement that was found and rejected because of that.
// `bodies` of the new file: give them when the old solid is only some bodies of its file.
std::optional<Vec3d> frame_shift(const indexed_triangle_set &old_solid, const indexed_triangle_set &new_file, const Options &options = {}, std::optional<Vec3d> *grew = nullptr,
                                 const std::vector<indexed_triangle_set> *bodies = nullptr, MoveCertainty *certain = nullptr);

// For a part that was not cut: how much a file changed. With Options::same_part it can always be put in; a large
// change is a warning then.
struct SourceChange
{
    bool                  unchanged { false };
    std::optional<Reason> reason;                               // LargeChange, AnotherPart, SurfaceChanged; none: small
    Level                 level { Level::Silent };
    double                fit { 0. };                           // share of the surface that is near the other solid
    double                changed { 0. };                       // share of the old surface that is gone
    Vec3d                 size_old { Vec3d::Zero() }, size_new { Vec3d::Zero() };
    std::optional<Vec3d>  moved, grew;                          // see Reason::PartMoved and PartGrew; moved: see MoveCertainty::enough
};
SourceChange compare_source(const indexed_triangle_set &old_file, const indexed_triangle_set &new_file, const Options &options = {});

// A new file, and the recorded solids that it is for: indexes in Journal::solids.
struct RefreshEntry
{
    indexed_triangle_set mesh;
    std::set<int>        solids;
    // The caller has a copy of this part that was never cut, and brings it to this file or knows that it has its shape. Then a copy
    // with a cut that cannot be repeated stays, see RefreshPlan::staying, also when no other piece can be updated.
    bool                 whole_copy { false };
    // Entries with the same number here are of the same part, and have the same mesh: for a caller with one entry for each name in the
    // record. Then a copy in one of them counts for the others. -1: no other entry is of this part.
    int                  part { -1 };
};
// Changes nothing. Plans the solids of the entries. All others are left alone, and say nothing about these: what is decided
// for solids of the same part together, as where a part moved to, needs them in ONE entry. Two entries can be about files of
// the same name. A solid in two entries, or one that is not recorded, gives a plan with nothing but Reason::PlanRefused.
// A plan with level Ask or Refuse still has all pieces that could be computed, for a preview.
RefreshPlan plan_refresh(const Model &model, const Recipe &recipe, const std::vector<RefreshEntry> &entries, const Options &options = {});
// The same with one entry for each file name, for all solids that are recorded with it.
RefreshPlan plan_refresh(const Model &model, const Recipe &recipe, const SourceFiles &files, const Options &options = {});

struct ApplyResult
{
    bool                  ok { false };
    std::optional<Reason> error;
    std::vector<std::pair<size_t, size_t>> changed;             // (object index, volume index), as they were when planned
    std::set<size_t>                       extended;            // objects that got new parts, at their end
    // The project had lost its ids, see follow_ids(): the parts that the record knows by the ids that they have now, also those
    // that stayed as they are. (object index, volume index), as they were when planned, and the id. Whoever writes the project
    // file himself has to write these ids, too.
    std::vector<std::tuple<size_t, size_t, std::string>> followed;
};
// One or two plain sentences for a dialog or a terminal, in English.
std::string describe(const Finding &finding, const RefreshPlan &plan);
// The user says which of plan.readings is right. The recipe keeps that for all volumes of the reading, so it is asked
// once. Other pieces of the same solid can still have a question of their own. Plan again after it. False, and nothing
// changed, when the reading cannot be chosen or the plan is of another journal.
bool use_reading(Recipe &recipe, const RefreshPlan &plan, size_t reading);
std::string describe(const Reading &reading);                  // "cut at x = 18.00 mm, part turned by 180 degrees"

// Reason::FoundByShape, a Yes: the parts are the pieces that they look like, for good. Plan again after it. Parts without an
// id get one.
void confirm_shapes(Model &model, Journal &journal, const RefreshPlan &plan);

// All pieces or none: when it fails, model and recipe are as before. Changes in a volume: mesh, matrix, paint,
// source.mesh_offset, part guid when it had none, ObjectID, convex hull. The volumes in RefreshPlan::dropped
// are removed, those for RefreshPlan::new_bodies added. Objects, instances, all other volumes and their order stay as they are.
// `store` gets the recipe as it will be, right before the first change. When it returns false or throws, nothing is changed. It is called a second time when the record
// has no room and old states could be left out, see drop_old_states().
// After it nothing can fail and nothing asks for memory: a record that is ahead of its pieces would take one that only
// moved for up to date.
ApplyResult apply_refresh(Model &model, Recipe &recipe, const RefreshPlan &plan, const Options &options = {}, const std::function<bool(const Recipe &next)> &store = {});

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_Recut_hpp_
