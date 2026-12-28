# Fork shell: identity, settings folder, Onshape tab. The GUI-free part is the library onslicer/shell, which
# onslicer/shell/identity.cmake links to libslic3r_gui.
list(APPEND SLIC3R_GUI_SOURCES
    GUI/onslicer/ClientName.cpp
    GUI/onslicer/ClientName.hpp
    GUI/onslicer/OnshapePanel.cpp
    GUI/onslicer/OnshapePanel.hpp
    GUI/onslicer/OwnTraces.cpp
    GUI/onslicer/OwnTraces.hpp
    GUI/onslicer/PartActions.cpp
    GUI/onslicer/PartActions.hpp
    GUI/onslicer/PickerIsOpen.hpp
    GUI/onslicer/Shell.cpp
    GUI/onslicer/Shell.hpp
    GUI/onslicer/TemplateFile.cpp
    GUI/onslicer/TemplateFile.hpp
    GUI/onslicer/TestPicker.hpp
    GUI/onslicer/WebCheckDialog.cpp
    GUI/onslicer/WebCheckDialog.hpp
    GUI/onslicer/WebCookies.hpp
    GUI/onslicer/WebUserAgent.hpp
)
if (APPLE)
    list(APPEND SLIC3R_GUI_SOURCES GUI/onslicer/TestPicker.mm GUI/onslicer/WebCookies.mm)
else ()
    list(APPEND SLIC3R_GUI_SOURCES GUI/onslicer/WebCookies.cpp)
endif ()
