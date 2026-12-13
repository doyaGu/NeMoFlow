# The runtime must execute the exported code, with no raw sidecar or anchors.
# Keep these checks separate from the byte-exact managed replay fixture.
file(MAKE_DIRECTORY "${SCRATCH}/run")
set(list "${SCRATCH}/lifted.list")
file(WRITE "${list}" "")
function(run expected diagnostic)
    execute_process(COMMAND "${CLI}" --data-dir "${DATA_DIR}" --library "${CMAKE_CURRENT_LIST_DIR}/../library"
                    --target nmo-ext --profile libnmo-message-v1 ${ARGN}
                    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "${ARGN} returned ${result}\n${output}${error}")
    endif()
endfunction()

function(decompile_inline graph source)
    run(0 "" decompile "${graph}" --lift --inline-raw -o "${source}")
    execute_process(COMMAND "${SEMANTICS}" analyze "${source}"
                    RESULT_VARIABLE status ERROR_VARIABLE error)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "Core analysis failed on ${source} without the base file\n${error}")
    endif()
endfunction()

function(queue_script name script scenario)
    set(path "${SCRATCH}/${name}")
    file(WRITE "${path}.nmf" "${script}")
    configure_file("${scenario}" "${path}.scn" COPYONLY)
    file(APPEND "${list}" "${path}.scn\t${scenario}\n")
endfunction()

function(reject_edit source graph before after)
    file(READ "${source}" original)
    string(REPLACE "${before}" "${after}" edited "${original}")
    if(edited STREQUAL original)
        message(FATAL_ERROR "Missing assertion in ${source}: ${before}")
    endif()
    file(WRITE "${SCRATCH}/edited.nmf" "${edited}")
    run(2 "E_FLOW_PRECONDITION" check "${SCRATCH}/edited.nmf" "${graph}")
endfunction()
