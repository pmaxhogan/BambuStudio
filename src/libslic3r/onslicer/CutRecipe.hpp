#ifndef slic3r_CutRecipe_hpp_
#define slic3r_CutRecipe_hpp_

// Research spike: record a cut so that it can be applied again to a changed source mesh.
// GUI-free. Two mechanisms work from the same record, so that they can be compared:
//   replay  - run the upstream Cut class again (design A),
//   view    - clip the source with half-spaces and map it with one affine matrix (design B).
//
// Frames. CAD: coordinates in the source file. OBJ: object frame of the object being cut.
// OUT(k): object frame of the pieces made by cut k; it equals OBJ mapped by the instance matrix
// without its offset. MESH: vertices as stored in a volume, so out = mesh + c, c = centering shift.

#include "../CutUtils.hpp"
#include "../Model.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r { namespace CutRecipe {

// Tolerant description of a mesh. Not a hash: a 3mf round trip may move vertices by an ulp.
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
Fingerprint fingerprint(const indexed_triangle_set &its);
bool        same_shape(const Fingerprint &a, const Fingerprint &b);

enum class Mode { Planar, Groove };

struct ConnectorDef
{
    int         type { 0 }, style { 0 }, shape { 0 };
    Vec3d       pos { Vec3d::Zero() };       // on the plane, frame of the cut matrix
    double      radius { 0. }, height { 0. };
    double      radius_tolerance { 0. }, height_tolerance { 0. }; // mm, added to radius and height
    double      snap_space { 0. }, snap_bulge { 0. };
};

// One solid that entered the cut.
struct Input
{
    std::string source;              // key of the source solid; empty when the input is a piece
    int         op { -1 };           // producer, when the input is a piece of an earlier cut
    int         output { -1 };
    Transform3d X { Transform3d::Identity() }; // CAD (or OUT of the producer) -> OBJ at the cut
};

struct Generation
{
    Vec3d       c { Vec3d::Zero() };
    Fingerprint fp;
};

struct Output
{
    int                     input { -1 };
    bool                    upper { true };
    std::string             guid;
    std::string             object_name;
    std::vector<Generation> gens;     // appended by each reload, never edited
};

struct Op
{
    Mode                      mode { Mode::Planar };
    ModelObjectCutAttributes  attributes;                            // informative
    Transform3d               I0 { Transform3d::Identity() };        // instance without offset
    Transform3d               C { Transform3d::Identity() };         // cut matrix, rigid
    Transform3d               rotation_m { Transform3d::Identity() };// groove only
    Groove                    groove;
    std::vector<Input>        inputs;
    std::vector<Output>       outputs;
    std::vector<ConnectorDef> connectors;
};

struct Journal
{
    static constexpr int CurrentSchema = 1;
    int             schema { CurrentSchema };
    std::vector<Op> ops;
};

// ASCII only and free of '&', '<' and '>', so that XML escaping never touches it.
std::string            to_json(const Journal &journal);
// Empty when the text is damaged, or its schema is newer than this build knows.
std::optional<Journal> from_json(const std::string &text);

// ---- Recording -----------------------------------------------------------------------------

struct CutCall
{
    int                      instance { 0 };
    Transform3d              C { Transform3d::Identity() };
    ModelObjectCutAttributes attributes;
    const Groove            *groove { nullptr };
    Transform3d              rotation_m { Transform3d::Identity() };
    std::vector<ConnectorDef> connectors;
};

// Source solids in the CAD frame, not centered. The key is the volume name.
using Sources = std::map<std::string, indexed_triangle_set>;

// `before` is the object as it was handed to Cut, `pieces` are the live result objects. The new op is
// replayed at once and its pieces are matched with the live ones. `sources` are the files the solids came
// from: the place of a volume in its file is computed from them, because source.mesh_offset is stale after
// a stock reload. Returns the index of the new op, or -1 when a solid is not the one in the file or the
// replay does not reproduce every piece; the journal is unchanged then.
int record(Journal &journal, const ModelObject &before, const CutCall &call, const ModelObjectPtrs &pieces, const Sources &sources);
// file = mesh + shift, when both are the same mesh vertex by vertex.
std::optional<Vec3d> shift_from_file(const indexed_triangle_set &mesh, const indexed_triangle_set &file);

// ---- Mechanism A: replay -------------------------------------------------------------------

struct ReplayedPiece
{
    bool         upper { true };
    TriangleMesh mesh;                   // centered, as Cut returns it
    Vec3d        c { Vec3d::Zero() };    // out = mesh + c
};

// (op, output index) -> piece. A missing entry means that side is empty for the new mesh.
using Pieces  = std::map<std::pair<int, int>, ReplayedPiece>;

// Cuts one solid alone with the upstream Cut class.
std::vector<ReplayedPiece> replay_input(const Op &op, const Input &input, const indexed_triangle_set &mesh);
Pieces                     replay(const Journal &journal, const Sources &sources);

// cut_mesh() can return broken caps when a face lies within about 0.001 mm of the plane. `scale` is the
// volume scale from source to pieces.
bool                       caps_are_sound(const indexed_triangle_set &source, double scale, const std::vector<const indexed_triangle_set *> &halves);

// ---- Mechanism B: view of the source -------------------------------------------------------

struct HalfSpace
{
    Vec3d  n { Vec3d::UnitZ() };         // unit normal, CAD frame
    double d { 0. };
    bool   upper { true };               // keep n.x >= d, else n.x <= d
};
using Cell = std::vector<HalfSpace>;

struct View
{
    std::string       source;
    Transform3d       M { Transform3d::Identity() }; // CAD -> OUT of the cut that made the piece
    std::vector<Cell> cells;                         // the piece is the concatenation of all cells
};

