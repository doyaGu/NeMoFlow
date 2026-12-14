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

# Disconnected nodes and bare pulse interfaces have a complete structural
# projection even without a control link. Check both export modes.
foreach(shape IN ITEMS ports node)
    set(body "    in Start;\n    out Done;\n")
    if(shape STREQUAL node)
        string(APPEND body "    node spare: Nop;\n")
    endif()
    set(stem "${SCRATCH}/idle-${shape}")
    set(text "script Idle on none {\n${body}}\n")
    file(WRITE "${stem}.nmf" "${text}")
    run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
    file(SHA256 "${stem}.nms" digest)
    foreach(mode IN ITEMS plain lift)
        set(options "")
        if(mode STREQUAL lift)
            set(options --lift)
        endif()
        set(back "${stem}.${mode}")
        run_cli(0 "" decompile ${options} "${stem}.nms" -o "${back}.nmf")
        file(READ "${back}.nmf" exported)
        without_editor_rectangles(projection "${exported}")
        if(NOT projection STREQUAL "@[file_id: 1, base_sha256: \"${digest}\"]\n${text}\n")
            message(FATAL_ERROR "Incomplete ${mode} projection for ${shape}:\n${exported}")
        endif()
        run_cli(0 "" compile "${back}.nmf" "${stem}.nms" -o "${back}.nms")
        file(SHA256 "${back}.nms" rebuilt_digest)
        if(NOT rebuilt_digest STREQUAL digest)
            message(FATAL_ERROR "Recompiled ${shape} differs after ${mode} export")
        endif()
    endforeach()
endforeach()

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
            @[priority: -2147483648] node relay: Nop;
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
without_editor_rectangles(topology "${actual}")
if(NOT topology STREQUAL expected)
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
refuse_change(port-name "            out Done;\n            @[priority:" "            out Other;\n            @[priority:")
refuse_change(priority "priority: -2147483648" "priority: 2147483647")
refuse_change(cross-scope "link Start -> relay.in[0];" "link Start -> Spare.in[0];")
refuse_change(edge-order "            link Start -> relay.in[0];\n            link relay.out[0] -> Done;"
    "            link relay.out[0] -> Done;\n            link Start -> relay.in[0];")

# A raw assertion cannot force a readable child back to an opaque body.
execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${base}" Idle
    RESULT_VARIABLE found OUTPUT_VARIABLE idle_id OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT found EQUAL 0 OR NOT idle_id MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "Could not locate the nested Idle graph")
endif()
refuse_change(raw_child "graph Idle {\n" "graph Idle {\n            raw self = {file_id: ${idle_id}};\n")
refuse_change(missing_priority "@[priority: -2147483648] " "")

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

# Catalogued native nodes write the saved priority beside their file ID.
set(native "${SCRATCH}/native-priority")
file(WRITE "${native}.nmf" [=[
script NativePriority on none {
    in Run;
    @[priority: 2147483647] node Copy: Identity;
    link Run -> Copy.in[0];
}
]=])
run_cli(0 "" compile --new "${native}.nmf" -o "${native}.nms")
run_cli(0 "" decompile "${native}.nms" --import Logics --inline-raw -o "${native}.back.nmf")
file(READ "${native}.back.nmf" native_view)
# Its default input value reads as the node's with.
if(NOT native_view MATCHES "@\\[file_id: [0-9]+, priority: 2147483647\\] ${EDITOR_RECTANGLE_PREFIX}node Copy: Logics\\.Identity with [{] @\\[file_id: [0-9]+\\] pin \"pIn 0\" = 0\\.0; [}]")
    message(FATAL_ERROR "The imported node lost its saved priority")
endif()
run_cli(0 "" compile "${native}.back.nmf" "${native}.nms" -o "${native}.again.nms")
run_cli(0 "" compare "${native}.nms" "${native}.again.nms")

file(WRITE "${SCRATCH}/inline-priority.nmf" [=[
block Inner {}
script S on none { @[priority: 1] node InnerGraph: file.Inner; }
]=])
run_cli(2 "inlined as a graph" compile --new "${SCRATCH}/inline-priority.nmf" -o "${rebuilt}")
file(WRITE "${SCRATCH}/call-priority.nmf" [=[
script S on none {
    in Run;
    @[priority: 1] node Private: Nop;
    on fire(Run) { call Private(); }
}
]=])
run_cli(2 "node is called synchronously" compile --new "${SCRATCH}/call-priority.nmf" -o "${rebuilt}")
file(SHA256 "${rebuilt}" after)
if(NOT after STREQUAL base_sha)
    message(FATAL_ERROR "An invalid priority declaration overwrote the output")
