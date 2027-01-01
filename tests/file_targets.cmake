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

set(body [=[
script "Saved targets" {
    in Start;
    out Done;
    pin SharedActor: CK3dEntity;
    pin DefaultFlag: bool = true;
    local DirectActor: CK3dEntity = none;
    target "Root receiver": CKBeObject from SharedActor;
    graph Direct with (target[0]: DirectActor) {
        in Start;
        out Done;
        target "Child receiver": CK3dEntity;
        Start -> Done;
    }
    graph Unbound {
        in Start;
        out Done;
        target "Spare receiver": CKBeObject;
        Start -> Done;
    }
    Start -> Direct.in[0];
    Direct.out[0] -> Unbound.in[0];
    Unbound.out[0] -> Done;
}
]=])
# Create the graph targets in source as well as via the independent edit fixture.
file(WRITE "${SCRATCH}/authored.nmf" "${body}")
run_cli(0 "" compile --new "${SCRATCH}/authored.nmf" -o "${SCRATCH}/authored.nms")
run_cli(0 "" decompile "${SCRATCH}/authored.nms" -o "${SCRATCH}/authored-back.nmf")
file(READ "${SCRATCH}/authored-back.nmf" authored)
foreach(fragment IN ITEMS "target \"Root receiver\"" "target \"Child receiver\""
                          "target \"Spare receiver\"" "link DirectActor -> Direct.target[0]"
                          "link SharedActor -> \"Root receiver\"")
    string(FIND "${authored}" "${fragment}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing ${fragment} from authored graph targets\n${authored}")
    endif()
endforeach()
run_cli(0 "" compile "${SCRATCH}/authored-back.nmf" "${SCRATCH}/authored.nms" -o "${SCRATCH}/authored-again.nms")
run_cli(0 "" compare "${SCRATCH}/authored.nms" "${SCRATCH}/authored-again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
    "${SCRATCH}/authored.nms" "${SCRATCH}/authored-again.nms" COMMAND_ERROR_IS_FATAL ANY)
foreach(invalid IN ITEMS "target A: int;" "target A: CKBeObject; target B: CKBeObject;")
    file(WRITE "${SCRATCH}/bad-target.nmf" "script S { ${invalid} }")
    run_cli(2 "target" compile --new "${SCRATCH}/bad-target.nmf" -o "${SCRATCH}/invalid.nms")
endforeach()

# Physical CK compatibility is symmetric, but assigning a base reference
# to a more specific target is unsafe, even for an unfed shared input.
foreach(source IN ITEMS "local actor:CKBeObject=none" "pin actor:CKBeObject")
    file(WRITE "${SCRATCH}/narrow.nmf"
         "script S { in A; out B; A->B; ${source}; target t:CK3dEntity from actor; }")
    run_cli(2 "target requires a source" compile --new "${SCRATCH}/narrow.nmf" -o "${SCRATCH}/invalid.nms")
endforeach()
foreach(pair IN ITEMS "local a:bool=true, pin b:int from a" "pin a:time=1ms, pin b:float from a"
                      "pout a:int writes b, local b:bool")
    string(REPLACE "," ";" declarations "${pair}")
    file(WRITE "${SCRATCH}/units.nmf" "script S {in A;out B;A->B; ${declarations};}")
    run_cli(2 "same type" compile --new "${SCRATCH}/units.nmf" -o "${SCRATCH}/invalid.nms")
endforeach()

