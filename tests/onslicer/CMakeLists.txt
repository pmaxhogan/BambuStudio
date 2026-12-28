# What upstream's test_common needs for the fork, done from here so that ../CMakeLists.txt has one line of the fork only.
if (MSVC)
    # The id of a new part comes from the Windows random generator. Without the library, /FORCE:UNRESOLVED links it to
    # address 0 and every test that makes a part crashes.
    target_link_libraries(test_common INTERFACE bcrypt)
elseif (APPLE)
    # ld only reports undefined symbols that live code references, so stripping unreachable code is enough here; a symbol
    # that a test really needs still fails the link.
    target_link_options(test_common INTERFACE "LINKER:-dead_strip")
endif ()
include(${PROJECT_SOURCE_DIR}/onslicer/cmake/test-symbols.cmake)
# Plain programs on the Mac. An app bundle would register itself with the system when a test starts it.
set(CMAKE_MACOSX_BUNDLE OFF)

add_subdirectory(project)
add_subdirectory(recut)
add_subdirectory(shell)
add_subdirectory(handoff)
add_subdirectory(update)
add_subdirectory(model)
add_subdirectory(theme)
