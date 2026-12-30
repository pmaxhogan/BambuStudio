# Gives the app the fork's main color without a change in the upstream files. Included by onslicer/shell/identity.cmake,
# at the end of the top-level CMakeLists.txt, because it changes targets that are defined further up.
#
# The build compiles copies of the .cpp and .mm files in src/slic3r/GUI, which onslicer_recolor makes: every green of the
# theme is replaced as colors.txt says. So whoever sees a blue where the source says green finds the reason here. All
# files of that folder go this way, with or without a green, so a green that comes in with an upstream change needs no
# attention. Everything else, libslic3r above all, is compiled as it is.
#
# Each copy starts with a #line directive: compiler errors, debug information and crash reports name the original.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR})

set(ONSLICER_THEME_ONLY "" CACHE STRING "Only make copies of GUI files that match this regular expression. For tests.")

# The names of the colors, for the headers: they are not copied.
set(_theme "${CMAKE_CURRENT_LIST_DIR}")
set(_names "${CMAKE_BINARY_DIR}/onslicer/theme/include/onslicer/ThemeColors.hpp")
add_custom_command(OUTPUT "${_names}"
    COMMAND onslicer_recolor names "${_theme}/colors.txt" "${_theme}/keep.txt" "${CMAKE_SOURCE_DIR}" "${_names}"
    DEPENDS onslicer_recolor "${_theme}/colors.txt" "${_theme}/keep.txt" VERBATIM)
add_custom_target(onslicer_theme_names DEPENDS "${_names}")

function(onslicer_use_theme_names target)
    target_include_directories(${target} PUBLIC "${CMAKE_BINARY_DIR}/onslicer/theme/include")
    add_dependencies(${target} onslicer_theme_names)
endfunction ()

function(onslicer_recolor_sources target)
    get_target_property(_dir ${target} SOURCE_DIR)
    get_target_property(_all ${target} SOURCES)
    set(_theme "${CMAKE_SOURCE_DIR}/onslicer/theme")
    set(_sources "")
    set(_copies "")
    set(_count 0)
    get_property(_made GLOBAL PROPERTY ONSLICER_THEMED_COPIES)
    foreach (_source IN LISTS _all)
        get_filename_component(_path "${_source}" ABSOLUTE BASE_DIR "${_dir}")
        file(RELATIVE_PATH _name "${CMAKE_SOURCE_DIR}" "${_path}")
        if (NOT _name MATCHES "^src/slic3r/GUI/.*\\.(cpp|mm)$" OR NOT _name MATCHES "${ONSLICER_THEME_ONLY}")
            list(APPEND _sources "${_source}")
            continue ()
        endif ()
        string(REGEX REPLACE "^src/slic3r/" "" _short "${_name}")
        set(_copy "${CMAKE_BINARY_DIR}/onslicer/themed/${_short}")
        # A copy that the app has too is made once, by the app's target, also when both are built at the same time.
        if (NOT "${_copy}" IN_LIST _made)
            add_custom_command(OUTPUT "${_copy}"
                COMMAND onslicer_recolor source "${_theme}/colors.txt" "${_theme}/keep.txt" "${CMAKE_SOURCE_DIR}" "${_name}" "${_copy}" "${_theme}/names.txt"
                DEPENDS onslicer_recolor "${_path}" "${_theme}/colors.txt" "${_theme}/keep.txt" "${_theme}/names.txt"
                COMMENT "Color of the theme: ${_name}" VERBATIM)
            list(APPEND _copies "${_copy}")
        endif ()
        # #include "Same folder.hpp" has to find the folder of the original first.
        get_filename_component(_folder "${_path}" DIRECTORY)
        set_source_files_properties("${_copy}" TARGET_DIRECTORY ${target} PROPERTIES GENERATED TRUE INCLUDE_DIRECTORIES "${_folder}")
        foreach (_property COMPILE_FLAGS COMPILE_OPTIONS COMPILE_DEFINITIONS SKIP_PRECOMPILE_HEADERS)
            get_source_file_property(_value "${_path}" TARGET_DIRECTORY ${target} ${_property})
            if (_value)
                set_source_files_properties("${_copy}" TARGET_DIRECTORY ${target} PROPERTIES ${_property} "${_value}")
            endif ()
        endforeach ()
        list(APPEND _sources "${_copy}")
        math(EXPR _count "${_count} + 1")
    endforeach ()
    if (_count EQUAL 0)
        message(FATAL_ERROR "onslicer/theme/theme.cmake: found no GUI file in ${target}")
    endif ()
    message(STATUS "Theme: ${_count} files of ${target} are compiled from copies")
    if (_copies)
        add_custom_target(${target}_themed DEPENDS ${_copies})
        add_dependencies(${target} ${target}_themed)
        set_property(GLOBAL APPEND PROPERTY ONSLICER_THEMED_COPIES ${_copies})
    endif ()
    if (_made)
        add_dependencies(${target} libslic3r_gui_themed)
    endif ()
    onslicer_use_theme_names(${target})
    set_target_properties(${target} PROPERTIES SOURCES "${_sources}")
endfunction ()

if (TARGET libslic3r_gui)
    onslicer_recolor_sources(libslic3r_gui)
endif ()
# Tests that compile a GUI file of their own. They get the same copies as the app.
foreach (_target onslicer_side_button_tests)
    if (TARGET ${_target})
        onslicer_recolor_sources(${_target})
    endif ()
endforeach ()

# The pictures and web pages with a green, recolored, and the pages in which names.txt puts the fork's name. Only those files, to be laid over resources/ in the package. An app
# that runs from the build folder uses resources/ itself, so its pictures and pages stay green.
# This runs at every build (it takes about a second), because the build itself makes some of the pages: see below.
set(ONSLICER_THEMED_RESOURCES "${CMAKE_BINARY_DIR}/onslicer/themed-resources")
if (APPLE AND CMAKE_MACOSX_BUNDLE AND TARGET BambuStudio)
    # Travels in the app to onslicer/package-macos.sh.
    set(ONSLICER_THEMED_RESOURCES "$<TARGET_BUNDLE_CONTENT_DIR:BambuStudio>/onslicer-theme")
endif ()
add_custom_target(onslicer_themed_resources ALL
    COMMAND onslicer_recolor folder "${_theme}/colors.txt" "${_theme}/keep.txt" "${CMAKE_SOURCE_DIR}" resources/images "${ONSLICER_THEMED_RESOURCES}/images"
    COMMAND onslicer_recolor folder "${_theme}/colors.txt" "${_theme}/keep.txt" "${CMAKE_SOURCE_DIR}" resources/web "${ONSLICER_THEMED_RESOURCES}/web" "${_theme}/names.txt"
    COMMENT "Color of the theme: pictures and web pages" VERBATIM)
# These put pages into resources/web.
foreach (_target device_page_build device_page_html_build)
    if (TARGET ${_target})
        add_dependencies(onslicer_themed_resources ${_target})
    endif ()
endforeach ()
if (WIN32)
    # After the upstream rule for resources/ and before the fork's icons.
    onslicer_install_over_resources("${ONSLICER_THEMED_RESOURCES}")
endif ()
