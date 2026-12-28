#ifndef slic3r_GUI_onslicer_RecutGui_hpp_
#define slic3r_GUI_onslicer_RecutGui_hpp_

// Records cuts and splits, and makes "Reload from disk" work for the pieces. Everything that is not about windows, the
// scene or the undo stack is in libslic3r/onslicer. Each function is called from one line of upstream code.

#include "libslic3r/Model.hpp"
#include "libslic3r/onslicer/RecutLinks.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
struct Groove;
namespace GUI {
class ImGuiWrapper;
class Plater;
class Selection;
namespace Onslicer {

// GLGizmoAdvancedCut::perform_cut(), before the connectors become volumes. Keeps what only the gizmo knows until
// record_cut() is called for the same object. A canceled cut never gets there; the next one replaces the note.
void note_cut(const ModelObject &object, int instance, const Transform3d &cut_matrix, const Groove *groove, const Transform3d &groove_rotation, bool by_contour);

// GLGizmoAdvancedCut::render_cut_plane_input_window(), after the button that cuts: its tooltip says what the project keeps.
void explain_cut(ImGuiWrapper &imgui);

// Plater::apply_cut_object_to_model(), while the object that was cut is still in the project. Never fails: a cut
// that cannot be recorded is just not recorded.
void record_cut(Plater &plater, size_t object, const ModelObjectPtrs &pieces);

// ObjectList::split(), around ModelVolume::split(): keeps a copy of the part, and records the split when it goes away.
class SplitRecorder
{
public:
    SplitRecorder(Plater &plater, const ModelVolume &volume);
    ~SplitRecorder();
    SplitRecorder(const SplitRecorder &) = delete;
    SplitRecorder &operator=(const SplitRecorder &) = delete;

private:
    Plater &               m_plater;
    std::unique_ptr<Model> m_before;
    ModelObject *          m_object;
    size_t                 m_count; // of its parts, before the split
    size_t                 m_index { 0 };
};

// Plater::priv::split_object(), after the snapshot and while the object is still in the project. `pieces` are the new
// objects, before they are copied into the project.
void record_split_objects(Plater &plater, const ModelObject &before, const ModelObjectPtrs &pieces);

// Plater::priv::can_reload_from_disk(). False: let the normal check decide.
bool can_reload(const Model &model, const Selection &selection);

// Plater::priv::replace_volume_with_stl(), and a member of Reload: around new volumes in the place of old ones. A plate
// whose parts changed is sliced again, and links[].bind.not_this follows to the new volume. `same`: the new volumes are the
// same parts, read again. Then they get the ids of the old ones.
class PartsReplaced
{
public:
    explicit PartsReplaced(Plater &plater, bool same = false);
    ~PartsReplaced();
    PartsReplaced(const PartsReplaced &) = delete;
    void parts_changed(); // volumes were added or deleted meanwhile: links follow from here

private:
    Plater &                           m_plater;
    std::optional<Recut::PartsInPlace> m_parts, m_linked; // for the plates, for the links; nothing when they could not be listed
    bool                               m_same;
};

// Plater::priv::reload_from_disk(). Cuts the new file again for all pieces that come from the files of the selected
// ones. For parts whose file the project does not know, the user picks it. done(): the user canceled. Otherwise the
// normal reload goes on; it does not see the pieces while this exists, and its changes belong to the same undo step.
// Next to pieces it only gets parts whose file is there: it must not ask for a file, as a cancel would come too late.
class Reload
{
public:
    Reload(Plater &plater, const Selection &selection);
    ~Reload();
    Reload(const Reload &) = delete;
    bool done() const { return m_done; }

private:
    void start(Plater &plater, const Selection &selection);

    Model &                                                  m_model;
    PartsReplaced                                            m_replaced;
    bool                                                     m_done { false };
    std::vector<std::pair<const ModelVolume *, std::string>> m_hidden; // and their input files
    std::shared_ptr<void>                                    m_step;   // a Plater::TakeSnapshot, once something changes
};

// The record of all cuts, link.json and the mesh files that they name, see libslic3r/onslicer/RecutStore.hpp. Undo and
// redo know nothing about them. So every snapshot keeps those of its time: Plater::priv::take_snapshot() and
// undo_redo_to(). Snapshots share what is equal.
std::shared_ptr<const void> record_for_undo(Model &model);
void                        restore_record(Model &model, const std::shared_ptr<const void> &state);

// Plater::export_3mf(), not for backups: leaves out the mesh files that the project no longer needs.
void before_save(Model &model);

}}} // namespace Slic3r::GUI::Onslicer

#endif // slic3r_GUI_onslicer_RecutGui_hpp_
