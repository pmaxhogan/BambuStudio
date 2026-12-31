# The part of the fork shell that needs neither wxWidgets nor libslic3r. Linked into the GUI library and into
# tests/onslicer/shell.
add_library(onslicer_shell STATIC
    Bridge.cpp
    Bridge.hpp
    ChildProcess.cpp
    ChildProcess.hpp
    ClientChoice.hpp
    EngineHost.cpp
    EngineHost.hpp
    FileTypes.cpp
    FileTypes.hpp
    FreePlace.cpp
    FreePlace.hpp
    LinkFile.cpp
    LinkFile.hpp
    LocalHttp.cpp
    LocalHttp.hpp
    NativeDialog.cpp
    NativeDialog.hpp
    PlainLog.cpp
    PlainLog.hpp
    SettingsFolder.cpp
    SettingsFolder.hpp
    TestScript.cpp
    TestScript.hpp
    Trouble.cpp
    Trouble.hpp
    UpdateNotice.cpp
    UpdateNotice.hpp
    UserAgent.cpp
    UserAgent.hpp
    WhileOpen.cpp
    WhileOpen.hpp
    WholeFile.hpp
)
target_include_directories(onslicer_shell PUBLIC ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(onslicer_shell PUBLIC boost_libs PRIVATE OpenSSL::Crypto)

# Stands in for the Onshape engine: in the tests, and in a development build that has no engine yet.
add_executable(onslicer_stub_engine EXCLUDE_FROM_ALL stub/stub_engine.cpp)
target_link_libraries(onslicer_stub_engine PRIVATE boost_libs onslicer_shell)
set_target_properties(onslicer_stub_engine PROPERTIES MACOSX_BUNDLE OFF)
if (WIN32)
    target_link_libraries(onslicer_shell PUBLIC ws2_32 mswsock crypt32) # crypt32: for OpenSSL
    target_link_libraries(onslicer_stub_engine PRIVATE ws2_32 mswsock)
endif ()
