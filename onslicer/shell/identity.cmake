# Gives the app an identity of its own and links the GUI-free part of the fork shell. Included at the end of the
# top-level CMakeLists.txt, because it changes targets that are defined further up.
#
# The upstream templates are read and changed at configure time instead of being copied, so that what upstream
# adds to them (file types, permissions, languages) arrives by itself. Every replacement must find its text:
# if upstream rewrites a template, configuring fails here instead of quietly building an app that macOS or
# Windows takes for the stock one.
#
# Not changed on purpose: SLIC3R_APP_KEY and SLIC3R_APP_NAME (project files, G-code and the settings file
# depend on them) and the names of the build outputs on macOS (see onslicer/package-macos.sh).

add_subdirectory(${CMAKE_CURRENT_LIST_DIR})

# Installs the files of a folder over those that upstream's rule has put into resources/. Every rule of the fork that does
# this has to go through here: by default install() leaves a file alone when its time is less than a second from the time
# of the new one, whatever is in it, and in a fresh checkout that is often so. With CMAKE_INSTALL_ALWAYS every file is
# copied. CMake reads that variable (seen in the source of 3.31.0 and 4.2.5) but does not document it. If it ever stops
# working, the test onslicer_laid_over is red, and the laid-over check of onslicer/ci/check-zip.sh finds every file that was
# left in a package.
function(onslicer_install_over_resources folder)
    install(CODE "set(ENV{CMAKE_INSTALL_ALWAYS} 1)")
    install(DIRECTORY "${folder}/" DESTINATION "${CMAKE_INSTALL_PREFIX}/resources")
    install(CODE "unset(ENV{CMAKE_INSTALL_ALWAYS})")
endfunction()

include(${CMAKE_CURRENT_LIST_DIR}/../theme/theme.cmake)
if (TARGET libslic3r_gui)
    target_link_libraries(libslic3r_gui onslicer_shell)
endif ()

set(ONSLICER_NAME "Onslicer")
set(ONSLICER_BUNDLE_ID "dev.maxhogan.onslicer")
set(ONSLICER_WIN_EXE "onslicer")
set(ONSLICER_BRANDING_DIR "${CMAKE_CURRENT_LIST_DIR}/branding")

function(onslicer_replace text_var old new)
    string(FIND "${${text_var}}" "${old}" position)
    if (position EQUAL -1)
        message(FATAL_ERROR "onslicer/shell/identity.cmake: upstream no longer contains: ${old}")
    endif ()
    string(REPLACE "${old}" "${new}" result "${${text_var}}")
    set(${text_var} "${result}" PARENT_SCOPE)
endfunction()

if (APPLE AND TARGET BambuStudio)
    file(READ "${CMAKE_SOURCE_DIR}/cmake/modules/MacOSXBundleInfo.plist.in" _plist)
    onslicer_replace(_plist "<string>com.bambulab.bambu-studio</string>" "<string>${ONSLICER_BUNDLE_ID}</string>")
    onslicer_replace(_plist "<string>\${MACOSX_BUNDLE_BUNDLE_NAME}</string>"
        "<string>${ONSLICER_NAME}</string>\n  <key>CFBundleDisplayName</key>\n  <string>${ONSLICER_NAME}</string>")
    # Links with this scheme belong to the stock app.
    string(REGEX REPLACE "[ \t]*<key>CFBundleURLTypes</key>[ \t\r\n]*<array>.*bambustudioopen</string>[ \t\r\n]*</array>[ \t\r\n]*</dict>[ \t\r\n]*</array>[ \t]*\r?\n"
        "" _plist_without_url "${_plist}")
    if (_plist_without_url STREQUAL _plist OR _plist_without_url MATCHES "bambustudioopen")
        message(FATAL_ERROR "onslicer/shell/identity.cmake: could not remove the stock app's URL scheme")
    endif ()
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/onslicer/Info.plist.in" CONTENT "@_plist_without_url@" @ONLY)
    set_target_properties(BambuStudio PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${CMAKE_BINARY_DIR}/onslicer/Info.plist.in")
endif ()

if (WIN32 AND TARGET BambuStudio_app_gui)
    get_target_property(_app_dir BambuStudio_app_gui BINARY_DIR)
    file(READ "${_app_dir}/BambuStudio.rc" _rc)
    include(${CMAKE_CURRENT_LIST_DIR}/one_icon.cmake)
    onslicer_icon_lines(_icons "${_rc}")
    if (NOT _icons EQUAL 1)
        message(FATAL_ERROR "onslicer/shell/identity.cmake: BambuStudio.rc has ${_icons} ICON lines, not one. Each of them needs the fork's icon")
    endif ()
    onslicer_replace(_rc "\"FileDescription\", \"${SLIC3R_APP_NAME}\"" "\"FileDescription\", \"${ONSLICER_NAME}\"")
    onslicer_replace(_rc "\"ProductName\", \"${SLIC3R_APP_NAME}\"" "\"ProductName\", \"${ONSLICER_NAME}\"")
    onslicer_replace(_rc "\"InternalName\", \"${SLIC3R_APP_NAME}\"" "\"InternalName\", \"${ONSLICER_NAME}\"")
    onslicer_replace(_rc "\"CompanyName\", \"Bambu Research\"" "\"CompanyName\", \"${ONSLICER_NAME}\"")
    onslicer_replace(_rc "bambu-studio.exe" "${ONSLICER_WIN_EXE}.exe")
    onslicer_replace(_rc "${SLIC3R_RESOURCES_DIR}/images/BambuStudio.ico" "${ONSLICER_BRANDING_DIR}/images/BambuStudio.ico")
    file(WRITE "${_app_dir}/BambuStudio.rc" "${_rc}")
    set_target_properties(BambuStudio_app_gui PROPERTIES OUTPUT_NAME "${ONSLICER_WIN_EXE}")
    # After the upstream rule that installs resources/, so that these files win.
    onslicer_install_over_resources("${ONSLICER_BRANDING_DIR}")
endif ()
