# Inline instances of blocks with identity through the command line: a new
# file decompiles back to `node n: Alias.Block;` for the libraries named with
# --import, the source checks and compiles against the file, and a file that
# is not what the block builds stays raw. Parameter operations decompile back
# to `operation o_7: Alias.Op(...) -> Type;` with the connections of their
# parameters the same way.
file(REMOVE_RECURSE "${SCRATCH}")
file(MAKE_DIRECTORY "${SCRATCH}/lib" "${SCRATCH}/changed")
unset(ENV{NMO_DATA_DIR})
include("${CMAKE_CURRENT_LIST_DIR}/editor_rectangles.cmake")

set(gate [=[
@[guid: guid"4E4D4601-00000002", version: 1]
block Gate {
    in Start; in Stop; in Go; out Done; out Skipped;
    pin Open: bool = true;
    setting Limit: int = 2;
    lifecycle(start: Start, stop: Stop);
    reg mode: int = 0;
    on go(Go) {
        if Open && mode == Limit { mode = 0; emit Done; } else { mode = 2; emit Skipped; }
    }
}
]=])
file(WRITE "${SCRATCH}/lib/gates.nmf" "${gate}")
string(REPLACE "Limit: int = 2" "Limit: int = 3" changed "${gate}")
file(WRITE "${SCRATCH}/changed/gates.nmf" "${changed}")
file(WRITE "${SCRATCH}/lib/pairs.nmf" [=[
import gates as G;
@[guid: guid"4E4D4601-00000003", version: 1]
block Pair {
    in Start; in Stop; in Go; out Done;
    node x: G.Gate;
    link Start -> x.in[0];
    link Stop -> x.in[1];
    link Go -> x.in[2];
    link x.out[0] -> Done;
}
]=])
file(WRITE "${SCRATCH}/lib/lamps.nmf" [=[
@[guid: guid"4E4D4601-00000004", version: 1]
block Lamp {
    in Start; in Stop; in Go; out Lit;
    pin On: bool;
    lifecycle(start: Start, stop: Stop);
    on go(Go) { if On { emit Lit; } }
}
]=])
file(WRITE "${SCRATCH}/wired.nmf" [=[
import lamps as L;
script Wired on none {
    in Start; in Stop; in Go; out Shown;
    local lit: bool = true;
    node wired: L.Lamp;
    node loose: L.Lamp;
    link lit -> wired.pin[0];
    link Start -> wired.in[0];
    link Stop -> wired.in[1];
    link Go -> wired.in[2];
    link wired.out[0] -> loose.in[2];
    link loose.out[0] -> Shown;
}
]=])
file(WRITE "${SCRATCH}/demo.nmf" [=[
import gates as G;
script Demo on none {
    in Start; in Stop; in Go; out Finished; out Missed;
    node a: G.Gate;
    node b: G.Gate;
    link Start -> a.in[0];
    link Stop -> a.in[1];
    link Go -> a.in[2];
    link a.out[0] -> b.in[2];
    link Start -> b.in[0];
    link Stop -> b.in[1];
    link b.out[0] -> Finished;
    link a.out[1] -> Missed;
}
]=])
file(WRITE "${SCRATCH}/nest.nmf" [=[
import pairs as P;
script Nest on none {
    in Start; in Stop; in Go; out Finished;
    node p: P.Pair;
    link Start -> p.in[0];
    link Stop -> p.in[1];
    link Go -> p.in[2];
    link p.out[0] -> Finished;
}
]=])

