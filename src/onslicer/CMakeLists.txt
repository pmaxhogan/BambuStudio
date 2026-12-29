# Headless tools for Bambu Studio project files. Links libslic3r only, no GUI.
# Out of the default build; build the target onslicer-cli explicitly.
add_library(onslicer_project STATIC EXCLUDE_FROM_ALL
    Centers.cpp
    Centers.hpp
    Create.cpp
    Create.hpp
    CutLinks.cpp
    CutLinks.hpp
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
    MeshLooks.cpp
    MeshLooks.hpp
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
    SameName.cpp
    SameName.hpp
    Save.cpp
    Save.hpp
    Splits.cpp
    Splits.hpp
    Strip.cpp
    Strip.hpp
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
    # Every new part gets a random id.
    target_link_libraries(onslicer_project PUBLIC bcrypt)
endif ()

# What libslic3r needs from the GUI layer, for programs without a GUI: the real code where that is possible, and functions
# that stop the program with a message for the network. With this library a program links completely, so the linker finds
# every symbol that is missing, on each system. Not for programs that link libslic3r_gui, which has the same symbols.
add_library(onslicer_gui_symbols STATIC EXCLUDE_FROM_ALL
    gui_symbols/Http.cpp
    gui_symbols/nanosvg.cpp
    ../slic3r/Utils/BBLUtil.cpp
    )
target_link_libraries(onslicer_gui_symbols PUBLIC libslic3r OpenSSL::Crypto)
if (MSVC)
    # OpenSSL needs it. Other programs get it from libcurl.
    target_link_libraries(onslicer_gui_symbols PUBLIC crypt32)
endif ()

add_executable(onslicer-cli EXCLUDE_FROM_ALL main.cpp)
target_link_libraries(onslicer-cli PRIVATE onslicer_project onslicer_gui_symbols OpenSSL::Crypto)
if (MSVC)
    target_sources(onslicer-cli PRIVATE onslicer-cli.manifest) # CMake puts it into the program
endif ()
if (APPLE)
    target_link_libraries(onslicer-cli PRIVATE "-liconv -framework IOKit" "-framework CoreFoundation" -lc++)
    target_link_options(onslicer-cli PRIVATE "LINKER:-dead_strip") # a sixth of the size
    # But then the linker says nothing about a missing symbol that only unused code needs, and the one of Windows does.
    # The same program without that option finds it here too. The tests build it.
    add_executable(onslicer_link_check EXCLUDE_FROM_ALL main.cpp)
    get_target_property(_onslicer_cli_libraries onslicer-cli LINK_LIBRARIES)
    target_link_libraries(onslicer_link_check PRIVATE ${_onslicer_cli_libraries})
    set_target_properties(onslicer-cli onslicer_link_check PROPERTIES MACOSX_BUNDLE OFF)
endif ()
