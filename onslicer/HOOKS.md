# Changes to upstream files

One row per change that this branch makes in an upstream file. All other code is in new files. After an upstream
merge, check that every change is still there and still in the same place in its function. Every changed line, or the
line above a changed block, has the comment `fork code`. The `#include` lines for the calls below are marked the same way
and are not listed. CI fails when an upstream file differs from the merged upstream tag and is not listed here
(`onslicer/ci/check-hooks.sh`).

## Print hand-off

The fork starts no print and sends no file to a printer. Each row says where an action went, and whether reading the
filament list from the printer (AMS) passes through it. It never does.

The filament sync reads what the printer reports about itself: Sidebar::sync_ams_list and the Device tab use
MachineObject::parse_json, command_request_push_all and publish_json. None of these is changed, and the messages that
go to a printer are not filtered.

| File | Function | Change | What upstream did there | Filament sync passes here |
|---|---|---|---|---|
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_plate | `Onslicer::send_to(q, false)` | Print dialog for the current plate. Also reached with Cmd/Ctrl+Shift+G and from the Helio notes. | no |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_all | `Onslicer::send_to(q, true)` | Print dialog for all plates | no |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_send_to_printer | `Onslicer::send_to(q, isall)` | "Send" and "Send all": upload to the printer's storage | no |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_send_to_multi_machine | `Onslicer::send_to(q, false)` | Print on several printers | no |
| src/slic3r/GUI/Plater.cpp | Plater::send_gcode_legacy | `Onslicer::send_to(this, false)` | Upload to a print server of another vendor | no |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_plate_from_sdcard | `Onslicer::explain_no_print(q)` | Print a file that is on the printer | no |
| src/slic3r/GUI/Plater.cpp | Plater::show_print_queue_dialog | `Onslicer::explain_no_print(this); return false;` | Print from the cloud queue | no |
| src/slic3r/GUI/ExtrusionCalibration.cpp | ExtrusionCalibration::on_click_cali | `Onslicer::explain_no_print(this)` | Prints a flow test | no |
| src/slic3r/Utils/CalibUtils.cpp | CalibUtils::send_to_print (both), calib_PA, calib_flowrate_X1C | `if (GUI::Onslicer::no_print(error_message)) return;` | The calibration pages print through these. The page shows the message. | no |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::create_side_tools | button text, and `Onslicer::show_send_menu(...)` in front of the upstream menu | Text and menu of the print button. The upstream menu stays below and is not reached. | no |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::set_print_button_to_default | one selection for all printers, and the button text | | no |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::init_menubar_as_editor | File menu entry "Open Project in Bambu Studio" | | no |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | group "Onslicer" with the row "Send sliced plates to" | | no |
| src/slic3r/GUI/KBShortcutsDialog.cpp | KBShortcutsDialog::fill_shortcuts | text of Cmd/Ctrl+Shift+G | | no |

The second lock, for a way in that upstream adds later. These functions refuse and write a line to the log:

| File | Function | Filament sync passes here |
|---|---|---|
| src/slic3r/Utils/NetworkAgent.cpp | start_print, start_print_queue_task, upload_print_queue_content, start_local_print_with_record, start_local_print, start_sdcard_print | no |
| src/slic3r/Utils/NetworkAgent.cpp | start_send_gcode_to_sdcard | Only the access code check of a printer on the local network, and that call still goes through: upstream sends a small test file named `verify_job` without a progress callback. |
| src/slic3r/Utils/PrintHost.cpp | PrintHostJobQueue::enqueue | no |
| src/slic3r/GUI/DeviceManager.cpp | MachineObject::command_start_extrusion_cali, command_start_pa_calibration, command_start_flow_ratio_calibration | no |

Left as upstream has it: the printer's self-test (MachineObject::command_start_calibration), pause, resume and stop of
a running print, moving, heating and loading filament, and the hand-off to the Bambu Farm Manager Client
(Plater::priv::do_send_to_multi_app), which has no menu entry in the fork.

## Self-update

Upstream's version check, its question about beta versions and its window for a new version are off. The fork asks its
own GitHub releases, see onslicer/update/Update.hpp. None of this reads or changes anything of a printer.

