file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(source "${SCRATCH}/edges.nmf")
set(seed "${SCRATCH}/edges.seed.nms")
set(base "${SCRATCH}/edges.nms")
set(exported "${SCRATCH}/edges.back.nmf")
set(rebuilt "${SCRATCH}/edges.again.nms")
file(WRITE "${source}" [=[
script Edges on none {
    in Start;
    in Tick;
    out Done;
    out Spent;
    out Spare;
    link Start -> Done;
    link Start -> Spent;
    link Tick -> Done;
    link Tick -> Spent;
    link Start -> Spare;
}
]=])
run_cli(0 "" compile --new "${source}" -o "${seed}")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${seed}" "${base}"
    RESULT_VARIABLE result OUTPUT_VARIABLE edge_ids OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not prepare parallel and delayed edges: ${result}")
endif()
list(GET edge_ids 0 parallel_first)
list(GET edge_ids 1 parallel_second)
list(GET edge_ids 2 initial)
list(GET edge_ids 3 current)
function(link_line out id from to current_delay initial_delay)
    set(${out} "    @[file_id: ${id}] link edge_${id} = ${from} -> ${to} { current_delay: ${current_delay}, initial_delay: ${initial_delay} };" PARENT_SCOPE)
endfunction()
link_line(first "${parallel_first}" Start Done 0 0)
link_line(second "${parallel_second}" Start Done 0 0)
link_line(initial_only "${initial}" Tick Done 0 7)
link_line(current_only "${current}" Tick Spent 2 0)

run_cli(0 "" decompile "${base}" -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n")
string(APPEND expected "script Edges on none {\n"
    "    in Start;\n    in Tick;\n    out Done;\n    out Spent;\n    out Spare;\n"
    "${first}\n${second}\n${initial_only}\n${current_only}\n    link Start -> Spare;\n}\n\n")
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Expected named links in saved order with both delays. Got\n${actual}")
endif()

run_cli(0 "" check "${exported}" "${base}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The saved graph changed on a roundtrip")
endif()
run_cli(0 "" decompile "${rebuilt}" -o "${SCRATCH}/edges.again.nmf")
file(READ "${SCRATCH}/edges.again.nmf" reexported)
if(NOT reexported STREQUAL actual)
    message(FATAL_ERROR "Named links changed when exported again after reload")
endif()

function(refuse_change name diagnostic old new)
    string(REPLACE "${old}" "${new}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    set(source "${SCRATCH}/edges-${name}.nmf")
    file(WRITE "${source}" "${changed}")
    run_cli(2 "${diagnostic}" check "${source}" "${base}")
    run_cli(2 "${diagnostic}" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL base_sha)
        message(FATAL_ERROR "A rejected assertion overwrote the output")
    endif()
endfunction()
refuse_change(file-id E_FLOW_PRECONDITION "@[file_id: ${parallel_first}] link" "@[file_id: ${parallel_second}] link")
refuse_change(order E_FLOW_PRECONDITION "${first}\n${second}" "${second}\n${first}")
refuse_change(current E_FLOW_PRECONDITION "current_delay: 2" "current_delay: 1")
refuse_change(initial E_FLOW_PRECONDITION "initial_delay: 7" "initial_delay: 6")
refuse_change(ambiguous E_FLOW_PRECONDITION "${first}" "    link Start -> Done;")
refuse_change(missing-delay E_FLOW_SYNTAX ", initial_delay: 7" "")
refuse_change(invalid-delay E_FLOW_SYNTAX "current_delay: 2" "current_delay: 32768")
refuse_change(invalid-id E_FLOW_SYNTAX "@[file_id: ${parallel_first}] link" "@[file_id: 0] link")
