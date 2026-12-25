# Headless tools for Bambu Studio project files. Links libslic3r only, no GUI.
# Out of the default build; build the target onslicer-cli explicitly.
add_library(onslicer_project STATIC EXCLUDE_FROM_ALL
    Centers.cpp
    Centers.hpp
    Create.cpp
    Create.hpp
    CutRefresh.cpp
    CutRefresh.hpp
    Files.cpp
    Files.hpp
    Geometry.cpp
    Geometry.hpp
    Inspect.cpp
    Inspect.hpp
    LinkData.cpp
    LinkData.hpp
    NewObjects.cpp
    NewObjects.hpp
    OpenProjects.cpp
    OpenProjects.hpp
    Paint.cpp
    Paint.hpp
    Plates.cpp
    Plates.hpp
    Policy.cpp
    Policy.hpp
    Project.cpp
    Project.hpp
    Splits.cpp
    Splits.hpp
    Update.cpp
    Update.hpp
    Verify.cpp
    Verify.hpp
    Xml.cpp
    Xml.hpp
    Zip.cpp
    Zip.hpp
    )
target_include_directories(onslicer_project PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(onslicer_project PUBLIC libslic3r)
if (MSVC)
    # Every new part gets a random id. The linker does not complain when this is missing, see /FORCE:UNRESOLVED below.
    target_link_libraries(onslicer_project PUBLIC bcrypt)
endif ()

add_executable(onslicer-cli EXCLUDE_FROM_ALL main.cpp)
target_link_libraries(onslicer-cli PRIVATE onslicer_project)
# libslic3r names a few symbols of the GUI layer that no code here reaches. The same as in tests/CMakeLists.txt.
target_link_libraries(onslicer-cli PRIVATE libcurl OpenSSL::SSL OpenSSL::Crypto)
if (MSVC)
    target_link_options(onslicer-cli PRIVATE /FORCE:UNRESOLVED)
elseif (APPLE)
    target_link_options(onslicer-cli PRIVATE "LINKER:-dead_strip")
    target_link_libraries(onslicer-cli PRIVATE "-liconv -framework IOKit" "-framework CoreFoundation" -lc++)
endif ()
