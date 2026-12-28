# cmake -DSOURCE=<folder of the repository> -P one_icon.cmake
include("${SOURCE}/onslicer/shell/one_icon.cmake")

function (expect count rc)
    onslicer_icon_lines(_found "${rc}")
    if (NOT _found EQUAL count)
        message(SEND_ERROR "expected ${count} ICON lines, found ${_found} in:\n${rc}")
    endif ()
endfunction ()

set(one "1 VERSIONINFO\n{\n VALUE \"FileDescription\", \"An ICON ; of\"\n}\n2 ICON \"a/b.ico\"\n1 24 \"a.manifest\"\n")
expect(1 "${one}")
expect(2 "${one}MAINICON ICON \"c.ico\"\n")
expect(2 "1 icon DISCARDABLE \"c.ico\"\r\n${one}")
expect(2 "${one}\t3\tICON\t\"c.ico\"\n")
expect(2 "${one}3 14 \"c.bin\"\n")
expect(1 "${one}// 3 ICON \"c.ico\"\n")
expect(0 "1 24 \"a.manifest\"\n")

# The real one
file(READ "${SOURCE}/src/platform/msw/BambuStudio.rc.in" rc)
expect(1 "${rc}")
file(READ "${SOURCE}/onslicer/shell/identity.cmake" identity)
if (NOT identity MATCHES "onslicer_icon_lines\\(_icons ")
    message(SEND_ERROR "onslicer/shell/identity.cmake does not count the ICON lines")
endif ()