View                 derive_view(const Journal &journal, int op, int output);
indexed_triangle_set clip(const indexed_triangle_set &mesh, const Cell &cell);
// The piece in its OUT frame, not centered.
indexed_triangle_set apply_view(const View &view, const indexed_triangle_set &source);

// For pieces cut without a record: finds the pose of the piece on its source and reads the cut planes off the
// faces that are not on the source surface. Rigid poses and planar cuts only. The result is a guess until
// apply_view() reproduces the piece.
struct Inferred
{
    View   view;
    double matched { 0. };        // share of the piece vertices that are source vertices
    int    poses { 0 };           // distinct poses with the same share: more than one means a symmetric part
};
std::optional<Inferred> infer_view(const indexed_triangle_set &piece, const indexed_triangle_set &source);

// ---- Putting a new mesh into a live piece --------------------------------------------------

// Stock reload's add, swap, delete sequence with V_new = V_old * T(c_new - c_old).
ModelVolume *swap_volume(ModelObject &object, size_t volume_idx, const ReplayedPiece &piece, const Vec3d &c_old);
// ModelVolume::set_mesh_keep_paint, then the bookkeeping upstream leaves to its callers. `mesh_out` is in
// the OUT frame. Returns the new centering shift.
Vec3d        refresh_volume(ModelVolume &volume, indexed_triangle_set mesh_out, const Vec3d &c_old);

// ---- Finding the live pieces ---------------------------------------------------------------

struct Match
{
    enum class How {
        None,        // not a piece of any recorded cut
        Guid,        // guid and shape agree
        Shape,       // only one output has this shape
        MeshOffset,  // equal shapes, told apart by the centering shift (same session only)
        ObjectName,  // equal shapes, told apart by the object name
        Stale,       // guid is known but the mesh was edited
        Ambiguous    // equal shapes and nothing tells them apart: must be refused
    };
    How how { How::None };
    int op { -1 }, output { -1 }, generation { -1 };
    bool found() const { return how == How::Guid || how == How::Shape || how == How::MeshOffset || how == How::ObjectName; }
};
Match resolve(const Journal &journal, const ModelVolume &volume);

// ---- Mesh comparison -----------------------------------------------------------------------

struct Deviation
{
    double max_dev { 0. };        // symmetric, vertices and face centroids to the other surface, mm
    double volume_rel { 0. };
    bool   within(double dev, double vol) const { return max_dev <= dev && volume_rel <= vol; }
};
Deviation compare(const indexed_triangle_set &a, const indexed_triangle_set &b);
double    mesh_volume(const indexed_triangle_set &its);
double    mesh_area(const indexed_triangle_set &its);

// ---- Confidence ----------------------------------------------------------------------------

// Distance from the connector edge to the outline of the section, mm. Negative: it sticks out.
struct ConnectorCheck
{
    double on_plane { 0. };
    double along_depth { 0. };    // smallest value from the plane to the tip
};

struct PieceSignals
{
    double agreement { 0. };      // share of the old surface, cut faces excluded, still on the new surface
    double sampled_area { 0. };
    double volume_change { 0. };  // relative
    double section_iou { 1. };    // cut face, old against new
    double section_old { 0. }, section_new { 0. }; // mm2
    int    contours_old { 0 }, contours_new { 0 };
    int    holes_old { 0 }, holes_new { 0 };
    int    shells_old { 0 }, shells_new { 0 };
    size_t open_edges_old { 0 }, open_edges_new { 0 };
    bool   empty { false };
    std::vector<ConnectorCheck> connectors_old, connectors_new; // in the order of Op::connectors
};
// Both meshes in the OUT frame of `op`. `faces` are the cut planes that bound the piece, in that frame.
PieceSignals piece_signals(const indexed_triangle_set &old_piece, const indexed_triangle_set &new_piece,
                           const Op &op, bool upper, const Cell &faces);
// Share of the surface of `a` that lies within `limit` of `b`.
double       surface_agreement(const indexed_triangle_set &a, const indexed_triangle_set &b, double limit, const Cell &skip = {});
// Same shape at another position: the frame of the export moved.
bool         rigid_move(const Fingerprint &old_source, const Fingerprint &new_source);
// The part moved in its file, edited or not: the displacement that puts clearly more of the old surface on the
// new one than no displacement does.
std::optional<Vec3d> frame_shift(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source);
// Half-spaces of a view, mapped to its OUT frame.
Cell         faces_in_out(const View &view);

// The connector on one side; `piece_out` is that piece in its OUT frame.
ConnectorCheck check_connector(const ConnectorDef &connector, const Op &op, bool upper, const indexed_triangle_set &piece_out);
// Share of either surface that lies within 2 percent of the part size of the other one, the lower of both directions.
// Tells an edit from another part, a turned export or a unit mistake.
double         source_fit(const indexed_triangle_set &old_source, const indexed_triangle_set &new_source);

struct Limits
{
    double source_fit { 0.7 };          // measured, see the corpus test
    double section_iou { 0.8 };
    double volume_change { 0.5 };
    double connector_clearance { 3. };  // mm
};
enum class Level { Silent, Warn, Refuse };
struct Assessment
{
    Level                    level { Level::Silent };
    std::vector<std::string> reasons;
};
// `pieces` are all live pieces of one source: they are updated together or not at all.
Assessment assess(double fit, bool moved, const std::vector<PieceSignals> &pieces, const Limits &limits = {});

}} // namespace Slic3r::CutRecipe

#endif // slic3r_CutRecipe_hpp_
