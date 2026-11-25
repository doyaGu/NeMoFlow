file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

function(check_roundtrip base exported rebuilt reexported)
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${base} changed on a roundtrip")
    endif()
    run_cli(0 "" decompile "${rebuilt}" -o "${reexported}")
    file(READ "${exported}" before)
    file(READ "${reexported}" after)
    if(NOT after STREQUAL before)
        message(FATAL_ERROR "${exported} changed when exported again after reload")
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
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/wires.again.nmf")

function(refuse_change name from to)
    string(REPLACE "${from}" "${to}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    get_filename_component(stem "${base}" NAME_WE)
    set(source "${SCRATCH}/${stem}-${name}.nmf")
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

# The shared chain keeps each immediate input source, including across graphs.
set(base "${SCRATCH}/shared.nms")
set(rebuilt "${SCRATCH}/shared.again.nms")
set(exported "${SCRATCH}/shared.back.nmf")
set(shared [=[
script SharedPins on none {
    pin Source: int = 7;
    pin Tap: int;
    pin FromChild: int;
    pout Feed: int = 17;
    graph First {
        pin Input: int;
        pin Alias: int;
        pin External: int;
        pin Forward: int;
        link Input -> Alias;
        link External -> Forward;
    }
    graph Second {
        pin Input: int;
    }
    link Source -> Tap;
    link First.pin[1] -> FromChild;
    link Tap -> First.pin[0];
    link Feed -> First.pin[2];
    link First.pin[1] -> Second.pin[0];
}
]=])
file(WRITE "${SCRATCH}/shared.nmf" "${shared}")
run_cli(0 "" compile --new "${SCRATCH}/shared.nmf" -o "${base}")
run_cli(0 "" decompile "${base}" -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${shared}\n")
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Expected ordinary links with the immediate shared sources")
endif()
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/shared.again.nmf")
refuse_change(mode "link Source -> Tap;" "link Feed -> Tap;")
refuse_change(source "link Tap -> First.pin[0];" "link Source -> First.pin[0];")
refuse_change(missing "    link First.pin[1] -> Second.pin[0];\n" "")
