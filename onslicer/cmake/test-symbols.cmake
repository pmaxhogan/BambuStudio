# Link the tests without a GUI completely: the symbols that libslic3r takes from the GUI layer
# come from onslicer_gui_symbols (src/onslicer), so /FORCE:UNRESOLVED can go. With that option,
# a missing function only shows as a crash when a test calls it.
#
# All programs that link test_common change this way. CI builds only the cut tests and
# tests/onslicer; the others of upstream (fff_print, sla_print, libslic3r and so on) are not
# tried on Windows, and a symbol that is not in the library is a link error there now.
#
# tests/onslicer/CMakeLists.txt includes this file, after ../CMakeLists.txt made test_common and test_gui.
if (NOT TARGET onslicer_gui_symbols)
    return()
endif()

# test_gui links libslic3r_gui, which has the real functions. It gets a copy of test_common as
# upstream made it.
add_library(test_common_gui INTERFACE)
foreach (_property INTERFACE_LINK_LIBRARIES INTERFACE_LINK_OPTIONS INTERFACE_COMPILE_DEFINITIONS)
    get_target_property(_value test_common ${_property})
    if (_value)
        set_property(TARGET test_common_gui PROPERTY ${_property} "${_value}")
    endif()
endforeach()
get_target_property(_value test_gui INTERFACE_LINK_LIBRARIES)
list(TRANSFORM _value REPLACE "^test_common$" test_common_gui)
if (NOT test_common_gui IN_LIST _value)
    message(FATAL_ERROR "test_gui does not link test_common any more, see onslicer/cmake/test-symbols.cmake")
endif()
set_property(TARGET test_gui PROPERTY INTERFACE_LINK_LIBRARIES "${_value}")

get_target_property(_value test_common INTERFACE_LINK_OPTIONS)
if (_value)
    list(REMOVE_ITEM _value /FORCE:UNRESOLVED)
    set_property(TARGET test_common PROPERTY INTERFACE_LINK_OPTIONS "${_value}")
endif()
target_link_libraries(test_common INTERFACE onslicer_gui_symbols)

# The cut tests are the only ones of upstream that CI builds. They set the option themselves.
function(_onslicer_link_cut_tests_completely)
    get_target_property(_options libslic3r_cut_mesh_tests LINK_OPTIONS)
    if (_options)
        list(REMOVE_ITEM _options /FORCE:UNRESOLVED)
        set_property(TARGET libslic3r_cut_mesh_tests PROPERTY LINK_OPTIONS "${_options}")
    endif()
endfunction()
cmake_language(DEFER DIRECTORY ${PROJECT_SOURCE_DIR}/tests CALL _onslicer_link_cut_tests_completely) # at the end of tests/CMakeLists.txt
