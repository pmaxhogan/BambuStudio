# Re-apply recorded cuts to changed source meshes. Headless, links libslic3r only.
add_executable(onslicer_recut_tests
    ../../libslic3r/cut_mesh_catch_main.cpp
    recut_utils.hpp
    test_unchanged.cpp
    test_changed.cpp
    test_identity.cpp
    test_connectors.cpp
    test_refresh.cpp
    test_links.cpp
    test_moved.cpp
    test_corpus.cpp
    test_pairs.cpp
    )
target_include_directories(onslicer_recut_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(onslicer_recut_tests PRIVATE test_common libslic3r)
set_property(TARGET onslicer_recut_tests PROPERTY FOLDER "tests")
if (MSVC)
    target_link_options(onslicer_recut_tests PRIVATE /FORCE:UNRESOLVED)
endif()
add_test(NAME onslicer_recut_tests COMMAND onslicer_recut_tests ${CATCH_EXTRA_ARGS})

# Apart from the tests above, because it links the project file reader and writer.
add_executable(onslicer_recut_3mf_tests
    ../../libslic3r/cut_mesh_catch_main.cpp
    recut_utils.hpp
    test_3mf.cpp
    test_reload.cpp
    )
target_include_directories(onslicer_recut_3mf_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(onslicer_recut_3mf_tests PRIVATE test_common libslic3r)
set_property(TARGET onslicer_recut_3mf_tests PROPERTY FOLDER "tests")
if (MSVC)
    target_link_options(onslicer_recut_3mf_tests PRIVATE /FORCE:UNRESOLVED)
endif()
add_test(NAME onslicer_recut_3mf_tests COMMAND onslicer_recut_3mf_tests ${CATCH_EXTRA_ARGS})