| File | Function | Change | Why |
|---|---|---|---|
| src/slic3r/GUI/GUI_App.cpp | GUI_App::check_new_version | first line: `return Onslicer::check_for_update(by_user != 0);` | The only way into upstream's check: at start, and Help > Check for Update. The rest of the function is not reached, so EVT_SLIC3R_VERSION_ONLINE and the forced update never come. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::OnExit | `Onslicer::finish_update();` before `return wxApp::OnExit()` | Starts the helper that replaces the app, after settings are saved |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | `sizer->Hide(...)` after the row "Support beta version update" | It does nothing any more |
| src/slic3r/GUI/VersionPolicyDialog.cpp | VersionPolicyDialog::UpdateByPolicyHits | `+ Onslicer::policy_note()` | One line below the vendor's messages: this is a fork, and its updates come from its own releases |

Left as upstream has it, on purpose:
- The version policy (VersionPolicyManager). With it the vendor warns about a version of Bambu Studio or stops it. The
  fork neither switches it off nor changes its text. The updater does not read it, so it is never taken for an update.
- The notice for a project from a newer Bambu Studio (Newer3mfVersionDialog). It has a download link only if the
  settings hold `cloud_software_url`, and nothing writes that any more: the code in PresetUpdater.cpp is in `#if 0`.
- Updates of presets, of the network plugin and of printer firmware.

## Build

| File | Function | Change | Why |
|---|---|---|---|
| src/slic3r/CMakeLists.txt | - | `include(GUI/onslicer/sources.cmake)` | Adds src/slic3r/GUI/onslicer to the GUI library. Before add_library(). |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | The fork's tests |
| src/CMakeLists.txt | - | last line: `include(${CMAKE_SOURCE_DIR}/onslicer/update/app.cmake)` | Builds onslicer-updater and puts it next to the app's program |
| deps/CMakeLists.txt | - | `CMAKE_OSX_DEPLOYMENT_TARGET` is only set when it is not given | `BuildMac.sh -t 11.0` must reach the deps: Xcode 27 rejects the 10.15 that upstream forces. Drop it when upstream fixes this. |
| deps/FREETYPE/FREETYPE.cmake | - | passes the deployment target to the script below | Same reason. |
| deps/FREETYPE/strip_libfreetype_zlib.sh | - | links with the given deployment target | Same reason. |
| tests/CMakeLists.txt | - | `target_link_options(test_common INTERFACE "LINKER:-dead_strip")` on macOS | Without it the headless tests do not link on macOS. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Tests of the fork's code. |
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` | Adds src/libslic3r/onslicer to the library. Before add_library(). |
| CMakeLists.txt | end of file | `include(onslicer/shell/identity.cmake)` | Bundle id, names, icons and the Windows exe name. Needs the targets, so it comes last. |
| src/libslic3r/libslic3r.h | - | `SLIC3R_APP_FULL_NAME "Onslicer"` | Name in dialog titles and the About box. SLIC3R_APP_NAME and SLIC3R_APP_KEY stay, because project files and G-code depend on them. |
| src/libslic3r/utils.cpp | user_path_layout | `Onslicer/user` in the macOS and Windows folder names | The log masks the user id by its position in the path. |
| src/slic3r/CMakeLists.txt | - | `include(GUI/onslicer/sources.cmake)` | Adds src/slic3r/GUI/onslicer to the GUI library. Before add_library(). |
| src/slic3r/GUI/GUI_App.cpp | include block | `#include "onslicer/Shell.hpp"` | |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::init_app_config | `data_dir = Onslicer::settings_folder(data_dir);` | The one place that picks the settings folder. Before the folder is created. Not reached with --datadir. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::enable_user_preset_folder | `else if (!Onslicer::select_shared_presets(*this))` | Shared presets stay visible without a sign-in in the fork. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::start_sync_user_preset | `if (Onslicer::presets_are_shared()) return;` | A cloud sync deletes preset files that are gone in the cloud. In a shared folder only the stock app does that. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::show_sync_dialog | `if (Onslicer::presets_are_shared()) return;` | Do not offer that sync after a sign-in. |
| src/slic3r/GUI/GUI_App.cpp | is_associate_files, associate_files, disassociate_files | program id ` Onslicer.1`, description `Onslicer` | Windows: the fork must not take over or delete the stock app's registration. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::get_extra_header | `ONSLICER_CLIENT_NAME` | X-BBL-Client-Name names the fork, not the official client. |
| src/slic3r/Utils/Http.cpp | include block, Http::priv::priv | `ONSLICER_USER_AGENT` | User agent of the app's own requests names the fork. |
| src/slic3r/GUI/Widgets/WebView.cpp | include block, WebView::CreateWebView (2), WebView::RecreateAll | `ONSLICER_USER_AGENT` in place of `BBL-Slicer` and `BBL-Language` in the user agent | Web pages must not take the fork for the official client. `(dark)` stays, because the bundled pages read it. |
| src/slic3r/GUI/InstanceCheck.cpp | EnumWindowsProc | `L"Onslicer"` | Windows: finds the running copy by window title. Goes with the next row. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::update_title | `" - Onslicer"` | Windows: window title. |
| src/slic3r/GUI/MainFrame.cpp | include block | `#include "onslicer/Shell.hpp"` | |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::init_tabpanel | `Onslicer::add_onshape_tab(m_tabpanel);` | The Onshape tab. After the last upstream tab, because upstream finds its tabs by position. |
| src/slic3r/GUI/WebDownPluginDlg.cpp | DownPluginFrame::OnScriptMessage | `data_dir()` in place of the default folder | "Open plugin folder" must show the fork's folder. |
| src/slic3r/GUI/Widgets/WebView.cpp | WebView::BuildEdgeUserDataPath | `data_dir.Replace(SLIC3R_APP_KEY, "Onslicer");` | Windows: web page cookies of its own. macOS separates them by bundle id. |
| src/slic3r/Utils/Process.cpp | start_new_slicer_or_gcodeviewer | `"onslicer.exe"`; on macOS the line that set the file name to `BambuStudio` is gone | "New window" must start this app under whatever name it is packaged. |
| resources/web/guide/js/globalapi.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |
| resources/web/helio/js/index.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |
| resources/web/include/globalapi.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |
| resources/web/login/js/globalapi.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |

