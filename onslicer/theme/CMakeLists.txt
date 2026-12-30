# The rule that gives the app the fork's main color, as a library for the tests and as a tool for the build.
add_library(onslicer_theme STATIC Check.cpp Check.hpp Names.cpp Names.hpp Ours.hpp Recolor.cpp Recolor.hpp)
target_include_directories(onslicer_theme PUBLIC ${CMAKE_SOURCE_DIR})
add_executable(onslicer_recolor recolor_main.cpp)
target_link_libraries(onslicer_recolor PRIVATE onslicer_theme)
