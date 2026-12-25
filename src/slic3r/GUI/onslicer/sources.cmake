# Fork-owned sources of libslic3r_gui. Included by ../../CMakeLists.txt before add_library().
include(${CMAKE_CURRENT_LIST_DIR}/shell.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/handoff.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/update.cmake)
list(APPEND SLIC3R_GUI_SOURCES
    GUI/onslicer/LinkedParts.hpp
    GUI/onslicer/RecutGui.cpp
    GUI/onslicer/RecutGui.hpp
)