# Run the command line with the scratch libraries first; `expected` is its
# exit status.
function(run_cli expected libraries)
    execute_process(COMMAND "${CLI}" --library "${libraries}" --library "${LIBRARY}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected)
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, not ${expected}\n${output}${error}")
    endif()
    set(cli_error "${error}" PARENT_SCOPE)
endfunction()
# The lines of a Level 0 export that match `pattern`: its import roots and
# the records written as items.
set(node_lines "^(import |    node )")
set(operation_lines "^(import |    (@\\[file_id: [0-9]+\\] )?operation |    link |    raw operation )")
function(exported path pattern out)
    string(REPLACE "node " "(${EDITOR_RECTANGLE_PREFIX})?node " pattern "${pattern}")
    file(STRINGS "${path}" lines REGEX "${pattern}")
    without_editor_rectangles(lines "${lines}")
    # A line's own semicolons are escaped in the list; the others part lines.
    string(REPLACE "\\;" "@semicolon@" lines "${lines}")
    string(REPLACE ";" "\n" lines "${lines}")
    string(REPLACE "@semicolon@" ";" lines "${lines}")
    set(${out} "${lines}" PARENT_SCOPE)
endfunction()

set(lib "${SCRATCH}/lib")
run_cli(0 "${lib}" compile --new "${SCRATCH}/demo.nmf" -o "${SCRATCH}/demo.nms")
run_cli(0 "${lib}" compile --new "${SCRATCH}/nest.nmf" -o "${SCRATCH}/nest.nms")

# Without --import every object is a raw record.
run_cli(0 "${lib}" decompile --no-import "${SCRATCH}/demo.nms" -o "${SCRATCH}/raw.nmf")
exported("${SCRATCH}/raw.nmf" "${node_lines}" found)
if(NOT found STREQUAL "")
    message(FATAL_ERROR "A plain export wrote nodes:\n${found}")
endif()

# With it, each instance is one node, and the source rebuilds the file.
run_cli(0 "${lib}" decompile "${SCRATCH}/demo.nms" --import gates -o "${SCRATCH}/demo.back.nmf")
exported("${SCRATCH}/demo.back.nmf" "${node_lines}" found)
set(want "import gates as gates;\n    node a: gates.Gate;\n    node b: gates.Gate;")
if(NOT found STREQUAL want)
    message(FATAL_ERROR "Expected\n${want}\nbut the export has\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms")
run_cli(0 "${lib}" compile "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms"
    -o "${SCRATCH}/demo.again.nms")
run_cli(0 "${lib}" compare "${SCRATCH}/demo.nms" "${SCRATCH}/demo.again.nms")

# The anchored simple pulse graph uses the original names and the same
# declaration and connection syntax as a new script.
file(READ "${SCRATCH}/demo.back.nmf" demo_export)
file(SHA256 "${SCRATCH}/demo.nms" demo_sha)
file(SHA256 "${SCRATCH}/demo.again.nms" demo_again_sha)
set(demo_expected "import gates as gates;\n@[file_id: 1, base_sha256: \"${demo_sha}\"]\n")
string(APPEND demo_expected [=[
script Demo on none {
    in Start;
    in Stop;
    in Go;
    out Finished;
    out Missed;
    node a: gates.Gate;
    node b: gates.Gate;
    link Start -> a.in[0];
    link Stop -> a.in[1];
    link Go -> a.in[2];
    link a.out[0] -> b.in[2];
    link Start -> b.in[0];
    link Stop -> b.in[1];
    link b.out[0] -> Finished;
    link a.out[1] -> Missed;
}

]=])
without_editor_rectangles(demo_topology "${demo_export}")
if(NOT demo_topology STREQUAL demo_expected OR NOT demo_again_sha STREQUAL demo_sha)
    message(FATAL_ERROR "Expected a compact anchored graph and an exact roundtrip:\n${demo_export}")
endif()
run_cli(0 "${lib}" decompile "${SCRATCH}/demo.again.nms" --import gates -o "${SCRATCH}/demo-again.nmf")
file(READ "${SCRATCH}/demo-again.nmf" demo_again_export)
if(NOT demo_again_export STREQUAL demo_export)
    message(FATAL_ERROR "The compact export changed after a roundtrip")
endif()

function(refuse_pulse_change name old new)
    string(REPLACE "${old}" "${new}" changed "${demo_export}")
    if(changed STREQUAL demo_export)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    file(WRITE "${SCRATCH}/pulse-${name}.nmf" "${changed}")
    run_cli(2 "${lib}" check "${SCRATCH}/pulse-${name}.nmf" "${SCRATCH}/demo.nms")
    if(NOT cli_error MATCHES "E_FLOW_PRECONDITION")
        message(FATAL_ERROR "Expected ${name} to fail the base assertions: ${cli_error}")
    endif()
    run_cli(2 "${lib}" compile "${SCRATCH}/pulse-${name}.nmf" "${SCRATCH}/demo.nms"
        -o "${SCRATCH}/demo.again.nms")
    file(SHA256 "${SCRATCH}/demo.again.nms" after)
    if(NOT after STREQUAL demo_sha)
        message(FATAL_ERROR "A failed ${name} assertion overwrote the output")
    endif()
endfunction()
# A script the base anchors by file ID may have another name: the name is
# only what the source calls it, and the file compiles the same.
string(REPLACE "script Demo" "script Renamed" renamed "${demo_export}")
file(WRITE "${SCRATCH}/pulse-renamed.nmf" "${renamed}")
file(WRITE "${SCRATCH}/pulse-same.nmf" "${demo_export}")
run_cli(0 "${lib}" compile "${SCRATCH}/pulse-same.nmf" "${SCRATCH}/demo.nms" -o "${SCRATCH}/demo.same.nms")
run_cli(0 "${lib}" compile "${SCRATCH}/pulse-renamed.nmf" "${SCRATCH}/demo.nms" -o "${SCRATCH}/demo.renamed.nms")
file(SHA256 "${SCRATCH}/demo.same.nms" same_sha)
file(SHA256 "${SCRATCH}/demo.renamed.nms" renamed_sha)
if(NOT same_sha STREQUAL renamed_sha)
    message(FATAL_ERROR "Renaming the script changed the compiled file")
endif()
refuse_pulse_change(wrong-base "${demo_sha}" "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff")
refuse_pulse_change(missing-port "    in Go;\n" "")
refuse_pulse_change(rewired "link Start -> a.in[0];" "link Start -> a.in[1];")
refuse_pulse_change(missing-edge "    link a.out[1] -> Missed;\n" "")
refuse_pulse_change(duplicate-edge "link a.out[1] -> Missed;"
    "link a.out[1] -> Missed;\n    link a.out[1] -> Missed;")
refuse_pulse_change(reordered "link Start -> a.in[0];\n    link Stop -> a.in[1];"
    "link Stop -> a.in[1];\n    link Start -> a.in[0];")

# The native Nop needs no library. Quoted names also work in selectors.
set(native_pulse [=[
script "Pulse Test" on none {
    in "Start Here";
    out Done;
    node "Pass-Through": Nop;
    link "Start Here" -> "Pass-Through".in[0];
    link "Pass-Through".out[0] -> Done;
}
]=])
file(WRITE "${SCRATCH}/native-pulse.nmf" "${native_pulse}")
run_cli(0 "${lib}" compile --new "${SCRATCH}/native-pulse.nmf" -o "${SCRATCH}/native-pulse.nms")
run_cli(0 "${lib}" decompile --no-import "${SCRATCH}/native-pulse.nms" -o "${SCRATCH}/native-pulse.back.nmf")
file(READ "${SCRATCH}/native-pulse.back.nmf" native_export)
file(SHA256 "${SCRATCH}/native-pulse.nms" native_sha)
set(native_expected "@[file_id: 1, base_sha256: \"${native_sha}\"]\n${native_pulse}\n")
without_editor_rectangles(native_topology "${native_export}")
if(NOT native_topology STREQUAL native_expected)
    message(FATAL_ERROR "Expected the anchored native pulse graph:\n${native_export}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/native-pulse.back.nmf" "${SCRATCH}/native-pulse.nms")
run_cli(0 "${lib}" compile "${SCRATCH}/native-pulse.back.nmf" "${SCRATCH}/native-pulse.nms"
    -o "${SCRATCH}/native-pulse.again.nms")
run_cli(0 "${lib}" compare "${SCRATCH}/native-pulse.nms" "${SCRATCH}/native-pulse.again.nms")

# An instance inside another is written by the outer one's node. With only
# the inner block imported, keep it in the original owner's retained body.
run_cli(0 "${lib}" decompile "${SCRATCH}/nest.nms" --import pairs --import gates
    -o "${SCRATCH}/nest.back.nmf")
exported("${SCRATCH}/nest.back.nmf" "${node_lines}" found)
if(NOT found STREQUAL "import pairs as pairs;\n    node p: pairs.Pair;")
    message(FATAL_ERROR "Expected only the outer instance:\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/nest.back.nmf" "${SCRATCH}/nest.nms")
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/nest.nms" --import gates -o "${SCRATCH}/inner.nmf")
exported("${SCRATCH}/inner.nmf" "^(import |        node )" found)
if(NOT found STREQUAL "import gates as gates;\n        node x: gates.Gate;")
    message(FATAL_ERROR "Expected the inner instance:\n${found}")
endif()
file(READ "${SCRATCH}/inner.nmf" inner)
without_editor_rectangles(inner_topology "${inner}")
string(FIND "${inner_topology}" "    graph p {\n        raw self = {" graph)
string(FIND "${inner}" "    link Go -> p.in[2];" parent_link)
if(graph LESS 0 OR parent_link LESS 0)
    message(FATAL_ERROR "The inner instance lost its owner scope or the parent's link")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/inner.nmf" "${SCRATCH}/nest.nms")
run_cli(0 "${lib}" compile "${SCRATCH}/inner.nmf" "${SCRATCH}/nest.nms" -o "${SCRATCH}/inner.again.nms")
run_cli(0 "${lib}" compare "${SCRATCH}/nest.nms" "${SCRATCH}/inner.again.nms")
file(SHA256 "${SCRATCH}/nest.nms" nest_sha)
file(SHA256 "${SCRATCH}/inner.again.nms" rebuilt_sha)
if(NOT nest_sha STREQUAL rebuilt_sha)
    message(FATAL_ERROR "The nested node changed the saved graph")
endif()
run_cli(2 "${SCRATCH}/changed" check "${SCRATCH}/inner.nmf" "${SCRATCH}/nest.nms")
if(NOT cli_error MATCHES "node x at source\\[1\\].records\\[[0-9]+\\].item.records\\[[0-9]+\\] is not an instance")
    message(FATAL_ERROR "Expected the stale nested node to be named: ${cli_error}")
endif()

# An instance named self must coexist with the retained graph's raw self.
file(WRITE "${SCRATCH}/closed.nmf" [=[
import gates as G;
script Closed on none {
    graph Retained {
        setting Options: int = 3;
        local "$flow.retained": int = 0;
        node "self": G.Gate;
    }
}
]=])
run_cli(0 "${lib}" compile --new "${SCRATCH}/closed.nmf" -o "${SCRATCH}/closed.nms")
run_cli(0 "${lib}" decompile "${SCRATCH}/closed.nms" --import gates -o "${SCRATCH}/closed.back.nmf")
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/closed.nms" --import gates -o "${SCRATCH}/closed.exact.nmf")
file(READ "${SCRATCH}/closed.exact.nmf" closed)
without_editor_rectangles(closed_topology "${closed}")
if(NOT closed_topology MATCHES "@\\[file_id: [1-9][0-9]*, raw_name: \"self\"\\] node o_[1-9][0-9]*: gates\\.Gate;")
    message(FATAL_ERROR "Expected an anchored symbol for the nested block named self")
endif()
run_cli(0 "${lib}" decompile --no-import --inline-raw "${SCRATCH}/closed.nms" -o "${SCRATCH}/closed.raw.nmf")
file(SHA256 "${SCRATCH}/closed.nms" closed_sha)
foreach(form IN ITEMS back raw)
    run_cli(0 "${lib}" check "${SCRATCH}/closed.${form}.nmf" "${SCRATCH}/closed.nms")
    run_cli(0 "${lib}" compile "${SCRATCH}/closed.${form}.nmf" "${SCRATCH}/closed.nms"
        -o "${SCRATCH}/closed.${form}.again.nms")
    run_cli(0 "${lib}" compare "${SCRATCH}/closed.nms" "${SCRATCH}/closed.${form}.again.nms")
    file(SHA256 "${SCRATCH}/closed.${form}.again.nms" rebuilt_sha)
    if(NOT closed_sha STREQUAL rebuilt_sha)
        message(FATAL_ERROR "The ${form} retained body changed the saved graph")
    endif()
endforeach()

# A wired instance keeps its exact body and uses a parent link at its pin.
# The unwired instance still fits one node.
run_cli(0 "${lib}" compile --new "${SCRATCH}/wired.nmf" -o "${SCRATCH}/wired.nms")
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/wired.nms" --import lamps -o "${SCRATCH}/wired.back.nmf")
exported("${SCRATCH}/wired.back.nmf" "${node_lines}" found)
if(NOT found STREQUAL "import lamps as lamps;\n    node loose: lamps.Lamp;")
    message(FATAL_ERROR "Expected only the unwired instance:\n${found}")
endif()
run_cli(0 "${lib}" compile "${SCRATCH}/wired.back.nmf" "${SCRATCH}/wired.nms"
    -o "${SCRATCH}/wired.again.nms")
run_cli(0 "${lib}" compare "${SCRATCH}/wired.nms" "${SCRATCH}/wired.again.nms")
file(READ "${SCRATCH}/wired.back.nmf" back)
without_editor_rectangles(back_topology "${back}")
string(FIND "${back_topology}" "    graph wired {\n        raw self = {" wired_graph)
string(FIND "${back}" "    link lit -> wired.pin[0];" wired_link)
if(wired_graph LESS 0 OR wired_link LESS 0)
    message(FATAL_ERROR "Expected the wired Lamp's raw body and its parent link")
endif()
# The raw input named On must retain its direct data source, not just its name.
string(REGEX MATCH "\"raw_name\": bytes\"4f6e\",(\n            [^\n]*)*" pin "${back}")
set(source "\"source\": [{]\n                \"state\": 1,\n                \"id\": [1-9][0-9]*,")
if(NOT pin MATCHES "${source}")
    message(FATAL_ERROR "Missing the wired Lamp input's saved source")
endif()
string(REGEX REPLACE "${source}" "\"source\": {\n                \"state\": 0,\n                \"id\": 0,"
    detached "${pin}")
string(REPLACE "${pin}" "${detached}" wrong "${back}")
file(WRITE "${SCRATCH}/wired.detached.nmf" "${wrong}")
run_cli(2 "${lib}" check "${SCRATCH}/wired.detached.nmf" "${SCRATCH}/wired.nms")
if(NOT cli_error MATCHES "data\\.source\\.state")
    message(FATAL_ERROR "Expected a detached raw input to be refused: ${cli_error}")
endif()

# A block that no longer builds what the file has: the export stays raw and
# a node written for it is refused by name.
set(other "${SCRATCH}/changed")
run_cli(0 "${other}" decompile "${SCRATCH}/demo.nms" --import gates -o "${SCRATCH}/stale.nmf")
file(SHA256 "${SCRATCH}/raw.nmf" raw_sha)
file(SHA256 "${SCRATCH}/stale.nmf" stale_sha)
if(NOT raw_sha STREQUAL stale_sha)
    message(FATAL_ERROR "An export for a changed block is not the plain export")
endif()
run_cli(2 "${other}" check "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms")
if(NOT cli_error MATCHES "node a at source\\[1\\]\\.records\\[[0-9]+\\] is not an instance of gates\\.Gate")
    message(FATAL_ERROR "Expected the stale node to be named: ${cli_error}")
endif()

# A library the path does not have, and --import where nothing is exported.
run_cli(2 "${lib}" decompile "${SCRATCH}/demo.nms" --import absent -o "${SCRATCH}/absent.nmf")
if(NOT cli_error MATCHES "no library has this name: absent")
    message(FATAL_ERROR "Expected an unknown library to be refused: ${cli_error}")
endif()
run_cli(1 "${lib}" check "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms" --import gates)

# Parameter operations (§3.10.18): with --import operations, each is its
# record with the connections of its parameters; one whose types only an
# import of types names stays raw without it. A record that says something
# else, or names an operation the file does not have, is refused.
file(WRITE "${SCRATCH}/ops.nmf" [=[
import operations as O;
import types as T;
script Ops on none {
    local a: time = 1.5s;
    local b: float = 2.0;
    local e: T."3D Entity";
    pout total: float;
    operation sum: O.Addition(time, float) -> time;
    operation root: O."Square Root"(float) -> float;
    operation twice: O.Addition(float, float) -> float;
    operation mouse: O."Get Mouse X"() -> int;
    operation named: O."Get Name"(T."3D Entity") -> str;
    link a -> sum.pin[0];
    link b -> sum.pin[1];
    link b -> root.pin[0];
    link root.pout[0] -> twice.pin[0];
    link root.pout[0] -> twice.pin[1];
    link twice.pout[0] -> total;
    link e -> named.pin[0];
}
]=])
set(operated "\
    @[file_id: 6] operation addition: operations.Addition(time, float) -> time;
    link o_2 -> addition.pin[0];
    link o_3 -> addition.pin[1];
    @[file_id: 10] operation squareRoot: operations.\"Square Root\"(float) -> float;
    link o_3 -> squareRoot.pin[0];
    @[file_id: 14] operation addition_2: operations.Addition(float, float) -> float;
    link squareRoot.pout[0] -> addition_2.pin[0];
    link squareRoot.pout[0] -> addition_2.pin[1];
    link addition_2.pout[0] -> o_5;
    @[file_id: 18] operation getMouseX: operations.\"Get Mouse X\"() -> int;")
run_cli(0 "${lib}" compile --new "${SCRATCH}/ops.nmf" -o "${SCRATCH}/ops.nms")
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/ops.nms" --import operations --import types
    -o "${SCRATCH}/ops.back.nmf")
