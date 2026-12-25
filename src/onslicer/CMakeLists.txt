# Headless tools for Bambu Studio project files. Links libslic3r only, no GUI.
# Out of the default build; build the target onslicer-cli explicitly.
add_library(onslicer_project STATIC EXCLUDE_FROM_ALL
    Project.cpp
    Project.hpp
    Xml.cpp
    Xml.hpp
    Zip.cpp
    Zip.hpp
    )
target_include_directories(onslicer_project PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(onslicer_project PUBLIC libslic3r)
