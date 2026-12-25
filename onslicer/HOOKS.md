# Changes to upstream files

One row per change that the fork makes in an upstream file. All other code is in new files. After an upstream
merge, check that every change is still there and still in the same place in its function. This table is complete;
the comment `fork code` in the source is not on every changed line. `#include` lines for the calls are not listed. CI fails when an upstream file differs from the merged upstream tag and is not listed here
(`onslicer/ci/check-hooks.sh`). More about the print hand-off is in onslicer/handoff/README.md, about updates in
onslicer/update/README.md.

The single-instance check needs no change of its own: its name is a hash of the program's path, and its lock file is
in the settings folder.

| File | Function | Change | Why |
|---|---|---|---|
| CMakeLists.txt | end of file | `include(onslicer/shell/identity.cmake)` | Bundle id, names, icons and the Windows exe name. Needs the targets, so it comes last. |
| deps/CMakeLists.txt | - | `CMAKE_OSX_DEPLOYMENT_TARGET` is only set when it is not given | `BuildMac.sh -t 11.0` must reach the deps: Xcode 27 rejects the 10.15 that upstream forces. Drop it when upstream fixes this. |
| deps/FREETYPE/FREETYPE.cmake | - | passes the deployment target to the script below | Same reason. |
| deps/FREETYPE/strip_libfreetype_zlib.sh | - | links with the given deployment target | Same reason. |
| resources/web/guide/js/globalapi.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |
| resources/web/helio/js/index.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |
| resources/web/include/globalapi.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |
| resources/web/login/js/globalapi.js | IsInSlicer | `Onslicer` in place of `BBL-Slicer` | The bundled pages only talk to an app that they know by its user agent. |
| src/BambuStudio.cpp | CLI::print_help | `Usage: onslicer` in place of `Usage: bambu-studio` | Own name. |
| src/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Builds onslicer-cli, the tool for projects that are not open. After add_subdirectory(libslic3r). |
| src/CMakeLists.txt | - | last line: `include(${CMAKE_SOURCE_DIR}/onslicer/update/app.cmake)` | Builds onslicer-updater and puts it next to the app's program. |
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` before the library is made | Adds the re-cut code to libslic3r. The list of files is in the included file. |
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` | Adds src/libslic3r/onslicer to the library. Before add_library(). |
| src/libslic3r/GCode.cpp | get_instance_name | the object name goes through `Onslicer::gcode_name()` | Object names are written to G-code as one token on one line: control characters are replaced. Usual names stay as they are. Test: tests/onslicer/model. |
| src/libslic3r/Model.cpp | includes | `#include "onslicer/OpenedFiles.hpp"` | For the two rows below. |
| src/libslic3r/Model.cpp | Model::read_from_step | `Recut::note_opened(input_file);` | First line. A cut reads the source of a part again, but only a file that the user opened: a project can name any path. All ways to import a part end in this function or the next. |
| src/libslic3r/Model.cpp | Model::read_from_file | `Recut::note_opened(input_file);` | First line. Same reason. |
| src/libslic3r/Model.cpp | Model::get_backup_path | one line that adds a number to the name of the folder | The name has the time in seconds only. Two new projects in one second got one folder, while another thread was still removing it: "Directory not empty", and at the start a crash in the box with that message. Measured: 63 to 94 failures in 300 tries, 0 with this line. Test: tests/onslicer/model. Drop it when upstream fixes this. |
| src/libslic3r/Preset.cpp | Preset::save, save_info, remove_files | `if (!this->is_project_embedded && !Onslicer::may_change_preset(...)) return ...;` first | In shared mode the presets are the official app's files. What the app does by itself must not change or delete one; what the user does may, after a copy was kept. Every write of a preset file goes through these three. |
| src/libslic3r/Preset.cpp | PresetCollection::load_presets | `namespace fs = Onslicer::preset_fs;` first | Upstream deletes a preset that it cannot read. From here on `fs::remove` asks first. |
| src/libslic3r/Preset.cpp | PresetCollection::load_presets | `if (!preset.loaded && Onslicer::presets_shared()) continue;` above `presets_loaded.emplace_back(preset);` | The file stays now, so do not list it with wrong values. |
| src/libslic3r/Preset.cpp | PresetCollection::clone_presets, save_current_preset, delete_current_preset, delete_preset | `const Onslicer::PresetEdit edit;` first | Marks what the user does to a preset. |
| src/libslic3r/PresetBundle.cpp | PresetBundle::import_json_presets | `const Onslicer::PresetEdit edit;` first | The same, for an import. |
| src/libslic3r/PresetBundle.cpp | PresetBundle::remove_user_presets_directory | `if (Onslicer::presets_shared()) return;` first | Nothing calls it today. It would delete a whole preset folder. |
| src/libslic3r/libslic3r.h | - | `SLIC3R_APP_FULL_NAME "Onslicer"` | Name in dialog titles and the About box. SLIC3R_APP_NAME and SLIC3R_APP_KEY stay, because project files and G-code depend on them. |
| src/libslic3r/utils.cpp | user_path_layout | `Onslicer/user` in the macOS and Windows folder names | The log masks the user id by its position in the path. |
| src/slic3r/CMakeLists.txt | - | `include(GUI/onslicer/sources.cmake)` | Adds src/slic3r/GUI/onslicer to the GUI library. Before add_library(). |
| src/slic3r/GUI/DeviceManager.cpp | MachineObject::command_start_extrusion_cali, command_start_pa_calibration, command_start_flow_ratio_calibration | `if (Slic3r::Onslicer::refuse_print("<function>")) return -1;` first | Second lock: these three commands print a calibration. The filament sync does not pass here. |
| src/slic3r/GUI/ExtrusionCalibration.cpp | ExtrusionCalibration::on_click_cali | `return Onslicer::explain_no_print(this);` right before `command_start_extrusion_cali`, after the checks of the input | Upstream prints a flow test. The filament sync does not pass here. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::check_new_version | `return Onslicer::check_for_update(by_user != 0);` first | The only way into upstream's version check: at start, and Help > Check for Update. The rest is not reached, so upstream's windows for a new version never come. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::OnExit | `Onslicer::finish_update();` before `return wxApp::OnExit();` | Starts the helper that replaces the app, after the settings are saved. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::init_app_config | `data_dir = Onslicer::settings_folder(data_dir);` | The one place that picks the settings folder. Before the folder is created. Not reached with --datadir. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::enable_user_preset_folder | `else if (!Onslicer::select_shared_presets(*this))` | Shared presets stay visible without a sign-in in the fork. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::start_sync_user_preset | `if (Onslicer::presets_are_shared()) return;` | A cloud sync deletes preset files that are gone in the cloud. In a shared folder only the stock app does that. |
| src/slic3r/GUI/GUI_App.cpp | is_associate_files, associate_files, disassociate_files | program id ` Onslicer.1`, description `Onslicer` | Windows: the fork must not take over or delete the stock app's registration. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::get_extra_header | `ONSLICER_CLIENT_NAME` | X-BBL-Client-Name names the fork, not the official client. |
| src/slic3r/GUI/GUI_ObjectList.cpp | ObjectList::split | `{ Onslicer::SplitRecorder record(...); volume->split(filament_cnt, scale_det); }` | Around the upstream call. Records which body of the file each part is, so that "Reload from disk" works after "Split to parts". |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | include block | `#include "slic3r/GUI/onslicer/RecutGui.hpp"` |  |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | GLGizmoAdvancedCut::perform_cut | `Onslicer::note_cut(...)` | Before apply_connectors_in_model(), which uses up the connectors. Only the gizmo knows the plane, the groove and the connectors. |
| src/slic3r/GUI/Gizmos/GLGizmoAdvancedCut.cpp | GLGizmoAdvancedCut::render_cut_plane_input_window | `Onslicer::explain_cut(*m_imgui);` | Right after the block of the button "Perform cut", which it asks about. The tooltip says that the project file keeps the original shape of the whole part. |
| src/slic3r/GUI/HintNotification.cpp | write_used_binary, read_used_binary | without `/ "user"` | The list of hints that were shown is not a preset. It must not go into the shared folder. |
| src/slic3r/GUI/InstanceCheck.cpp | EnumWindowsProc | `L"Onslicer"` | Windows: finds the running copy by window title. Goes with the next row. |
| src/slic3r/GUI/KBShortcutsDialog.cpp | KBShortcutsDialog::fill_shortcuts | text of Cmd/Ctrl+Shift+G | The shortcut sends the plate and does not print. The filament sync does not pass here. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::create_side_tools | button text, and `return Onslicer::show_send_menu(...)` in front of the upstream menu | Text and menu of the print button. The upstream menu stays below and is not reached. The filament sync does not pass here. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::set_print_button_to_default | one selection for all printers, and the button text | The button says where the file goes, not "Print". The filament sync does not pass here. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::init_menubar_as_editor | File menu entry "Open Project in Bambu Studio" | Saves the project and opens it in the official app. The filament sync does not pass here. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::show_sync_dialog | `if (Onslicer::presets_are_shared()) return;` | Do not offer that sync after a sign-in. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::update_title | `" - Onslicer"` | Windows: window title. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::init_tabpanel | `Onslicer::add_onshape_tab(m_tabpanel);` | The Onshape tab. After the last upstream tab, because upstream finds its tabs by position. |
| src/slic3r/GUI/MsgDialog.cpp | Newer3mfVersionDialog::get_msg_sizer | `download_url = Onslicer::release_page();` before the link is made | The notice for a project from a newer version: its link opened the vendor's download page. |
| src/slic3r/GUI/MsgDialog.cpp | Newer3mfVersionDialog::get_btn_sizer | `return (void) wxLaunchDefaultBrowser(Onslicer::release_page());` after `EndModal(wxID_OK)` | The same for its "Update" button. |
| src/slic3r/GUI/Plater.cpp | include block | `#include "onslicer/RecutGui.hpp"` |  |
| src/slic3r/GUI/Plater.cpp | Plater::priv::reload_from_disk | `Onslicer::Reload cut_parts(*q, get_selection()); if (cut_parts.done()) return;` | First line. Cuts the new file again for recorded pieces. The normal reload then sees only the other volumes, until the function ends. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::can_reload_from_disk | `if (Onslicer::can_reload(model, get_selection())) return true;` | First line. Upstream turns the menu item off for cut objects. |
| src/slic3r/GUI/Plater.cpp | Plater::apply_cut_object_to_model | `Onslicer::record_cut(*this, obj_idx, cut_objects);` | First line, because the function then deletes the object that was cut. |
| src/slic3r/GUI/Plater.cpp | Plater::export_3mf | `if (!(strategy & SaveStrategy::Backup)) Onslicer::before_save(p->model);` | Above `publish(p->model, strategy);`. Leaves out old mesh files, so that a project does not grow with every update. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::take_snapshot | `snapshot_data.onslicer_record = Onslicer::record_for_undo(model);` | Below `UndoRedo::SnapshotData snapshot_data;`. Each snapshot keeps the record of its time. Cost: each snapshot lists the folder Onshape/src and reads link.json; mesh files are read only when they changed. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::undo_redo_to(iterator) | `top_snapshot_data.onslicer_record = Onslicer::record_for_undo(model);` | Below `UndoRedo::SnapshotData top_snapshot_data;`. For redo. Not in the function of the same shape for the assembly view, which has a model of its own. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::undo_redo_to(iterator) | `Onslicer::restore_record(model, snapshot_copy.snapshot_data.onslicer_record);` | First line after the jump succeeded. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::split_object | `Onslicer::record_split_objects(*q, *model.objects[obj_idx], new_objects);` | Below the snapshot "Split to Objects" and before the object is removed. The same for "Split to objects". |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_plate | `return Onslicer::send_to(q, false);` above `check_send_print_version_policy()`, which send_to() calls itself | Upstream opens the print dialog for the current plate. Also reached with Cmd/Ctrl+Shift+G and from the Helio notes. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_all | `return Onslicer::send_to(q, true);` above `check_send_print_version_policy()`, which send_to() calls itself | Upstream opens the print dialog for all plates. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_send_to_printer | `return Onslicer::send_to(q, isall);` above `check_send_print_version_policy()`, which send_to() calls itself | "Send" and "Send all": upstream uploads to the printer's storage. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_send_to_multi_machine | `return Onslicer::send_to(q, false);` first | Upstream prints on several printers. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::send_gcode_legacy | `return Onslicer::send_to(this, false);` first | Upstream uploads to a print server of another vendor. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_plate_from_sdcard | `return Onslicer::explain_no_print(q);` first | Upstream prints a file that is on the printer. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::show_print_queue_dialog | `Onslicer::explain_no_print(this); return false;` first | Upstream prints from the cloud queue. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::reload_from_disk | `if (Onslicer::reload(*q, get_selection())) return;` | First line. Cuts the new file again for recorded pieces. The normal reload then sees only the other volumes. |
| src/slic3r/GUI/Plater.cpp | Plater::show_print_queue_dialog | `Onslicer::explain_no_print(this); return false;` after the check for a missing plater | Upstream prints from the cloud queue. The filament sync does not pass here. |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | group "Onslicer" with the row "Send sliced plates to" | Choice of the target app. The filament sync does not pass here. |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | in the group "Onslicer", the row from `Onslicer::create_sharing_row(scrolled)` | Turns sharing with Bambu Studio on or off, from the next start on. |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | `item_beta_version_update->GetContainingWindow()->Hide();` after `SetSizer(sizer)` | The row does nothing any more. |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | `sizer->Hide(...)` after the row "Support beta version update" | The row does nothing any more. |
| src/slic3r/GUI/SendToPrinter.cpp | SendToPrinterDialog::on_ok | `if (Slic3r::Onslicer::refuse_print("SendToPrinterDialog::on_ok")) return;` first | Second lock: this dialog can upload over a channel of its own, past NetworkAgent. Nothing opens it now. The filament sync does not pass here. |
| src/slic3r/GUI/VersionPolicyDialog.cpp | VersionPolicyDialog::UpdateByPolicyHits | `+ Onslicer::policy_note()` | One line below the vendor's messages: this is a fork, and its updates come from its own releases. |
| src/slic3r/GUI/WebDownPluginDlg.cpp | DownPluginFrame::OnScriptMessage | `data_dir()` in place of the default folder | "Open plugin folder" must show the fork's folder. |
| src/slic3r/GUI/Widgets/WebView.cpp | above EVT_WEBVIEW_RECREATED | `#include "slic3r/GUI/onslicer/WebUserAgent.hpp"` | From here on, `SetUserAgent(...)` puts the fork's name in the place of `BBL-Slicer` and `BBL-Language`: web pages must not take the fork for the official client. `(dark)` stays, because the bundled pages read it. Must stay below the classes that define `SetUserAgent` and above the calls. |
| src/slic3r/GUI/Widgets/WebView.cpp | WebView::BuildEdgeUserDataPath | `data_dir.Replace(SLIC3R_APP_KEY, "Onslicer");` | Windows: web page cookies of its own. macOS separates them by bundle id. |
| src/slic3r/Utils/CalibUtils.cpp | CalibUtils::send_to_print (both), calib_PA, calib_flowrate_X1C | `if (GUI::Onslicer::no_print(error_message)) return;` first | The calibration pages print through these. The page shows the message. The filament sync does not pass here. |
| src/slic3r/Utils/Http.cpp | include block, Http::priv::priv | `ONSLICER_USER_AGENT` | User agent of the app's own requests names the fork. |
| src/slic3r/Utils/NetworkAgent.cpp | NetworkAgent::start_print, start_print_queue_task, upload_print_queue_content, start_local_print_with_record, start_local_print, start_sdcard_print | `if (Onslicer::refuse_print("<function>")) return BAMBU_NETWORK_ERR_INVALID_HANDLE;` first | Second lock, for a way in that upstream adds later: refuses and writes a line to the log. The filament sync does not pass here. |
| src/slic3r/Utils/NetworkAgent.cpp | NetworkAgent::start_send_gcode_to_sdcard | `if (Onslicer::refuse_upload(...)) return BAMBU_NETWORK_ERR_INVALID_HANDLE;` first | Second lock against uploads. Only the access code check of a printer on the local network still goes through: a small test file named `verify_job`, sent without a progress callback. |
| src/slic3r/Utils/PrintHost.cpp | PrintHostJobQueue::enqueue | `if (Onslicer::refuse_print("PrintHostJobQueue::enqueue")) return;` first | Second lock against uploads to a print server of another vendor. The filament sync does not pass here. |
| src/slic3r/Utils/Process.cpp | start_new_slicer_or_gcodeviewer | `"onslicer.exe"`; on macOS the line that set the file name to `BambuStudio` is gone | "New window" must start this app under whatever name it is packaged. |
| src/slic3r/Utils/UndoRedo.hpp | SnapshotData | `std::shared_ptr<const void> onslicer_record;` | The record of cuts, link.json and their mesh files are not part of undo. |
| tests/CMakeLists.txt | - | `target_link_options(test_common INTERFACE "LINKER:-dead_strip")` on macOS | Without it the headless tests do not link on macOS. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Tests of the fork's code. |
| tests/CMakeLists.txt | - | `target_link_libraries(test_common INTERFACE bcrypt)` on Windows | The id of a new part comes from the Windows random generator. Without the library, `/FORCE:UNRESOLVED` links it to address 0 and every test that makes a part crashes. |
| tests/CMakeLists.txt | - | `include(${PROJECT_SOURCE_DIR}/onslicer/cmake/test-symbols.cmake)` after test_gui is made | The tests link completely, without `/FORCE:UNRESOLVED`, so a missing function fails the build instead of crashing a test. |
