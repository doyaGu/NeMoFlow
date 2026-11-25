file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(ordinary [=[
script "Saved slots" on none {
    in Start;
    out Done;
    pin "Threshold level": int = -2147483648;
    pin Flag: bool;
    pout Result: float = -0.0;
    pout Text: str = "café";
    local Ticks: time = 1.25ms;
    local Place: vec3 = vec3(-0.0, 1.25, 2.5);
    graph "Inner data" {
        in Start;
        out Done;
        local Leading: int = 12;
        pin Flag: bool = true;
        pout Result: int = 2147483647;
        local Empty: str = "";
        link Start -> Done;
    }
    link Start -> "Inner data".in[0];
    link "Inner data".out[0] -> Done;
}
]=])

function(roundtrip name body)
    set(source "${SCRATCH}/${name}.nmf")
    set(base "${SCRATCH}/${name}.nms")
    set(exported "${SCRATCH}/${name}.back.nmf")
    set(rebuilt "${SCRATCH}/${name}.again.nms")
    file(WRITE "${source}" "${body}")
    run_cli(0 "" compile --new "${source}" -o "${base}")
    run_cli(0 "" decompile "${base}" -o "${exported}")
    file(READ "${exported}" actual)
    file(SHA256 "${base}" base_sha)
    set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${body}\n")
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "Expected the saved names, slot order, types and values. Got\n${actual}")
    endif()
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "The graph changed on a roundtrip")
    endif()
    run_cli(0 "" decompile "${rebuilt}" -o "${SCRATCH}/${name}.again.nmf")
    file(READ "${SCRATCH}/${name}.again.nmf" reexported)
    if(NOT reexported STREQUAL actual)
        message(FATAL_ERROR "Slot declarations changed when exported again after reload")
    endif()
endfunction()

roundtrip(slots "${ordinary}")
roundtrip(data-only [=[
script Values on none {
    pin Initial: int;
    pout Result: bool = false;
    local MessageText: str = "ready";
}
]=])

file(READ "${SCRATCH}/slots.back.nmf" actual)
file(SHA256 "${SCRATCH}/slots.nms" original)
function(refuse_change name from to)
    string(REPLACE "${from}" "${to}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    set(source "${SCRATCH}/slots-${name}.nmf")
    set(rebuilt "${SCRATCH}/slots.again.nms")
    file(WRITE "${source}" "${changed}")
    run_cli(2 "E_FLOW_PRECONDITION" check "${source}" "${SCRATCH}/slots.nms")
    run_cli(2 "E_FLOW_PRECONDITION" compile "${source}" "${SCRATCH}/slots.nms" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL original)
        message(FATAL_ERROR "A rejected assertion overwrote the output")
    endif()
endfunction()
refuse_change(name "local Leading:" "local Renamed:")
refuse_change(type "local Leading: int" "local Leading: float")
refuse_change(pin-default "int = -2147483648" "int = -2147483647")
refuse_change(pin-source "pin Flag: bool;" "pin Flag: bool = false;")
refuse_change(value "local Empty: str = \"\";" "local Empty: str = \"Changed\";")
refuse_change(zero-sign "float = -0.0" "float = 0.0")
refuse_change(order
    "        local Leading: int = 12;\n        pin Flag: bool = true;"
    "        pin Flag: bool = true;\n        local Leading: int = 12;")

# A nonfinite float cannot be asserted by an ordinary numeric literal.
file(WRITE "${SCRATCH}/nonfinite.nmf" [=[
script Nonfinite on none {
    local Saved: float = bytes"0100c07f";
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/nonfinite.nmf" -o "${SCRATCH}/nonfinite.nms")
run_cli(0 "" decompile "${SCRATCH}/nonfinite.nms" -o "${SCRATCH}/nonfinite.back.nmf")
file(READ "${SCRATCH}/nonfinite.back.nmf" exact)
if(NOT exact MATCHES "raw self" OR NOT exact MATCHES "bytes\"0100c07f\"")
    message(FATAL_ERROR "Expected exact raw preservation of the nonfinite buffer")
endif()
run_cli(0 "" compile "${SCRATCH}/nonfinite.back.nmf" "${SCRATCH}/nonfinite.nms"
    -o "${SCRATCH}/nonfinite.again.nms")
run_cli(0 "" compare "${SCRATCH}/nonfinite.nms" "${SCRATCH}/nonfinite.again.nms")
