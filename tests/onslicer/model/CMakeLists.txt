# Changes of the fork in libslic3r that have no folder of their own.
add_executable(onslicer_model_tests
    ../../libslic3r/cut_mesh_catch_main.cpp
    test_backup_folder.cpp
    test_gcode_output.cpp
    test_gcode_name.cpp
    test_project_look.cpp
    test_shared_presets.cpp
    test_user_id.cpp
)
target_include_directories(onslicer_model_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(onslicer_model_tests PRIVATE test_common libslic3r onslicer_shell)
set_property(TARGET onslicer_model_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_model_tests COMMAND onslicer_model_tests ${CATCH_EXTRA_ARGS})
