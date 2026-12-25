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
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` before the library is made | Adds the re-cut code to libslic3r. The list of files is in the included file. |
| deps/OpenSSL/OpenSSL.cmake | - | `--openssldir` is a folder that only administrators can create | OpenSSL loads its settings from there at every start of the app, and they can name a DLL to run. Upstream has the build folder there. |
| deps/wxWidgets/wxWidgets.cmake | - | `GIT_TAG` is a commit, not `master` | Whoever can push to that branch would reach the users of our next release. When upstream changes the line, take its value only if it is a commit or a version tag (`onslicer/ci/FIX-SYNC.md`). |
| tests/CMakeLists.txt | - | `target_link_options(test_common INTERFACE "LINKER:-dead_strip")` on macOS | Without it the headless tests do not link on macOS. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Adds the fork's tests. |
| tests/CMakeLists.txt | - | `target_link_libraries(test_common INTERFACE bcrypt)` on Windows | The id of a new part comes from the Windows random generator. Without the library, `/FORCE:UNRESOLVED` links it to address 0 and every test that makes a part crashes. |
| tests/CMakeLists.txt | - | `include(${PROJECT_SOURCE_DIR}/onslicer/cmake/test-symbols.cmake)` after test_gui is made | The tests link completely, without `/FORCE:UNRESOLVED`, so a missing function fails the build instead of crashing a test. |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` after `set_property(GLOBAL PROPERTY USE_FOLDERS ON)` | Tests of the fork's code, and what upstream's test_common needs for the fork (tests/onslicer/CMakeLists.txt). |
