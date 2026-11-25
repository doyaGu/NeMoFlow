file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(source "${SCRATCH}/nested.nmf")
set(base "${SCRATCH}/nested.nms")
set(exported "${SCRATCH}/nested.back.nmf")
set(rebuilt "${SCRATCH}/nested.again.nms")
set(ordinary [=[
script "Nested relay" on none {
    in Start;
    out Done;
    graph "Outer hub" {
        in Start;
        out Done;
        graph "Inner relay" {
            in Start;
            out Done;
            node relay: Nop;
            link Start -> relay.in[0];
            link relay.out[0] -> Done;
        }
        graph Spare {
            in Start;
            out Done;
            link Start -> Done;
        }
        graph Idle {
        }
        link Start -> "Inner relay".in[0];
        link "Inner relay".out[0] -> Spare.in[0];
        link Spare.out[0] -> Done;
    }
    link Start -> "Outer hub".in[0];
    link "Outer hub".out[0] -> Done;
}
]=])
file(WRITE "${source}" "${ordinary}")
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile "${base}" -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${ordinary}\n")
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Expected the original graph hierarchy and control edges. Got\n${actual}")
endif()

run_cli(0 "" check "${exported}" "${base}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The nested pulse graph changed on a roundtrip")
endif()
run_cli(0 "" decompile "${rebuilt}" -o "${SCRATCH}/nested.again.nmf")
file(READ "${SCRATCH}/nested.again.nmf" reexported)
if(NOT reexported STREQUAL actual)
    message(FATAL_ERROR "The hierarchy changed when exported again after reload")
endif()

function(refuse_change name old new)
    string(REPLACE "${old}" "${new}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    set(source "${SCRATCH}/nested-${name}.nmf")
    file(WRITE "${source}" "${changed}")
    set(diagnostic "E_FLOW_PRECONDITION.*records\\[2\\]\\.item\\.records")
    run_cli(2 "${diagnostic}" check "${source}" "${base}")
    run_cli(2 "${diagnostic}" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL base_sha)
        message(FATAL_ERROR "A rejected assertion overwrote the output")
    endif()
endfunction()
refuse_change(graph-name "graph \"Inner relay\"" "graph \"Renamed relay\"")
refuse_change(port-name "            out Done;\n            node relay" "            out Other;\n            node relay")
refuse_change(cross-scope "link Start -> relay.in[0];" "link Start -> Spare.in[0];")
refuse_change(edge-order "            link Start -> relay.in[0];\n            link relay.out[0] -> Done;"
    "            link relay.out[0] -> Done;\n            link Start -> relay.in[0];")

# Keep the child's direct data connection in its own graph.
string(REPLACE "graph \"Inner relay\" {"
    "graph \"Inner relay\" {\n            local remembered: bool = false;\n            pin Stored: bool;\n            link remembered -> Stored;"
    with_data "${ordinary}")
file(WRITE "${SCRATCH}/data.nmf" "${with_data}")
run_cli(0 "" compile --new "${SCRATCH}/data.nmf" -o "${SCRATCH}/data.nms")
run_cli(0 "" decompile "${SCRATCH}/data.nms" -o "${SCRATCH}/data.back.nmf")
file(READ "${SCRATCH}/data.back.nmf" exported_data)
if(NOT exported_data MATCHES "            link remembered -> Stored;" OR exported_data MATCHES "raw self")
    message(FATAL_ERROR "Expected a scoped link for the graph with a nested data connection")
endif()
run_cli(0 "" compile "${SCRATCH}/data.back.nmf" "${SCRATCH}/data.nms" -o "${SCRATCH}/data.again.nms")
run_cli(0 "" compare "${SCRATCH}/data.nms" "${SCRATCH}/data.again.nms")