exported("${SCRATCH}/ops.back.nmf" "${operation_lines}" found)
set(want "import operations as operations;\nimport types as types;\n${operated}
    @[file_id: 22] operation getName: operations.\"Get Name\"(types.\"3D Entity\") -> str;
    link o_4 -> getName.pin[0];")
if(NOT found STREQUAL want)
    message(FATAL_ERROR "Expected\n${want}\nbut the export has\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/ops.back.nmf" "${SCRATCH}/ops.nms")
run_cli(0 "${lib}" compile "${SCRATCH}/ops.back.nmf" "${SCRATCH}/ops.nms"
    -o "${SCRATCH}/ops.again.nms")
run_cli(0 "${lib}" compare "${SCRATCH}/ops.nms" "${SCRATCH}/ops.again.nms")
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/ops.nms" --import operations -o "${SCRATCH}/ops.word.nmf")
exported("${SCRATCH}/ops.word.nmf" "${operation_lines}" found)
set(want "import operations as operations;\n${operated}\n    raw operation o_22 = {")
if(NOT found STREQUAL want)
    message(FATAL_ERROR "Expected\n${want}\nbut the export has\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/ops.word.nmf" "${SCRATCH}/ops.nms")
file(READ "${SCRATCH}/ops.back.nmf" back)
string(REPLACE "Addition(time, float) -> time;" "Addition(time, float) -> float;" wrong "${back}")
file(WRITE "${SCRATCH}/ops.wrong.nmf" "${wrong}")
run_cli(2 "${lib}" check "${SCRATCH}/ops.wrong.nmf" "${SCRATCH}/ops.nms")
if(NOT cli_error MATCHES "mismatch at .*\\[source\\[2\\]\\.records\\[[0-9]+\\]\\.item")
    message(FATAL_ERROR "Expected the changed operation to be found: ${cli_error}")
endif()
# An operation is anchored by file ID, so another name is the source's own.
string(REPLACE "operation getMouseX:" "operation mouseX:" renamed "${back}")
file(WRITE "${SCRATCH}/ops.renamed.nmf" "${renamed}")
run_cli(0 "${lib}" check "${SCRATCH}/ops.renamed.nmf" "${SCRATCH}/ops.nms")
string(REPLACE "@[file_id: 18] operation getMouseX:" "@[file_id: 19] operation getMouseX:" absent "${back}")
file(WRITE "${SCRATCH}/ops.absent.nmf" "${absent}")
run_cli(2 "${lib}" check "${SCRATCH}/ops.absent.nmf" "${SCRATCH}/ops.nms")
if(NOT cli_error MATCHES "operation getMouseX at source\\[2\\]\\.records\\[[0-9]+\\] is not one the base has")
    message(FATAL_ERROR "Expected the unknown operation to be named: ${cli_error}")
endif()

# The same imported signature is shorthand only for the operation whose
# parameter names the catalog would reconstruct. The other has saved names
# from the older convention, even though its types and links are expressible.
file(WRITE "${SCRATCH}/operation-pair.nmf" [=[
import operations as O;
script OperationPair on none {
    local a: int = 17; local b: int = 23;
    pout modern_value: int; pout legacy_value: int;
    operation modern: O.Addition(int, int) -> int;
    operation legacy: O.Addition(int, int) -> int;
    link a -> modern.pin[0]; link b -> modern.pin[1];
    link a -> legacy.pin[0]; link b -> legacy.pin[1];
    link modern.pout[0] -> modern_value;
    link legacy.pout[0] -> legacy_value;
}
]=])
run_cli(0 "${lib}" compile --new "${SCRATCH}/operation-pair.nmf" -o "${SCRATCH}/modern.nms")
execute_process(COMMAND "${LEGACY_OPERATION}" "${DATA_DIR}"
    "${SCRATCH}/modern.nms" "${SCRATCH}/legacy.nms" RESULT_VARIABLE made)
if(NOT made STREQUAL "0")
    message(FATAL_ERROR "Could not write the legacy operation fixture: ${made}")
endif()
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/legacy.nms" --import operations
    -o "${SCRATCH}/legacy.back.nmf")
