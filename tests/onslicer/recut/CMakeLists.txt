# Re-apply recorded cuts to changed source meshes. Headless, links libslic3r only.
add_executable(onslicer_recut_tests
    ../../libslic3r/cut_mesh_catch_main.cpp
    recut_utils.hpp
    own_folder.cpp
    time_limit.cpp
    test_unchanged.cpp
    test_untrusted.cpp
    test_changed.cpp
    test_identity.cpp
    test_connectors.cpp
    test_refresh.cpp
    equal_parts.hpp
    test_equal_parts.cpp
    test_copies.cpp
    test_by_shape.cpp
    test_origins.cpp
    test_links.cpp
    test_mixed_up.cpp
    test_moved.cpp
    test_sliced.cpp
    test_bodies.cpp
    test_split.cpp
    test_uncut.cpp
    test_work_limit.cpp
    test_finer.cpp
    test_corpus.cpp
    test_pairs.cpp
    test_paint_limits.cpp
    failing_memory.hpp
    test_memory.cpp
    test_record_full.cpp
    )
target_include_directories(onslicer_recut_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(onslicer_recut_tests PRIVATE test_common libslic3r)
set_property(TARGET onslicer_recut_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_recut_tests COMMAND onslicer_recut_tests ${CATCH_EXTRA_ARGS})

# Apart from the tests above, because it links the project file reader and writer.
add_executable(onslicer_recut_3mf_tests
    ../../libslic3r/cut_mesh_catch_main.cpp
    recut_utils.hpp
    own_folder.cpp
    time_limit.cpp
    test_3mf.cpp
    test_reload.cpp
    test_same_file.cpp
    link_cases.hpp
    test_link_cases.cpp
    )
target_include_directories(onslicer_recut_3mf_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(onslicer_recut_3mf_tests PRIVATE test_common libslic3r)
set_property(TARGET onslicer_recut_3mf_tests PROPERTY FOLDER "tests")
add_test(NAME onslicer_recut_3mf_tests COMMAND onslicer_recut_3mf_tests ${CATCH_EXTRA_ARGS})
