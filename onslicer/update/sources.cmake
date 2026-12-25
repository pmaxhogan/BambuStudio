# GUI-free sources of the updater. onslicer/process comes with it.
set(ONSLICER_SWAP_SOURCES
    ${CMAKE_SOURCE_DIR}/onslicer/process/Process.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/process/Process.hpp
    ${CMAKE_SOURCE_DIR}/onslicer/update/Swap.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/update/Swap.hpp
)
set(ONSLICER_UPDATE_SOURCES
    ${CMAKE_SOURCE_DIR}/onslicer/update/BuildNumber.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/update/Download.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/update/Install.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/update/Manifest.cpp
    ${CMAKE_SOURCE_DIR}/onslicer/update/Update.hpp
)
