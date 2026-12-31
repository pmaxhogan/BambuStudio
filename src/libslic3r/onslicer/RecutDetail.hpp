#ifndef slic3r_onslicer_RecutDetail_hpp_
#define slic3r_onslicer_RecutDetail_hpp_

// Parts of Recut that its tests reach into. Not for callers: this may change at any time.

#include "Recut.hpp"
#include "../AABBTreeIndirect.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <set>
#include <unordered_map>

namespace Slic3r { namespace Recut {

class Shapes; // see RecutRemember.hpp

using OutputId = std::pair<int, int>;              // op, output

// ---- Mesh measurements ---------------------------------------------------------------------

using Tree = AABBTreeIndirect::Tree<3, float>;
Tree          build_tree(const indexed_triangle_set &its);
double        distance_to(const indexed_triangle_set &its, const Tree &tree, const Vec3d &p);
double        mesh_volume(const indexed_triangle_set &its);
double        mesh_area(const indexed_triangle_set &its);
double        face_area(const indexed_triangle_set &its, const stl_triangle_vertex_indices &f);
BoundingBoxf3 used_bounding_box(const indexed_triangle_set &its);
std::vector<Vec3d>   points_of(const indexed_triangle_set &its); // vertices that a face uses
indexed_triangle_set translated(indexed_triangle_set its, const Vec3d &by);
bool          close_rel(double a, double b, double tolerance);
bool          close_abs(const Vec3d &a, const Vec3d &b, double tolerance);
bool          is_rigid(const Transform3d &t);
bool          is_solid(const ModelVolume &v);

Fingerprint   fingerprint(const indexed_triangle_set &its);
bool          same_shape(const Fingerprint &a, const Fingerprint &b);

struct Deviation
{
    double max_dev { 0. };        // symmetric, vertices and face centroids to the other surface
    double volume_rel { 0. };
    bool   within(double dev, double vol) const { return max_dev <= dev && volume_rel <= vol; }
};
Deviation     compare(const indexed_triangle_set &a, const indexed_triangle_set &b);

// Points by grid cell, for "is there a vertex here".
class PointGrid
{
public:
    PointGrid(const std::vector<Vec3d> &points, double cell);
    const Vec3d *find(const Vec3d &p, double limit) const; // limit <= cell
private:
    using Key = std::array<int64_t, 3>;
    struct Hash { size_t operator()(const Key &k) const { return size_t(k[0]) * 73856093u ^ size_t(k[1]) * 19349663u ^ size_t(k[2]) * 83492791u; } };
    Key key(const Vec3d &p, int x, int y, int z) const;
    double                                             m_cell;
    std::unordered_map<Key, std::vector<Vec3d>, Hash> m_map;
};

// ---- Work ----------------------------------------------------------------------------------

// Counts what a plan does and keeps, and ends it by an exception before it takes more than the options allow. Without one of
// these nothing is counted.
class WorkCount
{
public:
    WorkCount(PlanWork &work, const Options &options) : m_work(work), m_max_work(options.max_work), m_max_kept(options.max_kept) {}
    void cut(size_t triangles) { take(double(triangles)); }
    void section(size_t triangles) { take(double(triangles) / 3.); }
    void split(size_t triangles) { take(3. * double(triangles)); }
    void match(size_t bodies, size_t others) { take(double(bodies) * double(others)); } // each with each
    void keep(size_t triangles)
    {
        if (m_work.kept + double(triangles) > m_max_kept)
            throw TooMuchWork();
        m_work.kept += double(triangles);
        m_work.most_kept = std::max(m_work.most_kept, m_work.kept);
    }
    void let_go(double triangles) { m_work.kept -= triangles; }

private:
    void take(double triangles)
    {
        if (m_work.done + triangles > m_max_work)
            throw TooMuchWork();
        m_work.done += triangles;
    }
    PlanWork &m_work;
    double    m_max_work, m_max_kept;
};

// ---- View ----------------------------------------------------------------------------------

// The longest way from a cut down to a solid. Everything follows it by recursion, and each dovetail cut can make three
// cells of one, so there is a limit. Nobody comes near it, but the text of a journal may come from somebody else.
struct Chain { int cuts { 1 }, dovetails { 0 }; };
constexpr int        MaxChain = 200, MaxDovetails = 8;
Chain                chain_of(const Op &op, const std::vector<Chain> &earlier);
Chain                chain_of(const Op &op, const Journal &journal); // `op` is not in it yet
// False when the piece depends on a cut with Mode::Unsupported; `op` is then that cut.
bool                 has_view(const Journal &journal, int &op, int output);
// All cuts of a chain, seen from the CAD file. A split adds nothing to it, so for a piece of a split that is not the
// whole answer: see Pieces. With `from`, a piece of the same chain, only the cuts after it, and its OUT frame for CAD.
View                 derive_view(const Journal &journal, int op, int output, OutputId from = { -1, -1 });
// View::M alone, without the planes: a piece can have many cells.
Transform3d          to_out(const Journal &journal, int op, int output);
// Bodies that touch are clipped one by one when their common outline cannot be capped.
indexed_triangle_set clip(const indexed_triangle_set &mesh, const Cell &cell, double snap = Options().plane_snap, WorkCount *work = nullptr);
// The piece in its OUT frame, not centered. `solid` is in the CAD frame.
indexed_triangle_set apply_view(const View &view, const indexed_triangle_set &solid, double snap = Options().plane_snap, WorkCount *work = nullptr);
Transform3d          plane_frame(const HalfSpace &h); // CAD -> frame with the plane at z = 0
bool                 same_planes(const Cell &a, const Cell &b); // whichever side is kept
Cell                 faces_in_out(const View &view);  // the planes of a view in its OUT frame
// Largest distance of the vertices that are not at one of these planes. A cut moves a corner that is this close onto
// its plane. Where a shallow face meets the plane, that shifts the outline along the plane by many times as much.
constexpr double     AtPlane = 3e-3; // mm
double               deviation_off_planes(const indexed_triangle_set &a, const indexed_triangle_set &b, const Cell &faces, double at_plane = AtPlane);
// Is this what the view gives, apart from rounding? Both in the OUT frame.
bool                 same_piece(const indexed_triangle_set &is, const indexed_triangle_set &want, const View &view);

// ---- Sources and solids --------------------------------------------------------------------

// Connected surfaces. Unlike its_split() it keeps bodies apart that share edges or faces. `touching`: as in FileBodies.
std::vector<indexed_triangle_set> split_shells(const indexed_triangle_set &its, std::vector<int> *touching = nullptr);
// Closed bodies, each with the voids inside it.
std::vector<indexed_triangle_set> split_solid(const indexed_triangle_set &its);

struct Located
{
    Vec3d                shift { Vec3d::Zero() };  // file = mesh + shift
    indexed_triangle_set solid;                    // the bodies of the file that make up the mesh
    bool                 whole_file { true };
};
// Finds a volume in the file it came from, vertex by vertex: all of the file or some of its bodies.
// `hint` picks one of several equal bodies.
std::optional<Located> locate_in_file(const indexed_triangle_set &mesh, const indexed_triangle_set &file, const Vec3d &hint, double same_vertex = Options().same_vertex);

struct Picked
{
    indexed_triangle_set solid;
    int                  new_bodies { 0 };         // in the file, but not on the old solid
    int                  missing_bodies { 0 };     // of the old solid
};
// The bodies of a new file that belong to an old solid. An inner void goes with the body around it. `old_solid` is
// already moved to where the part is now. `all` takes the others as well.
Picked pick_bodies(const indexed_triangle_set &old_solid, const indexed_triangle_set &file, bool all, const Options &options);

// Vertices at the same place become one, as reading an STL does. Every solid in a recipe has this form.
indexed_triangle_set   normalized(indexed_triangle_set its);
// Of facets and coordinates, not of vertex numbers.
std::string            content_id(const indexed_triangle_set &its);
// Binary STL that keeps facet order and coordinates, so that the content id stays the same.
bool                   write_solid(const std::string &path, const indexed_triangle_set &its);
std::optional<indexed_triangle_set> read_solid(const std::string &path);
extern const char *const SidecarFolder;
// To another name first: a half written file must not take the place of a good one.
bool write_bytes(const std::string &path, const std::string &bytes);
// For names that come out of a project: no folder in it, and not a folder itself.
bool is_file_name(const std::string &name);
// links[].mesh_file of the link that all these parts belong to; empty when there is none, or not the same for all. `old`:
// the mesh that they may be from.
std::string linked_mesh_file(const Model &model, const Journal &journal, const std::string &link_data, const std::vector<const ModelVolume *> &parts, const indexed_triangle_set &old, const Options &options);
// "Onshape/src/a.stl" for "Auxiliaries/Onshape/src/a.stl"; nothing for anything outside of that folder.
std::string stored_mesh(const std::string &src_entry);

// ---- Pieces ----------------------------------------------------------------------------------

// All pieces of one version of a solid, computed when asked for. A split takes the bodies that the journal names for
// that version, or those given to choose().
class Pieces
{
public:
    // `placed` is the solid in the CAD frame, without SolidVersion::follow.
    Pieces(const Journal &journal, indexed_triangle_set placed, int version, double snap, WorkCount *work = nullptr) : m_journal(journal), m_placed(std::move(placed)), m_version(version), m_snap(snap), m_work(work) {}
    Pieces(const Pieces &) = delete;
    ~Pieces()
    {
        if (m_work)
            m_work->let_go(m_kept);
    }
    // OUT frame, not centered. Nothing when its body is gone or cannot be found; empty when the cut left nothing.
    const indexed_triangle_set *             mesh(OutputId id);
    // The bodies and voids that went into a split.
    const std::vector<indexed_triangle_set> &shells(int split);
    // Of each of them.
    const std::vector<BodyMark> &            marks(int split);
    // Indices of shells().
    const std::vector<int> &                 chosen(OutputId id);
    void                                     choose(OutputId id, std::vector<int> shells) { m_chosen[id] = std::move(shells); }
private:
    const Journal &                                    m_journal;
    indexed_triangle_set                               m_placed;
    int                                                m_version;
    double                                             m_snap;
    WorkCount *                                        m_work;
    double                                             m_kept { 0. }; // triangles in the meshes and bodies below
    void                                               keep(size_t triangles)
    {
        if (!m_work)
            return;
        m_work->keep(triangles);
        m_kept += double(triangles);
    }
    std::map<OutputId, std::optional<indexed_triangle_set>> m_meshes;
    std::map<int, std::vector<indexed_triangle_set>>   m_shells;
    std::map<int, std::vector<BodyMark>>               m_marks;
    std::map<OutputId, std::vector<int>>               m_chosen;
};
// A name that the program made for a piece of `whole`, see RecutLinks.cpp.
bool                 is_piece_name(const std::string &name, const std::string &whole);
BodyMark             mark_of(const indexed_triangle_set &shell);
// Apart from rounding. Marks without a form say less, so then this can be true for different bodies.
bool                 same_mark(const BodyMark &a, const BodyMark &b);
// Which bodies of the file a volume is, by geometry and place, see adopt_split().
struct BodyMatch
{
    std::vector<BodyMark> bodies;                  // empty: it is not made of them
    Vec3d                 shift { Vec3d::Zero() }; // file = mesh + shift
    bool                  whole { false };         // all of them
    bool                  unsure { false };        // equal to several
    MatchedBy             by { MatchedBy::Shape };
};
// By its name: "b.stl_2" when `file` is "a.stl".
bool                   is_from_other_file(const ModelVolume &v, const std::string &file);
std::vector<BodyMatch> match_bodies(const std::vector<const ModelVolume *> &volumes, const indexed_triangle_set &file, const std::string &name);
// Share of the boxes that they have in common.
double box_overlap(const BoundingBoxf3 &a, const BoundingBoxf3 &b);
// What a plan was made for. The id only names the project; it can come later, as onslicer-cli writes none.
std::string state_of(Journal journal);
// What from_json() reads: up to 10,000 of each kind of entry, and names of up to 1,024 bytes.
bool within_limits(const Journal &journal);
// The same, and its text is not too long either.
bool has_room(const Journal &journal);
// For a record that has no room: leaves out the generations that nothing needs, and says how many. All that is in `shown` stays,
// and for each output the first one, the newest one and the last one with a body. The versions stay, as they are counted.
struct ShownState { OutputId id; int generation; };
size_t drop_old_states(Journal &journal, const std::vector<ShownState> &shown);
// Which new bodies the old ones became.
struct ShellLinks
{
    std::vector<std::vector<int>> now;             // by old shell: indices of new ones
    std::vector<Vec3d>            moved;           // by old shell
    std::vector<char>             ambiguous;       // by old shell
    std::vector<char>             sure;            // by old shell: not only near it, but the same surface or shape
    std::vector<char>             guess;           // by old shell: only near it, and another one is as well, or it looks different
    std::vector<char>             slid;            // by old shell: `moved` is zero as it lies on the old one, but it has the same shape a little beside it
};
ShellLinks           link_shells(const std::vector<indexed_triangle_set> &old_shells, const std::vector<indexed_triangle_set> &new_shells);
// What a volume is for the next operation, see record_cut(). Adds solids.
struct CutInput
{
    Input                 input;
    Vec3d                 shift { Vec3d::Zero() }; // what `input` is made of = mesh + shift
    int                   version { 0 };           // of its solid
    bool                  known { false };         // a piece, or from a file
    std::optional<Reason> refused;                 // it says what it is, but that cannot be met
};
CutInput             input_of(Recipe &recipe, const ModelVolume &volume, const CutSources &sources, const Options &options);

// ---- Record-time check ---------------------------------------------------------------------

struct ReplayedPiece
{
    bool         upper { true };
    TriangleMesh mesh;                             // centered, as Cut returns it
    Vec3d        c { Vec3d::Zero() };              // out = mesh + c
};
// Cuts one solid alone with the upstream Cut class. V is the volume matrix.
std::vector<ReplayedPiece> replay(const Op &op, const Transform3d &V, const TriangleMesh &mesh);

// ---- Files ---------------------------------------------------------------------------------

// The solids of what `read` gives, where they are in the file. Nothing when there are none, or when `read` throws, whatever
// that is.
std::optional<indexed_triangle_set> solids_of(const std::function<Model()> &read);

// ---- Finding the live pieces ---------------------------------------------------------------

struct Match
{
    enum class How {
        None,        // not a piece of any recorded cut
        Guid,        // guid and shape agree
        Copy,        // the program noted that it is a copy of the piece, and the shape agrees
        Lost,        // only the shape, in a project that lost all its guids
        Shape,       // only one output has this shape
        MeshOffset,  // equal shapes, told apart by the centering shift (same session only)
        ObjectName,  // equal shapes, told apart by the object name
        Stale,       // the guid of the piece or of a copy, but the mesh was edited
        Ambiguous    // equal shapes and nothing tells them apart: must be refused; op and output are the first of them
    };
    How how { How::None };
    int op { -1 }, output { -1 }, generation { -1 };
    bool by_arrangement { false }; // the place of the part is not known, and the parts of its object stand as in this older generation. Or see `unplaced`
    bool unplaced { false };       // the part has a place that fits none of its generations, and nothing tells which one it is: the oldest one
    bool by_shape { false };       // nobody has confirmed that it is this piece, or the one that it was made from
    bool copy { false };           // its guid is that of a noted copy; also when it is Stale
    bool found() const { return how == How::Guid || how == How::Copy || how == How::Lost || how == How::Shape || how == How::MeshOffset || how == How::ObjectName; }
};
// `taken` are outputs that other volumes were found for; only a guid can still match those.
// The mesh was centered anew: moves the volume by that, on the plate and in the assembly view. In the frame of the mesh.
void  shift_volume(ModelVolume &volume, const Vec3d &by);
// A new mesh for a volume, with its paint. All that can fail or needs memory is done before put_mesh().
struct NewMesh
{
    PaintKeepPrepared                   paint; // see ModelVolume::reproject_paint_keep(). Its mesh is not used.
    std::shared_ptr<const TriangleMesh> mesh, hull;
};
void set_new_mesh(NewMesh &to, const indexed_triangle_set &its);
// Fails never. `by`: see shift_volume(). `center`: that of the mesh in its file.
void put_mesh(ModelVolume &volume, NewMesh &from, const Vec3d &by, const Vec3d &center);
// What a later cut or split was made from. No part is one of these only because it has their shape.
std::set<OutputId> used_up(const Journal &journal);
// For many volumes: `used` is used_up(), and what other volumes were found to be. `shapes` remembers the fingerprints.
Match resolve(const Journal &journal, const ModelVolume &volume, const std::set<OutputId> &used, Shapes *shapes = nullptr);
Match resolve(const Journal &journal, const ModelVolume &volume);
// Is the mesh of the volume one of several bodies of the file, or some of them? Its name and place do not count.
bool  is_body_of(const ModelVolume &v, const indexed_triangle_set &file, const Options &options);
// Which piece a volume is, by its guid or as a noted copy. A copy of a copy belongs to the first piece. Nothing for all
// others, also when they look like a piece.
Match piece_of(const Journal &journal, const ModelVolume &volume, Shapes *shapes = nullptr);
// The same, and what the whole project says about it when all guids are lost, see Origins.
Match match_of(const Journal &journal, const ModelVolume &volume);
std::vector<Match> matches_of(const Journal &journal, const std::vector<const ModelVolume *> &volumes); // goes through the record once
// The ids of the links that have this part among their whole parts.
std::set<std::string> links_with(const Journal &journal, const std::string &guid);
// Has any part of the project a guid that the journal, a note about a copy or a link knows?
bool  knows_a_part(const Model &model, const Journal &journal);
// The volumes of the project that come from the journal, in the order of the model.
struct Live { size_t object, volume; const ModelVolume *v; Match match; };
// One that only has the shape of these outputs. It can be a copy that an older version made, or another part.
struct Alike { size_t object, volume; const ModelVolume *v; std::vector<Match> of; };
struct Origins
{
    std::vector<Live>  live;
    // Stale, and no pieces any more: noted copies that the user changed, and parts with an older shape than the record still has.
    std::vector<Live>  changed;
    std::vector<Alike> alike;                      // no pieces; not those with the name of another file
    bool               lost { false };             // knows_a_part() is false: here the shape tells, one piece for one part
};
Origins origins_of(const Model &model, const Journal &journal, Shapes *shapes = nullptr);
// The outputs among these that the place, the name of the object or the name of the part speaks for; all when nothing does.
std::vector<Match> spoken_for(const Journal &journal, const ModelVolume &v, const std::vector<Match> &all);
// The pieces of such a project. See follow_ids().
struct LostId { ModelVolume *volume; OutputId id; };
std::vector<LostId> lost_ids(Model &model, const Journal &journal);
// The piece has this guid from now on. The one before counts as that of a copy.
void take_over_id(Journal &journal, const OutputId &id, const std::string &guid);
// Was a piece on the way from the file to this one found by its shape alone?
bool is_by_shape(const Journal &journal, int op, int output);
// Is the solid recorded with the file of this link? A part of which somebody said that it is not from there can be recorded
// with a file of the same name, see Solid::not_of.
bool is_named_for(const Journal &journal, int solid, const std::string &link, const std::string &mesh_file);
// The link with a file of this name that somebody said the part is none of, or nothing. And the name for the solid of such a
// part in the record: "a.stl~2".
std::string link_that_it_is_not(const Journal &journal, const std::string &guid, const std::string &file);
std::string name_beside(const Journal &journal, const std::string &file, const std::string &not_of);
// Did somebody say that the part with this guid is none of the links that the solid belongs to?
bool is_not_from(const Journal &journal, const std::string &guid, int solid);
// Writes the noted copies of recorded pieces that are in the project into the journal. True when it changed.
bool    keep_copies(Journal &journal, const Model &model);
std::vector<Live> find_live(const Model &model, const Journal &journal, Shapes *shapes = nullptr);
// The solid a piece goes back to, over all earlier cuts.
int   root_solid(const Journal &journal, int op, int output);

// ---- Confidence ----------------------------------------------------------------------------

// Share of the surface of `a` that lies within `limit` of `b`. Faces on a plane of `skip` do not count.
double               surface_agreement(const indexed_triangle_set &a, const indexed_triangle_set &b, double limit, const Cell &skip = {});
// Lower of both directions, `distance` as share of the part diagonal.
// The old shape, stretched along X, Y and Z to the size of the new one, is the new one. A plate that got thicker is
// still the same plate, although much of its surface is in another place.
// source_fit() after the old solid was stretched along X, Y and Z into the box of the new one.
double               stretched_fit(const indexed_triangle_set &old_solid, const indexed_triangle_set &new_solid, double distance);
bool                 is_clear_change(const indexed_triangle_set &old_solid, const indexed_triangle_set &new_solid, const Options &options = {});
double               source_fit(const indexed_triangle_set &old_solid, const indexed_triangle_set &new_solid, double distance = Options().fit_distance);
// Is a shift a move of the whole part, or did the part grow? Looks at the old faces across the shift.
struct MoveEvidence
{
    double stayed { 1. };          // share of them that is still where it was, facing the same way
    double landed { 0. };          // share of them that is there after the shift; of the two directions the lower one
    bool   ends_moved { false };   // both ends of the part went the way of the shift, on some axis
    bool   all_moved { false };    // and on each axis that the shift has a part of
};
MoveEvidence         move_evidence(const indexed_triangle_set &old_solid, const indexed_triangle_set &new_file, const Vec3d &shift, const Options &options = {}, const std::optional<BoundingBoxf3> &new_box = {});
// Both meshes in the OUT frame of `op`. `faces` are the cut planes that bound the piece, in that frame.
PieceSignals         piece_signals(const indexed_triangle_set &old_piece, const indexed_triangle_set &new_piece, const Op &op, bool upper, const Cell &faces, WorkCount *work = nullptr);
ConnectorCheck       check_connector(const ConnectorDef &connector, const Op &op, bool upper, const indexed_triangle_set &piece_out);

}} // namespace Slic3r::Recut

#endif // slic3r_onslicer_RecutDetail_hpp_
