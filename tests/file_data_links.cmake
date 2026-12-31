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

function(check_roundtrip base exported rebuilt reexported)
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${base} changed on a roundtrip")
    endif()
    run_cli(0 "" decompile --no-import "${rebuilt}" -o "${reexported}" ${ARGN})
    file(READ "${exported}" before)
    file(READ "${reexported}" after)
    if(NOT after STREQUAL before)
        message(FATAL_ERROR "${exported} changed when exported again after reload")
    endif()
endfunction()

# A component argument replaces the declaration default without a backing local.
foreach(mode IN ITEMS implicit explicit)
    set(default "")
    if(mode STREQUAL "explicit")
        set(default " = 73")
    endif()
    set(stem "${SCRATCH}/default-${mode}")
    file(WRITE "${stem}.nmf" "block Input { pin x:int${default}; } script Defaults { local v:int=2; node source: Input(x: v); }")
    run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
endforeach()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
    "${SCRATCH}/default-implicit.nms" "${SCRATCH}/default-explicit.nms" RESULT_VARIABLE different)
if(different)
    message(FATAL_ERROR "An incoming data link left a redundant default source")
endif()
run_cli(0 "" decompile --no-import "${stem}.nms" -o "${stem}.back.nmf")
check_roundtrip("${stem}.nms" "${stem}.back.nmf" "${stem}.again.nms" "${stem}.again.nmf")