endif()

set(geometry "${SCRATCH}/geometry")
file(WRITE "${geometry}.nmf" [=[
block Body { node Inner: Nop; }
script Geometry on none {
    @[layout: {x: -12.5, y: 128.25, width: 32, height: 24, expanded_width: 256, expanded_height: 96}]
    graph Frame {
        @[priority: 7] @[layout: {x: 1.5, y: -0.0, width: 64}] node Shown: Nop;
    }
    @[layout: {x: 150, height: 27}] node Instance: file.Body;
}
]=])
run_cli(0 "" compile --new "${geometry}.nmf" -o "${geometry}.nms")
run_cli(0 "" decompile "${geometry}.nms" -o "${geometry}.back.nmf")
run_cli(0 "" compile "${geometry}.back.nmf" "${geometry}.nms" -o "${geometry}.again.nms")
run_cli(0 "" compare "${geometry}.nms" "${geometry}.again.nms")
function(expect_rectangle name expected)
    foreach(saved IN ITEMS "${geometry}.nms" "${geometry}.again.nms")
        execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${saved}" --rectangle Geometry "${name}"
            RESULT_VARIABLE result OUTPUT_VARIABLE observed OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT result EQUAL 0 OR NOT observed STREQUAL expected)
            message(FATAL_ERROR "${name} in ${saved}: expected '${expected}', observed '${observed}'")
        endif()
    endforeach()
endfunction()
expect_rectangle(Frame "-12.5;128.25;32;24;256;96")
expect_rectangle(Shown "1.5;-0;64;32;60;32")
expect_rectangle(Instance "150;136;60;27;240;120")
file(READ "${geometry}.back.nmf" saved_rectangles)
if(NOT saved_rectangles MATCHES "@\\[layout: \\{x: -12\\.5, y: 128\\.25, width: 32\\.0, height: 24\\.0, expanded_width: 256\\.0, expanded_height: 96\\.0\\}\\] graph Frame"
   OR NOT saved_rectangles MATCHES "@\\[priority: 7\\] @\\[layout: \\{x: 1\\.5, y: -0\\.0,[^}]+\\}\\] node Shown: Nop;")
    message(FATAL_ERROR "The saved editor rectangles should be visible in Level 0")
endif()
without_editor_rectangles(without_layout "${saved_rectangles}")
file(WRITE "${geometry}.without-layout.nmf" "${without_layout}")
run_cli(0 "" check "${geometry}.without-layout.nmf" "${geometry}.nms")
string(REPLACE "x: 1.5, y: -0.0" "x: 1.5, y: 0.0" forged "${saved_rectangles}")
file(WRITE "${geometry}.edited.nmf" "${forged}")
run_cli(2 "E_FLOW_PRECONDITION.*layout\\.y" check "${geometry}.edited.nmf" "${geometry}.nms")
file(SHA256 "${geometry}.again.nms" before)
run_cli(2 "E_FLOW_PRECONDITION.*layout\\.y" compile "${geometry}.edited.nmf" "${geometry}.nms" -o "${geometry}.again.nms")
file(SHA256 "${geometry}.again.nms" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "A rejected layout assertion overwrote the previous output")
endif()

execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${geometry}.nms" --duplicate-rectangle
    Geometry Shown "${geometry}.duplicate.nms" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not create the file with two rectangles for Shown")
endif()
run_cli(0 "" decompile "${geometry}.duplicate.nms" -o "${geometry}.duplicate.nmf")
file(READ "${geometry}.duplicate.nmf" ambiguous)
if(NOT ambiguous MATCHES "@\\[priority: 7\\] node Shown: Nop;"
   OR NOT ambiguous MATCHES "${EDITOR_RECTANGLE_PREFIX}graph Frame")
    message(FATAL_ERROR "Only the ambiguous rectangle should stay in the original layout payload")
endif()
run_cli(0 "" compile "${geometry}.duplicate.nmf" "${geometry}.duplicate.nms"
    -o "${geometry}.duplicate-again.nms")
