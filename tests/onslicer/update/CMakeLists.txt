# The updater without a GUI: manifest, download from a server in the test, unpacking, and the exchange of the app folder.
include(${CMAKE_SOURCE_DIR}/onslicer/update/sources.cmake)
add_executable(onslicer_update_tests main.cpp test_manifest.cpp test_download.cpp test_swap.cpp ${ONSLICER_UPDATE_SOURCES} ${ONSLICER_SWAP_SOURCES})
target_link_libraries(onslicer_update_tests test_common boost_libs libcurl OpenSSL::SSL OpenSSL::Crypto)
target_include_directories(onslicer_update_tests PRIVATE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
# Swaps are tried with the real helper program.
add_dependencies(onslicer_update_tests onslicer_updater)
target_compile_definitions(onslicer_update_tests PRIVATE ONSLICER_HELPER="$<TARGET_FILE:onslicer_updater>")
set_property(TARGET onslicer_update_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_update_tests COMMAND onslicer_update_tests ${CATCH_EXTRA_ARGS})
