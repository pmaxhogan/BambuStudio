# Changes to upstream files

One row per change that the fork makes in an upstream file. All other code is in new files. After an upstream
merge, check that every change is still there and still in the same place in its function. CI fails when an
upstream file differs from the merged upstream tag and is not listed here (`onslicer/ci/check-hooks.sh`).

| File | Function | Change | Why |
|---|---|---|---|
| deps/CMakeLists.txt | - | `CMAKE_OSX_DEPLOYMENT_TARGET` is only set when it is not given | `BuildMac.sh -t 11.0` must reach the deps: Xcode 27 rejects the 10.15 that upstream forces. Drop it when upstream fixes this. |
| deps/FREETYPE/FREETYPE.cmake | - | passes the deployment target to the script below | Same reason. |
| deps/FREETYPE/strip_libfreetype_zlib.sh | - | links with the given deployment target | Same reason. |
| src/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Builds onslicer-cli, the tool for projects that are not open. After add_subdirectory(libslic3r). |
| src/libslic3r/Model.cpp | includes | `#include "onslicer/OpenedFiles.hpp"` | For the two rows below. |
| src/libslic3r/Model.cpp | Model::read_from_step | `Recut::note_opened(input_file);` | First line. A cut reads the source of a part again, but only a file that the user opened: a project can name any path. All ways to import a part end in this function or the next. |
| src/libslic3r/Model.cpp | Model::read_from_file | `Recut::note_opened(input_file);` | First line. Same reason. |
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` before the library is made | Adds the re-cut code to libslic3r. The list of files is in the included file. |
| tests/CMakeLists.txt | - | `target_link_options(test_common INTERFACE "LINKER:-dead_strip")` on macOS | Without it the headless tests do not link on macOS. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Adds the fork's tests. |
| tests/CMakeLists.txt | - | `target_link_libraries(test_common INTERFACE bcrypt)` on Windows | The id of a new part comes from the Windows random generator. Without the library, `/FORCE:UNRESOLVED` links it to address 0 and every test that makes a part crashes. |
| tests/CMakeLists.txt | - | `include(${PROJECT_SOURCE_DIR}/onslicer/cmake/test-symbols.cmake)` after test_gui is made | The tests link completely, without `/FORCE:UNRESOLVED`, so a missing function fails the build instead of crashing a test. |
