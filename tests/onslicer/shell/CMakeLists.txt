# Fork shell: settings folder, helper process, host bridge. Headless, without libslic3r.
add_executable(onslicer_shell_tests
    ../../libslic3r/cut_mesh_catch_main.cpp
    test_bridge.cpp
    test_native_dialog.cpp
    test_plain_log.cpp
    test_engine_host.cpp
    test_file_types.cpp
    test_free_place.cpp
    test_link_file.cpp
    test_settings_folder.cpp
    test_test_script.cpp
    test_trouble.cpp
    test_update_notice.cpp
    test_user_agent.cpp
    test_user_names.cpp
    test_web_hooks.cpp
    test_while_open.cpp
    ../../../onslicer/handoff/ForkSettings.cpp
    )
target_link_libraries(onslicer_shell_tests PRIVATE test_common onslicer_shell)
if (WIN32)
    target_link_libraries(onslicer_shell_tests PRIVATE ole32 user32)
endif ()
add_dependencies(onslicer_shell_tests onslicer_stub_engine)
target_compile_definitions(onslicer_shell_tests PRIVATE
    "ONSLICER_STUB_ENGINE=\"$<TARGET_FILE:onslicer_stub_engine>\""
    "ONSLICER_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\""
    "ONSLICER_PROTOCOL_FILE=\"${CMAKE_SOURCE_DIR}/onslicer/bridge/protocol.json\"")
set_property(TARGET onslicer_shell_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_shell_tests COMMAND onslicer_shell_tests "~[new-program]~[.]" ${CATCH_EXTRA_ARGS})
# By itself, because ctest does not show the warnings of a test that passed: "Skipped" says that nothing was started.
# NoTests: without a case that has the tag it fails.
add_test(NAME onslicer_new_program COMMAND onslicer_shell_tests "[new-program]" -w NoTests)
set_tests_properties(onslicer_new_program PROPERTIES SKIP_REGULAR_EXPRESSION "Left out:" TIMEOUT 120)
if (WIN32)
    # By itself, because ctest does not show the warnings of a test that passed: "Skipped" says that no picker was checked.
    add_test(NAME onslicer_file_picker COMMAND onslicer_shell_tests "[github]" -w NoTests)
    # The test closes the picker after 60 s, but only while the picker handles messages. Without TIMEOUT only the general
    # limit of the ctest call would end it.
    set_tests_properties(onslicer_file_picker PROPERTIES SKIP_REGULAR_EXPRESSION "Left out:;Not checked:" TIMEOUT 120)
endif ()
add_test(NAME onslicer_one_icon COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_SOURCE_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/one_icon.cmake")
# Visual Studio finds its own program.
if (NOT CMAKE_CONFIGURATION_TYPES)
    set(_make_program "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
endif ()
add_test(NAME onslicer_laid_over COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_SOURCE_DIR}"
    "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/laid_over" "-DGENERATOR=${CMAKE_GENERATOR}"
    ${_make_program} -P "${CMAKE_CURRENT_SOURCE_DIR}/laid_over.cmake")
set_tests_properties(onslicer_laid_over PROPERTIES TIMEOUT 120)
# The display name of the app, with wx itself. Built only on macOS, where the app sets the name that the menus show.
if (SLIC3R_GUI AND APPLE)
    # wxWidgets is found in src/, and only known there.
    foreach (var LIBRARIES INCLUDE_DIRS DEFINITIONS CXX_FLAGS)
        get_directory_property(wx_${var} DIRECTORY ${CMAKE_SOURCE_DIR}/src DEFINITION wxWidgets_${var})
    endforeach ()
    add_executable(onslicer_app_name_tests ../../libslic3r/cut_mesh_catch_main.cpp test_app_name.cpp)
    target_link_libraries(onslicer_app_name_tests test_common boost_libs ${wx_LIBRARIES})
    target_include_directories(onslicer_app_name_tests PRIVATE ${CMAKE_SOURCE_DIR})
    target_include_directories(onslicer_app_name_tests SYSTEM PRIVATE ${wx_INCLUDE_DIRS})
    target_compile_definitions(onslicer_app_name_tests PRIVATE ${wx_DEFINITIONS} $<$<BOOL:${SLIC3R_STATIC}>:wxDEBUG_LEVEL=0>
        "ONSLICER_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"")
    separate_arguments(wx_CXX_FLAGS)
    target_compile_options(onslicer_app_name_tests PRIVATE ${wx_CXX_FLAGS})
    set_target_properties(onslicer_app_name_tests PROPERTIES MACOSX_BUNDLE OFF)
    set_property(TARGET onslicer_app_name_tests PROPERTY FOLDER "tests")
    add_test(NAME onslicer_app_name_tests COMMAND onslicer_app_name_tests ${CATCH_EXTRA_ARGS})
endif ()
