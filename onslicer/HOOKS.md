# Changes to upstream files

One row per line that the fork adds to an upstream file. All other code is in new files. After an upstream
merge, check that every line is still there and still in the same place in its function.

| File | Function | Line | Why |
|---|---|---|---|
| src/libslic3r/CMakeLists.txt | - | `include(onslicer/sources.cmake)` | Adds src/libslic3r/onslicer to the library. Before add_library(). |
| tests/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Tests of the fork code. |
| src/CMakeLists.txt | - | `add_subdirectory(onslicer)` | Builds onslicer-cli, the tool for projects that are not open. After add_subdirectory(libslic3r). |
