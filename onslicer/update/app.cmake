# onslicer-updater: the small program that replaces the app after it has quit. It goes next to the app's program:
# Contents/MacOS on macOS, the folder of the .exe on Windows. Included at the end of src/CMakeLists.txt.
include(${CMAKE_SOURCE_DIR}/onslicer/update/sources.cmake)
add_executable(onslicer_updater WIN32 ${CMAKE_SOURCE_DIR}/onslicer/update/helper.cpp ${ONSLICER_SWAP_SOURCES})
set_target_properties(onslicer_updater PROPERTIES OUTPUT_NAME "onslicer-updater" MACOSX_BUNDLE OFF)
target_compile_definitions(onslicer_updater PRIVATE "ONSLICER_UPDATER_VERSION=\"${SLIC3R_VERSION}\"" ONSLICER_UPDATER_BUILD=${ONSLICER_BUILD_NUMBER})
if (MSVC)
    # It runs from a folder without the app's DLLs.
    target_compile_options(onslicer_updater PRIVATE $<IF:$<CONFIG:Debug>,/MTd,/MT>)
    target_link_libraries(onslicer_updater shell32 user32)
elseif (APPLE)
    target_link_libraries(onslicer_updater "-framework CoreFoundation")
endif ()
add_dependencies(BambuStudio onslicer_updater)
add_custom_command(TARGET BambuStudio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:onslicer_updater> $<TARGET_FILE_DIR:BambuStudio>
    VERBATIM)
if (WIN32)
    install(TARGETS onslicer_updater RUNTIME DESTINATION "${CMAKE_INSTALL_PREFIX}")
endif ()
