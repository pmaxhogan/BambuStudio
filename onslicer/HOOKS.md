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