The single-instance check needs no change of its own: its name is a hash of the program's path, and its lock file is
in the settings folder.
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` before the library is made | Adds the re-cut code to libslic3r. The list of files is in the included file. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Adds the fork's tests. |
| src/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Builds onslicer-cli, the tool for projects that are not open. After add_subdirectory(libslic3r). |
| src/slic3r/CMakeLists.txt | - | `include(GUI/onslicer/sources.cmake)` | Adds src/slic3r/GUI/onslicer to the GUI library. Before add_library(). |
| src/slic3r/GUI/Plater.cpp | include block | `#include "onslicer/RecutGui.hpp"` | |
| src/slic3r/GUI/Plater.cpp | Plater::priv::reload_from_disk | `if (Onslicer::reload(*q, get_selection())) return;` | First line. Cuts the new file again for recorded pieces. The normal reload then sees only the other volumes. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::can_reload_from_disk | `if (Onslicer::can_reload(model, get_selection())) return true;` | First line. Upstream turns the menu item off for cut objects. |
| src/slic3r/GUI/Plater.cpp | Plater::apply_cut_object_to_model | `Onslicer::record_cut(*this, obj_idx, cut_objects);` | First line, because the function then deletes the object that was cut. |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | include block | `#include "slic3r/GUI/onslicer/RecutGui.hpp"` | |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | GLGizmoAdvancedCut::perform_cut | `Onslicer::note_cut(...)` | Before apply_connectors_in_model(), which uses up the connectors. Only the gizmo knows the plane, the groove and the connectors. |
| src/slic3r/Utils/UndoRedo.hpp | SnapshotData | `std::shared_ptr<const std::string> onslicer_record;` | The record of cuts is in the metadata of the model, which is not part of undo. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::take_snapshot | `snapshot_data.onslicer_record = Onslicer::record_for_undo(model);` | Below `UndoRedo::SnapshotData snapshot_data;`. Each snapshot keeps the record of its time. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::undo_redo_to(iterator) | `top_snapshot_data.onslicer_record = Onslicer::record_for_undo(model);` | Below `UndoRedo::SnapshotData top_snapshot_data;`. For redo. Not in the function of the same shape for the assembly view, which has a model of its own. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::undo_redo_to(iterator) | `Onslicer::restore_record(model, snapshot_copy.snapshot_data.onslicer_record);` | First line after the jump succeeded. |
| tests/CMakeLists.txt | - | `target_link_libraries(test_common INTERFACE bcrypt)` on Windows | The id of a new part comes from the Windows random generator. Without the library, `/FORCE:UNRESOLVED` links it to address 0 and every test that makes a part crashes. |
