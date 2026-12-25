# Makes a project with the program itself and reads it again: cmake -DCLI=<program> -DSAMPLE=<folder> -DOUTPUT=<new project> -P ...
# New parts get random ids, which needs a library of the system that a link with /FORCE:UNRESOLVED does not miss.
file(REMOVE "${OUTPUT}")
execute_process(COMMAND "${CLI}" create "${OUTPUT}" --template "${SAMPLE}/sample.3mf" --mesh "${SAMPLE}/bracket.stl*2"
    RESULT_VARIABLE code OUTPUT_VARIABLE text ERROR_VARIABLE errors)
if (NOT code STREQUAL "0")
    message(FATAL_ERROR "create ended with ${code}\n${text}\n${errors}")
endif ()
execute_process(COMMAND "${CLI}" inspect "${OUTPUT}" RESULT_VARIABLE code OUTPUT_VARIABLE text ERROR_VARIABLE errors)
if (NOT code STREQUAL "0")
    message(FATAL_ERROR "inspect ended with ${code}\n${text}\n${errors}")
endif ()
set(hex "[0-9a-f]")
if (NOT text MATCHES "\"guid\": *\"${hex}+-${hex}+-${hex}+-${hex}+-${hex}+\"")
    message(FATAL_ERROR "the new part has no id\n${text}")
endif ()
file(REMOVE "${OUTPUT}")