exported("${SCRATCH}/legacy.back.nmf" "^(import |    (@\\[file_id: [0-9]+\\] )?operation |    raw operation )" found)
if(NOT found MATCHES "^import operations as operations;\n    @\\[file_id: [0-9]+\\] operation addition: operations[.]Addition[(]int, int[)] -> int;\n    raw operation o_[0-9]+ = [{]$")
    message(FATAL_ERROR "Expected only the operation with modern slot names as shorthand:\n${found}")
endif()
file(READ "${SCRATCH}/legacy.back.nmf" back)
foreach(name IN ITEMS 496e31 496e32 4f7574) # In1, In2, Out
    if(NOT back MATCHES "\"raw_name\": bytes\"${name}\"")
        message(FATAL_ERROR "Missing legacy slot name bytes ${name}")
    endif()
endforeach()
run_cli(0 "${lib}" compile "${SCRATCH}/legacy.back.nmf" "${SCRATCH}/legacy.nms"
    -o "${SCRATCH}/legacy.again.nms")
run_cli(0 "${lib}" compare "${SCRATCH}/legacy.nms" "${SCRATCH}/legacy.again.nms")
string(REPLACE "\"raw_name\": bytes\"496e31\"" "\"raw_name\": bytes\"50696e2031\"" wrong "${back}")
file(WRITE "${SCRATCH}/legacy.renamed.nmf" "${wrong}")
run_cli(2 "${lib}" check "${SCRATCH}/legacy.renamed.nmf" "${SCRATCH}/legacy.nms")
if(NOT cli_error MATCHES "data\\.raw_name")
    message(FATAL_ERROR "Expected a renamed legacy slot to be refused: ${cli_error}")
