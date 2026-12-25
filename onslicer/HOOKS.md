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
