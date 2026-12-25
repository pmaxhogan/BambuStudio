# Print hand-off: the GUI part and the GUI-free sources.
include(${CMAKE_SOURCE_DIR}/onslicer/handoff/sources.cmake)
list(APPEND SLIC3R_GUI_SOURCES
    GUI/onslicer/HandoffActions.cpp
    GUI/onslicer/HandoffActions.hpp
    ${ONSLICER_HANDOFF_SOURCES}
)
