# Load and save a project the way the app does, to measure what that changes. Used by onslicer/tools/fidelity.py.
add_executable(onslicer_roundtrip EXCLUDE_FROM_ALL roundtrip.cpp)
target_link_libraries(onslicer_roundtrip PRIVATE test_common onslicer_project)
set_property(TARGET onslicer_roundtrip PROPERTY FOLDER "tests")

# Headless project tool, on projects that the tests make themselves.
add_executable(onslicer_project_tests
    ../../libslic3r/cut_mesh_catch_main.cpp
    app_project.hpp
    cli.hpp
    fixtures.hpp
    test_add.cpp
    test_basics.cpp
    test_cli.cpp
    test_create.cpp
    test_cuts.cpp
    test_links.cpp
    test_split.cpp
    test_safety.cpp
    test_same_name.cpp
    test_splits.cpp
    test_strip.cpp
    test_update.cpp
    test_whose.cpp
    )
target_include_directories(onslicer_project_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(onslicer_project_tests PRIVATE test_common onslicer_project)
set_property(TARGET onslicer_project_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_project_tests COMMAND onslicer_project_tests ${CATCH_EXTRA_ARGS})

add_dependencies(onslicer_project_tests onslicer-cli)
if (TARGET onslicer_link_check)
    add_dependencies(onslicer_project_tests onslicer_link_check)
endif ()
add_test(NAME onslicer_cli_starts COMMAND onslicer-cli --help)
# On a project that was made on another computer. Both must end with exit code 0.
add_test(NAME onslicer_cli_inspects COMMAND onslicer-cli inspect ${CMAKE_CURRENT_SOURCE_DIR}/sample/sample.3mf)
add_test(NAME onslicer_cli_plans COMMAND onslicer-cli update ${CMAKE_CURRENT_SOURCE_DIR}/sample/sample.3mf
    --mesh ${CMAKE_CURRENT_SOURCE_DIR}/sample/bracket.stl --dry-run)
add_test(NAME onslicer_cli_creates COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:onslicer-cli> -DSAMPLE=${CMAKE_CURRENT_SOURCE_DIR}/sample
    -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/created.3mf -P ${CMAKE_CURRENT_SOURCE_DIR}/create_and_inspect.cmake)

target_compile_definitions(onslicer_project_tests PRIVATE
    ONSLICER_TRI_SET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tri_set"
    ONSLICER_SAMPLE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sample"
    ONSLICER_CLI="$<TARGET_FILE:onslicer-cli>")
