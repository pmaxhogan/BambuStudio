# The log says "<seconds> s: <name>" for every test. Some of them run only on GitHub, and there somebody looks for their names.
list(APPEND CATCH_EXTRA_ARGS --durations yes)

# The updater without a GUI: manifest, download from a server in the test, unpacking, and the exchange of the app folder.
include(${CMAKE_SOURCE_DIR}/onslicer/update/sources.cmake)
add_executable(onslicer_update_tests main.cpp test_manifest.cpp test_download.cpp test_install.cpp test_swap.cpp ${ONSLICER_UPDATE_SOURCES} ${ONSLICER_SWAP_SOURCES})
target_link_libraries(onslicer_update_tests test_common boost_libs libcurl OpenSSL::SSL OpenSSL::Crypto)
target_include_directories(onslicer_update_tests PRIVATE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
# Swaps are tried with the real helper program and a small program in the place of the app.
add_executable(onslicer_update_test_app test_app.cpp ${ONSLICER_SWAP_SOURCES})
target_include_directories(onslicer_update_test_app PRIVATE ${CMAKE_SOURCE_DIR})
set_target_properties(onslicer_update_test_app PROPERTIES MACOSX_BUNDLE OFF)
add_dependencies(onslicer_update_tests onslicer_updater onslicer_update_test_app)
target_compile_definitions(onslicer_update_tests PRIVATE
    ONSLICER_HELPER="$<TARGET_FILE:onslicer_updater>"
    ONSLICER_TEST_APP="$<TARGET_FILE:onslicer_update_test_app>"
    ONSLICER_TEST_HELPER_VERSION="${SLIC3R_VERSION}"
    ONSLICER_TEST_HELPER_BUILD=${ONSLICER_BUILD_NUMBER})
set_property(TARGET onslicer_update_tests onslicer_update_test_app PROPERTY FOLDER "tests")
add_test(NAME onslicer_update_tests COMMAND onslicer_update_tests ${CATCH_EXTRA_ARGS})
