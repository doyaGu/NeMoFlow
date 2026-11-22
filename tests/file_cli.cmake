file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})
set(graph "${SCRATCH}/merge.nms")
set(exported "${SCRATCH}/exported.nmf")

function(run_cli)
    execute_process(COMMAND "${CLI}" --library "${LIBRARY}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "nemoflow ${ARGN} failed: ${result}\n${output}${error}")
    endif()
    set(cli_output "${output}" PARENT_SCOPE)
endfunction()

run_cli(-f json compile --new "${SOURCE}" -o "${graph}")
if(NOT cli_output MATCHES "native-sync\\.any\\.v1")
    message(FATAL_ERROR "Expected native any lowering: ${cli_output}")
endif()
run_cli(decompile "${graph}" -o "${exported}")
file(READ "${exported}" raw)
if(NOT raw MATCHES "^// NeMoFlow schema 1" OR
   NOT raw MATCHES "script script_1" OR NOT raw MATCHES "base_sha256")
    message(FATAL_ERROR "Expected a Level 0 export of the merge example")
endif()
run_cli(check "${exported}" "${graph}")
run_cli(compare "${graph}" "${graph}")

set(unsupported "${SCRATCH}/unsupported.nmf")
file(WRITE "${unsupported}" [=[
script WallWitness on none {
    in Start; in Stop; out Done;
    lifecycle(start: Start, stop: Stop);
    on boot(lifecycle.start) { after timer(wall(250ms)) { emit Done; } }
}
]=])
file(SHA256 "${graph}" before)
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" --data-dir "${DATA_DIR}" compile --new "${unsupported}" -o "${graph}"
    RESULT_VARIABLE result ERROR_VARIABLE error)
file(SHA256 "${graph}" after)
if(NOT result EQUAL 2 OR NOT error MATCHES "behavior\\.native-wall\\.v1" OR NOT before STREQUAL after)
    message(FATAL_ERROR "Expected wall-clock preflight to fail without writing: ${result} ${error}")
endif()