endif()
# Split, a raw record that a readable link names keeps its declaration in
# the readable source, `raw parameter o_N;`, with its body in the companion,
# so the source may rename it, though only everywhere at once.
run_cli(0 "${lib}" decompile "${SCRATCH}/legacy.nms" --import operations -o "${SCRATCH}/legacy.split.nmf")
file(READ "${SCRATCH}/legacy.split.nmf" split)
if(NOT split MATCHES "\n    raw parameter (o_[0-9]+);\n")
    message(FATAL_ERROR "Expected the raw parameter declared in the readable source:\n${split}")
endif()
set(raw_parameter "${CMAKE_MATCH_1}")
string(REGEX REPLACE "([^A-Za-z0-9_])${raw_parameter}([^A-Za-z0-9_])" "\\1first\\2" renamed "${split}")
file(WRITE "${SCRATCH}/legacy.split.renamed.nmf" "${renamed}")
set(companion "${SCRATCH}/legacy.split.raw.nmf")
get_filename_component(companion_name "${companion}" NAME)
string(REPLACE "legacy.split.raw.nmf" "legacy.split.renamed.raw.nmf" companion_name "${companion_name}")
file(COPY_FILE "${companion}" "${SCRATCH}/${companion_name}")
run_cli(0 "${lib}" check "${SCRATCH}/legacy.split.renamed.nmf" "${SCRATCH}/legacy.nms")
# A new decompile keeps the names an edited source gave the saved objects.
run_cli(0 "${lib}" decompile "${SCRATCH}/legacy.nms" --import operations -o "${SCRATCH}/legacy.again.nmf"
    --names-from "${SCRATCH}/legacy.split.renamed.nmf")
