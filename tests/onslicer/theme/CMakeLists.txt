# The fork's main color: the rule, and that no green of the theme is left where it cannot be replaced.
add_executable(onslicer_theme_tests ../../libslic3r/cut_mesh_catch_main.cpp test_check.cpp test_includes.cpp test_link_color.cpp test_names.cpp test_recolor.cpp)
target_link_libraries(onslicer_theme_tests PRIVATE test_common onslicer_theme)
target_compile_definitions(onslicer_theme_tests PRIVATE "ONSLICER_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
# ThemeLink.hpp needs the header of imgui and the names of the colors, which theme.cmake makes.
target_include_directories(onslicer_theme_tests PRIVATE "${CMAKE_SOURCE_DIR}/src" "${CMAKE_BINARY_DIR}/onslicer/theme/include")
add_dependencies(onslicer_theme_tests onslicer_theme_names)
set_property(TARGET onslicer_theme_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_theme_tests COMMAND onslicer_theme_tests ${CATCH_EXTRA_ARGS})

# Every green of the real tree must have a decision. A failure names file and line.
add_test(NAME onslicer_theme_check
    COMMAND onslicer_recolor check "${CMAKE_SOURCE_DIR}/onslicer/theme/colors.txt" "${CMAKE_SOURCE_DIR}/onslicer/theme/keep.txt"
        "${CMAKE_SOURCE_DIR}" src/slic3r/GUI resources/images resources/web)
add_test(NAME onslicer_theme_keep COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_SOURCE_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/keep_in_git.cmake")
