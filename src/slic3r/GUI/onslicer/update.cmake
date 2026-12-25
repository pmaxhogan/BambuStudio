# Self-update: the GUI part is compiled into libslic3r_gui, the GUI-free part is a library of its own.
# The process code is in onslicer_handoff already.
include(${CMAKE_SOURCE_DIR}/onslicer/update/sources.cmake)
list(APPEND SLIC3R_GUI_SOURCES
    GUI/onslicer/UpdateActions.cpp
    GUI/onslicer/UpdateActions.hpp
)
set(ONSLICER_BUILD_NUMBER 0 CACHE STRING "Number of this release build. 0: not a release, never offers an update.")
set(ONSLICER_TEST_FEED "" CACHE STRING "Tests only: address of a local server that has onslicer-update.json. Never set it for a release.")
set(_onslicer_build_definitions ONSLICER_BUILD_NUMBER=${ONSLICER_BUILD_NUMBER})
if (ONSLICER_TEST_FEED)
    message(WARNING "This build takes updates from ${ONSLICER_TEST_FEED}. It is for tests only.")
    list(APPEND _onslicer_build_definitions ONSLICER_TEST_FEED=\"${ONSLICER_TEST_FEED}\")
endif ()
set_source_files_properties(${CMAKE_SOURCE_DIR}/onslicer/update/BuildNumber.cpp PROPERTIES COMPILE_DEFINITIONS "${_onslicer_build_definitions}")

add_library(onslicer_update STATIC ${ONSLICER_UPDATE_SOURCES} ${CMAKE_SOURCE_DIR}/onslicer/update/Swap.cpp ${CMAKE_SOURCE_DIR}/onslicer/update/Swap.hpp)
target_include_directories(onslicer_update PUBLIC ${CMAKE_SOURCE_DIR} PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(onslicer_update onslicer_handoff libcurl OpenSSL::SSL OpenSSL::Crypto)
cmake_language(DEFER CALL target_link_libraries libslic3r_gui onslicer_update)