file(READ "${SCRATCH}/legacy.again.nmf" again)
if(NOT again MATCHES "\n    raw parameter first;\n" OR again MATCHES "[^A-Za-z0-9_]${raw_parameter}[^A-Za-z0-9_]")
    message(FATAL_ERROR "Expected the new decompile to call the raw parameter first:\n${again}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/legacy.again.nmf" "${SCRATCH}/legacy.nms")
run_cli(1 "${lib}" decompile "${SCRATCH}/legacy.nms" --view --names-from "${SCRATCH}/legacy.split.renamed.nmf")
string(REPLACE "raw parameter ${raw_parameter};" "raw parameter first;" half "${split}")
file(WRITE "${SCRATCH}/legacy.split.half.nmf" "${half}")
string(REPLACE "legacy.split.renamed.raw.nmf" "legacy.split.half.raw.nmf" companion_name "${companion_name}")
file(COPY_FILE "${companion}" "${SCRATCH}/${companion_name}")
run_cli(2 "${lib}" check "${SCRATCH}/legacy.split.half.nmf" "${SCRATCH}/legacy.nms")
if(NOT cli_error MATCHES "mismatch at")
    message(FATAL_ERROR "Expected a raw parameter renamed in its declaration only to be refused: ${cli_error}")
endif()