file(WRITE "${SCRATCH}/native.nmf" [=[
script S {
    node create: "Object Create" with {
        pin Class: classid = "Wave Sound";
        pout Object: CKObject as sound;
    }
    node load: "Sound Load" with { target Target: CKWaveSound from sound; }
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/native.nmf" -o "${SCRATCH}/native.nms")
file(WRITE "${SCRATCH}/unsafe.nmf" [=[
script S {
    local objectRef: CKObject = none;
    node load: "Sound Load" with { target Target: CKWaveSound from objectRef; }
}
]=])
run_cli(2 "target requires a source" compile --new "${SCRATCH}/unsafe.nmf" -o "${SCRATCH}/invalid.nms")

# A native publication may appear after the consumer. A graph writer
# cannot borrow the native edge's compatibility, in either source order.
set(consumer [=[
    local obj: CKObject = none;
    node sink: "Sound Load" with { target Target: CKWaveSound from obj; }
]=])
set(producer [=[
    node src: "Object Create" with {
        pin Class: classid = "Wave Sound";
        pout Object: CKObject writes obj;
    }
]=])
file(WRITE "${SCRATCH}/publish.nmf" "script S { ${consumer} ${producer} }")
run_cli(0 "" compile --new "${SCRATCH}/publish.nmf" -o "${SCRATCH}/publish.nms")
set(other "pout extra: CKObject writes obj;")
foreach(writers IN ITEMS "${producer} ${other}" "${other} ${producer}")
    file(WRITE "${SCRATCH}/mixed.nmf" "script S { ${consumer} ${writers} }")
    run_cli(2 "target requires a source" compile --new "${SCRATCH}/mixed.nmf" -o "${SCRATCH}/invalid.nms")
endforeach()

# The fixture attaches graph targets to the saved root and subgraphs.
string(REGEX REPLACE "[ \t]+target [^\n]+\n|[ \t]+link (SharedActor|DirectActor) [^\n]+\n" "" seed "${body}")
string(REPLACE " with (target[0]: DirectActor)" "" seed "${seed}")
file(WRITE "${SCRATCH}/seed.nmf" "${seed}")
run_cli(0 "" compile --new "${SCRATCH}/seed.nmf" -o "${SCRATCH}/seed.nms")

function(refuse_change name from to)
    string(REPLACE "${from}" "${to}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion did not change")
    endif()
    set(source "${SCRATCH}/changed-${name}.nmf")
    file(WRITE "${source}" "${changed}")
    set(diagnostic "E_FLOW_PRECONDITION")
    if(ARGC GREATER 3)
        set(diagnostic "${ARGV3}")
    endif()
    run_cli(2 "${diagnostic}" check "${source}" "${base}")
    run_cli(2 "${diagnostic}" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL sha)
        message(FATAL_ERROR "Changing the ${name} assertion overwrote the result")
    endif()
endfunction()

foreach(mode IN ITEMS plain disabled duplicate)
    set(base "${SCRATCH}/${mode}.nms")
    set(exported "${SCRATCH}/${mode}.back.nmf")
    set(rebuilt "${SCRATCH}/${mode}.again.nms")
    set(reexported "${SCRATCH}/${mode}.again.nmf")
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${SCRATCH}/seed.nms" "${base}" "${mode}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not create the ${mode} target fixture: ${result}")
    endif()
    run_cli(0 "" decompile --inline-raw "${base}" -o "${exported}")
    file(READ "${exported}" actual)
set(physical [=[
script "Saved targets" {
    in Start;
    out Done;
    pin SharedActor: CK3dEntity;
    pin DefaultFlag: bool = true;
    local DirectActor: CK3dEntity = none;
    target "Root receiver": CKBeObject;
    graph Direct {
        in Start;
        out Done;
        target "Child receiver": CK3dEntity;
        link Start -> Done;
    }
    graph Unbound {
        in Start;
        out Done;
        target "Spare receiver": CKBeObject;
        link Start -> Done;
    }
    link Start -> Direct.in[0];
    link Direct.out[0] -> Unbound.in[0];
    link Unbound.out[0] -> Done;
    link SharedActor -> "Root receiver";
    link DirectActor -> Direct.target[0];
}
]=])
    file(SHA256 "${base}" sha)
    if(mode STREQUAL plain)
        set(expected "@[file_id: 1, base_sha256: \"${sha}\"]\n${physical}\n")
        without_editor_rectangles(topology "${actual}")
        if(NOT topology STREQUAL expected)
            message(FATAL_ERROR "Expected ordinary target declarations and saved links. Got\n${actual}")
        endif()
    elseif(mode STREQUAL disabled)
        string(REPLACE "    pin " "    @[disabled: true] pin " expected "${physical}")
        string(REPLACE "    target " "    @[disabled: true] target " expected "${expected}")
        without_editor_rectangles(topology "${actual}")
        if(NOT topology STREQUAL "@[file_id: 1, base_sha256: \"${sha}\"]\n${expected}\n")
            message(FATAL_ERROR "Expected the disabled bits and both source bindings in the readable target export:\n${actual}")
        endif()
    elseif(NOT actual MATCHES "@\\[file_id: ([1-9][0-9]*), raw_name: \"Done\"\\] target target_([1-9][0-9]*): CKBeObject;"
            OR actual MATCHES "raw self")
        message(FATAL_ERROR "Expected an ordinary target with a reversible name assertion")
    endif()
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "The ${mode} target graph changed on a roundtrip")
    endif()
    run_cli(0 "" decompile --inline-raw "${rebuilt}" -o "${reexported}")
    file(READ "${reexported}" again)
    if(NOT again STREQUAL actual)
        message(FATAL_ERROR "The ${mode} target declarations changed after reload")
    endif()
    if(mode STREQUAL plain)
        refuse_change(name "target \"Spare receiver\":" "target Changed:")
        refuse_change(type "\"Root receiver\": CKBeObject" "\"Root receiver\": CK3dEntity")
        refuse_change(shared "link SharedActor -> \"Root receiver\";" "link DirectActor -> \"Root receiver\";")
        refuse_change(direct "link DirectActor -> Direct.target[0];" "link SharedActor -> Direct.target[0];")
        refuse_change(binding "Direct.target[0]" "Direct.target[1]")
        refuse_change(unbound "    link DirectActor -> Direct.target[0];\n"
            "    link DirectActor -> Direct.target[0];\n    link SharedActor -> Unbound.target[0];\n")
    elseif(mode STREQUAL disabled)
        refuse_change(disabled_target "@[disabled: true] target \"Root receiver\"" "target \"Root receiver\""
            "E_FLOW_PRECONDITION: mismatch at .*\\.disabled")
        refuse_change(disabled_default "@[disabled: true] pin DefaultFlag" "pin DefaultFlag"
            "E_FLOW_PRECONDITION: mismatch at .*\\.disabled")
    endif()
endforeach()

# Standalone scripts can instantiate targetable native nodes through the
# catalog, or declare the same contract in an exact node body.
set(native_body [=[
import _3DTransfo as Transform;
script "Standalone targets" {
    in Start;
    out Done;
    pin SharedActor: CK3dEntity;
    local DirectActor: CK3dObject = none;
    node shared: Transform."Set Position"(target[0]: SharedActor);
    node direct: "Set Position"(target[0]: DirectActor) {
        in In;
        out Out;
        pin Position: vec3;
        pin Referential: CK3dEntity;
        pin Hierarchy: bool = true;
        target Receiver: CK3dEntity;
    }
    node unbound: Transform."Set Position";
    Start -> shared.in[0];
    shared.out[0] -> direct.in[0];
    direct.out[0] -> unbound.in[0];
    unbound.out[0] -> Done;
}
]=])
set(source "${SCRATCH}/native-targets.nmf")
set(base "${SCRATCH}/native-targets.nms")
set(exported "${SCRATCH}/native-targets.back.nmf")
set(rebuilt "${SCRATCH}/native-targets.again.nms")
file(WRITE "${source}" "${native_body}")
run_cli(0 "" compile --new "${source}" -o "${base}")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" check-native RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Compiled native targets did not match their declarations after reload")
endif()
run_cli(0 "" decompile "${base}" -o "${exported}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")

file(SHA256 "${base}" sha)
string(REPLACE "DirectActor: CK3dObject = none" "DirectActor: int = 0" bad "${native_body}")
file(WRITE "${SCRATCH}/native-bad-target.nmf" "${bad}")
run_cli(2 "of a type derived from it" compile --new
    "${SCRATCH}/native-bad-target.nmf" -o "${base}")
file(SHA256 "${base}" after)
if(NOT after STREQUAL sha)
    message(FATAL_ERROR "The rejected target connection overwrote the output")
endif()

# The target consumes an object through an exposed child input. The sibling
# target consumes a direct local of the same compatible type.
set(exposed_target [=[
script ExposedTarget {
    in Start; out Done;
    local Actor: CK3dObject = none;
    local Backup: CK3dObject = none;
    local Enable: bool = false;
    graph Port with (pin[1]: Enable) {
        pin Receiver: CK3dObject;
        pin Enabled: bool;
    }
    node Move: "Set Position"(target[0]: PublicActor) with { pin Position = vec3(2, 3, 4); }
    node MoveBackup: "Set Position"(target[0]: Backup) with { pin Position = vec3(-5, 1, 0); }
    expose Port.pin[0] as pin PublicActor from Actor;
    Start -> Move.in[0];
    Move.out[0] -> MoveBackup.in[0];
    MoveBackup.out[0] -> Done;
}
]=])
foreach(mode IN ITEMS exposed retained disabled-native disabled-retained)
    set(base "${SCRATCH}/${mode}.nms")
    set(exported "${SCRATCH}/${mode}.back.nmf")
    set(rebuilt "${SCRATCH}/${mode}.again.nms")
    if(mode MATCHES "^disabled-")
        set(seed exposed)
        if(mode STREQUAL disabled-retained)
            set(seed retained)
        endif()
        execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${SCRATCH}/${seed}.nms" "${base}" disabled-native
            RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Could not save a disabled native target")
        endif()
    else()
        set(body "${exposed_target}")
        if(mode STREQUAL retained)
            string(REPLACE "pin Receiver: CK3dObject;"
                "pin Receiver: CK3dObject; local \"$flow.retained\": int = 0;" body "${body}")
        endif()
        file(WRITE "${SCRATCH}/${mode}.nmf" "${body}")
        run_cli(0 "" compile --new "${SCRATCH}/${mode}.nmf" -o "${base}")
    endif()

    run_cli(0 "" decompile --inline-raw "${base}" -o "${exported}")
    file(READ "${exported}" actual)
    set(exposure "expose Port.pin[0] as pin Receiver;")
    set(binding "link Receiver -> Move.target[0];")
    set(pin_binding "link Enable -> Port.pin[1];")
    if(mode MATCHES "^disabled-")
        set(exposure "@[disabled: true] ${exposure}")
        set(binding "@[disabled: true] ${binding}")
        if(mode STREQUAL disabled-retained)
            set(pin_binding "@[disabled: true] ${pin_binding}")
        endif()
        if(NOT actual MATCHES "\"disabled\": 1")
            message(FATAL_ERROR "The disabled native target needs its exact raw binding")
        endif()
    endif()
    foreach(assertion IN ITEMS "${exposure}" "link Actor -> Receiver;" "${binding}" "${pin_binding}"
                               "link Backup -> MoveBackup.target[0];"
                               "link Move.out[0] -> MoveBackup.in[0];" "raw behavior Move = {")
        string(FIND "${actual}" "${assertion}" position)
        if(position LESS 0)
            message(FATAL_ERROR "Expected '${assertion}' for the ${mode} target fixture")
        endif()
    endforeach()
    if(mode MATCHES "retained$" AND NOT actual MATCHES "graph Port [{]\n        raw self")
        message(FATAL_ERROR "Expected an exposed parameter in the retained body")
    endif()
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    file(SHA256 "${base}" sha)
    file(SHA256 "${rebuilt}" after)
    if(NOT sha STREQUAL after)
        message(FATAL_ERROR "The ${mode} target graph changed on a roundtrip")
    endif()
    if(mode MATCHES "^disabled-")
        refuse_change("${mode}-target" "${binding}" "link Receiver -> Move.target[0];"
            "E_FLOW_PRECONDITION: mismatch at .*\\.disabled")
        refuse_change("${mode}-exposure" "${exposure}" "expose Port.pin[0] as pin Receiver;"
            "E_FLOW_PRECONDITION: mismatch at .*\\.disabled")
        if(mode STREQUAL disabled-retained)
            refuse_change(disabled_retained_pin "${pin_binding}" "link Enable -> Port.pin[1];"
                "E_FLOW_PRECONDITION: mismatch at .*\\.disabled")
        endif()
    elseif(mode STREQUAL exposed)
        refuse_change(exposed_target_mode "link Receiver -> Move.target[0];" "link Backup -> Move.target[0];")
        refuse_change(enabled_target "link Receiver -> Move.target[0];" "@[disabled: true] link Receiver -> Move.target[0];")
    endif()
    if(mode STREQUAL exposed OR mode STREQUAL disabled-retained)
        set(detached "${SCRATCH}/${mode}.detached.nmf")
        set(lift_option)
        if(mode STREQUAL disabled-retained)
            set(lift_option --lift)
        endif()
        run_cli(0 "" decompile ${lift_option} "${base}" -o "${detached}")
        run_cli(0 "" compile "${detached}" "${base}" -o "${rebuilt}")
        file(SHA256 "${rebuilt}" after)
        if(NOT sha STREQUAL after)
            message(FATAL_ERROR "The target graph with a raw sidecar changed on a roundtrip")
        endif()
    endif()
endforeach()

# Empty native labels are addressed by ordinal, including after serialization.
file(WRITE "${SCRATCH}/empty-labels.nmf" [=[
script Labels {
    in Start; out Done;
    node Relay: Nop { in ""; out ""; }
    Start -> Relay.in[0]; Relay.out[0] -> Done;
}
]=])
set(labels "${SCRATCH}/empty-labels")
run_cli(0 "" compile --new "${labels}.nmf" -o "${labels}.nms")
run_cli(0 "" decompile "${labels}.nms" --inline-raw -o "${labels}.back.nmf")
run_cli(0 "" compile "${labels}.back.nmf" "${labels}.nms" -o "${labels}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${labels}.nms" "${labels}.again.nms"
                COMMAND_ERROR_IS_FATAL ANY)

# Concurrent waits that share a delivery or have explicit order need only
# stock blocks. Different unordered keys must preserve arrival order.
set(messages "${CMAKE_CURRENT_LIST_DIR}/messages")
set(catalog --data-dir "${DATA_DIR}" --library "${CMAKE_CURRENT_LIST_DIR}/../library")
# Target preflight is distinct from the source range and host dequeue budgets.
foreach(duration IN ITEMS 262144ms 262145ms 0.000000001ms -1ms)
    file(WRITE "${SCRATCH}/duration.nmf"
        "script S {in Start; in Stop; lifecycle(start:Start,stop:Stop); out Done;"
        "on lifecycle.start as init {after t(${duration});} timer t:time{emit Done;} }")
    if(duration STREQUAL "262144ms")
        run_cli(0 "" ${catalog} compile --dry-run --new "${SCRATCH}/duration.nmf")
    else()
        run_cli(2 "E_FLOW_CAPABILITY.*lattice" ${catalog} compile --dry-run --new "${SCRATCH}/duration.nmf")
    endif()
endforeach()
# A range keeps one body whatever its trip count, so nesting costs dequeues
# and not graph size. The bound multiplies the trips of nested ranges.
foreach(depth IN ITEMS 1 3)
    set(ranges "emit Done;")
    foreach(level RANGE 1 ${depth})
        set(ranges "for i${level} in 0..64{${ranges}}")
    endforeach()
    file(WRITE "${SCRATCH}/ranges.nmf"
        "script S {in Start;in Stop;out Done;lifecycle(start:Start,stop:Stop);"
        "on lifecycle.start as init{${ranges}}}")
    if(depth EQUAL 1)
        run_cli(0 "" ${catalog} compile --dry-run --new "${SCRATCH}/ranges.nmf")
    else()
        run_cli(2 "E_FLOW_BUDGET: native graph S needs a saved allowance of at least [0-9]+ dequeues"
                ${catalog} compile --dry-run --new "${SCRATCH}/ranges.nmf")
    endif()
endforeach()

set(inbox ${catalog} --target nmo-ext --profile libnmo-message-v1)
foreach(case IN ITEMS ordered-waits shared-waits)
    run_cli(0 "" ${catalog} compile --new "${messages}/${case}.nmf" -o "${SCRATCH}/${case}.nms")
endforeach()
set(arrival "${SCRATCH}/arrival")
run_cli(2 "E_FLOW_CAPABILITY.*libnmo-message-v1" ${catalog} compile --dry-run --new "${messages}/arrival.nmf")
run_cli(2 "E_FLOW_CAPABILITY.*libnmo-message-v1" ${catalog} --target nmo-ext --profile libnmo-wire-v1
        compile --dry-run --new "${messages}/arrival.nmf")
run_cli(0 "" ${inbox} compile --new "${messages}/arrival.nmf" -o "${arrival}.nms")
foreach(mode IN ITEMS plain lift)
    set(options)
    if(mode STREQUAL "lift")
        set(options --lift)
    endif()
    run_cli(0 "" ${inbox} decompile "${arrival}.nms" ${options} -o "${arrival}.${mode}.nmf")
    run_cli(0 "" ${inbox} check "${arrival}.${mode}.nmf" "${arrival}.nms")
    run_cli(0 "" ${inbox} compile "${arrival}.${mode}.nmf" "${arrival}.nms" -o "${arrival}.${mode}.nms")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${arrival}.nms" "${arrival}.${mode}.nms"
                    COMMAND_ERROR_IS_FATAL ANY)
endforeach()
