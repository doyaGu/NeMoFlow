file(MAKE_DIRECTORY "${SCRATCH}")
set(source "${SCRATCH}/compare.nmf")
set(graph "${SCRATCH}/compare.nms")
set(exported "${SCRATCH}/exported.nmf")
file(WRITE "${source}" [=[
complete script Compare on none {
    in Start: pulse; in Stop: pulse; in Run: pulse;
    out Equal: pulse; out Different: pulse;
    reg left: int = 16777216;
    reg right: int = 16777217;
    reg result: bool = false;
    reg fail_next: bool = false;
    lifecycle { start: Start; stop: Stop; }
    on run(Run) {
        if (fail_next) {
            result = left == 1 / 0;
            emit Equal;
        } else {
            let previous = left;
            result = previous != right;
            if (previous == right) { fail_next = true; emit Equal; }
            else { emit Different; }
            left = right;
        }
    }
}
]=])

function(run_cli)
    execute_process(COMMAND "${CLI}" --data-dir "${DATA_DIR}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "nemoflow ${ARGN} failed: ${result}\n${output}${error}")
    endif()
    set(cli_output "${output}" PARENT_SCOPE)
endfunction()

run_cli(-f json compile --new "${source}" -o "${graph}")
if(NOT cli_output MATCHES "\"behavior\\.native-int-equality\\.v1\":\"verified\"")
    message(FATAL_ERROR "Expected the native integer equality capability in the compile report")
endif()
run_cli(decompile "${graph}" -o "${exported}")
file(READ "${exported}" raw)
if(NOT raw MATCHES "4c42aace[- ]1da45635")
    message(FATAL_ERROR "Expected a saved Switch On Parameter for integer equality")
endif()
run_cli(check "${exported}" "${graph}")

set(reduced "${SCRATCH}/without-switch")
file(MAKE_DIRECTORY "${reduced}")
file(GLOB catalogs "${DATA_DIR}/virtools_*.json")
file(COPY ${catalogs} DESTINATION "${reduced}")
set(blocks "${reduced}/virtools_building_blocks.json")
file(READ "${blocks}" original)
string(REPLACE "\"Switch On Parameter\"" "\"Unavailable Switch\"" modified "${original}")
if(original STREQUAL modified)
    message(FATAL_ERROR "Could not remove Switch On Parameter from the test catalog")
endif()
file(WRITE "${blocks}" "${modified}")

file(SHA256 "${graph}" before)
execute_process(COMMAND "${CLI}" --data-dir "${reduced}" compile --new "${source}" -o "${graph}"
    RESULT_VARIABLE result ERROR_VARIABLE error OUTPUT_QUIET)
file(SHA256 "${graph}" after)
if(NOT result EQUAL 2 OR NOT error MATCHES "behavior\\.native-int-equality\\.v1"
   OR NOT before STREQUAL after)
    message(FATAL_ERROR "Expected preflight to reject missing integer switch without a write: ${result} ${error}")
endif()
