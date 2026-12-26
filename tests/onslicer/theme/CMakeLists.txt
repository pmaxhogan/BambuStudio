# The fork's main color: the rule, and that no green of the theme is left where it cannot be replaced.
add_executable(onslicer_theme_tests ../../libslic3r/cut_mesh_catch_main.cpp test_recolor.cpp)
target_link_libraries(onslicer_theme_tests PRIVATE test_common onslicer_theme)
target_compile_definitions(onslicer_theme_tests PRIVATE "ONSLICER_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
set_property(TARGET onslicer_theme_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_theme_tests COMMAND onslicer_theme_tests ${CATCH_EXTRA_ARGS})
