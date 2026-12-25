# Fork-owned sources of libslic3r. Included by ../CMakeLists.txt before add_library().
list(APPEND lisbslic3r_sources
    onslicer/MeshFingerprint.cpp
    onslicer/MeshFingerprint.hpp
    onslicer/Recut.hpp
    onslicer/RecutDetail.hpp
    onslicer/RecutGeometry.cpp
    onslicer/RecutInfer.cpp
    onslicer/RecutJournal.cpp
    onslicer/RecutLinks.cpp
    onslicer/RecutLinks.hpp
    onslicer/RecutRecord.cpp
    onslicer/RecutRefresh.cpp
    onslicer/RecutReload.cpp
    onslicer/RecutReload.hpp
    onslicer/RecutSignals.cpp
    onslicer/RecutSource.cpp
    onslicer/RecutStore.cpp
    onslicer/RecutStore.hpp
    onslicer/RecutText.cpp
    onslicer/SharedPresets.cpp
    onslicer/SharedPresets.hpp
)