run_cli(0 "" compare "${geometry}.duplicate.nms" "${geometry}.duplicate-again.nms")
file(SHA256 "${geometry}.duplicate.nms" before)
file(SHA256 "${geometry}.duplicate-again.nms" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "A duplicate editor rectangle was changed by the roundtrip")
endif()

set(geometry "${SCRATCH}/topology-layout")
file(WRITE "${geometry}.nmf" [=[
script Geometry on none {
    in Run; out Done;
    node Final: Nop;
    graph Branch {
        in Begin; out Done;
        node InnerLast: Nop;
        node InnerFirst: Nop;
        link Begin -> InnerFirst.in[0]; link InnerFirst.out[0] -> InnerLast.in[0];
        link InnerLast.out[0] -> Done;
    }
    node Side: Nop;
    @[layout: {width: 260}] node Driver: Nop;
    node Consumer: Identity;
    node Producer: Identity;
    graph Feedback {
        in Begin;
        node CycleTail: Nop;
        node CycleA: Nop;
        node CycleB: Nop;
        link Begin -> CycleA.in[0]; link CycleA.out[0] -> CycleB.in[0];
        link Later = CycleB.out[0] -> CycleA.in[0] { current_delay: 0, initial_delay: 1 };
        link CycleB.out[0] -> CycleTail.in[0];
    }
    link Run -> Driver.in[0]; link Run -> Feedback.in[0];
    link Driver.out[0] -> Branch.in[0]; link Driver.out[0] -> Side.in[0];
    link Branch.out[0] -> Final.in[0]; link Side.out[0] -> Final.in[0];
    link Final.out[0] -> Done;
    link Producer.pout[0] -> Consumer.pin[0];
}
]=])
run_cli(0 "" compile --new "${geometry}.nmf" -o "${geometry}.nms")
run_cli(0 "" compile --new "${geometry}.nmf" -o "${geometry}.repeat.nms")
run_cli(0 "" decompile "${geometry}.nms" -o "${geometry}.back.nmf")
run_cli(0 "" compile "${geometry}.back.nmf" "${geometry}.nms" -o "${geometry}.again.nms")
file(SHA256 "${geometry}.nms" original)
file(SHA256 "${geometry}.repeat.nms" repeated)
file(SHA256 "${geometry}.again.nms" replayed)
if(NOT original STREQUAL repeated OR NOT original STREQUAL replayed)
    message(FATAL_ERROR "Default topology layout was not stable through recompilation")
endif()
expect_rectangle(Driver "80;40;260;32;60;32")
expect_rectangle(Branch "372;40;60;40;240;120")
expect_rectangle(Side "372;136;60;32;60;32")
expect_rectangle(Final "532;40;60;32;60;32")
expect_rectangle(Producer "80;136;60;32;60;32")
expect_rectangle(Consumer "372;232;60;32;60;32")
expect_rectangle(InnerFirst "80;40;60;32;60;32")
expect_rectangle(InnerLast "240;40;60;32;60;32")
expect_rectangle(CycleA "80;40;60;32;60;32")
expect_rectangle(CycleB "80;136;60;32;60;32")
expect_rectangle(CycleTail "240;40;60;32;60;32")

set(saved "${SCRATCH}/behavior-state")
file(WRITE "${saved}.nmf" [=[
script Started on none {
    in Run; out Done;
    graph Child {
        in Begin; out Finish;
        node Relay: Nop;
        link Begin -> Relay.in[0]; link Relay.out[0] -> Finish;
    }
    link Run -> Child.in[0]; link Child.out[0] -> Done;
}
]=])
run_cli(0 "" compile --new "${saved}.nmf" -o "${saved}.plain.nms")
set(previous "${saved}.plain.nms")
set(runtime_Started 268435457)
set(runtime_Child 2097152)
set(runtime_Relay 0)
foreach(behavior IN ITEMS Started Child Relay)
    set(next "${saved}.${behavior}.nms")
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${previous}" --set-behavior-state
        "${behavior}" "${runtime_${behavior}}" "${next}" RESULT_VARIABLE fixture_result)
    if(NOT fixture_result EQUAL 0)
        message(FATAL_ERROR "Could not set saved attributes for ${behavior}")
    endif()
    set(previous "${next}")
