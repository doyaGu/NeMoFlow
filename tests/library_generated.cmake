# The libraries in the repository are what the generator makes of the
# original's export: the same files, each the same text.
file(REMOVE_RECURSE "${SCRATCH}")
file(MAKE_DIRECTORY "${SCRATCH}")
execute_process(COMMAND "${CLI}" library generate --from "${EXPORT}" -o "${SCRATCH}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "nemoflow library generate failed: ${result}\n${output}${error}")
endif()
file(GLOB generated RELATIVE "${SCRATCH}" "${SCRATCH}/*.nmf")
file(GLOB kept RELATIVE "${LIBRARY}" "${LIBRARY}/*.nmf")
list(SORT generated)
list(SORT kept)
if(NOT generated STREQUAL kept)
    message(FATAL_ERROR "The libraries differ from the generator's: ${kept} against ${generated}")
endif()
foreach(name IN LISTS generated)
    file(SHA256 "${SCRATCH}/${name}" made)
    file(SHA256 "${LIBRARY}/${name}" there)
    if(NOT made STREQUAL there)
        message(FATAL_ERROR "${name} is not what the generator makes; regenerate it with "
                            "nemoflow library generate --from ${EXPORT} -o ${LIBRARY}")
    endif()
endforeach()
