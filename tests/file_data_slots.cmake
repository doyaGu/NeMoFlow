file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})
include("${CMAKE_CURRENT_LIST_DIR}/editor_rectangles.cmake")

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(ordinary [=[
script "Saved slots" {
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
        Start -> Done;
    }
    Start -> "Inner data".in[0];
    "Inner data".out[0] -> Done;
}
]=])

function(roundtrip name body)
    set(source "${SCRATCH}/${name}.nmf")
    set(base "${SCRATCH}/${name}.nms")
    set(exported "${SCRATCH}/${name}.back.nmf")
    set(rebuilt "${SCRATCH}/${name}.again.nms")
    if(name STREQUAL "settings")
        set(input "${body}")
        string(REPLACE "pin FromSetting: int;" "pin FromSetting: int from \"Saved mask\";" input "${input}")
        string(REPLACE "pin Input: int;" "pin Input: int from Options;" input "${input}")
        string(REPLACE "local Last:" "export inout local Last:" input "${input}")
        string(REPLACE "Value: int = 1;" "Value: int = 1 writes Inner.Last;" input "${input}")
        string(REGEX REPLACE " +link [^\n]+\n" "" input "${input}")
    else()
        set(input "${body}")
        string(REGEX REPLACE "(\n +)([^\n;]+ -> )" "\\1link \\2" body "${body}")
    endif()
    file(WRITE "${source}" "${input}")
    run_cli(0 "" compile --new "${source}" -o "${base}")
    run_cli(0 "" decompile "${base}" -o "${exported}")
    file(READ "${exported}" actual)
    file(SHA256 "${base}" base_sha)
    set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${body}\n")
    without_editor_rectangles(topology "${actual}")
    if(NOT topology STREQUAL expected)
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
script Values {
    pin Initial: int;
    pout Result: bool = false;
    local MessageText: str = "ready";
}
]=])

function(refuse_change name from to)
    string(REPLACE "${from}" "${to}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    set(source "${SCRATCH}/${fixture}-${name}.nmf")
    set(base "${SCRATCH}/${fixture}.nms")
    set(rebuilt "${SCRATCH}/${fixture}.again.nms")
    file(SHA256 "${base}" original)
    file(WRITE "${source}" "${changed}")
    run_cli(2 "E_FLOW_PRECONDITION" check "${source}" "${base}")
    run_cli(2 "E_FLOW_PRECONDITION" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL original)
        message(FATAL_ERROR "A rejected assertion overwrote the output")
    endif()
endfunction()
set(fixture slots)
file(READ "${SCRATCH}/${fixture}.back.nmf" actual)
refuse_change(name "local Leading:" "local Renamed:")
refuse_change(type "local Leading: int" "local Leading: float")
refuse_change(pin-default "int = -2147483648" "int = -2147483647")
refuse_change(pin-source "pin Flag: bool;" "pin Flag: bool = false;")
refuse_change(value "local Empty: str = \"\";" "local Empty: str = \"Changed\";")
refuse_change(zero-sign "float = -0.0" "float = 0.0")
refuse_change(order
    "        local Leading: int = 12;\n        pin Flag: bool = true;"
    "        pin Flag: bool = true;\n        local Leading: int = 12;")

# The saved local lane interleaves settings, locals and hidden pin defaults.
# .local[2] counts the holder and skips the settings in the child.
roundtrip(settings [=[
script "Saved settings" {
    pin FromSetting: int;
    setting "Saved mask": int = -7;
    pin Default: int = 19;
    pout Value: int = 1;
    local Tail: int = 12;
    setting Enabled: bool = true;
    graph Inner {
        pin Input: int;
        local First: int = 1;
        setting Options: int = 23;
        pin Default: int = 27;
        setting Saved: float = -0.0;
        local Last: int = 29;
        setting Label: str = "café";
        link Options -> Input;
    }
    link "Saved mask" -> FromSetting;
    link Value -> Inner.local[2];
}
]=])
set(fixture settings)
file(READ "${SCRATCH}/${fixture}.back.nmf" actual)
refuse_change(setting-kind "setting Options:" "local Options:")
refuse_change(setting-name "setting Label:" "setting Renamed:")
refuse_change(setting-type "setting Options: int" "setting Options: float")
refuse_change(setting-value "setting Enabled: bool = true;" "setting Enabled: bool = false;")
refuse_change(setting-zero-sign "setting Saved: float = -0.0;" "setting Saved: float = 0.0;")
refuse_change(setting-order
    "        setting Options: int = 23;\n        pin Default: int = 27;"
    "        pin Default: int = 27;\n        setting Options: int = 23;")

# A nonfinite float cannot be asserted by an ordinary numeric literal.
file(WRITE "${SCRATCH}/nonfinite.nmf" [=[
script Nonfinite {
    local Saved: float = bytes"0100c07f";
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/nonfinite.nmf" -o "${SCRATCH}/nonfinite.nms")
run_cli(0 "" decompile --inline-raw "${SCRATCH}/nonfinite.nms" -o "${SCRATCH}/nonfinite.back.nmf")
file(READ "${SCRATCH}/nonfinite.back.nmf" exact)
if(NOT exact MATCHES "raw self" OR NOT exact MATCHES "bytes\"0100c07f\"")
    message(FATAL_ERROR "Expected exact raw preservation of the nonfinite buffer")
endif()
run_cli(0 "" compile "${SCRATCH}/nonfinite.back.nmf" "${SCRATCH}/nonfinite.nms"
    -o "${SCRATCH}/nonfinite.again.nms")
run_cli(0 "" compare "${SCRATCH}/nonfinite.nms" "${SCRATCH}/nonfinite.again.nms")