set(source "${SCRATCH}/wires.nmf")
set(base "${SCRATCH}/wires.nms")
set(exported "${SCRATCH}/wires.back.nmf")
set(rebuilt "${SCRATCH}/wires.again.nms")
set(ordinary [=[
script "Saved wires" {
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
file(WRITE "${source}" [=[
script "Saved wires" {
    in Start;
    out Done;
    pin Direct: int from Bus;
    pout RootResult: int = 71;
    pout Fan: int = 39 writes "First stage"."Private state";
    local Bus: int = 9;
    local "Root local": int = 10;
    graph "First stage" with (pin[0]: Fan, pout[0]: writes ["Root local", RootResult]) {
        in Start;
        out Done;
        pin Value: int;
        pin Default: int = 19;
        pout Measured: int = 48 writes "Inner result";
        export inout local "Private state": int = 0;
        local "Inner result": int = 1;
        Start -> Done;
    }
    graph "Second stage" with (pin[0]: "First stage".pout[0]) {
        in Start;
        out Done;
        pin Input: int;
        pout Output: int = 33 writes [Later, Earlier];
        local Earlier: int = 1;
        local Later: int = 2;
        Start -> Done;
    }
    Start -> "First stage".in[0];
    "First stage".out[0] -> "Second stage".in[0];
    "Second stage".out[0] -> Done;
}
]=])
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${ordinary}\n")
without_editor_rectangles(topology "${actual}")
if(NOT topology STREQUAL expected)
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
script SharedPins {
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
file(WRITE "${SCRATCH}/shared.nmf" [=[
script SharedPins {
    pin Source: int = 7;
    pin Tap: int from Source;
    pin FromChild: int from First.pin[1];
    pout Feed: int = 17;
    graph First with (pin[0]: Tap, pin[2]: Feed) {
        pin Input: int;
        pin Alias: int from Input;
        pin External: int;
        pin Forward: int from External;
    }
    graph Second with (pin[0]: First.pin[1]) {
        pin Input: int;
    }
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/shared.nmf" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${shared}\n")
without_editor_rectangles(topology "${actual}")
if(NOT topology STREQUAL expected)
    message(FATAL_ERROR "Expected ordinary links with the immediate shared sources")
endif()
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/shared.again.nmf")
refuse_change(mode "link Source -> Tap;" "link Feed -> Tap;")
refuse_change(source "link Tap -> First.pin[0];" "link Source -> First.pin[0];")
refuse_change(missing "    link First.pin[1] -> Second.pin[0];\n" "")

set(source "${SCRATCH}/data-cycle.nmf")
set(base "${SCRATCH}/stored-feedback.nms")
set(exported "${SCRATCH}/stored-feedback.back.nmf")
set(rebuilt "${SCRATCH}/stored-feedback.again.nms")
set(feedback [=[
import operations as O;
script StoredFeedback {
    local Total: int = 0;
    local Increment: int = 1;
    pout Snapshot: int = 0;
    graph Relay with (pin[0]: Snapshot) {
        pin Value: int;
        pin Forward: int from Value;
    }
    expose Relay.pin["Forward"] as pin Feed;
    operation accumulate: O.Addition(int, int) -> int with {
        pin[0] from Total; pin[1] from Increment; pout[0] writes Total;
    }
    operation publish: O.Addition(int, int) -> int with {
        pin[0] from Feed; pin[1] from Increment; pout[0] writes Snapshot;
    }
}
]=])
file(WRITE "${source}" "${feedback}")
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/stored-feedback.again.nmf")
file(SHA256 "${base}" base_sha)

string(REPLACE "pin[0] from Total;" "pin[0] from publish.pout[0];"
    cycle "${feedback}")
string(REPLACE "pin[0]: Snapshot" "pin[0]: accumulate.pout[0]"
    cycle "${cycle}")
file(WRITE "${source}" "${cycle}")
run_cli(2 "cyclic parameter reference:.*(accumulate.*Relay.*publish|Relay.*publish.*accumulate|publish.*accumulate.*Relay).*data-cycle[.]nmf:[0-9]+:[0-9]+"
    compile --new "${source}" -o "${base}")

file(WRITE "${source}" [=[
script OutputCycle {
    pout Result: int writes Stage.pout[0];
    graph Stage with (pout[0]: writes Result) { pout Result: int; }
}
]=])
run_cli(2 "cyclic parameter output propagation:.*Stage.*data-cycle[.]nmf:3:[0-9]+"
    compile --new "${source}" -o "${base}")
file(SHA256 "${base}" after)
if(NOT after STREQUAL base_sha)
    message(FATAL_ERROR "A rejected parameter cycle overwrote the output")
endif()

set(source "${SCRATCH}/cycle-preimage.nmf")
set(acyclic "${SCRATCH}/cycle-preimage.nms")
set(base "${SCRATCH}/saved-cycles.nms")
set(exported "${SCRATCH}/saved-cycles.back.nmf")
set(rebuilt "${SCRATCH}/saved-cycles.again.nms")
file(WRITE "${source}" [=[
import operations as O;
script SavedCycles {
    in Start;
    out Done;
    pin Signal: int;
    pin Forward: int from Signal;
    pin First: int;
    pin Second: int from First;
    pout Result: int writes Relay.pout[0];
    local Sink: int;
    local One: int = 1;
    graph Relay with (pout[0]: writes Sink) { pout Return: int; }
    node Source: Nop { in In; out Out; }
    graph Target {
        in In; out Out;
        node relay: Nop { in In; out Out; }
        In -> relay.in[0]; relay.out[0] -> Out;
    }
    node Source2: Nop { in In; out Out; }
    graph Target2 {
        in In; out Out;
        node relay: Nop { in In; out Out; }
        In -> relay.in[0]; relay.out[0] -> Out;
    }
    operation step: O.Addition(int, int) -> int with { pin[0] from Forward; pin[1] from One; }
    Start -> Source.in[0];
    Source.out[0] -> Target.in[0];
    Target.out[0] -> Done;
    Start -> Source2.in[0];
    Source2.out[0] -> Target2.in[0];
    Target2.out[0] -> Done;
}
]=])
run_cli(0 "" compile --new "${source}" -o "${acyclic}")
run_cli(0 "" decompile --no-import "${acyclic}" -o "${exported}")
execute_process(COMMAND "${CLI}" --format json check "${exported}" "${acyclic}"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not check the acyclic preimage\n${error}")
endif()
string(JSON cycle_count LENGTH "${report}" data_cycles)
if(NOT cycle_count EQUAL 0)
    message(FATAL_ERROR "The acyclic preimage reported a cycle\n${report}${error}")
endif()
execute_process(COMMAND "${DATA_FIXTURE}" "${DATA_DIR}" "${acyclic}" "${base}" cycles
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not create cyclic baseline graph")
endif()

run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
run_cli(0 "W_FLOW_DATA_CYCLE: baseline lazy read.*W_FLOW_DATA_CYCLE: baseline output propagation"
    check "${exported}" "${base}")
execute_process(COMMAND "${CLI}" --format json check "${exported}" "${base}"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not check the saved cyclic graph\n${error}")
endif()
string(JSON cycle_count LENGTH "${report}" data_cycles)
if(NOT cycle_count EQUAL 3)
    message(FATAL_ERROR "Expected witnesses for both read cycles and the propagation cycle\n${report}${error}")
endif()
set(witnesses)
foreach(i RANGE 0 2)
    string(JSON kind GET "${report}" data_cycles ${i} kind)
    string(JSON length LENGTH "${report}" data_cycles ${i} file_ids)
    math(EXPR last "${length} - 1")
    string(JSON start GET "${report}" data_cycles ${i} file_ids 0)
    string(JSON end GET "${report}" data_cycles ${i} file_ids ${last})
    if(NOT start GREATER 0 OR NOT start EQUAL end)
        message(FATAL_ERROR "Expected a closed file ID path\n${report}")
    endif()
    list(APPEND witnesses "${kind}:${length}")
endforeach()
list(SORT witnesses)
if(NOT witnesses STREQUAL "lazy_read:3;lazy_read:5;output_propagation:3")
    message(FATAL_ERROR "Unexpected cycle witnesses ${witnesses}\n${report}")
endif()
string(JSON baseline GET "${report}" data_cycles)
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/saved-cycles.again.nmf")

set(overlay_dir "${SCRATCH}/cyclic-overlays")
file(REMOVE_RECURSE "${overlay_dir}")
file(MAKE_DIRECTORY "${overlay_dir}")
set(overlay "${overlay_dir}/edit.nmf")
set(bridge [=[
    ref src: node<Nop> = path("Source"); ref dst: graph = path("Target");
    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;
    graph bridge {
        in Activate; out Done;
        node hop: Nop { in In; out Out; }
        Activate -> hop.in[0]; hop.out[0] -> Done;
    }
    src.out[0] -> bridge.in[0]; bridge.out[0] -> dst.in[0];
]=])
set(bridge2 [=[
    ref src2: node<Nop> = path("Source2"); ref dst2: graph = path("Target2");
    ref old2: edge = edge(src2.out[0], dst2.in[0], initial_delay: 0, current_delay: 0); delete old2;
    graph bridge2 {
        in Activate; out Done;
        node hop: Nop { in In; out Out; }
        Activate -> hop.in[0]; hop.out[0] -> Done;
    }
    src2.out[0] -> bridge2.in[0]; bridge2.out[0] -> dst2.in[0];
]=])
set(cycle_warning "W_FLOW_DATA_CYCLE: baseline lazy read.*W_FLOW_DATA_CYCLE: baseline output propagation")
foreach(version IN ITEMS single set)
    if(version STREQUAL "set")
        string(APPEND bridge "${bridge2}")
    endif()
    file(WRITE "${overlay}" "overlay Probe for script(\"SavedCycles\") {\n${bridge}}\n")
    set(edited "${overlay_dir}/${version}.nms")
    run_cli(0 "${cycle_warning}" compile "${overlay}" "${base}" --managed -o "${edited}")
    run_cli(0 "${cycle_warning}" check "${overlay}" "${edited}" --managed)
endforeach()
execute_process(COMMAND "${CLI}" --format json compile "${overlay}" "${overlay_dir}/single.nms"
    --managed -o "${overlay_dir}/migrated.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not migrate the managed cyclic base\n${error}")
endif()
string(JSON migrated GET "${report}" data_cycles)
if(NOT migrated STREQUAL baseline)
    message(FATAL_ERROR "Migration changed the baseline witnesses\n${report}")
endif()

set(source "${SCRATCH}/expose.nmf")
set(base "${SCRATCH}/expose.nms")
set(exported "${SCRATCH}/expose.back.nmf")
set(rebuilt "${SCRATCH}/expose.again.nms")
set(exposing [=[
script Exposed {
    pin Own: int;
    local Bus: int = 7;
    local Sink: int = 0;
    graph Stage {
        expose counter.pin["Count"] as pin Limit;
        pin Inside: int;
        expose counter.pin[1] as pin Begin;
        expose counter.pout[0] as pout Result;
        node counter: Counter;
    }
    expose Stage.pin["Limit"] as pin PublicLimit from Bus;
    expose Stage.pout[0] as pout PublicResult writes Sink;
}
]=])
function(check_exposure file)
    execute_process(COMMAND "${EXPOSURE_FIXTURE}" "${DATA_DIR}" "${file}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "The saved interfaces do not share their original parameters")
    endif()
endfunction()
file(WRITE "${source}" "${exposing}")
run_cli(0 "" compile --new "${source}" -o "${base}")
check_exposure("${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
file(READ "${exported}" retained_exposure)
foreach(assertion IN ITEMS "expose Stage.pin[1] as pin Count;" "expose Stage.pout[0] as pout Value;"
                           "link Bus -> Count;" "link Value -> Sink;")
    string(FIND "${retained_exposure}" "${assertion}" position)
    if(position LESS 0)
        message(FATAL_ERROR "Expected '${assertion}' in the retained graph interface")
    endif()
endforeach()
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/expose.again.nmf")
check_exposure("${rebuilt}")

string(REPLACE "PublicLimit from Bus" "PublicLimit" indexed "${exposing}")
string(REPLACE "graph Stage {" "graph Stage with (pin[1]: Bus) {" indexed "${indexed}")
file(WRITE "${source}" "${indexed}")
run_cli(0 "" compile --new "${source}" -o "${SCRATCH}/expose-indexed.nms")
check_exposure("${SCRATCH}/expose-indexed.nms")

file(SHA256 "${base}" base_sha)
string(REPLACE "    expose Stage.pout[0] as pout PublicResult writes Sink;"
    "    expose Stage.pout[0] as pout PublicResult writes Sink;\n    expose Stage.pout[0] as pout Again;"
    duplicate "${exposing}")
file(WRITE "${source}" "${duplicate}")
run_cli(2 "expose a parameter only once" compile --new "${source}" -o "${base}")
string(REPLACE "Stage.pout[0] as pout PublicResult" "Stage.pin[0] as pout PublicResult"
    wrong_lane "${exposing}")
file(WRITE "${source}" "${wrong_lane}")
run_cli(2 "child slot of the same lane" compile --new "${source}" -o "${base}")
string(REPLACE "node counter: Counter;" "node counter: Counter with { pin Count = 5; }"
    override "${exposing}")
file(WRITE "${source}" "${override}")
run_cli(2 "overridden by 'with' cannot have an explicit data source" compile --new
    "${source}" -o "${base}")
file(SHA256 "${base}" after)
if(NOT after STREQUAL base_sha)
    message(FATAL_ERROR "A rejected exposure overwrote the output")
endif()

set(source "${SCRATCH}/expose-graphs.nmf")
set(base "${SCRATCH}/expose-graphs.nms")
set(exported "${SCRATCH}/expose-graphs.back.nmf")
set(rebuilt "${SCRATCH}/expose-graphs.again.nms")
file(WRITE "${source}" [=[
script ExposedGraphs {
    local Bus: int = 7;
    local Sink: int = 0;
    graph Stage {
        pin Own: int;
        graph Leaf {
            pin Value: int;
            pin Fallback: int = 2;
            pout Result: int = 21 writes Internal;
            local Internal: int = 0;
        }
        expose Leaf.pin[0] as pin StageValue;
        expose Leaf.pout[0] as pout StageResult;
    }
    expose Stage.pin[1] as pin PublicValue from Bus;
    expose Stage.pout[0] as pout PublicResult writes Sink;
}
]=])
file(READ "${source}" structured_source)
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
file(READ "${exported}" exposed_source)
foreach(assertion IN ITEMS "expose Stage.pin[1] as pin Value;" "expose Stage.pout[0] as pout Result;"
                           "expose Leaf.pin[0] as pin Value;" "expose Leaf.pout[0] as pout Result;"
                           "link Bus -> Value;" "link Result -> Internal;" "link Result -> Sink;")
    string(FIND "${exposed_source}" "${assertion}" position)
    if(position LESS 0)
        message(FATAL_ERROR "Expected '${assertion}' in the exported shared interface:\n${exposed_source}")
    endif()
endforeach()
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/expose-graphs.again.nmf")

file(SHA256 "${rebuilt}" before)
string(REPLACE "expose Stage.pin[1]" "expose Stage.pin[0]" wrong_parameter "${exposed_source}")
file(WRITE "${source}" "${wrong_parameter}")
run_cli(2 "E_FLOW_PRECONDITION: mismatch at .*\\[source.*[.]item" compile "${source}" "${base}" -o "${rebuilt}")
file(SHA256 "${rebuilt}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "A rejected exposure assertion overwrote the output")
endif()

foreach(mode IN ITEMS linked unconnected)
    set(source "${SCRATCH}/expose-retained-${mode}.nmf")
    set(base "${SCRATCH}/expose-retained-${mode}.nms")
    set(exported "${SCRATCH}/expose-retained-${mode}.back.nmf")
    set(rebuilt "${SCRATCH}/expose-retained-${mode}.again.nms")
    # A reserved local keeps Leaf's body in raw records. Its input and output
    # are still visible through two levels of exposures.
    string(REPLACE "Internal" "\"$flow.retained\"" retained_source "${structured_source}")
    if(mode STREQUAL unconnected)
        string(REPLACE "PublicValue from Bus;" "PublicValue;" retained_source "${retained_source}")
        string(REPLACE "    link PublicResult -> Sink;\n" "" retained_source "${retained_source}")
    endif()
    file(WRITE "${source}" "${retained_source}")
    run_cli(0 "" compile --new "${source}" -o "${base}")
    run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
    file(READ "${exported}" exposed_source)
    foreach(assertion IN ITEMS "expose Stage.pin[1] as pin Value;" "expose Stage.pout[0] as pout Result;"
                               "expose Leaf.pin[0] as pin Value;" "expose Leaf.pout[0] as pout Result;"
                               "graph Leaf" "nmf raw sidecar sha256")
        string(FIND "${exposed_source}" "${assertion}" position)
        if(position LESS 0)
            message(FATAL_ERROR "Expected '${assertion}' in the ${mode} retained interface:\n${exposed_source}")
        endif()
    endforeach()
    if(mode STREQUAL linked)
        if(NOT exposed_source MATCHES "link Bus -> Value;" OR NOT exposed_source MATCHES "link Result -> Sink;")
            message(FATAL_ERROR "Expected both links above the retained boundary:\n${exposed_source}")
        endif()
    endif()
    check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/expose-retained-${mode}.again.nmf")
    if(mode STREQUAL linked)
        set(inlined "${SCRATCH}/expose-retained.inline.nmf")
        run_cli(0 "" decompile --no-import --inline-raw "${base}" -o "${inlined}")
        file(READ "${inlined}" exact_source)
        string(REPLACE "expose Leaf.pin[0]" "expose Leaf.pin[1]" wrong_parameter "${exact_source}")
        if(wrong_parameter STREQUAL exact_source)
            message(FATAL_ERROR "Expected a slot assertion for the retained child in the inline export")
        endif()
        file(WRITE "${inlined}" "${wrong_parameter}")
        file(SHA256 "${rebuilt}" before)
        run_cli(2 "E_FLOW_PRECONDITION: mismatch at .*\\[source.*[.]item" compile "${inlined}" "${base}" -o "${rebuilt}")
        file(SHA256 "${rebuilt}" after)
        if(NOT before STREQUAL after)
            message(FATAL_ERROR "Changing an exposure of a retained slot overwrote the output")
        endif()
    endif()
endforeach()

set(source "${SCRATCH}/expose-native.nmf")
set(base "${SCRATCH}/expose-native.nms")
set(exported "${SCRATCH}/expose-native.back.nmf")
set(rebuilt "${SCRATCH}/expose-native.again.nms")
file(WRITE "${source}" [=[
script NativeExposure {
    in Start; out Done;
    local Bus: int = 2;
    local Sink: int = 0;
    local Copied: float = 0.0;
    node "Native counter": Counter;
    node Copy: Identity(pout[0]: writes Copied) with { pin "pIn 0" = 6.25; }
    expose "Native counter".pin[0] as pin Limit from Bus;
    expose "Native counter".pout[0] as pout Result writes Sink;
    Start -> "Native counter".in[0];
    "Native counter".out[0] -> Done;
    "Native counter".out[1] -> Copy.in[0];
    Copy.out[0] -> Done;
}
]=])
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/expose-native.again.nmf")

set(inlined "${SCRATCH}/expose-native.inline.nmf")
run_cli(0 "" decompile --no-import --inline-raw "${base}" -o "${inlined}")
file(READ "${inlined}" native_source)
foreach(assertion IN ITEMS "raw behavior \"Native counter\" = {" "raw behavior Copy = {"
                           "expose \"Native counter\".pin[0] as pin Count;"
                           "expose \"Native counter\".pout[0] as pout Value;"
                           "link Start -> \"Native counter\".in[0];"
                           "link \"Native counter\".out[1] -> Copy.in[0];"
                           "link Copy.pout[0] -> Copied;" "link Bus -> Count;" "link Value -> Sink;")
    string(FIND "${native_source}" "${assertion}" position)
    if(position LESS 0)
        message(FATAL_ERROR "Expected '${assertion}' in the native exposure export")
    endif()
endforeach()
run_cli(0 "" compile "${inlined}" "${base}" -o "${rebuilt}")
file(SHA256 "${base}" before)
file(SHA256 "${rebuilt}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "The inline native exposure changed the saved graph")
endif()

string(REPLACE "expose \"Native counter\".pin[0]" "expose \"Native counter\".pin[1]" wrong_slot "${native_source}")
string(REPLACE "\"version\": 131072" "\"version\": 65536" wrong_version "${native_source}")
foreach(forged IN ITEMS wrong_slot wrong_version)
    if("${${forged}}" STREQUAL native_source)
        message(FATAL_ERROR "Could not prepare the ${forged} assertion")
    endif()
    file(WRITE "${inlined}" "${${forged}}")
    run_cli(2 "E_FLOW_PRECONDITION: mismatch at .*\\[source" compile "${inlined}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT before STREQUAL after)
        message(FATAL_ERROR "A rejected native exposure assertion overwrote the output")
    endif()
endforeach()

set(source "${SCRATCH}/published.nmf")
set(base "${SCRATCH}/published.nms")
set(exported "${SCRATCH}/published.back.nmf")
set(rebuilt "${SCRATCH}/published.again.nms")
set(publishing [=[
@[name: "Publish"] script Publisher {
    in Publish;
    in Reset;
    out Done;
    pout Value: int = 42 writes Sink;
    local Sink: int;
    on Publish as write { update { Value = 19; } Value += 1; emit Done; }
    on Reset as clear { Value = 0; }
    order write < clear;
}
]=])
file(WRITE "${source}" "${publishing}")
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/published.again.nmf")

string(REPLACE "    order write < clear;\n" "" unordered "${publishing}")
file(WRITE "${source}" "${unordered}")
run_cli(2 "access data output Value without ordering" compile --new "${source}" -o "${rebuilt}")

string(REPLACE "Value = 19;" "Value += 19;" grouped "${publishing}")
file(WRITE "${source}" "${grouped}")
run_cli(2 "An update block takes plain assignments" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
script BooleanUpdate {
    in Go;
    pout Flag: bool;
    on Go as set { Flag += true; }
}
]=])
run_cli(2 "needs an int data output" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
script ExternalWriter {
    graph Values with (pout[0]: writes Child.pout[0]) { pout External: int = 27; }
    graph Child {
        in Go;
        pout Result: int;
        on Go as publish { Result = 1; }
    }
}
]=])
run_cli(2 "only the handlers write a behavior's data outputs" compile --new "${source}" -o "${rebuilt}")

set(source "${SCRATCH}/lazy.nmf")
set(base "${SCRATCH}/lazy.nms")
set(exported "${SCRATCH}/lazy.back.nmf")
set(rebuilt "${SCRATCH}/lazy.again.nms")
set(lazy [=[
script Lazy {
    local Value: int = 2;
    wire Half: int = Value / 2;
    wire VariableDivisor: int = Value / (Value / 2147483647 + 2);
    wire Remainder: int = Value % (Value / 2147483647 + 2);
    wire Bounded: int = (Value % 3) + 2147483645;
    wire Zero: int = Half % -1;
    graph Child with (pin[0]: Remainder) {
        pin Input: int;
        graph Sink with (pin[0]: from lane[0].Match) { pin Flag: bool = false; }
        generate lane for i in 0..1 {
            wire Match: bool = !(Input + 1 < i);
        }
    }
}
]=])
file(WRITE "${source}" "${lazy}")
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/lazy.again.nmf")
run_cli(0 "" decompile --no-import --inline-raw "${base}" -o "${SCRATCH}/lazy.inline.nmf")
file(READ "${SCRATCH}/lazy.inline.nmf" raw)
string(REGEX REPLACE "raw operation ([A-Za-z0-9_]+) =" "raw operation \"\\1\" =" quoted "${raw}")
if(quoted STREQUAL raw)
    message(FATAL_ERROR "No raw operations to check")
endif()
file(WRITE "${SCRATCH}/lazy.quoted.nmf" "${quoted}")
run_cli(0 "" check "${SCRATCH}/lazy.quoted.nmf" "${base}")
run_cli(0 "" compile "${SCRATCH}/lazy.quoted.nmf" "${base}" -o "${SCRATCH}/lazy.quoted.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${SCRATCH}/lazy.quoted.nms"
                COMMAND_ERROR_IS_FATAL ANY)

string(REPLACE " with (pin[0]: Remainder)" "" unbound "${lazy}")
file(WRITE "${source}" "${unbound}")
run_cli(2 "wire reads an input without a bound source" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
script Lazy {
    pin Input: bool from Reply;
    wire Reply: bool = !Input;
}
]=])
run_cli(2 "cyclic wire dependency" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
script Lazy {
    pin Input: int from Reply;
    wire Reply: int = Input % 3;
}
]=])
run_cli(2 "cyclic wire dependency" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
script Lazy {
    wire First: bool = Second;
    wire Second: bool = !First;
}
]=])
run_cli(2 "cyclic wire dependency" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
import operations as O;
script Lazy {
    pin Input: bool from random.pout[0];
    operation random: O.Random() -> bool;
    wire Reply: bool = !Input;
}
]=])
run_cli(2 "operation whose lazy evaluation is not verified" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
script Lazy {
    pout Value: int = 8 writes Alias;
    wire Alias: int = Value;
}
]=])
run_cli(2 "a wire is read-only" compile --new "${source}" -o "${rebuilt}")

file(SHA256 "${base}" base_sha)
foreach(expression IN ITEMS "Value + 1" "Value - 1" "Value * 2" "Value / -1" "-Value"
                            "2147483647 + 1" "(Value % 3) + 2147483647" "(Value + 1) % 3")
    file(WRITE "${source}"
        "script Lazy { local Value: int = 8; wire Unsafe: int = ${expression}; }\n")
    run_cli(2 "wire arithmetic can overflow int32" compile --new "${source}" -o "${base}")
endforeach()
foreach(divisor IN ITEMS Value 0 "Value / 2")
    file(WRITE "${source}"
        "script Lazy { local Value: int = 8; wire Unsafe: int = 7 / (${divisor}); }\n")
    run_cli(2 "wire division can divide by zero" compile --new "${source}" -o "${base}")
endforeach()
foreach(divisor IN ITEMS Value 0 "Value / 2")
    file(WRITE "${source}"
        "script Lazy { local Value: int = 8; wire Unsafe: int = 7 % (${divisor}); }\n")
    run_cli(2 "wire remainder divisor can be zero" compile --new "${source}" -o "${base}")
endforeach()
foreach(dividend IN ITEMS Value -2147483648)
    file(WRITE "${source}"
        "script Lazy { local Value: int = 8; wire Unsafe: int = ${dividend} % -1; }\n")
    run_cli(2 "wire remainder quotient can overflow int32" compile --new "${source}" -o "${base}")
endforeach()
file(SHA256 "${base}" after)
if(NOT after STREQUAL base_sha)
    message(FATAL_ERROR "Rejected wire arithmetic overwrote the output")
endif()

set(source "${SCRATCH}/short-circuit.nmf")
set(base "${SCRATCH}/short-circuit.nms")
set(exported "${SCRATCH}/short-circuit.back.nmf")
set(rebuilt "${SCRATCH}/short-circuit.again.nms")
file(WRITE "${source}" [=[
script ShortCircuit {
    local Gate: bool = true;
    local Value: int = 10;
    graph Sink with (pin[0]: Match, pin[1]: Either) { pin Match: bool; pin Either: bool; }
    wire IsZero: bool = Value == 0;
    wire Match: bool = Gate && !IsZero;
    wire Either: bool = IsZero || Match;
}
]=])
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile --no-import "${base}" -o "${exported}")
check_roundtrip("${base}" "${exported}" "${rebuilt}" "${SCRATCH}/short-circuit.again.nmf")

set(lifted "${SCRATCH}/short-circuit.lift.nmf")
set(lifted_rebuilt "${SCRATCH}/short-circuit.lift.nms")
run_cli(0 "" decompile --no-import "${base}" --lift -o "${lifted}")
check_roundtrip("${base}" "${lifted}" "${lifted_rebuilt}" "${SCRATCH}/short-circuit.lift.again.nmf" --lift)
file(READ "${lifted}" wire_view)
if(NOT wire_view MATCHES "wire o_[0-9]+: bool = o_[0-9]+ && o_[0-9]+;" OR
   NOT wire_view MATCHES "wire o_[0-9]+: bool = o_[0-9]+ \\|\\| o_[0-9]+;" OR
   wire_view MATCHES "operation o_")
    message(FATAL_ERROR "Expected the Boolean dependency tree to be lifted:\n${wire_view}")
endif()
run_cli(0 "" decompile --no-import "${base}" --lift --inline-raw -o "${SCRATCH}/short-circuit.lift.inline.nmf")
file(READ "${SCRATCH}/short-circuit.lift.inline.nmf" inline_view)
if(NOT inline_view MATCHES "lift: \"wire\\.v5\"" OR
   NOT inline_view MATCHES "@\\[file_id: [0-9]+\\] wire o_")
    message(FATAL_ERROR "Lifted wires are missing their saved provenance")
endif()
run_cli(0 "" check "${SCRATCH}/short-circuit.lift.inline.nmf" "${base}")
string(REPLACE " && " " || " edited_lift "${inline_view}")
file(WRITE "${SCRATCH}/short-circuit.lift.edited.nmf" "${edited_lift}")
file(SHA256 "${lifted_rebuilt}" lifted_sha)
run_cli(2 "E_FLOW_PRECONDITION" compile "${SCRATCH}/short-circuit.lift.edited.nmf"
    "${base}" -o "${lifted_rebuilt}")
foreach(operator IN ITEMS "&&" "||")
    string(REPLACE "|" "\\|" escaped_operator "${operator}")
    string(REGEX REPLACE "(wire o_[0-9]+: bool = )(o_[0-9]+) ${escaped_operator} (o_[0-9]+);"
        "\\1\\3 ${operator} \\2;" swapped_lift "${inline_view}")
    if(swapped_lift STREQUAL inline_view)
        message(FATAL_ERROR "Expected to swap the operands of lifted ${operator}")
    endif()
    file(WRITE "${SCRATCH}/short-circuit.lift.swapped.nmf" "${swapped_lift}")
    run_cli(2 "E_FLOW_PRECONDITION" compile "${SCRATCH}/short-circuit.lift.swapped.nmf"
        "${base}" -o "${lifted_rebuilt}")
endforeach()
file(SHA256 "${lifted_rebuilt}" after)
if(NOT after STREQUAL lifted_sha)
    message(FATAL_ERROR "A changed lifted assertion overwrote the output")
endif()

file(SHA256 "${rebuilt}" short_circuit_sha)
foreach(operator IN ITEMS "&&" "||")
    file(WRITE "${source}" "script S { wire Bad: bool = 1 ${operator} 2; }\n")
    run_cli(2 "wire logical operators take bool operands" compile --new "${source}" -o "${rebuilt}")
endforeach()
file(WRITE "${source}" "script S { pin Input: bool; wire Bad: bool = false && Input; }\n")
run_cli(2 "wire reads an input without a bound source" compile --new "${source}" -o "${rebuilt}")
file(WRITE "${source}" "script S { wire Bad: bool = true || (1 % 0 == 0); }\n")
run_cli(2 "wire remainder divisor can be zero" compile --new "${source}" -o "${rebuilt}")
file(SHA256 "${rebuilt}" after)
if(NOT after STREQUAL short_circuit_sha)
    message(FATAL_ERROR "Rejected short-circuit expressions overwrote the output")
endif()

set(stem "${SCRATCH}/lift-shared-inputs")
file(WRITE "${stem}.nmf" [=[
import operations as operations;
script SharedInputs {
    local Value: int = 12;
    pin Source: int from Value;
    pin Alias: int from Source;
    pin Divisor: int from Positive;
    pin Unbound: int;
    pin Sample: int from random.pout[0];
    wire Positive: int = Value / 2147483647 + 2;
    wire Half: int = Alias / 2;
    wire Quotient: int = Alias / Divisor;
    wire Rest: int = Alias % -3;
    operation unbound: operations.Division(int, int) -> int with { pin[0] from Value; pin[1] from Unbound; }
    operation unsafe: operations.Division(int, int) -> int with { pin[0] from Value; pin[1] from Alias; }
    operation random: operations.Random(int, int) -> int with { pin[0] from Value; pin[1] from Value; }
    operation effectful: operations.Superior(int, int) -> bool with { pin[0] from Sample; pin[1] from Value; }
    graph Child with (pin[0]: Alias, pin[1]: Divisor) {
        pin Argument: int;
        pin Denominator: int;
        wire Ratio: int = Argument / Denominator;
    }
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile --no-import "${stem}.nms" --lift --inline-raw -o "${stem}.lift.nmf")
check_roundtrip("${stem}.nms" "${stem}.lift.nmf" "${stem}.again.nms" "${stem}.again.nmf" --lift --inline-raw)
file(READ "${stem}.lift.nmf" alias_view)
set(input_names Alias Divisor Argument Denominator)
set(input_names_hex 416c696173 44697669736f72 417267756d656e74 44656e6f6d696e61746f72)
foreach(index RANGE 3)
    list(GET input_names ${index} input)
    list(GET input_names_hex ${index} encoded)
    if(NOT alias_view MATCHES "raw parameter (o_[0-9]+) = [^}]*\"raw_name\": bytes\"${encoded}\"")
        message(FATAL_ERROR "Missing saved input ${input} in lifted graph")
    endif()
    set("${input}" "${CMAKE_MATCH_1}")
endforeach()
foreach(expr IN ITEMS "${Alias} / 2" "${Alias} / ${Divisor}" "${Alias} % -\\(3\\)" "${Argument} / ${Denominator}")
    if(NOT alias_view MATCHES "wire o_[0-9]+: int = ${expr};")
        message(FATAL_ERROR "Expected an input-preserving wire for ${expr}")
    endif()
endforeach()
string(REGEX MATCHALL "operation [A-Za-z_][A-Za-z0-9_]*: operations\\.Division" native_divisions "${alias_view}")
list(LENGTH native_divisions native_count)
if(NOT native_count EQUAL 2 OR NOT alias_view MATCHES "operation [A-Za-z_][A-Za-z0-9_]*: operations\\.Superior")
    message(FATAL_ERROR "Unbound, unsafe, or effectful pulls were lifted")
endif()

set(stem "${SCRATCH}/lift-effects")
file(WRITE "${stem}.nmf" [=[
import operations as O;
script LiftEffects {
    local Gate: bool = true;
    local Value: int = 5;
    local Divisor: int = 1;
    local Published: bool;
    operation safe: O.Equal(int, int) -> bool with { pin[0] from Value; pin[1] from Divisor; }
    operation publisher: O.Not(bool) -> bool with { pin[0] from safe.pout[0]; pout[0] writes Published; }
    operation random: O.Random() -> bool;
    operation guarded: O.And(bool, bool) -> bool with { pin[0] from Gate; pin[1] from random.pout[0]; }
    operation division: O.Division(int, int) -> int with { pin[0] from Value; pin[1] from Divisor; }
    operation comparison: O.Equal(int, int) -> bool with { pin[0] from division.pout[0]; pin[1] from Value; }
    graph Nested {
        local A: bool;
        operation invert: O.Not(bool) -> bool with { pin[0] from A; }
    }
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile --no-import "${stem}.nms" --lift -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" effect_view)
foreach(operation IN ITEMS Not Random And Division Equal)
    if(NOT effect_view MATCHES "operation [A-Za-z_][A-Za-z0-9_]*: operations\\.${operation}\\(")
        message(FATAL_ERROR "Expected ${operation} to remain structural:\n${effect_view}")
    endif()
endforeach()
if(NOT effect_view MATCHES "wire (o_[0-9]+): bool = o_[0-9]+ == o_[0-9]+;")
    message(FATAL_ERROR "Expected the independent comparison to lift:\n${effect_view}")
endif()
set(lifted_comparison "${CMAKE_MATCH_1}")
if(NOT effect_view MATCHES "link ${lifted_comparison} -> [A-Za-z_][A-Za-z0-9_]*\\.pin\\[0\\];")
    message(FATAL_ERROR "A preserved operation lost its link to a lifted result:\n${effect_view}")
endif()
if(NOT effect_view MATCHES "wire o_[0-9]+: bool = !o_[0-9]+;")
    message(FATAL_ERROR "Expected the nested pure operation to lift:\n${effect_view}")
endif()
check_roundtrip("${stem}.nms" "${stem}.back.nmf" "${stem}.again.nms" "${stem}.again.nmf" --lift)

set(stem "${SCRATCH}/lift-arithmetic")
file(WRITE "${stem}.nmf" [=[
import operations as O;
script Arithmetic {
    local Input: int = 2147483647;
    wire Half: int = Input / -2;
    wire Bias: int = Half + 1;
    wire Difference: int = Bias - 2;
    wire Flipped: int = -Difference;
    wire Product: int = Flipped * -2;
    wire Min: int = -2147483648 + 0;
    wire Compare: bool = Product < Min;
    graph ZeroDivisor {
        local A: int = 5;
        local "$wire.literal": int = 0;
        operation unsafe: O.Division(int, int) -> int with { pin[0] from A; pin[1] from "$wire.literal"; }
    }
    graph Overflow {
        local A: int = 5;
        local "$wire.literal": int = -1;
        operation unsafe: O.Division(int, int) -> int with { pin[0] from A; pin[1] from "$wire.literal"; }
    }
    graph WrittenSlot {
        local A: int = 5;
        local "$wire.literal": int = 2;
        operation writer: O.Addition(int, int) -> int with { pin[0] from A; pin[1] from A; pout[0] writes "$wire.literal"; }
        operation unsafe: O.Division(int, int) -> int with { pin[0] from A; pin[1] from "$wire.literal"; }
    }
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile --no-import "${stem}.nms" --lift -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" arithmetic_view)
foreach(expression IN ITEMS "o_[0-9]+ / -\\(2\\)" "o_[0-9]+ \\+ 1" "o_[0-9]+ - 2"
                            "-o_[0-9]+" "o_[0-9]+ \\* -\\(2\\)" "-\\(2147483648\\) \\+ 0")
    if(NOT arithmetic_view MATCHES "wire o_[0-9]+: int = ${expression};")
        message(FATAL_ERROR "Expected safe arithmetic '${expression}' to lift:\n${arithmetic_view}")
    endif()
endforeach()
if(NOT arithmetic_view MATCHES "wire o_[0-9]+: bool = o_[0-9]+ < o_[0-9]+;")
    message(FATAL_ERROR "Expected the comparison over lifted arithmetic to lift:\n${arithmetic_view}")
endif()
string(REGEX MATCHALL "operation [A-Za-z_][A-Za-z0-9_]*: operations\\.Division\\(int, int\\) -> int" divisions "${arithmetic_view}")
list(LENGTH divisions kept_count)
if(NOT kept_count EQUAL 3)
    message(FATAL_ERROR "Expected three unsafe divisions to remain structural:\n${arithmetic_view}")
endif()
check_roundtrip("${stem}.nms" "${stem}.back.nmf" "${stem}.again.nms" "${stem}.again.nmf" --lift)

set(stem "${SCRATCH}/lift-remainder")
string(REPLACE "    wire Half: int" "    wire Nested: int = (Value % 3) % -2;\n    wire Half: int"
       nested_remainder "${lazy}")
file(WRITE "${stem}.nmf" "${nested_remainder}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile --no-import "${stem}.nms" --lift -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" remainder_view)
foreach(rhs IN ITEMS "3" "o_[0-9]+" "-\\(1\\)" "-\\(2\\)")
    if(NOT remainder_view MATCHES "wire o_[0-9]+: int = o_[0-9]+ % ${rhs};")
        message(FATAL_ERROR "Expected the proven remainder with divisor '${rhs}':\n${remainder_view}")
    endif()
endforeach()
if(remainder_view MATCHES "(operation [A-Za-z_][A-Za-z0-9_]*: operations\\.Multiplication|wire o_[0-9]+: int = [^\n]* \\* )")
    message(FATAL_ERROR "Private remainder helpers should be folded into their wire:\n${remainder_view}")
endif()
check_roundtrip("${stem}.nms" "${stem}.back.nmf" "${stem}.again.nms" "${stem}.again.nmf" --lift)

set(native_remainder [=[
import operations as O;
script Remainder {
    local Value: int = -7;
    local Other: int = -7;
    local "$wire.literal": int = -3;
    graph Observer { pin Number: int; }
    operation quotient: O.Division(int, int) -> int with {
        pin[0] from Value; pin[1] from "$wire.literal"; // publish
    }
    operation product: O.Multiplication(int, int) -> int with { pin[0] from quotient.pout[0]; pin[1] from "$wire.literal"; }
    operation difference: O.Subtraction(int, int) -> int with { pin[0] from Value; pin[1] from product.pout[0]; }
}
]=])
foreach(case IN ITEMS share_quotient share_product share_input bounded_product different_dividend different_divisor
                      share_subtraction_input publishing_helper legacy_modulo zero overflow)
    set(fixture "${native_remainder}")
    if(case STREQUAL share_quotient)
        string(REPLACE "graph Observer {" "graph Observer with (pin[0]: quotient.pout[0]) {" fixture "${fixture}")
    elseif(case STREQUAL share_product)
        string(REPLACE "graph Observer {" "graph Observer with (pin[0]: product.pout[0]) {" fixture "${fixture}")
    elseif(case STREQUAL share_input)
        string(REPLACE "graph Observer {" "graph Observer with (pin[0]: quotient.pin[0]) {" fixture "${fixture}")
    elseif(case STREQUAL share_subtraction_input)
        string(REPLACE "graph Observer {" "graph Observer with (pin[0]: difference.pin[1]) {" fixture "${fixture}")
    elseif(case STREQUAL bounded_product)
        string(REPLACE "local \"$wire.literal\": int = -3;" "wire Divisor: int = Value / 2147483647 + 2;"
               fixture "${fixture}")
        string(REPLACE "from \"$wire.literal\";" "from Divisor;" fixture "${fixture}")
        string(REPLACE "graph Observer {" "graph Observer with (pin[0]: product.pout[0]) {" fixture "${fixture}")
    elseif(case STREQUAL different_dividend)
        string(REPLACE "Value; pin[1] from product" "Other; pin[1] from product" fixture "${fixture}")
    elseif(case STREQUAL different_divisor)
        string(REPLACE "quotient.pout[0]; pin[1] from \"$wire.literal\"" "quotient.pout[0]; pin[1] from Other" fixture "${fixture}")
    elseif(case STREQUAL publishing_helper)
        string(REPLACE "// publish" "pout[0] writes Published;" fixture "${fixture}")
        string(REPLACE "local Value:" "local Published: int; local Value:" fixture "${fixture}")
    elseif(case STREQUAL legacy_modulo)
        set(fixture [=[
import operations as O;
script Remainder {
    local Value: int = -7;
    local "$wire.literal": int = -3;
    operation legacy: O.Modulo(int, int) -> int with { pin[0] from Value; pin[1] from "$wire.literal"; }
}
]=])
    elseif(case STREQUAL zero)
        string(REPLACE "int = -3" "int = 0" fixture "${fixture}")
    else()
        string(REPLACE "int = -3" "int = -1" fixture "${fixture}")
    endif()
    set(stem "${SCRATCH}/lift-remainder-${case}")
    file(WRITE "${stem}.nmf" "${fixture}")
    run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
    run_cli(0 "" decompile --no-import "${stem}.nms" --lift -o "${stem}.back.nmf")
    file(READ "${stem}.back.nmf" remainder_view)
    if(case MATCHES "^share_(quotient|product|input)$")
        if(NOT remainder_view MATCHES "wire o_[0-9]+: int = o_[0-9]+ % -\\(3\\);")
            message(FATAL_ERROR "Expected a remainder in ${case}:\n${remainder_view}")
        endif()
        if(case STREQUAL share_input)
            if(NOT remainder_view MATCHES "operation [A-Za-z_][A-Za-z0-9_]*: operations\\.Division\\(int, int\\) -> int;")
                message(FATAL_ERROR "Expected the shared quotient input to retain its native operation")
            endif()
        elseif(NOT remainder_view MATCHES "wire o_[0-9]+: int = o_[0-9]+ / -\\(3\\);")
            message(FATAL_ERROR "Expected the independently read quotient to remain visible in ${case}")
        endif()
        if(case STREQUAL share_product)
            if(NOT remainder_view MATCHES "wire o_[0-9]+: int = o_[0-9]+ \\* -\\(3\\);")
                message(FATAL_ERROR "Expected the independently read product to remain visible in ${case}")
            endif()
        elseif(remainder_view MATCHES "wire o_[0-9]+: int = [^\n]* \\* ")
            message(FATAL_ERROR "Expected the private product to be folded in ${case}")
        endif()
    elseif(case STREQUAL bounded_product)
        if(NOT remainder_view MATCHES "wire o_[0-9]+: int = o_[0-9]+ % o_[0-9]+;" OR
           NOT remainder_view MATCHES "operation [A-Za-z_][A-Za-z0-9_]*: operations\\.Multiplication\\(int, int\\) -> int;")
            message(FATAL_ERROR "Expected a bounded remainder and a shared native product:\n${remainder_view}")
        endif()
    elseif(remainder_view MATCHES " % ")
        message(FATAL_ERROR "The remainder lift accepted ${case}:\n${remainder_view}")
    endif()
    check_roundtrip("${stem}.nms" "${stem}.back.nmf" "${stem}.again.nms" "${stem}.again.nmf" --lift)
endforeach()

set(stem "${SCRATCH}/time-inputs")
run_cli(0 "" compile --new "${CMAKE_CURRENT_LIST_DIR}/scenarios/time-inputs.nmf" -o "${stem}.nms")
run_cli(0 "" decompile --no-import "${stem}.nms" -o "${stem}.back.nmf")
check_roundtrip("${stem}.nms" "${stem}.back.nmf" "${stem}.again.nms" "${stem}.again.nmf")
