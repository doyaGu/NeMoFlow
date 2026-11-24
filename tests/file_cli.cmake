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
if(raw MATCHES "^// NeMoFlow schema 1" OR
   NOT raw MATCHES "script script_1" OR NOT raw MATCHES "base_sha256")
    message(FATAL_ERROR "Expected a Level 0 export of the merge example")
endif()
run_cli(check "${exported}" "${graph}")
run_cli(compare "${graph}" "${graph}")

# The checker and native lowering must assign the same boundary slots to a
# host prototype's named ports and numeric indices, even when both are used.
set(sibling_source [=[
script S on none {
    in Start; in Stop; in Go; in Extra; out Done;
    lifecycle(start: Start, stop: Stop);
    node relay: Nop;
    graph back { in Take; out Then; link Take -> Then; }
    link Go -> relay.in[0]; link back.out[0] -> Done;
    on ready(EVENT) { emit back.in[0]; emit back.in[SINK]; }
}
]=])
foreach(form single any all)
    if(form STREQUAL single)
        set(event "relay.out[PORT]")
    else()
        set(event "${form}(relay.out[PORT], Extra)")
    endif()
    string(REPLACE "EVENT" "${event}" template "${sibling_source}")
    string(REPLACE "PORT" "0" indexed "${template}")
    string(REPLACE "SINK" "0" indexed "${indexed}")
    string(REPLACE "PORT" "\"Out 0\"" named "${template}")
    string(REPLACE "SINK" "\"Take\"" named "${named}")
    foreach(style indexed named)
        file(WRITE "${SCRATCH}/${style}.nmf" "${${style}}")
        run_cli(compile --new "${SCRATCH}/${style}.nmf" -o "${SCRATCH}/${style}.nms")
        file(SHA256 "${SCRATCH}/${style}.nms" ${style}_sha)
    endforeach()
    if(NOT indexed_sha STREQUAL named_sha)
        message(FATAL_ERROR "Named and indexed ${form} events produced different graphs")
    endif()
endforeach()

# A with body changes values, not the declaration order or kind of slots.
set(slot_source [=[
block Template(n: int) {
    pin Count: int = n; local First: int = 2; setting Mask: int = 3; local Last: int = 4;
}
script S on none {
    local Feed: int = 12;
    node x: Template(n: 1) BODY
    LINKS
}
]=])
string(REPLACE "BODY" "with { pin[0]: int = 8; local[1] = 9; setting Mask = 7; }" with_slots "${slot_source}")
string(REPLACE "BODY" "{ pin Count: int = 8; local First: int = 2; setting Mask: int = 7; local Last: int = 9; }" exact_slots "${slot_source}")
foreach(mode with_slots exact_slots)
    string(REPLACE "LINKS" "" input "${${mode}}")
    file(WRITE "${SCRATCH}/${mode}.nmf" "${input}")
    run_cli(compile --new "${SCRATCH}/${mode}.nmf" -o "${SCRATCH}/${mode}.nms")
    file(SHA256 "${SCRATCH}/${mode}.nms" ${mode}_sha)
endforeach()
if(NOT with_slots_sha STREQUAL exact_slots_sha)
    message(FATAL_ERROR "Slot overrides and the equivalent exact body produced different graphs")
endif()
string(REPLACE "LINKS" "link Feed -> x.pin[\"Count\"];" conflict "${with_slots}")
file(WRITE "${SCRATCH}/with-conflict.nmf" "${conflict}")
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" compile --new
    "${SCRATCH}/with-conflict.nmf" -o "${SCRATCH}/conflict.nms"
    RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 2 OR NOT error MATCHES "cannot have an explicit data source")
    message(FATAL_ERROR "Expected override/connection conflict: ${result} ${error}")
endif()
string(REPLACE "pin[0]: int = 8; " "" linked_default "${conflict}")
file(WRITE "${SCRATCH}/linked-default.nmf" "${linked_default}")
run_cli(compile --new "${SCRATCH}/linked-default.nmf" -o "${SCRATCH}/linked-default.nms")

set(header "script S on none { node c: ")
set(host_body "with { pin Step = 3; pout[0]: Integer = 16; } }")
set(host_exact [=[
Counter {
    in In; in "Loop In"; out Out; out "Loop Out";
    pin Count: int = 10; pin "Start Index": int = 1; pin Step: int = 3; pout Value: int = 16;
} }
]=])
file(WRITE "${SCRATCH}/host-with.nmf" "${header}Counter ${host_body}")
file(WRITE "${SCRATCH}/extern-with.nmf" "import Logics as L;\n${header}L.Counter ${host_body}")
file(WRITE "${SCRATCH}/host-exact.nmf" "${header}${host_exact}")
foreach(mode host-with extern-with host-exact)
    run_cli(compile --new "${SCRATCH}/${mode}.nmf" -o "${SCRATCH}/${mode}.nms")
    file(SHA256 "${SCRATCH}/${mode}.nms" ${mode}_sha)
endforeach()
if(NOT host-with_sha STREQUAL host-exact_sha OR NOT extern-with_sha STREQUAL host-exact_sha)
    message(FATAL_ERROR "Catalog and extern overrides must match the exact native body")
endif()

set(unsupported "${SCRATCH}/unsupported.nmf")
file(WRITE "${unsupported}" [=[
script WallWitness on none {
    in Start; in Stop; out Done;
    lifecycle(start: Start, stop: Stop);
    on boot(lifecycle.start) { after timer(250ms); }
    timer timer: wall { emit Done; }
}
]=])
file(SHA256 "${graph}" before)
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" --data-dir "${DATA_DIR}" compile --new "${unsupported}" -o "${graph}"
    RESULT_VARIABLE result ERROR_VARIABLE error)
file(SHA256 "${graph}" after)
if(NOT result EQUAL 2 OR NOT error MATCHES "behavior\\.native-wall\\.v1" OR NOT before STREQUAL after)
    message(FATAL_ERROR "Expected wall-clock preflight to fail without writing: ${result} ${error}")
endif()