# A connected retained graph can name its verified operations and their
# links while other records, including unverified operations, stay raw.
file(WRITE "${SCRATCH}/retained-ops.nmf" [=[
import gates as G;
import operations as O;
script RetainedOperations on none {
    in Start; out Done;
    local base: int = 17;
    pout result: int;
    graph Compute {
        in Start; out Done;
        pin Value: int;
        pout Sum: int; pout Also: int;
        local constant: int = 23;
        setting Options: int = 3;
        node dormant: G.Gate;
        operation add: O.Addition(int, int) -> int;
        operation twice: O.Addition(int, int) -> int;
        link Value -> twice.pin[0];
        link Value -> twice.pin[1];
        link twice.pout[0] -> add.pin[0];
        link constant -> add.pin[1];
        link add.pout[0] -> Also;
        link add.pout[0] -> Sum;
        link Start -> Done;
    }
    link Start -> Compute.in[0];
    link Compute.out[0] -> Done;
    link base -> Compute.pin[0];
    link Compute.pout[0] -> result;
}
]=])
run_cli(0 "${lib}" compile --new "${SCRATCH}/retained-ops.nmf" -o "${SCRATCH}/retained-ops.nms")
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/retained-ops.nms" --import gates --import operations
    -o "${SCRATCH}/retained-ops.back.nmf")
file(READ "${SCRATCH}/retained-ops.back.nmf" back)
without_editor_rectangles(back_topology "${back}")
foreach(line IN ITEMS
        "    graph Compute {\n        raw self = {"
        "        node dormant: gates.Gate;"
        "    link Start -> Compute.in[0];"
        "    link Compute.out[0] -> Done;"
        "    link base -> Compute.pin[0];"
        "    link Compute.pout[0] -> result;")
    string(FIND "${back_topology}" "${line}" found)
    if(found LESS 0)
        message(FATAL_ERROR "Missing ${line} in the operation graph export")
    endif()
endforeach()
exported("${SCRATCH}/retained-ops.back.nmf" "^        ((@\\[file_id: [0-9]+\\] )?operation |link )" found)
if(NOT found MATCHES
        "@\\[file_id: ([0-9]+)\\] operation (addition): operations[.]Addition[(]int, int[)] -> int;\n        link (addition_2)[.]pout.*@\\[file_id: ([0-9]+)\\] operation addition_2:")
    message(FATAL_ERROR "Expected a nested operation reading another operation's output:\n${found}")