endforeach()
set(saved_base "${previous}")
file(SHA256 "${saved_base}" original)
foreach(mode IN ITEMS inline detached lifted)
    set(options)
    if(mode STREQUAL inline)
        list(APPEND options --inline-raw)
    elseif(mode STREQUAL lifted)
        list(APPEND options --lift)
    endif()
    run_cli(0 "" decompile "${saved_base}" ${options} -o "${saved}.${mode}.nmf")
    run_cli(0 "" check "${saved}.${mode}.nmf" "${saved_base}")
    run_cli(0 "" compile "${saved}.${mode}.nmf" "${saved_base}" -o "${saved}.${mode}.nms")
    run_cli(0 "" compare "${saved_base}" "${saved}.${mode}.nms")
    file(SHA256 "${saved}.${mode}.nms" replayed)
    if(NOT replayed STREQUAL original)
        message(FATAL_ERROR "Saved behavior flags changed during the ${mode} roundtrip")
    endif()
endforeach()

file(READ "${saved}.inline.nmf" saved_view)
if(NOT saved_view MATCHES "script Started on none" OR NOT saved_view MATCHES "graph Child [{]" OR
   NOT saved_view MATCHES "link Run -> Child.in\\[0\\];" OR saved_view MATCHES "raw self")
    message(FATAL_ERROR "Saved execution state should allow a readable graph and pulse links")
endif()
file(READ "${saved}.detached.nmf" detached_view)
foreach(behavior IN ITEMS Started Child Relay)
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${saved}.inline.nms"
        --behavior-state "${behavior}" RESULT_VARIABLE result OUTPUT_VARIABLE properties
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not read the saved behavior attributes for ${behavior}")
    endif()
    list(GET properties 0 flags)
    list(GET properties 1 runtime)
    list(GET properties 2 priority)
    list(GET properties 3 class)
    list(GET properties 4 version)
    set(assertion_${behavior}
        "@[behavior_state: {flags: ${flags}, runtime_flags: ${runtime}, priority: ${priority}, compatible_class: ${class}, version: ${version}}]")
    foreach(view IN ITEMS saved_view detached_view)
        string(FIND "${${view}}" "${assertion_${behavior}}" found)
        if(found LESS 0 OR NOT runtime STREQUAL runtime_${behavior} OR NOT priority STREQUAL "-7")
            message(FATAL_ERROR "Missing a readable assertion for ${behavior} in ${view}")
        endif()
    endforeach()
endforeach()

string(REGEX REPLACE "@\\[behavior_state: \\{[^}]+\\}\\][ \n]*" "" implicit "${saved_view}")
file(WRITE "${saved}.implicit.nmf" "${implicit}")
run_cli(0 "" check "${saved}.implicit.nmf" "${saved_base}")
string(REPLACE "runtime_flags: 2097152" "runtime_flags: 0" wrong_child "${assertion_Child}")
string(REPLACE "${assertion_Child}" "${wrong_child}" forged "${saved_view}")
file(WRITE "${saved}.forged.nmf" "${forged}")
run_cli(2 "E_FLOW_PRECONDITION.*behavior_state\\.runtime_flags" check "${saved}.forged.nmf" "${saved_base}")
run_cli(2 "E_FLOW_PRECONDITION.*behavior_state\\.runtime_flags" compile "${saved}.forged.nmf"
    "${saved_base}" -o "${saved}.inline.nms")
file(SHA256 "${saved}.inline.nms" unchanged)
if(NOT unchanged STREQUAL original)
    message(FATAL_ERROR "Rejecting a changed state assertion must preserve the output")
endif()

string(REPLACE "priority: -7" "priority: 0" wrong_root "${assertion_Started}")
string(REPLACE "${assertion_Started}" "${wrong_root}" forged "${saved_view}")
file(WRITE "${saved}.forged-root.nmf" "${forged}")
run_cli(2 "E_FLOW_PRECONDITION.*behavior_state\\.priority" check "${saved}.forged-root.nmf" "${saved_base}")
string(REPLACE "version: 65536" "version: 65537" wrong_node "${assertion_Relay}")
string(REPLACE "${assertion_Relay}" "${wrong_node}" forged "${saved_view}")
file(WRITE "${saved}.forged-node.nmf" "${forged}")
run_cli(2 "E_FLOW_PRECONDITION.*behavior_state\\.version" check "${saved}.forged-node.nmf" "${saved_base}")
