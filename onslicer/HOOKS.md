# Changes to upstream files

One row per change that the fork makes in an upstream file. All other code is in new files. After an upstream
merge, check that every change is still there and still in the same place in its function. CI fails when an
upstream file differs from the merged upstream tag and is not listed here (`onslicer/ci/check-hooks.sh`).

| File | Function | Change | Why |
|---|---|---|---|
| deps/CMakeLists.txt | - | `CMAKE_OSX_DEPLOYMENT_TARGET` is only set when it is not given | `BuildMac.sh -t 11.0` must reach the deps: Xcode 27 rejects the 10.15 that upstream forces. Drop it when upstream fixes this. |
| deps/FREETYPE/FREETYPE.cmake | - | passes the deployment target to the script below | Same reason. |
| deps/FREETYPE/strip_libfreetype_zlib.sh | - | links with the given deployment target | Same reason. |
| tests/CMakeLists.txt | - | `target_link_options(test_common INTERFACE "LINKER:-dead_strip")` on macOS | Without it the headless tests do not link on macOS. |
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` before the library is made | Adds the re-cut code to libslic3r. The list of files is in the included file. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Adds the fork's tests. |
| src/slic3r/CMakeLists.txt | - | `include(GUI/onslicer/sources.cmake)` | Adds src/slic3r/GUI/onslicer to the GUI library. Before add_library(). |
| src/slic3r/GUI/Plater.cpp | include block | `#include "onslicer/RecutGui.hpp"` | |
| src/slic3r/GUI/Plater.cpp | Plater::priv::reload_from_disk | `Onslicer::Reload cut_parts(*q, get_selection()); if (cut_parts.done()) return;` | First line. Cuts the new file again for recorded pieces. The normal reload then sees only the other volumes, until the function ends. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::can_reload_from_disk | `if (Onslicer::can_reload(model, get_selection())) return true;` | First line. Upstream turns the menu item off for cut objects. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::replace_volume_with_stl | `Onslicer::PartsReplaced replaced(*q);` | First line. When the function ends, a plate whose parts changed is sliced again, and what the project says about the part follows to the new volume. |
| src/slic3r/GUI/Plater.cpp | Plater::apply_cut_object_to_model | `Onslicer::record_cut(*this, obj_idx, cut_objects);` | First line, because the function then deletes the object that was cut. |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | include block | `#include "slic3r/GUI/onslicer/RecutGui.hpp"` | |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | GLGizmoAdvancedCut::perform_cut | `Onslicer::note_cut(...)` | Before apply_connectors_in_model(), which uses up the connectors. Only the gizmo knows the plane, the groove and the connectors. |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | GLGizmoAdvancedCut::render_cut_plane_input_window | `Onslicer::explain_cut(*m_imgui);` | Right after the block of the button "Perform cut", which it asks about. The tooltip says that the project file keeps the original shape of the whole part. |
| src/slic3r/Utils/UndoRedo.hpp | SnapshotData | `std::shared_ptr<const void> onslicer_record;` | The record of cuts, link.json and their mesh files are not part of undo. |
| src/slic3r/GUI/Plater.cpp | Plater::export_3mf | `if (!(strategy & SaveStrategy::Backup)) Onslicer::before_save(p->model);` | Above `publish(p->model, strategy);`. Leaves out old mesh files, so that a project does not grow with every update. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::take_snapshot | `snapshot_data.onslicer_record = Onslicer::record_for_undo(model);` | Below `UndoRedo::SnapshotData snapshot_data;`. Each snapshot keeps the record of its time. Cost: each snapshot lists the folder Onshape/src and reads link.json; mesh files are read only when they changed. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::undo_redo_to(iterator) | `top_snapshot_data.onslicer_record = Onslicer::record_for_undo(model);` | Below `UndoRedo::SnapshotData top_snapshot_data;`. For redo. Not in the function of the same shape for the assembly view, which has a model of its own. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::undo_redo_to(iterator) | `this->background_process.stop();` | Above the comment "Do the jump in time.". A slicing job that is running is stopped before undo and redo, so that the comparison after the jump (restore_record) reads plates that no job is writing. Not in the function of the same shape for the assembly view, which has a model of its own. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::undo_redo_to(iterator) | `Onslicer::restore_record(model, snapshot_copy.snapshot_data.onslicer_record);` | First line after the jump succeeded. |
| src/slic3r/GUI/GUI_ObjectList.cpp | ObjectList::split | `{ Onslicer::SplitRecorder record(...); volume->split(filament_cnt, scale_det); }` | Around the upstream call. Records which body of the file each part is, so that "Reload from disk" works after "Split to parts". |
| src/slic3r/GUI/Plater.cpp | Plater::priv::split_object | `Onslicer::record_split_objects(*q, *model.objects[obj_idx], new_objects);` | Below the snapshot "Split to Objects" and before the object is removed. The same for "Split to objects". |
| src/libslic3r/Model.cpp | includes | `#include "onslicer/OpenedFiles.hpp"` | For the two rows below. |
| src/libslic3r/Model.cpp | Model::read_from_step | `Recut::note_opened(input_file);` | First line. A cut reads the source of a part again, but only a file that the user opened: a project can name any path. All ways to import a part end in this function or the next. |
| src/libslic3r/Model.cpp | Model::read_from_file | `Recut::note_opened(input_file);` | First line. Same reason. |
