file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(source "${SCRATCH}/wires.nmf")
set(base "${SCRATCH}/wires.nms")
set(exported "${SCRATCH}/wires.back.nmf")
set(rebuilt "${SCRATCH}/wires.again.nms")
set(ordinary [=[
script "Saved wires" on none {
    in Start;
    out Done;
    pin Direct: int;
    pout RootResult: int = 71;
    pout Fan: int = 39;
    local Bus: int = 9;
    local "Root local": int = 10;
    graph "First stage" {
        in Start;
        out Done;
        pin Value: int;
        pin Default: int = 19;
        pout Measured: int = 48;
        local "Private state": int = 0;
        local "Inner result": int = 1;
        link Start -> Done;
        link Measured -> "Inner result";
    }
    graph "Second stage" {
        in Start;
        out Done;
        pin Input: int;
        pout Output: int = 33;
        local Earlier: int = 1;
        local Later: int = 2;
        link Start -> Done;
        link Output -> Later;
        link Output -> Earlier;
    }
    link Start -> "First stage".in[0];
    link "First stage".out[0] -> "Second stage".in[0];
    link "Second stage".out[0] -> Done;
    link Bus -> Direct;
    link Fan -> "First stage".local[1];
    link Fan -> "First stage".pin[0];
    link "First stage".pout[0] -> "Root local";
    link "First stage".pout[0] -> RootResult;
    link "First stage".pout[0] -> "Second stage".pin[0];
}
]=])
file(WRITE "${source}" "${ordinary}")
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile "${base}" -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${ordinary}\n")
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Expected direct endpoints and the original destination order. Got\n${actual}")
endif()
run_cli(0 "" check "${exported}" "${base}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The data links changed on a roundtrip")
endif()
run_cli(0 "" decompile "${rebuilt}" -o "${SCRATCH}/wires.again.nmf")
file(READ "${SCRATCH}/wires.again.nmf" reexported)
if(NOT reexported STREQUAL actual)
    message(FATAL_ERROR "The data links changed when exported again after reload")
endif()

function(refuse_change name from to)
    string(REPLACE "${from}" "${to}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    set(source "${SCRATCH}/wires-${name}.nmf")
    file(WRITE "${source}" "${changed}")
    run_cli(2 "E_FLOW_PRECONDITION" check "${source}" "${base}")
    run_cli(2 "E_FLOW_PRECONDITION" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL base_sha)
        message(FATAL_ERROR "A rejected assertion overwrote the output")
    endif()
endfunction()
refuse_change(source "link Bus -> Direct;" "link Fan -> Direct;")
refuse_change(hidden-local "link Fan -> \"First stage\".local[1];" "link Fan -> \"First stage\".local[0];")
refuse_change(endpoint "link \"First stage\".pout[0] -> \"Second stage\".pin[0];"
                       "link \"First stage\".pout[0] -> \"Second stage\".pin[1];")
refuse_change(order "link Output -> Later;\n        link Output -> Earlier;"
                    "link Output -> Earlier;\n        link Output -> Later;")
refuse_change(missing "    link \"First stage\".pout[0] -> RootResult;\n" "")

# Shared pins use their own stored mode and remain on the exact raw path.
file(WRITE "${SCRATCH}/shared.nmf" [=[
script SharedPins on none {
    pin Source: int;
    pin Target: int;
    link Source -> Target;
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/shared.nmf" -o "${SCRATCH}/shared.nms")
run_cli(0 "" decompile "${SCRATCH}/shared.nms" -o "${SCRATCH}/shared.back.nmf")
file(READ "${SCRATCH}/shared.back.nmf" raw)
if(NOT raw MATCHES "raw self" OR NOT raw MATCHES "\"is_shared\": 1")
    message(FATAL_ERROR "Expected the shared input's raw storage mode")
endif()
run_cli(0 "" compile "${SCRATCH}/shared.back.nmf" "${SCRATCH}/shared.nms"
    -o "${SCRATCH}/shared.again.nms")
run_cli(0 "" compare "${SCRATCH}/shared.nms" "${SCRATCH}/shared.again.nms")
