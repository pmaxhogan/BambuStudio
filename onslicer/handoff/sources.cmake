# GUI-free sources of the print hand-off. Compiled into the GUI library and into tests/onslicer/handoff.
set(ONSLICER_HANDOFF_SOURCES
    ${CMAKE_SOURCE_DIR}/onslicer/handoff/ForkSettings.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/handoff/ForkSettings.hpp
    ${CMAKE_SOURCE_DIR}/onslicer/handoff/Handoff.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/handoff/Handoff.hpp
    ${CMAKE_SOURCE_DIR}/onslicer/handoff/NoPrint.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/handoff/NoPrint.hpp
    ${CMAKE_SOURCE_DIR}/onslicer/process/DiskFile.hpp
    ${CMAKE_SOURCE_DIR}/onslicer/process/Guard.hpp
    ${CMAKE_SOURCE_DIR}/onslicer/process/Process.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/process/Process.hpp
)
if (WIN32)
    list(APPEND ONSLICER_HANDOFF_SOURCES ${CMAKE_SOURCE_DIR}/onslicer/handoff/System_win.cpp)
elseif (APPLE)
    list(APPEND ONSLICER_HANDOFF_SOURCES ${CMAKE_SOURCE_DIR}/onslicer/handoff/System_mac.mm)
endif ()
