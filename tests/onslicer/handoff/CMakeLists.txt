# Which app a print is handed to, and how that app is started. No GUI.
include(${CMAKE_SOURCE_DIR}/onslicer/handoff/sources.cmake)
add_executable(onslicer_handoff_tests main.cpp test_guard.cpp test_handoff.cpp test_hooks.cpp ${ONSLICER_HANDOFF_SOURCES})
target_link_libraries(onslicer_handoff_tests test_common boost_libs)
target_sources(onslicer_handoff_tests PRIVATE test_handlers.cpp)
target_compile_definitions(onslicer_handoff_tests PRIVATE ONSLICER_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(onslicer_handoff_tests PRIVATE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
if (APPLE)
    target_link_libraries(onslicer_handoff_tests "-framework AppKit" "-framework Security")
endif ()
set_property(TARGET onslicer_handoff_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_handoff_tests COMMAND onslicer_handoff_tests ${CATCH_EXTRA_ARGS})

# The button classes of the app alone: "Send" and "Slice plate", the tabs and the buttons of the Device page. These tests
# send a press that arrives after another window has closed. They are built only on macOS, where they need no visible window.
# Without a window service (a login over the network) they are skipped.
if (SLIC3R_GUI AND APPLE)
    # wxWidgets is found in src/, and only known there.
    foreach (var LIBRARIES INCLUDE_DIRS DEFINITIONS CXX_FLAGS)
        get_directory_property(wx_${var} DIRECTORY ${CMAKE_SOURCE_DIR}/src DEFINITION wxWidgets_${var})
    endforeach ()
    set(widgets ${CMAKE_SOURCE_DIR}/src/slic3r/GUI/Widgets)
    set(buttons ${widgets}/SideButton.cpp ${widgets}/Button.cpp ${widgets}/ImageSwitchButton.cpp ${widgets}/AxisCtrlButton.cpp ${CMAKE_SOURCE_DIR}/src/slic3r/GUI/TabButton.cpp)
    add_executable(onslicer_side_button_tests test_side_button.cpp ${buttons} ${widgets}/StaticBox.cpp ${widgets}/StateHandler.cpp ${widgets}/StateColor.cpp)
    # The test says whether the left button is down, not the real mouse.
    set_source_files_properties(${buttons} PROPERTIES COMPILE_DEFINITIONS wxGetMouseState=test_mouse_state)
    target_link_libraries(onslicer_side_button_tests test_common boost_libs ${wx_LIBRARIES} "-framework ApplicationServices")
    target_include_directories(onslicer_side_button_tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/src/slic3r/GUI ${widgets})
    target_include_directories(onslicer_side_button_tests SYSTEM PRIVATE ${wx_INCLUDE_DIRS})
    target_compile_definitions(onslicer_side_button_tests PRIVATE ${wx_DEFINITIONS} $<$<BOOL:${SLIC3R_STATIC}>:wxDEBUG_LEVEL=0>)
    separate_arguments(wx_CXX_FLAGS)
    target_compile_options(onslicer_side_button_tests PRIVATE ${wx_CXX_FLAGS})
    set_target_properties(onslicer_side_button_tests PROPERTIES MACOSX_BUNDLE OFF)
    set_property(TARGET onslicer_side_button_tests PROPERTY FOLDER "tests")
    add_test(NAME onslicer_side_button_tests COMMAND onslicer_side_button_tests ${CATCH_EXTRA_ARGS})
    set_tests_properties(onslicer_side_button_tests PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
endif ()
