# Load and save a project the way the app does, to measure what that changes. Used by onslicer/tools/fidelity.py.
add_executable(onslicer_roundtrip EXCLUDE_FROM_ALL roundtrip.cpp)
target_link_libraries(onslicer_roundtrip PRIVATE test_common onslicer_project)
set_property(TARGET onslicer_roundtrip PROPERTY FOLDER "tests")