endif()
set(add_id "${CMAKE_MATCH_1}")
set(add "${CMAKE_MATCH_2}")
set(twice "${CMAKE_MATCH_3}")
set(twice_id "${CMAKE_MATCH_4}")
set(want [=[
        @[file_id: @add_id@] operation @add@: operations.Addition(int, int) -> int;
        link @twice@.pout[0] -> @add@.pin[0];
        link o_12 -> @add@.pin[1];
        link @add@.pout[0] -> o_11;
        link @add@.pout[0] -> o_10;
        @[file_id: @twice_id@] operation @twice@: operations.Addition(int, int) -> int;
        link o_9 -> @twice@.pin[0];
        link o_9 -> @twice@.pin[1];]=])
string(CONFIGURE "${want}" want @ONLY)
if(NOT found STREQUAL want)
    message(FATAL_ERROR "Expected nested operations and links in saved order:\n${found}")
endif()
string(REPLACE "@[file_id: ${twice_id}] operation ${twice}:" "@[file_id: 4294967295] operation o_4294967295:" wrong "${back}")
file(WRITE "${SCRATCH}/retained-ops.absent.nmf" "${wrong}")
run_cli(2 "${lib}" check "${SCRATCH}/retained-ops.absent.nmf" "${SCRATCH}/retained-ops.nms")
if(NOT cli_error MATCHES
        "operation o_4294967295 at source\\[2\\]\\.records\\[[0-9]+\\]\\.item\\.records\\[[0-9]+\\] is not one the base has")
    message(FATAL_ERROR "Expected the missing nested operation to be named: ${cli_error}")
endif()
string(REPLACE "link ${add}.pout[0] -> o_11;" "link ${add}.pout[0] -> o_10;" wrong "${back}")
file(WRITE "${SCRATCH}/retained-ops.wrong.nmf" "${wrong}")
run_cli(2 "${lib}" check "${SCRATCH}/retained-ops.wrong.nmf" "${SCRATCH}/retained-ops.nms")
if(NOT cli_error MATCHES "mismatch at .*\\[source\\[2\\]\\.records\\[[0-9]+\\]\\.item\\.records\\[[0-9]+\\]\\.item")
    message(FATAL_ERROR "Expected the changed nested link to be refused: ${cli_error}")
endif()

# The second operation has old slot names. The modern one must link to its
# retained raw output record, which has a different symbol from the operation.
set(legacy_id "${twice_id}")
execute_process(COMMAND "${LEGACY_OPERATION}" "${DATA_DIR}"
    "${SCRATCH}/retained-ops.nms" "${SCRATCH}/retained-ops-legacy.nms" "${legacy_id}" RESULT_VARIABLE made)
if(NOT made STREQUAL "0")
    message(FATAL_ERROR "Could not write the nested legacy operation fixture: ${made}")
endif()
run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/retained-ops-legacy.nms" --import gates --import operations
    -o "${SCRATCH}/retained-ops-legacy.back.nmf")
file(READ "${SCRATCH}/retained-ops-legacy.back.nmf" legacy)
if(NOT legacy MATCHES "        raw operation o_${twice_id} = [{]"
        OR NOT legacy MATCHES "        link (o_[0-9]+) -> ${add}[.]pin\\[0\\];")
    message(FATAL_ERROR "Expected a link from the legacy operation's retained raw output")
endif()
set(raw_output "${CMAKE_MATCH_1}")
if(raw_output STREQUAL "o_${twice_id}" OR NOT legacy MATCHES "        raw parameter ${raw_output} = [{]")
    message(FATAL_ERROR "Missing raw parameter ${raw_output} for the legacy operation's output")
endif()

run_cli(0 "${lib}" decompile --inline-raw "${SCRATCH}/retained-ops.nms" --import gates
    -o "${SCRATCH}/retained-ops.raw.nmf")
foreach(form IN ITEMS retained-ops.back retained-ops-legacy.back retained-ops.raw)
    string(REGEX REPLACE "[.][^.]+$" "" base "${form}")
    run_cli(0 "${lib}" check "${SCRATCH}/${form}.nmf" "${SCRATCH}/${base}.nms")
    run_cli(0 "${lib}" compile "${SCRATCH}/${form}.nmf" "${SCRATCH}/${base}.nms"
        -o "${SCRATCH}/${form}.again.nms")
    run_cli(0 "${lib}" compare "${SCRATCH}/${base}.nms" "${SCRATCH}/${form}.again.nms")
    file(SHA256 "${SCRATCH}/${base}.nms" base_sha)
    file(SHA256 "${SCRATCH}/${form}.again.nms" rebuilt_sha)
    if(NOT base_sha STREQUAL rebuilt_sha)
        message(FATAL_ERROR "The ${form} retained operation body changed the saved graph")
    endif()
endforeach()
