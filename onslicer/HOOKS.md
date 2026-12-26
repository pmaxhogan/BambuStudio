# Changes to upstream files

One row per change that the fork makes in an upstream file. All other code is in new files. After an upstream
merge, check that every change is still there and still in the same place in its function. Every changed line, or the
line above a changed block, has the comment `fork code`; the `#include` lines for the calls are marked the same way and
are not listed. CI fails when an upstream file differs from the merged upstream tag and is not listed here
(`onslicer/ci/check-hooks.sh`). More about the print hand-off is in onslicer/handoff/README.md, about updates in
onslicer/update/README.md.

| File | Function | Change | Why |
|---|---|---|---|
| deps/CMakeLists.txt | - | `CMAKE_OSX_DEPLOYMENT_TARGET` is only set when it is not given | `BuildMac.sh -t 11.0` must reach the deps: Xcode 27 rejects the 10.15 that upstream forces. Drop it when upstream fixes this. |
| deps/FREETYPE/FREETYPE.cmake | - | passes the deployment target to the script below | Same reason. |
| deps/FREETYPE/strip_libfreetype_zlib.sh | - | links with the given deployment target | Same reason. |
| src/CMakeLists.txt | - | last line: `include(${CMAKE_SOURCE_DIR}/onslicer/update/app.cmake)` | Builds onslicer-updater and puts it next to the app's program. |
| src/slic3r/CMakeLists.txt | - | `include(GUI/onslicer/sources.cmake)` | Adds src/slic3r/GUI/onslicer to the GUI library. Before add_library(). |
| src/slic3r/GUI/DeviceManager.cpp | MachineObject::command_start_extrusion_cali, command_start_pa_calibration, command_start_flow_ratio_calibration | `if (Slic3r::Onslicer::refuse_print("<function>")) return -1;` first | Second lock: these three commands print a calibration. The filament sync does not pass here. |
| src/slic3r/GUI/ExtrusionCalibration.cpp | ExtrusionCalibration::on_click_cali | `return Onslicer::explain_no_print(this);` right before `command_start_extrusion_cali`, after the checks of the input | Upstream prints a flow test. The filament sync does not pass here. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::check_new_version | `return Onslicer::check_for_update(by_user != 0);` first | The only way into upstream's version check: at start, and Help > Check for Update. The rest is not reached, so upstream's windows for a new version never come. |
| src/slic3r/GUI/GUI_App.cpp | GUI_App::OnExit | `Onslicer::finish_update();` before `return wxApp::OnExit();` | Starts the helper that replaces the app, after the settings are saved. |
| src/slic3r/GUI/KBShortcutsDialog.cpp | KBShortcutsDialog::fill_shortcuts | text of Cmd/Ctrl+Shift+G | The shortcut sends the plate and does not print. The filament sync does not pass here. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::create_side_tools | button text, and `return Onslicer::show_send_menu(...)` in front of the upstream menu | Text and menu of the print button. The upstream menu stays below and is not reached. The filament sync does not pass here. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::set_print_button_to_default | one selection for all printers, and the button text | The button says where the file goes, not "Print". The filament sync does not pass here. |
| src/slic3r/GUI/MainFrame.cpp | MainFrame::init_menubar_as_editor | File menu entry "Open Project in Bambu Studio" | Saves the project and opens it in the official app. The filament sync does not pass here. |
| src/slic3r/GUI/MsgDialog.cpp | Newer3mfVersionDialog::get_msg_sizer | `download_url = Onslicer::release_page();` before the link is made | The notice for a project from a newer version: its link opened the vendor's download page. |
| src/slic3r/GUI/MsgDialog.cpp | Newer3mfVersionDialog::get_btn_sizer | `return (void) wxLaunchDefaultBrowser(Onslicer::release_page());` after `EndModal(wxID_OK)` | The same for its "Update" button. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_plate | `return Onslicer::send_to(q, false);` after the vendor's version policy check, which can still stop it | Upstream opens the print dialog for the current plate. Also reached with Cmd/Ctrl+Shift+G and from the Helio notes. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_all | `return Onslicer::send_to(q, true);` after the vendor's version policy check | Upstream opens the print dialog for all plates. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_send_to_printer | `return Onslicer::send_to(q, isall);` after the vendor's version policy check | "Send" and "Send all": upstream uploads to the printer's storage. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_send_to_multi_machine | `return Onslicer::send_to(q, false);` first | Upstream prints on several printers. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::send_gcode_legacy | `return Onslicer::send_to(this, false);` first | Upstream uploads to a print server of another vendor. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::priv::on_action_print_plate_from_sdcard | `return Onslicer::explain_no_print(q);` first | Upstream prints a file that is on the printer. The filament sync does not pass here. |
| src/slic3r/GUI/Plater.cpp | Plater::show_print_queue_dialog | `Onslicer::explain_no_print(this); return false;` after the check for a missing plater | Upstream prints from the cloud queue. The filament sync does not pass here. |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | group "Onslicer" with the row "Send sliced plates to" | Choice of the target app. The filament sync does not pass here. |
| src/slic3r/GUI/Preferences.cpp | PreferencesDialog::create_general_tab | `sizer->Hide(...)` after the row "Support beta version update" | The row does nothing any more. |
| src/slic3r/GUI/SendToPrinter.cpp | SendToPrinterDialog::on_ok | `if (Slic3r::Onslicer::refuse_print("SendToPrinterDialog::on_ok")) return;` first | Second lock: this dialog can upload over a channel of its own, past NetworkAgent. Nothing opens it now. The filament sync does not pass here. |
| src/slic3r/GUI/VersionPolicyDialog.cpp | VersionPolicyDialog::UpdateByPolicyHits | `+ Onslicer::policy_note()` | One line below the vendor's messages: this is a fork, and its updates come from its own releases. |
| src/slic3r/GUI/Widgets/SideButton.cpp | SideButton::mouseDown | `if (!HasCapture() && wxGetMouseState().LeftIsDown())` in front of `CaptureMouse();` | The button takes the mouse once, and only while the left button is down. |
| src/slic3r/Utils/CalibUtils.cpp | CalibUtils::process_and_store_3mf | `if (GUI::Onslicer::no_print(error_message)) return false;` first | The step before send_to_print in every calibration that is sliced. With `false` the pages show the message, and none of the calibration's own files are written. The filament sync does not pass here. |
| src/slic3r/Utils/CalibUtils.cpp | CalibUtils::send_to_print (both), calib_PA, calib_flowrate_X1C | `if (GUI::Onslicer::no_print(error_message)) return;` first | The calibration pages print through these. The page shows the message. The filament sync does not pass here. |
| src/slic3r/Utils/NetworkAgent.cpp | NetworkAgent::start_print, start_print_queue_task, upload_print_queue_content, start_local_print_with_record, start_local_print, start_sdcard_print | `if (Onslicer::refuse_print("<function>")) return BAMBU_NETWORK_ERR_INVALID_HANDLE;` first | Second lock, for a way in that upstream adds later: refuses and writes a line to the log. The filament sync does not pass here. |
| src/slic3r/Utils/NetworkAgent.cpp | NetworkAgent::start_send_gcode_to_sdcard | `if (Onslicer::refuse_upload(...)) return BAMBU_NETWORK_ERR_INVALID_HANDLE;` first | Second lock against uploads. Only the access code check of a printer on the local network still goes through: a small test file named `verify_job`, sent without a progress callback. |
| src/slic3r/Utils/PrintHost.cpp | PrintHostJobQueue::enqueue | `if (Onslicer::refuse_print("PrintHostJobQueue::enqueue")) return;` first | Second lock against uploads to a print server of another vendor. The filament sync does not pass here. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Tests of the fork's code. |
| tests/CMakeLists.txt | - | `target_link_options(test_common INTERFACE "LINKER:-dead_strip")` on macOS | Without it the headless tests do not link on macOS. |
