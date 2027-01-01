# Print hand-off: the GUI part is compiled into libslic3r_gui, the GUI-free part is a library of its own.
include(${CMAKE_SOURCE_DIR}/onslicer/handoff/sources.cmake)
list(APPEND SLIC3R_GUI_SOURCES
    GUI/onslicer/HandoffActions.cpp
    GUI/onslicer/HandoffActions.hpp
)
add_library(onslicer_handoff STATIC ${ONSLICER_HANDOFF_SOURCES})
target_include_directories(onslicer_handoff PUBLIC ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(onslicer_handoff PUBLIC boost_libs PRIVATE libslic3r) # data_dir()
if (APPLE)
    target_link_libraries(onslicer_handoff PUBLIC "-framework AppKit" "-framework Security")
endif ()
# libslic3r_gui does not exist yet at this point.
cmake_language(DEFER CALL target_link_libraries libslic3r_gui onslicer_handoff)
