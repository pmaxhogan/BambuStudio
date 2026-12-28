# The Windows program shows the icon with the lowest number, and the check of a package (onslicer/ci/pictures.py) cannot read
# every form of a second one. So the resource script has to have one ICON line, the one that identity.cmake changes.
function (onslicer_icon_lines out rc)
    string(REPLACE ";" " " _text "\n${rc}")
    string(REGEX REPLACE "//[^\n]*" "" _text "${_text}")
    # "2 ICON ...", or the number of that kind of resource
    string(REGEX MATCHALL "\n[ \t]*[^ \t\r\n]+[ \t]+([Ii][Cc][Oo][Nn]|14)[ \t]" _lines "${_text}")
    list(LENGTH _lines _count)
    set(${out} ${_count} PARENT_SCOPE)
endfunction ()
