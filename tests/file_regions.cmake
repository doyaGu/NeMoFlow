include("${CMAKE_CURRENT_LIST_DIR}/saved_countdowns.cmake")
# Managed regions through the command line: overlays compiled onto a small
# base, then compiled again on top of their own result.
file(REMOVE_RECURSE "${SCRATCH}")
file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

# Run the CLI in the scratch directory and require its exit status. A third
# argument is a pattern its output has to match.
function(run code)
    set(arguments ${ARGN})
    list(FIND arguments MATCHES at)
    set(pattern "")
    if(NOT at EQUAL -1)
        math(EXPR next "${at} + 1")
        list(GET arguments ${next} pattern)
        list(SUBLIST arguments 0 ${at} arguments)
    endif()
    execute_process(COMMAND "${CLI}" --library "${LIBRARY}" ${arguments} WORKING_DIRECTORY "${SCRATCH}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL code)
        message(SEND_ERROR "nemoflow ${arguments}: expected ${code}, got ${result}\n${output}${error}")
    endif()
    if(pattern AND NOT "${output}${error}" MATCHES "${pattern}")
        message(SEND_ERROR "nemoflow ${arguments}: expected '${pattern}'\n${output}${error}")
    endif()
endfunction()
function(managed code source base output)
    run(${code} compile ${source} ${base} -o ${output} --managed ${ARGN})
endfunction()
function(same_file a b)
    file(SHA256 "${SCRATCH}/${a}" left)
    file(SHA256 "${SCRATCH}/${b}" right)
    if(NOT left STREQUAL right)
        message(SEND_ERROR "${a} and ${b} differ")
    endif()
endfunction()
function(fixture_ids out graph)
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${SCRATCH}/${graph}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE ids OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not read saved IDs for ${ARGN} from ${graph}")
    endif()
    set(${out} "${ids}" PARENT_SCOPE)
endfunction()
# Export paths get their own generation IDs even for identical ledger state.
function(same_region_state a b)
    file(READ "${SCRATCH}/${a}.flow-map.json" left)
    file(READ "${SCRATCH}/${b}.flow-map.json" right)
    string(JSON left REMOVE "${left}" generation)
    string(JSON right REMOVE "${right}" generation)
    if(NOT left STREQUAL right)
        message(SEND_ERROR "${a} and ${b} have different region ledgers")
    endif()
endfunction()
# The ledger of a managed graph: its kind and, per region, its name and state.
# The text of each region is left in region_<its name as an identifier>.
function(ledger graph)
    file(READ "${SCRATCH}/${graph}.flow-map.json" map)
    file(READ "${SCRATCH}/${graph}.flow-commit.json" manifest)
    string(JSON manifest_schema GET "${manifest}" schema)
    string(JSON language GET "${manifest}" language)
    if(NOT manifest_schema EQUAL 3 OR NOT language STREQUAL "0.5")
        message(FATAL_ERROR "${graph}: unexpected manifest schema ${manifest_schema}")
    endif()
    string(JSON actual GET "${map}" kind)
    string(JSON schema GET "${map}" schema)
    if(NOT actual STREQUAL "regions.v49" OR NOT schema EQUAL 49)
        message(SEND_ERROR "${graph}: unexpected ledger ${actual}, schema ${schema}")
    endif()
    string(JSON count LENGTH "${map}" regions)
    set(regions "")
    if(count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(i RANGE ${last})
            string(JSON layout GET "${map}" regions ${i} layout)
            if(NOT layout STREQUAL "dag.v1")
                message(FATAL_ERROR "${graph}: unexpected region layout ${layout}")
            endif()
            string(JSON name GET "${map}" regions ${i} name)
            string(JSON state GET "${map}" regions ${i} state)
            string(JSON text GET "${map}" regions ${i} region_source)
            list(APPEND regions "${name}=${state}")
            string(MAKE_C_IDENTIFIER "${name}" id)
            set(region_${id} "${text}" PARENT_SCOPE)
        endforeach()
    endif()
    # The ledger orders regions by their keys, not by where they are written.
    set(expected ${ARGN})
    list(SORT regions)
    list(SORT expected)
    if(NOT "${regions}" STREQUAL "${expected}")
        message(SEND_ERROR "${graph}: expected regions '${expected}', got '${regions}'")
    endif()
endfunction()

# Two relays, each feeding a graph: two edges an overlay can replace.
file(WRITE "${SCRATCH}/base.nmf" [=[
script Main {
    in Start;
    node Source: Nop { in In; out Out; }
    graph Target {
        in In; out Out;
        node inner: Nop { in In; out Out; }
        In -> inner.in[0]; inner.out[0] -> Out;
    }
    node Source2: Nop { in In; out Out; }
    graph Target2 {
        in In; out Out;
        node inner: Nop { in In; out Out; }
        In -> inner.in[0]; inner.out[0] -> Out;
    }
    Start -> Source.in[0]; Source.out[0] -> Target.in[0];
    Start -> Source2.in[0]; Source2.out[0] -> Target2.in[0];
}
]=])
run(0 compile --new base.nmf -o base.nms)

set(first [=[
    ref src: node<Nop> = path("Source"); ref dst: graph = path("Target");
    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;
]=])
set(first_wires "    src.out[0] -> bridge.in[0]; bridge.out[0] -> dst.in[0];\n")
set(relay [=[
    graph bridge {
        in Activate; out Done;
        node relay: Nop { in In; out Out; }
        Activate -> relay.in[0]; relay.out[0] -> Done;
    }
]=])
# The second region names its boundary ports by label.
set(second [=[
    ref src2: node<Nop> = path("Source2"); ref dst2: graph = path("Target2");
    ref old2: edge = edge(src2.out[0], dst2.in[0], initial_delay: 0, current_delay: 0); delete old2;
    graph bridge2 {
        in Activate; out Done;
        node a: Nop { in In; out Out; }
        node b: Nop { in In; out Out; }
        Activate -> a.in[0]; a.out[0] -> b.in[0]; b.out[0] -> Done;
    }
    src2.out[0] -> bridge2.in["Activate"]; bridge2.out["Done"] -> dst2.in[0];
]=])
set(SCRIPT Main)
function(overlay file body)
    file(WRITE "${SCRATCH}/${file}" "${HEAD}overlay Edit for script(\"${SCRIPT}\") {\n${body}}\n")
endfunction()

# ---- One bridge: the single-region ledger --------------------------------
overlay(bridge.nmf "${first}${relay}${first_wires}")
string(REPLACE "relay" "hop" renamed "${relay}")
string(REPLACE "Activate" "Go" renamed "${renamed}")
overlay(renamed.nmf "${first}${renamed}${first_wires}")
overlay(empty.nmf "")
managed(0 bridge.nmf base.nms one.nms MATCHES "region created")
ledger(one.nms bridge=active)
run(0 check bridge.nmf base.nms)
run(0 check bridge.nmf base.nms --managed)
run(0 compile bridge.nmf base.nms -o plain.nms MATCHES "1 changed, 10 created, 1 deleted")
fixture_ids(plain_owners plain.nms Main Source Target)
fixture_ids(managed_owners one.nms Main Source Target)
if(NOT plain_owners STREQUAL managed_owners)
    message(FATAL_ERROR "Managed compile changed the original owner or endpoint IDs")
endif()

set(nop_selector [=[prototype<guid"302561c4-0d282980">]=])
string(REPLACE "node<Nop>" "node<${nop_selector}>" first_guid "${first}")
string(REPLACE "relay: Nop" "relay: ${nop_selector}" relay_guid "${relay}")
overlay(bridge-guid.nmf "${first_guid}${relay_guid}${first_wires}")
run(0 check bridge-guid.nmf base.nms)
run(0 compile bridge-guid.nmf base.nms -o bridge-guid.nms)
same_file(plain.nms bridge-guid.nms)
managed(0 bridge-guid.nmf base.nms bridge-guid-managed.nms MATCHES "region created")
ledger(bridge-guid-managed.nms bridge=active)
same_file(one.nms bridge-guid-managed.nms)
managed(0 bridge-guid.nmf bridge-guid-managed.nms bridge-guid-again.nms MATCHES "region reused")
same_file(bridge-guid-managed.nms bridge-guid-again.nms)
overlay(ref-guid.nmf [=[ref src: node<prototype<guid"302561c4-0d282980">> = path("Source");]=])
run(0 check ref-guid.nmf base.nms)
string(REPLACE "302561c4-0d282980" "15151652-aeefffd5" wrong_guid "${first_guid}")
overlay(bridge-wrong-guid.nmf "${wrong_guid}${relay_guid}${first_wires}")
run(2 compile bridge-wrong-guid.nmf base.nms -o bridge-guid.nms MATCHES "prototype/version/port catalog mismatch")
same_file(plain.nms bridge-guid.nms)

# Roundtrip the origin with the anchor split over two attribute groups.
run(0 decompile base.nms -o base-exact.nmf)
file(READ "${SCRATCH}/base-exact.nmf" exact)
string(REGEX REPLACE "(@\\[file_id: [0-9]+), base_sha256:" "\\1]\n/* origin */ @[base_sha256:"
       split_exact "${exact}")
if(split_exact STREQUAL exact)
    message(FATAL_ERROR "Expected a combined anchor in the base export")
endif()
file(WRITE "${SCRATCH}/base-split.nmf" "${split_exact}")
run(0 check base-split.nmf base.nms)
run(0 compile base-split.nmf base.nms -o base-split.nms)
same_file(base.nms base-split.nms)
# Either object named inner suffices. Both are outside the direct-child scope.
fixture_ids(ids base.nms Main Source Target inner)
list(GET ids 0 root_id)
list(GET ids 1 src_id)
list(GET ids 2 dst_id)
list(GET ids 3 nested_id)
file(SHA256 "${SCRATCH}/base.nms" origin)
set(HEAD "@[base_sha256: \"${origin}\"]\n")
string(REPLACE "path(\"Source\")" "path(file_id: ${src_id})" first_ids "${first}")
string(REPLACE "path(\"Target\")" "path(file_id: ${dst_id})" first_ids "${first_ids}")
set(bridge_ids "${first_ids}${relay}${first_wires}")
file(WRITE "${SCRATCH}/bridge-ids.nmf" "${HEAD}overlay Edit for script(file_id: ${root_id}) {\n${bridge_ids}}\n")
run(0 compile bridge-ids.nmf base.nms -o by-id.nms)
same_file(plain.nms by-id.nms)
managed(0 bridge-ids.nmf base.nms by-id-managed.nms MATCHES "region created")
same_file(one.nms by-id-managed.nms)
managed(0 bridge-ids.nmf by-id-managed.nms by-id-again.nms MATCHES "region reused")
same_file(by-id-managed.nms by-id-again.nms)
file(WRITE "${SCRATCH}/empty-id.nmf" "${HEAD}overlay Edit for script(file_id: ${root_id}) {}\n")
managed(0 empty-id.nmf one.nms kept-by-id.nms MATCHES "region reused")
same_file(one.nms kept-by-id.nms)
managed(0 empty.nmf by-id-managed.nms kept-by-name.nms MATCHES "region reused")
same_file(by-id-managed.nms kept-by-name.nms)
file(WRITE "${SCRATCH}/empty-id-no-digest.nmf" "overlay Edit for script(file_id: ${root_id}) {}\n")
managed(2 empty-id-no-digest.nmf by-id-managed.nms no.nms MATCHES "requires the origin base_sha256")
file(WRITE "${SCRATCH}/not-root.nmf" "${HEAD}overlay Edit for script(file_id: ${src_id}) {\n${bridge_ids}}\n")
run(2 compile not-root.nmf base.nms -o no.nms MATCHES "script selector must match exactly one root")
string(REPLACE "path(file_id: ${src_id})" "path(file_id: ${nested_id})" nested "${bridge_ids}")
overlay(nested-id.nmf "${nested}")
run(2 compile nested-id.nmf base.nms -o no.nms MATCHES "unique direct-child ref required")
string(REPLACE "path(file_id: ${src_id})" "file_id(${src_id})" legacy "${bridge_ids}")
overlay(legacy-id.nmf "${legacy}")
run(2 compile legacy-id.nmf base.nms -o no.nms)
unset(HEAD)
overlay(unanchored-id.nmf "${bridge_ids}")
run(2 compile unanchored-id.nmf base.nms -o no.nms MATCHES "requires the origin base_sha256")
set(HEAD "@[base_sha256: \"${origin}\\u0000suffix\"]\n")
overlay(truncated-digest.nmf "${bridge_ids}")
run(2 compile truncated-digest.nmf base.nms -o no.nms MATCHES "E_FLOW_SYNTAX")
foreach(attr IN ITEMS "base_sha256: 3" "base_sha256: none" "base_sha256: \"xyz\""
                      "priority: 1" "guid: guid\"12345678-11111111\"")
    set(HEAD "@[${attr}]\n")
    overlay(wrong-attr.nmf "${first}${relay}${first_wires}")
    run(2 check wrong-attr.nmf base.nms --managed MATCHES "E_FLOW_SYNTAX")
    managed(2 wrong-attr.nmf base.nms rejected.nms --emit-patch rejected.patch.json MATCHES "E_FLOW_SYNTAX")
    if(EXISTS "${SCRATCH}/rejected.nms" OR EXISTS "${SCRATCH}/rejected.patch.json")
        message(FATAL_ERROR "Invalid overlay attribute published output")
    endif()
endforeach()
unset(HEAD)
string(REPLACE "path(\"Source\")" "path([\"Target\", \"inner\"])" nested_source "${first}")
overlay(nested-endpoint.nmf "${nested_source}${relay}${first_wires}")
run(2 compile nested-endpoint.nmf base.nms -o no.nms MATCHES "region endpoints must belong to the same saved parent graph")

file(WRITE "${SCRATCH}/paths-source.nmf" [=[
script Main {
    in Start;
    node Source: Nop;
    node Source2: Nop;
    graph Target2 { in In; out Out; In -> Out; }
    graph "Locator/Group" {
        node FirstWait: Nop;
        node SecondWait: Identity;
        graph "Forward/Test" { node Raw: Nop; }
    }
    Start -> Source.in[0];
    Start -> Source2.in[0];
    Source2.out[0] -> Target2.in[0];
}
]=])
run(0 compile --new paths-source.nmf -o paths-source.nms)
fixture_ids(paths_ids paths-source.nms Source2)
execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${SCRATCH}/paths-source.nms" --rename-behaviors
    "${SCRATCH}/paths-base.nms" Source2 Source FirstWait Wait SecondWait Wait Raw hex:ff81
    RESULT_VARIABLE paths_status)
if(NOT paths_status EQUAL 0)
    message(FATAL_ERROR "Could not save the nested and duplicate-name path fixture")
endif()

set(path_refs [=[
    ref firstWait: node<Nop> = path(["Locator/Group", { name: "Wait", occurrence: 0 }]);
    ref secondWait: node<Identity> = path(["Locator/Group", { name: "Wait", occurrence: 1 }]);
    ref rawNode: node<Nop> = path(["Locator/Group", "Forward/Test", { raw_name: bytes"ff81" }]);
]=])
overlay(paths-assert.nmf "${path_refs}")
run(0 check paths-assert.nmf paths-base.nms)
run(0 compile paths-assert.nmf paths-base.nms -o paths-asserted.nms --require-schedule-preserved)
same_file(paths-base.nms paths-asserted.nms)

string(REPLACE "path(\"Source\")" "path({ name: \"Source\", occurrence: 1 })" paths_edge "${first}")
string(REPLACE "path(\"Target\")" "path([\"Target2\"])" paths_edge "${paths_edge}")
overlay(paths-edge.nmf "${paths_edge}${relay}${first_wires}")
run(0 compile paths-edge.nmf paths-base.nms -o paths-edited.nms)
file(SHA256 "${SCRATCH}/paths-base.nms" paths_origin)
set(HEAD "@[base_sha256: \"${paths_origin}\"]\n")
string(REPLACE "path({ name: \"Source\", occurrence: 1 })" "path(file_id: ${paths_ids})" paths_id_edge "${paths_edge}")
overlay(paths-by-id.nmf "${paths_id_edge}${relay}${first_wires}")
unset(HEAD)
run(0 compile paths-by-id.nmf paths-base.nms -o paths-id-edited.nms)
same_file(paths-id-edited.nms paths-edited.nms)

string(REPLACE "\"Locator/Group\"" "Locator" managed_path_refs "${path_refs}")
set(HEAD "const Locator = \"Locator/Group\";\n")
overlay(paths-managed.nmf "${paths_edge}${relay}${first_wires}${managed_path_refs}")
unset(HEAD)
managed(0 paths-managed.nmf paths-base.nms paths-managed.nms --emit-patch paths.patch.json MATCHES "region created")
run(0 apply-patch paths.patch.json paths-base.nms -o paths-replayed.nms MATCHES "patch replay matched")
same_file(paths-managed.nms paths-replayed.nms)
managed(0 paths-managed.nmf paths-managed.nms paths-again.nms MATCHES "region reused")
same_file(paths-managed.nms paths-again.nms)

string(REPLACE "{ name: \"Wait\", occurrence: 1 }" "\"Wait\"" ambiguous_paths "${path_refs}")
overlay(paths-ambiguous.nmf "${ambiguous_paths}")
run(2 check paths-ambiguous.nmf paths-base.nms MATCHES "path segment 2 does not select one saved child")
string(REPLACE "occurrence: 1" "occurrence: 2" missing_paths "${path_refs}")
overlay(paths-missing.nmf "${missing_paths}")
run(2 check paths-missing.nmf paths-base.nms MATCHES "path segment 2 does not select one saved child")
run(2 compile paths-missing.nmf paths-base.nms -o paths-asserted.nms MATCHES "E_FLOW_BINDING")
same_file(paths-base.nms paths-asserted.nms)
string(REPLACE "occurrence: 1" "occurrence: 0" wrong_type "${path_refs}")
overlay(paths-wrong-type.nmf "${wrong_type}")
run(2 check paths-wrong-type.nmf paths-base.nms MATCHES "ref type/catalog mismatch")
string(REPLACE "bytes\"ff81\"" "bytes\"ff0081\"" nul_paths "${path_refs}")
overlay(paths-nul.nmf "${nul_paths}")
run(2 check paths-nul.nmf paths-base.nms MATCHES "malformed path selector")

# The layout of a nested graph is saved on the script. The same overlay
# can also edit a file that has no saved route for the nested graph.
file(WRITE "${SCRATCH}/nested-source.nmf" [=[
script Main {
    in Start; out Done;
    graph Outer {
        in In; out Out;
        node Source: Nop;
        graph Target { in In; out Out; In -> Out; }
        In -> Source.in[0];
        Source.out[0] -> Target.in[0];
        Target.out[0] -> Out;
    }
    graph Unchanged { node Idle: Nop; }
    Start -> Outer.in[0];
    Outer.out[0] -> Done;
}
]=])
run(0 compile --new nested-source.nmf -o nested-routed.nms)
string(REPLACE "path(\"Source\")" "path([\"Outer\", \"Source\"])" nested_refs "${first}")
string(REPLACE "path(\"Target\")" "path([\"Outer\", \"Target\"])" nested_refs "${nested_refs}")
overlay(nested-bridge.nmf "${nested_refs}${relay}${first_wires}")
run(0 check nested-bridge.nmf nested-routed.nms MATCHES "2 changed, 10 created, 1 deleted.*Layout: one routed edge split")
managed(0 nested-bridge.nmf nested-routed.nms nested-routed-edit.nms --emit-patch nested-routed.patch.json)
run(0 apply-patch nested-routed.patch.json nested-routed.nms -o nested-routed-replayed.nms
    MATCHES "patch replay matched")
same_file(nested-routed-edit.nms nested-routed-replayed.nms)
execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${SCRATCH}/nested-routed.nms" --without-layout
    Main "${SCRATCH}/nested-base.nms" RESULT_VARIABLE nested_status)
if(NOT nested_status EQUAL 0)
    message(FATAL_ERROR "Could not save the unrouted nested fixture")
endif()
run(0 check nested-bridge.nmf nested-base.nms MATCHES "unknown [(]nested_context[)]")
run(0 compile nested-bridge.nmf nested-base.nms -o nested-plain.nms MATCHES "1 changed, 10 created, 1 deleted")
run(2 compile nested-bridge.nmf nested-base.nms -o nested-plain.nms --require-schedule-preserved
    MATCHES "E_SCHEDULE_INTERFERENCE.*nested_context")
managed(0 nested-bridge.nmf nested-base.nms nested-edit.nms --emit-patch nested.patch.json MATCHES "region created")
run(0 check nested-bridge.nmf nested-edit.nms --managed)
ledger(nested-edit.nms bridge=active)
fixture_ids(nested_ids nested-base.nms Main Outer)
list(GET nested_ids 0 nested_script)
list(GET nested_ids 1 nested_owner)
file(READ "${SCRATCH}/nested-edit.nms.flow-map.json" nested_map)
string(JSON script_id GET "${nested_map}" regions 0 script_file_id)
string(JSON owner_id GET "${nested_map}" regions 0 owner_file_id)
if(NOT script_id EQUAL nested_script OR NOT owner_id EQUAL nested_owner)
    message(FATAL_ERROR "The nested region must retain separate script and parent identities")
endif()
run(0 apply-patch nested.patch.json nested-base.nms -o nested-replayed.nms MATCHES "patch replay matched")
same_file(nested-edit.nms nested-replayed.nms)
managed(0 nested-bridge.nmf nested-edit.nms nested-again.nms MATCHES "region reused")
same_file(nested-edit.nms nested-again.nms)
overlay(nested-drop.nmf "    delete region \"bridge\";\n")
managed(0 nested-drop.nmf nested-routed-edit.nms nested-routed-restored.nms)
same_file(nested-routed.nms nested-routed-restored.nms)
managed(0 nested-drop.nmf nested-edit.nms nested-restored.nms)
same_file(nested-base.nms nested-restored.nms)
ledger(nested-restored.nms bridge=deleted)

string(REPLACE "node relay: Nop { in In; out Out; }"
               "node relay: Nop { in In; out Out; } @[priority: -7] node hop: Nop;" nested_structure "${relay}")
string(REPLACE "relay.out[0] -> Done;"
               "relay.out[0] -> hop.in[0]; hop.out[0] -> Done;" nested_structure "${nested_structure}")
overlay(nested-structure.nmf "${nested_refs}${nested_structure}${first_wires}")
managed(0 nested-structure.nmf nested-base.nms nested-structure.nms --emit-patch nested-structure.patch.json
    MATCHES "region created")
ledger(nested-structure.nms bridge=active)
run(0 apply-patch nested-structure.patch.json nested-base.nms -o nested-structure-replayed.nms
    MATCHES "patch replay matched")
same_file(nested-structure.nms nested-structure-replayed.nms)
managed(0 nested-structure.nmf nested-routed.nms nested-routed-structure.nms
    --emit-patch nested-routed-structure.patch.json MATCHES "region created")
ledger(nested-routed-structure.nms bridge=active)
run(0 apply-patch nested-routed-structure.patch.json nested-routed.nms -o nested-routed-structure-replayed.nms
    MATCHES "patch replay matched")
same_file(nested-routed-structure.nms nested-routed-structure-replayed.nms)
fixture_ids(relay_rect nested-routed-structure-replayed.nms --rectangle Main relay)
fixture_ids(hop_default_rect nested-routed-structure-replayed.nms --rectangle Main hop)
if(NOT relay_rect STREQUAL "80;40;60;32;60;32" OR
   NOT hop_default_rect STREQUAL "240;40;60;32;60;32")
    message(FATAL_ERROR "Expected the new region to be laid out along its pulse links")
endif()

# Insert a node in the first column of that graph. Existing automatic
# positions and identities survive the edit, patch replay and a tombstone.
string(REPLACE "Activate -> relay.in[0];"
    "node Before: Nop; Activate -> Before.in[0]; Before.out[0] -> relay.in[0];"
    nested_grow "${nested_structure}")
overlay(nested-grow.nmf "${nested_refs}${nested_grow}${first_wires}")
managed(0 nested-grow.nmf nested-routed-structure.nms nested-grow.nms --emit-patch nested-grow.patch.json)
run(0 apply-patch nested-grow.patch.json nested-routed-structure.nms -o nested-grow-replayed.nms)
same_file(nested-grow.nms nested-grow-replayed.nms)
fixture_ids(old_role_ids nested-routed-structure.nms relay hop Unchanged)
fixture_ids(new_role_ids nested-grow-replayed.nms relay hop Unchanged)
fixture_ids(relay_after nested-grow-replayed.nms --rectangle Main relay)
fixture_ids(hop_after nested-grow-replayed.nms --rectangle Main hop)
fixture_ids(before_after nested-grow-replayed.nms --rectangle Main Before)
if(NOT old_role_ids STREQUAL new_role_ids OR NOT relay_after STREQUAL relay_rect OR
   NOT hop_after STREQUAL hop_default_rect OR NOT before_after STREQUAL "80;104;60;32;60;32")
    message(FATAL_ERROR "Growing the DAG layout must use a free row and preserve the old positions")
endif()
managed(0 nested-structure.nmf nested-grow.nms nested-shrink.nms)
same_file(nested-routed-structure.nms nested-shrink.nms)
managed(0 nested-grow.nmf nested-shrink.nms nested-regrow.nms)
same_file(nested-grow.nms nested-regrow.nms)
file(READ "${SCRATCH}/nested-grow.patch.json" dag_patch)
string(REPLACE "dag.v1" "unknown-layout" bad_layout_patch "${dag_patch}")
file(WRITE "${SCRATCH}/nested-grow-bad.patch.json" "${bad_layout_patch}")
run(2 apply-patch nested-grow-bad.patch.json nested-routed-structure.nms -o nested-grow-replayed.nms
    MATCHES "malformed, duplicate or unordered region operation")
same_file(nested-grow.nms nested-grow-replayed.nms)

run(0 decompile nested-routed-structure-replayed.nms --inline-raw -o nested-priority.nmf)
file(READ "${SCRATCH}/nested-priority.nmf" nested_priority)
if(NOT nested_priority MATCHES "priority: -7")
    message(FATAL_ERROR "The replay lost the priority of the added node")
endif()
managed(0 nested-drop.nmf nested-routed-structure.nms nested-routed-structure-restored.nms)
same_file(nested-routed.nms nested-routed-structure-restored.nms)

string(REPLACE "graph bridge {" "@[layout: {x: -18.25, y: 173, expanded_width: 320}] graph bridge {"
    nested_layout "${nested_structure}")
string(REPLACE "node hop: Nop;" "@[layout: {x: 16, y: -0.0, width: 72, height: 35}] node hop: Nop;"
    nested_layout "${nested_layout}")
overlay(nested-layout.nmf "${nested_refs}${nested_layout}${first_wires}")
managed(2 nested-layout.nmf nested-base.nms nested-layout-rejected.nms MATCHES "layout needs a file target")
if(EXISTS "${SCRATCH}/nested-layout-rejected.nms")
    message(FATAL_ERROR "A layout without a saved route wrote an output")
endif()
managed(0 nested-layout.nmf nested-routed.nms nested-layout.nms --emit-patch nested-layout.patch.json
    MATCHES "region created")
run(0 apply-patch nested-layout.patch.json nested-routed.nms -o nested-layout-replayed.nms
    MATCHES "patch replay matched")
same_file(nested-layout.nms nested-layout-replayed.nms)
fixture_ids(bridge_rect nested-layout-replayed.nms --rectangle Main bridge)
fixture_ids(hop_rect nested-layout-replayed.nms --rectangle Main hop)
fixture_ids(before_rect nested-routed.nms --rectangle Main Unchanged)
fixture_ids(after_rect nested-layout-replayed.nms --rectangle Main Unchanged)
if(NOT bridge_rect STREQUAL "-18.25;173;60;40;320;120" OR
   NOT hop_rect STREQUAL "16;-0;72;35;60;32" OR NOT before_rect STREQUAL after_rect)
    message(FATAL_ERROR "The replay changed a rectangle outside its declared layout: ${bridge_rect}, ${hop_rect}")
endif()
string(REPLACE "x: -18.25" "x: 71.5" moved_layout "${nested_layout}")
overlay(nested-layout-moved.nmf "${nested_refs}${moved_layout}${first_wires}")
managed(0 nested-layout-moved.nmf nested-layout.nms nested-layout-moved.nms
    --emit-patch nested-layout-moved.patch.json)
run(0 apply-patch nested-layout-moved.patch.json nested-layout.nms -o nested-layout-moved-replayed.nms
    MATCHES "patch replay matched")
same_file(nested-layout-moved.nms nested-layout-moved-replayed.nms)
fixture_ids(ids_before_move nested-layout.nms bridge hop Unchanged)
fixture_ids(ids_after_move nested-layout-moved.nms bridge hop Unchanged)
fixture_ids(rect_after_move nested-layout-moved.nms --rectangle Main bridge)
if(NOT ids_before_move STREQUAL ids_after_move OR NOT rect_after_move STREQUAL "71.5;173;60;40;320;120")
    message(FATAL_ERROR "Moving a managed rectangle must preserve the saved object identities")
endif()
managed(0 nested-drop.nmf nested-layout-moved.nms nested-layout-restored.nms)
same_file(nested-routed.nms nested-layout-restored.nms)

managed(0 bridge.nmf one.nms again.nms MATCHES "region reused")
same_file(one.nms again.nms)
managed(0 empty.nmf one.nms kept.nms MATCHES "region reused")
same_file(one.nms kept.nms)
# The region survives a rename. Its named input follows the same role
# rules as the renamed node, while the unchanged output keeps its ID.
managed(0 renamed.nmf one.nms labels.nms --emit-patch labels.patch.json
    MATCHES "region reused.*Delta: 3 changed, 6 created, 6 deleted")
function(port_id result graph key expected)
    file(READ "${SCRATCH}/${graph}.flow-map.json" map)
    string(JSON roles GET "${map}" regions 0 roles)
    string(JSON count LENGTH "${roles}")
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON role GET "${roles}" ${i} role)
        if(role STREQUAL key)
            string(JSON present GET "${roles}" ${i} present)
            if(NOT present STREQUAL expected)
                message(FATAL_ERROR "Unexpected presence for ${key} in ${graph}")
            endif()
            string(JSON id GET "${roles}" ${i} file_id)
            set(${result} "${id}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    message(FATAL_ERROR "Missing port role ${key} in ${graph}")
endfunction()
port_id(input_before one.nms "graph/input:8:Activate" ON)
port_id(input_reserved labels.nms "graph/input:8:Activate" OFF)
port_id(input_after labels.nms "graph/input:2:Go" ON)
port_id(output_before one.nms "graph/output:4:Done" ON)
port_id(output_after labels.nms "graph/output:4:Done" ON)
if(NOT input_before EQUAL input_reserved OR input_after EQUAL input_before OR
   NOT output_before EQUAL output_after)
    message(FATAL_ERROR "Unexpected port identity after renaming the region input")
endif()
run(0 apply-patch labels.patch.json one.nms -o labels-replayed.nms MATCHES "patch replay matched")
same_file(labels.nms labels-replayed.nms)
same_region_state(labels.nms labels-replayed.nms)
run(2 compare one.nms labels.nms MATCHES "E_FLOW_ORACLE")
run(0 decompile labels.nms -o labels.nmf)
run(0 check labels.nmf labels.nms)
run(0 recover one.nms --dry-run)
managed(0 bridge.nmf base.nms dry.nms --dry-run)
if(EXISTS "${SCRATCH}/dry.nms")
    message(SEND_ERROR "A dry run wrote its output")
endif()
managed(0 bridge.nmf base.nms patched.nms --emit-patch bridge.patch.json)
run(0 apply-patch bridge.patch.json base.nms -o replayed.nms MATCHES "patch replay matched")
same_file(patched.nms replayed.nms)
same_file(one.nms replayed.nms)
same_region_state(one.nms replayed.nms)
file(READ "${SCRATCH}/bridge.patch.json" patch)
string(JSON protocol GET "${patch}" region_protocol)
string(JSON layout GET "${patch}" operations 0 layout)
string(JSON language GET "${patch}" language)
if(NOT language STREQUAL "0.5" OR NOT protocol EQUAL 49 OR NOT layout STREQUAL "dag.v1")
    message(FATAL_ERROR "Unexpected region protocol or layout in the patch")
endif()
string(JSON invalid SET "${patch}" region_protocol 999)
file(WRITE "${SCRATCH}/invalid.patch.json" "${invalid}")
run(2 apply-patch invalid.patch.json base.nms -o replayed.nms MATCHES "invalid schema or region protocol")
string(JSON invalid REMOVE "${patch}" operations 0 layout)
file(WRITE "${SCRATCH}/invalid.patch.json" "${invalid}")
run(2 apply-patch invalid.patch.json base.nms -o replayed.nms MATCHES "malformed, duplicate or unordered")
same_file(one.nms replayed.nms)
same_region_state(one.nms replayed.nms)

# What a bridge may not be, and what its references must name.
set(shape "supported overlay is one exact zero-delay edge")
function(malformed file from to)
    file(READ "${SCRATCH}/bridge.nmf" text)
    string(FIND "${text}" "${from}" at)
    if(at EQUAL -1)
        message(SEND_ERROR "bridge.nmf has no ${from}")
    endif()
    string(REPLACE "${from}" "${to}" text "${text}")
    file(WRITE "${SCRATCH}/${file}" "${text}")
endfunction()
malformed(delayed.nmf "initial_delay: 0, current_delay: 0" "initial_delay: 1, current_delay: 0")
run(2 compile delayed.nmf base.nms -o no.nms MATCHES "no edge matches")
malformed(lingering.nmf "initial_delay: 0, current_delay: 0" "initial_delay: 0, current_delay: 1")
run(2 compile lingering.nmf base.nms -o no.nms MATCHES "no edge matches")

# Both saved delay fields select the precise edge even with shared endpoints.
# Give that edge a highlighted, bent route to exercise layout inversion.
file(READ "${SCRATCH}/base.nmf" delayed_origin)
string(REPLACE "Source.out[0] -> Target.in[0];" [=[
    Source.out[0] -> Target.in[0] delay visits(5) as Timed;
    Source.out[0] -> Target.in[0] delay visits(5) as Other;]=]
    delayed_origin "${delayed_origin}")
file(WRITE "${SCRATCH}/delayed-origin.nmf" "${delayed_origin}")
run(0 compile --new delayed-origin.nmf -o delayed-straight.nms)
save_countdowns("${SCRATCH}/delayed-straight.nms" 5 -2 5 6)
run(0 decompile delayed-straight.nms -o delayed-straight.back.nmf)
file(READ "${SCRATCH}/delayed-straight.back.nmf" delayed_export)
string(REGEX MATCH "@\\[file_id: ([0-9]+)\\] link (wait5) = Source.out\\[0\\] -> Target.in\\[0\\] [{] current_delay: -2, initial_delay: 5" timed "${delayed_export}")
set(timed_id "${CMAKE_MATCH_1}")
set(timed_name "${CMAKE_MATCH_2}")
if(NOT timed)
    message(FATAL_ERROR "Could not find the delayed origin edge")
endif()
execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${SCRATCH}/delayed-straight.nms"
    --bend-route Main "${timed_id}" "${SCRATCH}/delayed-origin.nms" RESULT_VARIABLE bend_status)
if(NOT bend_status EQUAL 0)
    message(FATAL_ERROR "Could not bend the delayed origin route")
endif()
string(REPLACE "initial_delay: 0, current_delay: 0" "initial_delay: 5, current_delay: -2" timed_ref "${first}")
overlay(delayed-bridge.nmf "${timed_ref}${relay}${first_wires}")
managed(0 delayed-bridge.nmf delayed-origin.nms delayed-bridge.nms --emit-patch delayed-bridge.patch.json
    MATCHES "Layout: one routed edge split")
ledger(delayed-bridge.nms bridge=active)
file(READ "${SCRATCH}/delayed-bridge.nms.flow-map.json" timed_map)
string(JSON consumed GET "${timed_map}" regions 0 consumed file_id)
string(JSON initial GET "${timed_map}" regions 0 consumed initial_delay)
string(JSON current GET "${timed_map}" regions 0 consumed current_delay)
if(NOT consumed EQUAL timed_id OR NOT initial EQUAL 5 OR NOT current EQUAL -2)
    message(FATAL_ERROR "The ledger records the wrong delayed edge or overwrote one of its delays")
endif()
run(0 decompile delayed-bridge.nms -o delayed-bridge.back.nmf)
file(READ "${SCRATCH}/delayed-bridge.back.nmf" delayed_export)
if(NOT delayed_export MATCHES "@\\[file_id: ${timed_id}\\] link ${timed_name} = Source.out\\[0\\] -> bridge.in\\[0\\] [{] current_delay: -2, initial_delay: 5" OR
   NOT delayed_export MATCHES "bridge.out\\[0\\] -> Target.in\\[0\\];" OR
   NOT delayed_export MATCHES "link wait5(_[0-9]+)? = Source.out\\[0\\] -> Target.in\\[0\\] [{] current_delay: 6, initial_delay: 5")
    message(FATAL_ERROR "The delayed incoming link, immediate outgoing link, or parallel edge changed")
endif()
managed(0 delayed-bridge.nmf delayed-bridge.nms delayed-again.nms MATCHES "region reused")
same_file(delayed-bridge.nms delayed-again.nms)
run(0 apply-patch delayed-bridge.patch.json delayed-origin.nms -o delayed-replayed.nms MATCHES "patch replay matched")
same_file(delayed-bridge.nms delayed-replayed.nms)
same_region_state(delayed-bridge.nms delayed-replayed.nms)

# Either selector is optional. A partial selector must still be unique.
string(REPLACE ", current_delay: -2" "" incomplete "${timed_ref}")
overlay(delayed-incomplete.nmf "${incomplete}${relay}${first_wires}")
managed(2 delayed-incomplete.nmf delayed-origin.nms no.nms MATCHES "ambiguous edge")
string(REPLACE "initial_delay: 5, " "" partial "${timed_ref}")
overlay(delayed-partial.nmf "${partial}${relay}${first_wires}")
managed(0 delayed-partial.nmf delayed-origin.nms delayed-partial.nms)
same_file(delayed-partial.nms delayed-bridge.nms)
string(REPLACE "current_delay: 6" "current_delay: -2" twins "${delayed_origin}")
file(WRITE "${SCRATCH}/twins.nmf" "${twins}")
run(0 compile --new twins.nmf -o twins.nms)
save_countdowns("${SCRATCH}/twins.nms" 5 -2 5 -2)
managed(2 delayed-bridge.nmf twins.nms no.nms MATCHES "ambiguous edge")

string(REPLACE "current_delay: -2" "current_delay: 3" missing_delay "${timed_ref}")
overlay(delayed-missing.nmf "${missing_delay}${relay}${first_wires}")
managed(2 delayed-missing.nmf delayed-origin.nms delayed-bridge.nms MATCHES "no edge matches the endpoints, file ID and")
string(REPLACE "current_delay: -2" "current_delay: 32768" invalid_delay "${timed_ref}")
overlay(delayed-invalid.nmf "${invalid_delay}${relay}${first_wires}")
managed(2 delayed-invalid.nmf delayed-origin.nms delayed-bridge.nms MATCHES "signed 16-bit")
string(REPLACE "current_delay: -2" "current_delay: 6" other_delay "${timed_ref}")
overlay(delayed-retarget.nmf "${other_delay}${relay}${first_wires}")
managed(2 delayed-retarget.nmf delayed-bridge.nms delayed-bridge.nms MATCHES "reserved region birth slot")
managed(2 delayed-bridge.nmf delayed-origin.nms delayed-bridge.nms --require-schedule-preserved
    MATCHES "E_SCHEDULE_INTERFERENCE.*unknown")
same_file(delayed-bridge.nms delayed-replayed.nms)
same_region_state(delayed-bridge.nms delayed-replayed.nms)

overlay(delayed-drop.nmf [=[delete region "bridge";]=])
managed(0 delayed-drop.nmf delayed-bridge.nms delayed-restored.nms --emit-patch delayed-drop.patch.json)
same_file(delayed-origin.nms delayed-restored.nms)
ledger(delayed-restored.nms bridge=deleted)
run(0 apply-patch delayed-drop.patch.json delayed-bridge.nms -o delayed-drop-replayed.nms MATCHES "patch replay matched")
same_file(delayed-restored.nms delayed-drop-replayed.nms)
same_region_state(delayed-restored.nms delayed-drop-replayed.nms)

malformed(second-input.nmf "bridge.in[0]" "bridge.in[1]")
run(2 compile second-input.nmf base.nms -o no.nms MATCHES "${shape}")
malformed(other-source.nmf "src.out[0] -> bridge" "src.in[0] -> bridge")
run(2 compile other-source.nmf base.nms -o no.nms MATCHES "Expected a pulse out endpoint")
malformed(other-removed.nmf "delete old;" "delete src;")
run(2 compile other-removed.nmf base.nms -o no.nms MATCHES "${shape}")
malformed(typed-relay.nmf "node relay: Nop {" "node relay: Identity {")
run(2 compile typed-relay.nmf base.nms -o no.nms MATCHES "${shape}")
# The edge has to exist: Source has one output.
file(READ "${SCRATCH}/bridge.nmf" text)
string(REPLACE "src.out[0]" "src.out[1]" text "${text}")
file(WRITE "${SCRATCH}/no-port.nmf" "${text}")
run(2 compile no-port.nmf base.nms -o no.nms MATCHES "E_FLOW_BINDING: control port selector must be unique")
run(2 compile --new bridge.nmf -o no.nms MATCHES "E_FLOW_LINK: expected a new document")
string(REPLACE "node<Nop>" "node<bb.Nop>" foreign "${first}")
overlay(foreign.nmf "${foreign}${relay}${first_wires}")
managed(2 foreign.nmf base.nms no.nms MATCHES "E_FLOW_TYPE_NAMESPACE: namespace 'bb'")
string(REPLACE "\"Source\"" "\"Nowhere\"" missing "${first}")
overlay(missing.nmf "${missing}${relay}${first_wires}")
managed(2 missing.nmf base.nms no.nms MATCHES "E_FLOW_BINDING: unique direct-child ref required")
run(2 compile missing.nmf base.nms -o no.nms MATCHES "E_FLOW_BINDING")
string(REPLACE "bridge {" "loose {" loose "${relay}")
overlay(loose.nmf "${first}${relay}${first_wires}${loose}")
managed(2 loose.nmf base.nms no.nms MATCHES "region requires explicit boundary connections")
set(HEAD "@[base_sha256: \"0000000000000000000000000000000000000000000000000000000000000000\"]\n")
overlay(stale.nmf "${first}${relay}${first_wires}")
unset(HEAD)
managed(2 stale.nmf base.nms no.nms MATCHES "E_FLOW_PRECONDITION")
# A reference no region uses is only checked.
set(watch "    ref watch: node<Nop> = path(\"Source2\"); ref far: graph = path(\"Target2\");\n")
overlay(watching.nmf "${first}${relay}${first_wires}${watch}")
managed(0 watching.nmf base.nms watching.nms MATCHES "region created")

# ---- Several regions: the structural ledger ------------------------------
overlay(two.nmf "${first}${relay}${first_wires}${second}")
overlay(drop.nmf "    delete region \"bridge2\";\n")
overlay(stray.nmf "    delete region \"nothing\";\n")
managed(0 two.nmf base.nms two.nms MATCHES "region created")
ledger(two.nms bridge=active bridge2=active)

# An early return ends just one handler. It cannot order two co-delivered pulses.
set(unordered [=[
    graph Worker {
        in Start; in Stop; in Scan; in Pick; reg n: int = 0;
        lifecycle(start: Start, stop: Stop);
        on Scan as scan { for i in 0..5 { n += 1; if i == 2 { return; } } }
        on Pick as pick { if n == 3 { n = 7; return; } }
    }
]=])
string(REPLACE "node relay:" "${unordered} node relay:" conflict "${relay}")
overlay(unordered-exits.nmf "${first}${conflict}${first_wires}")
run(2 check unordered-exits.nmf base.nms --managed MATCHES "E_FLOW_RTL_CONFLICT.*scan and pick access register n")

# A generated pair of Nops takes six roles. 700 pairs fit in one native
# region but two such regions exceed the shared 8192-role budget.
set(rows "generate rows for i in 0..700 { node a: Nop; node b: Nop; }")
string(REPLACE "node relay:" "${rows} node relay:" structural_bank "${relay}")
overlay(structural-bank.nmf "${first}${structural_bank}${first_wires}")
run(0 check structural-bank.nmf base.nms --managed)
set(bank "graph Counter { in Go; out Done; on Go as count { emit Done; } } ${rows}")
string(REPLACE "node relay:" "${bank} node relay:" large_first "${relay}")
string(REPLACE "node a:" "${bank} node a:" large_second "${second}")
overlay(large-bank.nmf "${first}${large_first}${first_wires}")
run(0 check large-bank.nmf base.nms --managed)
overlay(too-many-roles.nmf "${first}${large_first}${first_wires}${large_second}")
managed(2 too-many-roles.nmf base.nms over-budget.nms --emit-patch over-budget.patch.json
    MATCHES "total cumulative role limit exceeded")
if(EXISTS "${SCRATCH}/over-budget.nms" OR EXISTS "${SCRATCH}/over-budget.patch.json")
    message(FATAL_ERROR "An over-budget ledger published a graph or patch")
endif()

string(REPLACE "Activate -> relay.in[0]; relay.out[0] -> Done;"
    "Activate -> relay.in[0]; relay.out[0] -> Done;\n        relay.out[0] -> relay.in[0];"
    cyclic_relay "${relay}")
overlay(control-cycle.nmf "${first}${cyclic_relay}${first_wires}${second}")
run(2 check control-cycle.nmf base.nms --managed MATCHES "E_FLOW_ZERO_DELAY.*relay")
managed(2 control-cycle.nmf base.nms control-cycle.nms MATCHES "E_FLOW_ZERO_DELAY.*relay")
if(EXISTS "${SCRATCH}/control-cycle.nms" OR EXISTS "${SCRATCH}/control-cycle.nms.flow-map.json")
    message(FATAL_ERROR "A rejected control cycle published a managed artifact")
endif()
set(timed [=[
    graph bridge {
        in Activate; out Done;
        node DelayStep: Delayer with { pin "Time to Wait" = 2ms; }
        Activate -> DelayStep.in[0];
        DelayStep.out[0] -> Done;
    }
]=])
overlay(delayer.nmf "${first}${timed}${first_wires}${second}")
run(0 check delayer.nmf base.nms --managed)
string(REPLACE "DelayStep.out[0] -> Done;"
    "DelayStep.out[0] -> Done; DelayStep.out[0] -> DelayStep.in[0];" feedback "${timed}")
overlay(delayer-cycle.nmf "${first}${feedback}${first_wires}${second}")
managed(2 delayer-cycle.nmf base.nms delayer-cycle.nms MATCHES "E_FLOW_ZERO_DELAY.*DelayStep")
if(EXISTS "${SCRATCH}/delayer-cycle.nms" OR EXISTS "${SCRATCH}/delayer-cycle.nms.flow-map.json")
    message(FATAL_ERROR "A Delayer cycle published a managed artifact")
endif()
set(switch [=[
    graph bridge {
        in Activate; out Done;
        node Gate: "Binary Switch" { in In; out True; out False; pin Condition: bool; }
        Activate -> Gate.in[0];
        Gate.out["True"] -> Done;
        Gate.out["False"] -> Gate.in[0];
    }
]=])
overlay(switch-disconnected.nmf "${first}${switch}${first_wires}${second}")
run(0 check switch-disconnected.nmf base.nms --managed)
string(REPLACE "pin Condition: bool;" "pin Condition: bool = false;" switch_connected "${switch}")
overlay(switch-feedback.nmf "${first}${switch_connected}${first_wires}${second}")
managed(2 switch-feedback.nmf base.nms switch-rejected.nms MATCHES "E_FLOW_ZERO_DELAY.*Gate")
if(EXISTS "${SCRATCH}/switch-rejected.nms" OR EXISTS "${SCRATCH}/switch-rejected.nms.flow-map.json")
    message(FATAL_ERROR "Binary Switch feedback published a managed artifact")
endif()
set(identity [=[
    graph bridge {
        in Activate; out Done;
        node Copy: Identity with { pin "pIn 0" = 7.25; }
        Activate -> Copy.in[0];
        Copy.out[0] -> Done;
    }
]=])
overlay(identity.nmf "${first}${identity}${first_wires}${second}")
run(0 check identity.nmf base.nms --managed)
string(REPLACE "Copy.out[0] -> Done;" "Copy.out[0] -> Done; Copy.out[0] -> Copy.in[0];"
    identity_feedback "${identity}")
overlay(identity-feedback.nmf "${first}${identity_feedback}${first_wires}${second}")
managed(2 identity-feedback.nmf base.nms identity-rejected.nms MATCHES "E_FLOW_ZERO_DELAY.*Copy")
if(EXISTS "${SCRATCH}/identity-rejected.nms" OR EXISTS "${SCRATCH}/identity-rejected.nms.flow-map.json")
    message(FATAL_ERROR "Identity feedback published a managed artifact")
endif()
set(kept [=[
    graph bridge {
        in Activate; out Done;
        node Hold: "Keep Active";
        Activate -> Hold.in[0];
        Hold.out[0] -> Done;
    }
]=])
overlay(keep-active.nmf "${first}${kept}${first_wires}${second}")
run(0 check keep-active.nmf base.nms --managed)
string(REPLACE "Hold.out[0] -> Done;" "Hold.out[0] -> Done; Hold.out[0] -> Hold.in[0];"
    kept_feedback "${kept}")
overlay(keep-active-feedback.nmf "${first}${kept_feedback}${first_wires}${second}")
managed(2 keep-active-feedback.nmf base.nms keep-active-rejected.nms MATCHES "E_FLOW_ZERO_DELAY.*Hold")
if(EXISTS "${SCRATCH}/keep-active-rejected.nms" OR EXISTS "${SCRATCH}/keep-active-rejected.nms.flow-map.json")
    message(FATAL_ERROR "Keep Active feedback published a managed artifact")
endif()

set(timer [=[
    graph bridge {
        in Activate; out Done;
        node Clock: Timer with { pin Duration = 2ms; }
        Activate -> Clock.in[0];
        Clock.out[0] -> Done;
    }
]=])
overlay(timer.nmf "${first}${timer}${first_wires}${second}")
run(0 check timer.nmf base.nms --managed)
string(REPLACE "Clock.out[0] -> Done;" "Clock.out[0] -> Done;
        Clock.out[\"Loop Out\"] -> Clock.in[\"Loop In\"];" timer_feedback "${timer}")
overlay(timer-feedback.nmf "${first}${timer_feedback}${first_wires}${second}")
managed(2 timer-feedback.nmf base.nms timer-rejected.nms MATCHES "E_FLOW_ZERO_DELAY.*Clock")
if(EXISTS "${SCRATCH}/timer-rejected.nms" OR EXISTS "${SCRATCH}/timer-rejected.nms.flow-map.json")
    message(FATAL_ERROR "Timer feedback published a managed artifact")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/control_budget_source.cmake")
relay_budget_body(body 4 Activate Done)
set(costly "    graph bridge {\n    in Activate; out Done;\n${body}    }\n")
overlay(relay-budget.nmf "${first}${costly}${first_wires}${second}")
foreach(budget IN ITEMS 59 60)
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${SCRATCH}/base.nms"
        --with-budget ${budget} "${SCRATCH}/budget-${budget}.nms" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not save the Behavior Manager budget ${budget}")
    endif()
endforeach()
managed(0 relay-budget.nmf budget-60.nms budget-fit.nms MATCHES "region created")
managed(2 relay-budget.nmf budget-59.nms budget-rejected.nms
    MATCHES "E_FLOW_BUDGET.*bridge.*61 dequeues.*budget 59 permits 60")
if(EXISTS "${SCRATCH}/budget-rejected.nms" OR EXISTS "${SCRATCH}/budget-rejected.nms.flow-map.json")
    message(FATAL_ERROR "An over-budget region published a managed artifact")
endif()

set(counted [=[
    graph bridge {
        in Activate; out Done;
        node Tally: Counter with { pin Count = 2; }
        node Return: Nop;
        Activate -> Tally.in[0];
        Tally.out["Loop Out"] -> Tally.in["Loop In"];
        Tally.out[0] -> Return.in[0];
        Return.out[0] -> Done;
    }
]=])
overlay(counter-budget.nmf "${first}${counted}${first_wires}${second}")
foreach(budget IN ITEMS 2 3)
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${SCRATCH}/base.nms"
        --with-budget ${budget} "${SCRATCH}/counter-base-${budget}.nms" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not save the Counter fixture with budget ${budget}")
    endif()
endforeach()
managed(0 counter-budget.nmf counter-base-3.nms counter-fit.nms MATCHES "region created")
managed(0 counter-budget.nmf counter-fit.nms counter-fit-again.nms MATCHES "region reused")
same_file(counter-fit.nms counter-fit-again.nms)
managed(2 counter-budget.nmf counter-base-2.nms counter-rejected.nms
    MATCHES "E_FLOW_BUDGET.*bridge.*4 dequeues.*budget 2 permits 3")
if(EXISTS "${SCRATCH}/counter-rejected.nms" OR EXISTS "${SCRATCH}/counter-rejected.nms.flow-map.json")
    message(FATAL_ERROR "An over-budget Counter published a managed artifact")
endif()

set(HEAD "@[base_sha256: \"${origin}\"]\n")
file(WRITE "${SCRATCH}/two-ids.nmf" "${HEAD}overlay Edit for script(file_id: ${root_id}) {\n${bridge_ids}${second}}\n")
unset(HEAD)
managed(0 two-ids.nmf base.nms two-by-id.nms MATCHES "region created")
same_file(two.nms two-by-id.nms)
managed(0 two-ids.nmf two-by-id.nms two-by-id-again.nms MATCHES "region reused")
same_file(two-by-id.nms two-by-id-again.nms)
managed(0 two.nmf two.nms two-again.nms MATCHES "region reused")
same_file(two.nms two-again.nms)
managed(0 drop.nmf two.nms dropped.nms)
ledger(dropped.nms bridge=active bridge2=deleted)
managed(2 stray.nmf two.nms no.nms MATCHES "delete region does not name an owned region")
# An overlay may assert the graph it is compiled onto; the ledger keeps the
# original base, so the next generation still reads its own text.
file(SHA256 "${SCRATCH}/two.nms" current)
set(HEAD "@[base_sha256: \"${current}\"]\n")
overlay(asserting.nmf "${first}${relay}${first_wires}${second}")
# For ID refs the CURRENT digest cannot be restamped to the origin just because
# it is accepted for a name-based overlay.
overlay(asserting-ids.nmf "${bridge_ids}${second}")
unset(HEAD)
managed(2 asserting-ids.nmf two.nms no.nms MATCHES "requires the origin base_sha256")
managed(0 asserting.nmf two.nms asserted.nms MATCHES "region reused")
managed(0 two.nmf asserted.nms asserted-again.nms MATCHES "region reused")
# A region is found by its boundary and by the edge it replaces.
string(REPLACE "-> bridge2.in[\"Activate\"]" "-> bridge2.out[\"Done\"]" inverted "${second}")
string(REPLACE "bridge2.out[\"Done\"] -> dst2" "bridge2.in[\"Activate\"] -> dst2" inverted "${inverted}")
overlay(inverted.nmf "${first}${relay}${first_wires}${inverted}")
managed(2 inverted.nmf base.nms no.nms MATCHES "Expected a pulse in endpoint")
string(REPLACE "edge(src2.out[0], dst2.in[0]," "edge(src2.out[0], dst.in[0]," elsewhere "${second}")
overlay(elsewhere.nmf "${first}${relay}${first_wires}${elsewhere}")
managed(2 elsewhere.nmf base.nms no.nms MATCHES "unbound region endpoint or consumed anchor")
set(SCRIPT Nowhere)
overlay(nowhere.nmf "${first}${relay}${first_wires}${second}")
set(SCRIPT Main)
managed(2 nowhere.nmf base.nms no.nms MATCHES "script selector must match exactly one root")
managed(0 two.nmf dropped.nms restored.nms)
ledger(restored.nms bridge=active bridge2=active)
same_file(two.nms restored.nms)
# Extend a committed ledger with a second region.
managed(0 two.nmf one.nms extended.nms)
ledger(extended.nms bridge=active bridge2=active)
run(2 compile two.nmf base.nms -o no.nms MATCHES "E_FLOW_CAPABILITY")
managed(0 two.nmf base.nms two-patched.nms --emit-patch two.patch.json)
run(0 apply-patch two.patch.json base.nms -o two-replayed.nms MATCHES "patch replay matched")
same_file(two-patched.nms two-replayed.nms)
run(0 decompile two.nms -o two-back.nmf)
run(0 check two-back.nmf two.nms)

# ---- Native nodes and stored values ---------------------------------------
set(identity [=[
    graph bridge {
        in Activate; out Done;
        node id: Identity;
        Activate -> id.in[0]; id.out[0] -> Done;
    }
]=])
overlay(native.nmf "${first}${identity}${first_wires}")
managed(0 native.nmf base.nms native.nms)
ledger(native.nms bridge=active)
# The ledger records the node with the ports its prototype gives it.
if(NOT region_bridge MATCHES "node id: Identity {")
    message(SEND_ERROR "Expected the native node's ports in the region text:\n${region_bridge}")
endif()
managed(0 native.nmf native.nms native-again.nms MATCHES "region reused")
same_file(native.nms native-again.nms)
set(locals [=[
    graph bridge {
        in Activate; out Done;
        local Note: String = "hi"; local Count: Integer = 3;
        node relay: Nop { in In; out Out; }
        Activate -> relay.in[0]; relay.out[0] -> Done;
    }
]=])
overlay(stored.nmf "${first}${locals}${first_wires}")
managed(0 stored.nmf base.nms stored-fresh.nms)
ledger(stored-fresh.nms bridge=active)
managed(0 stored.nmf native.nms stored.nms)
ledger(stored.nms bridge=active)
if(NOT region_bridge MATCHES "local Note: String = \"hi\";")
    message(SEND_ERROR "Expected the stored value in the region text:\n${region_bridge}")
endif()
# Going back to a plain relay keeps the ledger the region has reached.
managed(0 bridge.nmf stored.nms plain-again.nms)
ledger(plain-again.nms bridge=active)

# Resolve both kinds of saved values against an independent origin document.
file(READ "${SCRATCH}/base.nmf" with_seed)
string(REPLACE "in Start;" "in Start; local FixtureSeed: int = 314;" with_seed "${with_seed}")
file(WRITE "${SCRATCH}/storage-base.nmf" "${with_seed}")
run(0 compile --new storage-base.nmf -o storage-base.nms)
fixture_ids(ids storage-base.nms Source FixtureSeed)
list(GET ids 0 storage_src_id)
list(GET ids 1 seed_id)
string(REPLACE "local Count: Integer = 3;" "local Count: int = saved_value(file_id: ${seed_id} + 0);\n        local Ref: Behavior = object(file_id: ${storage_src_id});" saved "${locals}")
overlay(saved-ids.nmf "${first}${saved}${first_wires}")
managed(0 saved-ids.nmf storage-base.nms saved-ids.nms)
managed(0 saved-ids.nmf saved-ids.nms saved-ids-again.nms MATCHES "region reused")
same_file(saved-ids.nms saved-ids-again.nms)
string(REPLACE "saved_value(file_id: ${seed_id} + 0)" "314" literal "${saved}")
overlay(saved-literal.nmf "${first}${literal}${first_wires}")
managed(0 saved-literal.nmf storage-base.nms saved-literal.nms)
same_file(saved-ids.nms saved-literal.nms)
string(REPLACE "local Count: int" "local Count: float" wrong_type "${saved}")
overlay(saved-wrong-type.nmf "${first}${wrong_type}${first_wires}")
managed(2 saved-wrong-type.nmf storage-base.nms no.nms MATCHES "origin value parameter of the exact type")
string(REPLACE "Ref: Behavior" "Ref: \"3D Entity\"" wrong_class "${saved}")
overlay(saved-wrong-class.nmf "${first}${wrong_class}${first_wires}")
managed(2 saved-wrong-class.nmf storage-base.nms no.nms MATCHES "incompatible with its declared object class")
string(REPLACE "saved_value(file_id: ${seed_id} + 0)" "saved_value(${seed_id})" legacy "${saved}")
overlay(saved-legacy.nmf "${first}${legacy}${first_wires}")
managed(2 saved-legacy.nmf storage-base.nms no.nms MATCHES "saved_value")

file(SHA256 "${SCRATCH}/storage-base.nms" storage_sha)
set(HEAD "@[base_sha256: \"${storage_sha}\"]\n")
set(saved_refs "    ref seed: parameter<int> = parameter(file_id: ${seed_id} + 0);\n    ref receiver: object<Behavior> = object(file_id: ${storage_src_id});\n")
string(REPLACE "saved_value(file_id: ${seed_id} + 0)" "seed" aliased "${saved}")
string(REPLACE "object(file_id: ${storage_src_id})" "receiver" aliased "${aliased}")
overlay(saved-refs.nmf "${saved_refs}${first}${aliased}${first_wires}")
managed(0 saved-refs.nmf storage-base.nms saved-refs.nms --emit-patch saved-refs.patch.json)
same_file(saved-ids.nms saved-refs.nms)
run(0 apply-patch saved-refs.patch.json storage-base.nms -o saved-refs-replayed.nms MATCHES "patch replay matched")
same_file(saved-refs.nms saved-refs-replayed.nms)
same_region_state(saved-refs.nms saved-refs-replayed.nms)
string(REPLACE "parameter<int>" "parameter<bool>" bad_ref "${saved_refs}")
overlay(saved-ref-bad-type.nmf "${bad_ref}${first}${aliased}${first_wires}")
managed(2 saved-ref-bad-type.nmf storage-base.nms no.nms MATCHES "exact type")
string(REPLACE "object<Behavior>" "object<\"3D Entity\">" bad_ref "${saved_refs}")
overlay(saved-ref-bad-object.nmf "${bad_ref}${first}${aliased}${first_wires}")
managed(2 saved-ref-bad-object.nmf storage-base.nms no.nms MATCHES "saved object class mismatch")
overlay(saved-ref-delete.nmf "${saved_refs}    delete seed;\n")
managed(2 saved-ref-delete.nmf storage-base.nms no.nms MATCHES "reference is read-only")
unset(HEAD)
overlay(saved-ref-unanchored.nmf "${saved_refs}${first}${aliased}${first_wires}")
managed(2 saved-ref-unanchored.nmf storage-base.nms no.nms MATCHES "requires the origin base_sha256")

# ---- A behavior inside a region --------------------------------------------
set(HEAD [=[
block Toggle {
    in Start; in Stop; in Run; out Done;
    reg seen: bool = false;
    lifecycle(start: Start, stop: Stop);
    on Run as run { seen = !seen; BODY }
}
]=])
set(instance [=[
    graph bridge {
        in Activate; out Done;
        node toggle: Toggle;
        Activate -> toggle.in["Start"]; Activate -> toggle.in["Run"];
        toggle.out["Done"] -> Done;
    }
]=])
set(module "${HEAD}")
string(REPLACE "BODY" "if (seen) { emit Done; }" HEAD "${module}")
overlay(toggle.nmf "${first}${instance}${first_wires}")
string(REPLACE "BODY }" "after wait(2); }\n    timer wait: frames { emit Done; }" HEAD "${module}")
overlay(timed.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 toggle.nmf base.nms toggle.nms MATCHES "Phase 2A")
ledger(toggle.nms bridge=active)
managed(0 toggle.nmf toggle.nms toggle-again.nms MATCHES "region reused")
same_file(toggle.nms toggle-again.nms)

# A managed wire owns its literal and operation roles and closes over the
# expanded region. A connected native pin drops the catalog default.
set(wire_graph [=[
    graph bridge {
        in Activate; out Done;
        local Gate: bool = true;
        local Value: int = 17;
        wire Rest: int = +Value % 3;
        wire Permit: bool = Gate && Rest == 2;
        node Select: "Binary Switch"(pin[0]: Permit);
        Activate -> Select.in[0];
        Select.out[0] -> Done;
    }
]=])
overlay(wire.nmf "${first}${wire_graph}${first_wires}")
managed(0 wire.nmf base.nms wire.nms --emit-patch wire.patch.json)
ledger(wire.nms bridge=active)
if(NOT region_bridge MATCHES "wire Rest: int = [+]Value % 3;" OR
   NOT region_bridge MATCHES "pin Condition: (bool|Boolean);" OR region_bridge MATCHES "Condition: .*=")
    message(FATAL_ERROR "The wire ledger did not close its source with the connected pin: ${region_bridge}")
endif()
managed(0 wire.nmf wire.nms wire-again.nms MATCHES "region reused")
same_file(wire.nms wire-again.nms)
same_region_state(wire.nms wire-again.nms)
file(REMOVE "${SCRATCH}/wire.nmf")
run(0 apply-patch wire.patch.json base.nms -o wire-replayed.nms MATCHES "patch replay matched")
same_file(wire.nms wire-replayed.nms)
same_region_state(wire.nms wire-replayed.nms)

string(REPLACE "&&" "||" changed_wire "${wire_graph}")
overlay(wire-changed.nmf "${first}${changed_wire}${first_wires}")
managed(0 wire-changed.nmf wire.nms wire-changed.nms --emit-patch wire-changed.patch.json)
ledger(wire-changed.nms bridge=active)
run(0 apply-patch wire-changed.patch.json wire.nms -o wire-changed-replayed.nms MATCHES "patch replay matched")
same_file(wire-changed.nms wire-changed-replayed.nms)
same_region_state(wire-changed.nms wire-changed-replayed.nms)

string(REPLACE "+Value % 3" "+Value % 0" invalid_wire "${wire_graph}")
overlay(wire-invalid.nmf "${first}${invalid_wire}${first_wires}")
managed(2 wire-invalid.nmf wire.nms wire-changed.nms MATCHES "wire remainder divisor can be zero")
same_file(wire-changed.nms wire-changed-replayed.nms)
same_region_state(wire-changed.nms wire-changed-replayed.nms)

set(HEAD "block Decision { in In; out True; out False; pin Condition: bool = false; }\n")
string(REPLACE "node Select: \"Binary Switch\"(pin[0]: Permit);" "node Select: Decision(pin[0]: Permit) with { pin Condition = false; }" locked_wire "${wire_graph}")
overlay(wire-locked.nmf "${first}${locked_wire}${first_wires}")
unset(HEAD)
managed(2 wire-locked.nmf base.nms wire-changed.nms MATCHES "Duplicate binding")
same_file(wire-changed.nms wire-changed-replayed.nms)
same_region_state(wire-changed.nms wire-changed-replayed.nms)

string(REPLACE "node Select: \"Binary Switch\"(pin[0]: Permit);" "node Select: \"Binary Switch\"(pin[0]: Permit) with { pin Condition = false; }" locked_native "${wire_graph}")
overlay(wire-locked-native.nmf "${first}${locked_native}${first_wires}")
managed(2 wire-locked-native.nmf base.nms wire-changed.nms MATCHES "Duplicate binding")
same_file(wire-changed.nms wire-changed-replayed.nms)
same_region_state(wire-changed.nms wire-changed-replayed.nms)

# Both exposed lanes append the same descendant slot to each graph.
set(exposed_graph [=[
    graph bridge {
        in Activate; out Done;
        local Bus: int = 7; local Sink: int = 0;
        graph Stage {
            in Go; out Done;
            pin Own: int; pout Other: int = 99;
            node Tally: Counter with { pin Count = 10; }
            expose Tally.pin[1] as pin Initial;
            expose Tally.pout["Value"] as pout Current;
            Go -> Tally.in[0]; Tally.out[1] -> Done;
        }
        expose Stage.pin["Initial"] as pin PublicBegin from Bus;
        expose Stage.pout[1] as pout PublicValue writes Sink;
        Activate -> Stage.in[0]; Stage.out[0] -> Done;
    }
]=])
overlay(expose.nmf "${first}${exposed_graph}${first_wires}")
managed(0 expose.nmf base.nms expose.nms --emit-patch expose.patch.json)
ledger(expose.nms bridge=active)
if(NOT region_bridge MATCHES "expose Stage[.]pin\\[\"Initial\"\\] as pin PublicBegin;" OR
   NOT region_bridge MATCHES "expose Stage[.]pout\\[1\\] as pout PublicValue;" OR
   NOT region_bridge MATCHES "pin \"Start Index\": int;")
    message(FATAL_ERROR "The region did not keep its exposed lanes or replace the linked catalog default")
endif()
managed(0 expose.nmf expose.nms expose-again.nms MATCHES "region reused")
same_file(expose.nms expose-again.nms)
same_region_state(expose.nms expose-again.nms)
file(REMOVE "${SCRATCH}/expose.nmf")
run(0 apply-patch expose.patch.json base.nms -o expose-replayed.nms MATCHES "patch replay matched")
same_file(expose.nms expose-replayed.nms)
same_region_state(expose.nms expose-replayed.nms)

run(0 decompile expose-replayed.nms -o expose-back.nmf)
file(READ "${SCRATCH}/expose-back.nmf" exposed_source)
foreach(assertion IN ITEMS "expose Stage.pin[1] as pin \"Start Index\";"
                           "expose Stage.pout[1] as pout Value;"
                           "expose Tally.pin[1] as pin \"Start Index\";"
                           "expose Tally.pout[0] as pout Value;")
    string(FIND "${exposed_source}" "${assertion}" position)
    if(position LESS 0)
        message(FATAL_ERROR "Expected '${assertion}' in the replayed graph's source")
    endif()
endforeach()
run(0 check expose-back.nmf expose-replayed.nms)
run(0 compile expose-back.nmf expose-replayed.nms -o expose-roundtrip.nms)
same_file(expose-replayed.nms expose-roundtrip.nms)

string(REPLACE "Stage.pout[1] as pout" "Stage.pin[1] as pout" crossed "${exposed_graph}")
overlay(expose-crossed.nmf "${first}${crossed}${first_wires}")
managed(2 expose-crossed.nmf base.nms expose.nms MATCHES "child slot of the same lane")
string(REPLACE "expose Stage.pout[1] as pout PublicValue writes Sink;"
    "expose Stage.pout[1] as pout PublicValue writes Sink; expose Stage.pout[1] as pout Again;" repeated "${exposed_graph}")
overlay(expose-repeated.nmf "${first}${repeated}${first_wires}")
managed(2 expose-repeated.nmf base.nms expose.nms MATCHES "expose a parameter only once")
string(REPLACE "pin Count = 10;" "pin Count = 10; pin \"Start Index\" = 4;" locked "${exposed_graph}")
overlay(expose-locked.nmf "${first}${locked}${first_wires}")
managed(2 expose-locked.nmf base.nms expose.nms MATCHES "parameter has multiple producers")
same_file(expose.nms expose-replayed.nms)
same_region_state(expose.nms expose-replayed.nms)

# Handler stores use the region's own output roles, including an output
# exposed to a consumer in the bridge graph.
set(publish_block [=[
block Publisher {
    in Write; out Complete;
    pin Divisor: int = 2;
    pout Amount: int = 5;
    pout Valid: bool = false;
    on Write as publish {
        Amount += 1;
        update { Amount = Amount / Divisor; Valid = Amount == 6; }
        emit Complete;
    }
}
]=])
set(publish_graph [=[
    graph bridge {
        in Activate; out Done;
        local Sink: int = 0;
        node PublisherNode: Publisher;
        expose PublisherNode.pout["Amount"] as pout Amount writes Sink;
        Activate -> PublisherNode.in[0];
        PublisherNode.out[0] -> Done;
    }
]=])
set(HEAD "${publish_block}")
overlay(pout.nmf "${first}${publish_graph}${first_wires}")
managed(0 pout.nmf base.nms pout.nms --emit-patch pout.patch.json)
ledger(pout.nms bridge=active)
if(NOT region_bridge MATCHES "pout Amount: int = 5;" OR NOT region_bridge MATCHES "update [{]")
    message(FATAL_ERROR "The managed ledger lost the output or its update body")
endif()
managed(0 pout.nmf pout.nms pout-again.nms MATCHES "region reused")
same_file(pout.nms pout-again.nms)
same_region_state(pout.nms pout-again.nms)
file(REMOVE "${SCRATCH}/pout.nmf")
run(0 apply-patch pout.patch.json base.nms -o pout-replayed.nms MATCHES "patch replay matched")
same_file(pout.nms pout-replayed.nms)
same_region_state(pout.nms pout-replayed.nms)
run(0 recover pout-replayed.nms --dry-run)

string(REPLACE "Amount writes Sink;" "Amount writes Sink; graph External with (pout[0]: writes PublisherNode.pout[0]) { pout Value: int = 0; }" foreign_writer "${publish_graph}")
overlay(pout-foreign-writer.nmf "${first}${foreign_writer}${first_wires}")
unset(HEAD)
managed(2 pout-foreign-writer.nmf base.nms pout.nms MATCHES "only the handlers write a behavior's data outputs")
same_file(pout.nms pout-replayed.nms)
same_region_state(pout.nms pout-replayed.nms)

# Internal pulses use ordinary relay roles in a structure-only region.
set(pulse_graph [=[
    graph bridge {
        in Activate; out Done;
        pulse "First leg"; pulse "Last leg"; pulse Unused;
        Activate -> "First leg";
        "First leg" -> "Last leg";
        "Last leg" -> Done;
    }
]=])
overlay(pulse.nmf "${first}${pulse_graph}${first_wires}")
managed(0 pulse.nmf base.nms pulse.nms --emit-patch pulse.patch.json)
ledger(pulse.nms bridge=active)
if(NOT region_bridge MATCHES "pulse \"First leg\";" OR
   NOT region_bridge MATCHES "\"First leg\" -> \"Last leg\";")
    message(FATAL_ERROR "The structural ledger lost the internal pulse or its link")
endif()
fixture_ids(relay_ids pulse.nms "First leg" "Last leg")
if(NOT relay_ids MATCHES "^[1-9][0-9]*;[1-9][0-9]*$")
    message(FATAL_ERROR "The linked pulses need saved relay identities")
endif()
file(READ "${SCRATCH}/pulse.nms.flow-map.json" pulse_map)
string(JSON pulse_roles GET "${pulse_map}" regions 0 roles)
if(pulse_roles MATCHES "Unused")
    message(FATAL_ERROR "An unused pulse allocated a role")
endif()
managed(0 pulse.nmf pulse.nms pulse-again.nms MATCHES "region reused")
same_file(pulse.nms pulse-again.nms)
same_region_state(pulse.nms pulse-again.nms)
file(REMOVE "${SCRATCH}/pulse.nmf")
run(0 apply-patch pulse.patch.json base.nms -o pulse-replayed.nms MATCHES "patch replay matched")
same_file(pulse.nms pulse-replayed.nms)
same_region_state(pulse.nms pulse-replayed.nms)

string(REPLACE "\"Last leg\" -> Done;"
    "\"Last leg\" -> Done; \"Last leg\" -> \"First leg\";" pulse_cycle "${pulse_graph}")
overlay(pulse-cycle.nmf "${first}${pulse_cycle}${first_wires}")
managed(2 pulse-cycle.nmf base.nms pulse.nms MATCHES "E_FLOW_ZERO_DELAY.*First leg")
same_file(pulse.nms pulse-replayed.nms)
same_region_state(pulse.nms pulse-replayed.nms)

overlay(direct.nmf "${first}graph bridge { in Activate; out Done; Activate -> Done; }\n${first_wires}")
managed(0 direct.nmf base.nms direct.nms --emit-patch direct.patch.json)
ledger(direct.nms bridge=active)
run(0 apply-patch direct.patch.json base.nms -o direct-replayed.nms MATCHES "patch replay matched")
same_file(direct.nms direct-replayed.nms)

# A single replacement edge may enter and leave non-first graph terminals.
set(multi_graph [=[
    graph bridge {
        in Stop; in Start; out Spare; out Done;
        lifecycle(start: Start, stop: Stop);
        on lifecycle.start as begin { emit Done; }
    }
    src.out[0] -> bridge.in["Start"]; bridge.out[1] -> dst.in[0];
]=])
overlay(multi-port.nmf "${first}${multi_graph}")
managed(0 multi-port.nmf base.nms multi-port.nms --emit-patch multi-port.patch.json)
run(0 apply-patch multi-port.patch.json base.nms -o multi-replay.nms MATCHES "patch replay matched")
same_file(multi-port.nms multi-replay.nms)
same_region_state(multi-port.nms multi-replay.nms)
run(0 decompile --inline-raw multi-port.nms -o multi-port-back.nmf)
run(0 compile multi-port-back.nmf multi-port.nms -o multi-port-again.nms)
same_file(multi-port.nms multi-port-again.nms)
file(READ "${SCRATCH}/multi-port-back.nmf" multi_back)
if(NOT multi_back MATCHES "Source.out\\[0\\] -> bridge.in\\[1\\];" OR
   NOT multi_back MATCHES "bridge.out\\[1\\] -> Target.in\\[0\\];")
    message(FATAL_ERROR "Managed graph did not retain the selected boundary ports")
endif()
string(REPLACE "bridge.in[\"Start\"]" "bridge.in[0]" redirected "${multi_graph}")
string(REPLACE "bridge.out[1]" "bridge.out[\"Spare\"]" redirected "${redirected}")
overlay(redirect.nmf "${first}${redirected}")
managed(0 redirect.nmf multi-port.nms redirected.nms --emit-patch redirect.patch.json
    MATCHES "0 created, 0 deleted")
run(0 apply-patch redirect.patch.json multi-port.nms -o redirected-replay.nms MATCHES "patch replay matched")
same_file(redirected.nms redirected-replay.nms)
same_region_state(redirected.nms redirected-replay.nms)
run(0 decompile --inline-raw redirected-replay.nms -o redirected-back.nmf)
file(READ "${SCRATCH}/redirected-back.nmf" redirected_back)
if(NOT redirected_back MATCHES "Source.out\\[0\\] -> bridge.in\\[0\\];" OR
   NOT redirected_back MATCHES "bridge.out\\[0\\] -> Target.in\\[0\\];")
    message(FATAL_ERROR "Replaying the new boundary selected stale ports")
endif()
overlay(remove-multi.nmf "delete region \"bridge\";")
managed(0 remove-multi.nmf redirected-replay.nms removed-multi.nms)
same_file(base.nms removed-multi.nms)
string(REPLACE "bridge.out[1]" "bridge.out[2]" bad_multi "${multi_graph}")
overlay(bad-multi.nmf "${first}${bad_multi}")
managed(2 bad-multi.nmf base.nms no.nms MATCHES "E_FLOW_STATIC .*out-of-range pulse output")
string(REPLACE "bridge.in[\"Start\"]" "bridge.in[\"Unknown\"]" bad_multi "${multi_graph}")
overlay(bad-entry.nmf "${first}${bad_multi}")
managed(2 bad-entry.nmf base.nms no.nms MATCHES "E_FLOW_STATIC .*out-of-range pulse input")

# The new object is a native block, including on a route with nonzero port ordinal.
set(native_boundary "    src.out[0] -> bridge.in[0]; bridge.out[1] -> dst.in[0];\n")
set(native_bridge [=[    node bridge: Counter with { pin Count = 3; pin "Start Index" = 7; }
]=])
overlay(native-direct.nmf "${nested_refs}${native_bridge}${native_boundary}")
managed(0 native-direct.nmf nested-routed.nms native-direct.nms --emit-patch native-direct.patch.json)
ledger(native-direct.nms bridge=active)
if(NOT region_bridge MATCHES "node bridge: Counter" OR region_bridge MATCHES "graph bridge")
    message(SEND_ERROR "Expected a direct Counter in the region ledger:\n${region_bridge}")
endif()
run(0 apply-patch native-direct.patch.json nested-routed.nms -o native-direct-replayed.nms MATCHES "patch replay matched")
same_file(native-direct.nms native-direct-replayed.nms)
same_region_state(native-direct.nms native-direct-replayed.nms)
string(REPLACE "Count = 3" "Count = 4" updated_native "${native_bridge}")
overlay(native-direct-updated.nmf "${nested_refs}${updated_native}${native_boundary}")
managed(0 native-direct-updated.nmf native-direct.nms native-direct-updated.nms)
fixture_ids(native_before native-direct.nms bridge)
fixture_ids(native_after native-direct-updated.nms bridge)
if(NOT native_before STREQUAL native_after)
    message(SEND_ERROR "Changing a native slot default changed the Counter's file ID")
endif()
managed(0 nested-drop.nmf native-direct-updated.nms native-direct-restored.nms)
same_file(nested-routed.nms native-direct-restored.nms)

string(REPLACE "Activate -> relay.in[0];" [=[
        Activate -> relay.in[0] delay visits(2) as fast;]=]
    named "${relay}")
overlay(named.nmf "${first}${named}${first_wires}")
managed(0 named.nmf base.nms named.nms)
ledger(named.nms bridge=active)

managed(0 named.nmf one.nms named-updated.nms --emit-patch named-updated.patch.json)
ledger(named-updated.nms bridge=active)
fixture_ids(seed_relay one.nms relay)
fixture_ids(updated_relay named-updated.nms relay)
if(NOT seed_relay STREQUAL updated_relay)
    message(FATAL_ERROR "Adding a named link to a bridge changed its existing relay identity")
endif()
run(0 apply-patch named-updated.patch.json one.nms -o named-updated-replayed.nms MATCHES "patch replay matched")
same_file(named-updated.nms named-updated-replayed.nms)
same_region_state(named-updated.nms named-updated-replayed.nms)

string(REPLACE "relay.out[0] -> Done;" [=[
        Activate -> relay.in[0] delay visits(4) as slow;
        relay.out[0] -> Done;]=] parallel "${named}")
overlay(parallel.nmf "${first}${parallel}${first_wires}")
managed(0 parallel.nmf named.nms parallel.nms --emit-patch parallel.patch.json)
ledger(parallel.nms bridge=active)
if(NOT region_bridge MATCHES "physical pulse .*delay visits[(]2[)] as fast" OR
   NOT region_bridge MATCHES "physical pulse .*delay visits[(]4[)] as slow")
    message(FATAL_ERROR "The ledger lost a named link or changed its delay fields")
endif()
run(0 decompile parallel.nms -o parallel.back.nmf)
file(READ "${SCRATCH}/parallel.back.nmf" saved)
# A link that waits is named after its frames; its file ID is its identity.
string(REGEX MATCH "@\\[file_id: ([0-9]+)\\] link wait2 = Activate -> relay.in\\[0\\] [{] current_delay: 2, initial_delay: 2" fast "${saved}")
set(fast_id "${CMAKE_MATCH_1}")
string(REGEX MATCH "@\\[file_id: ([0-9]+)\\] link wait4 = Activate -> relay.in\\[0\\] [{] current_delay: 4, initial_delay: 4" slow "${saved}")
set(slow_id "${CMAKE_MATCH_1}")
if(NOT fast OR NOT slow OR fast_id STREQUAL slow_id)
    message(FATAL_ERROR "The two links must retain separate file IDs and delay pairs after reload")
endif()
run(0 apply-patch parallel.patch.json named.nms -o parallel-replayed.nms MATCHES "patch replay matched")
same_file(parallel.nms parallel-replayed.nms)
same_region_state(parallel.nms parallel-replayed.nms)

string(REPLACE "delay visits(2)" "delay visits(6)" updated "${parallel}")
overlay(parallel-updated.nmf "${first}${updated}${first_wires}")
managed(0 parallel-updated.nmf parallel.nms parallel-updated.nms --emit-patch parallel-updated.patch.json)
run(0 decompile parallel-updated.nms -o parallel-updated.back.nmf)
file(READ "${SCRATCH}/parallel-updated.back.nmf" saved)
if(NOT saved MATCHES "@\\[file_id: ${fast_id}\\] link wait6 = Activate -> relay.in\\[0\\] [{] current_delay: 6, initial_delay: 6" OR
   NOT saved MATCHES "@\\[file_id: ${slow_id}\\] link wait4 = Activate -> relay.in\\[0\\] [{] current_delay: 4, initial_delay: 4")
    message(FATAL_ERROR "Changing one delay pair changed link identities or the other pair")
endif()
file(REMOVE "${SCRATCH}/parallel-updated.nmf")
run(0 apply-patch parallel-updated.patch.json parallel.nms -o parallel-updated-replayed.nms MATCHES "patch replay matched")
same_file(parallel-updated.nms parallel-updated-replayed.nms)
same_region_state(parallel-updated.nms parallel-updated-replayed.nms)

string(REPLACE "as slow;" "as fast;" duplicate "${parallel}")
overlay(parallel-duplicate.nmf "${first}${duplicate}${first_wires}")
managed(2 parallel-duplicate.nmf base.nms parallel.nms MATCHES "Duplicate pulse path name")
same_file(parallel.nms parallel-replayed.nms)
same_region_state(parallel.nms parallel-replayed.nms)

# Both ends of a managed anchor can be typed nodes or graphs. A batch with
# opposite anchor kinds must survive replay and restore its original edges.
file(WRITE "${SCRATCH}/anchor-kinds-base.nmf" [=[
script Main {
    node A: Nop; node B: Nop;
    graph C { in In; out Out; In -> Out; }
    graph D { in In; out Out; In -> Out; }
    A.out[0] -> B.in[0]; C.out[0] -> D.in[0];
    D.out[0] -> A.in[0];
}
]=])
run(0 compile --new anchor-kinds-base.nmf -o anchor-kinds-base.nms)
set(kinds [=[
    ref a: node<Nop> = path("A"); ref b: node<Nop> = path("B");
    ref c: graph = path("C"); ref d: graph = path("D");
    ref ab: edge = edge(a.out[0], b.in[0], initial_delay: 0, current_delay: 0); delete ab;
    ref cd: edge = edge(c.out[0], d.in[0], initial_delay: 0, current_delay: 0); delete cd;
    ref da: edge = edge(d.out[0], a.in[0], initial_delay: 0, current_delay: 0); delete da;
    graph Nodes { in In; out Out; In -> Out; }
    graph Graphs { in In; out Out; In -> Out; }
    graph Mixed { in In; out Out; In -> Out; }
    a.out[0] -> Nodes.in[0]; Nodes.out[0] -> b.in[0];
    c.out[0] -> Graphs.in[0]; Graphs.out[0] -> d.in[0];
    d.out[0] -> Mixed.in[0]; Mixed.out[0] -> a.in[0];
]=])
overlay(anchor-kinds.nmf "${kinds}")
managed(0 anchor-kinds.nmf anchor-kinds-base.nms anchor-kinds.nms --emit-patch anchor-kinds.patch.json)
ledger(anchor-kinds.nms Nodes=active Graphs=active Mixed=active)
run(0 apply-patch anchor-kinds.patch.json anchor-kinds-base.nms -o anchor-kinds-replayed.nms MATCHES "patch replay matched")
same_file(anchor-kinds.nms anchor-kinds-replayed.nms)
same_region_state(anchor-kinds.nms anchor-kinds-replayed.nms)
string(REPLACE "ref d: graph" "ref d: node<Nop>" bad_kinds "${kinds}")
overlay(anchor-kinds-bad.nmf "${bad_kinds}")
managed(2 anchor-kinds-bad.nmf anchor-kinds-base.nms anchor-kinds.nms MATCHES "prototype/version/port catalog mismatch")
same_file(anchor-kinds.nms anchor-kinds-replayed.nms)
overlay(anchor-kinds-delete.nmf [=[delete region "Nodes"; delete region "Graphs"; delete region "Mixed";]=])
managed(0 anchor-kinds-delete.nmf anchor-kinds.nms anchor-kinds-restored.nms)
run(0 compare anchor-kinds-base.nms anchor-kinds-restored.nms)

# The same scalar ledger can contain a lazy parameter operation. Its inputs,
# result and operation object must all survive the region's role replay.
string(REPLACE "reg seen: bool = false;" "reg seen: bool = false; reg n: int = 16777217;" compare "${module}")
string(REPLACE "BODY" "if (n > 16777216) { emit Done; }" HEAD "${compare}")
overlay(compare.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 compare.nmf base.nms compare.nms --emit-patch compare.patch.json)
ledger(compare.nms bridge=active)
run(0 apply-patch compare.patch.json base.nms -o compare-replayed.nms MATCHES "patch replay matched")
same_file(compare.nms compare-replayed.nms)

string(REPLACE "BODY" "n += 1; if (n % 3 == 0) { emit Done; }" HEAD "${compare}")
overlay(arithmetic.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 arithmetic.nmf base.nms arithmetic.nms --emit-patch arithmetic.patch.json)
ledger(arithmetic.nms bridge=active)
run(0 apply-patch arithmetic.patch.json base.nms -o arithmetic-replayed.nms MATCHES "patch replay matched")
same_file(arithmetic.nms arithmetic-replayed.nms)

string(REPLACE "BODY" "for i in 0..=3 { if i == 2 { emit Done; return; } }" HEAD "${module}")
overlay(bounded-for.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 bounded-for.nmf base.nms bounded-for.nms --emit-patch bounded-for.patch.json)
ledger(bounded-for.nms bridge=active)
run(0 apply-patch bounded-for.patch.json base.nms -o bounded-for-replayed.nms MATCHES "patch replay matched")
same_file(bounded-for.nms bounded-for-replayed.nms)
# The range keeps one body, so the bound counts it once for each of the
# four trips and once more for the test that ends the range.
fixture_ids(unused base.nms --with-budget 61 "${SCRATCH}/bounded-for-fit.nms")
managed(0 bounded-for.nmf bounded-for-fit.nms bounded-for-budget.nms)
fixture_ids(unused base.nms --with-budget 60 "${SCRATCH}/bounded-for-low.nms")
managed(2 bounded-for.nmf bounded-for-low.nms bounded-for-rejected.nms
    MATCHES "E_FLOW_BUDGET.*toggle.*saved allowance of at least 62 dequeues")
if(EXISTS "${SCRATCH}/bounded-for-rejected.nms" OR EXISTS "${SCRATCH}/bounded-for-rejected.nms.flow-map.json")
    message(FATAL_ERROR "An over-budget for loop published a managed artifact")
endif()

# A source block's static parameters are folded before behavior lowering and
# saved as resolved values in a managed patch, without the source library.
file(WRITE "${SCRATCH}/static-values-library.nmf" [=[
const Offset: int = 2;
export block Gate(amount: int, open: bool = amount > Offset, label: str = "Gate") {
    in Run; out Done;
    pin Threshold: int = Expected + Offset;
    pout Label: str = label;
    const Expected: int = amount + 1;
    on Run as run { if open && Threshold == Expected + Offset { emit Done; } }
}
]=])
set(HEAD "import \"./static-values-library.nmf\" as Lib;\n")
overlay(static-values.nmf "${first}    node bridge: Lib.Gate(\"amount\": 4);\n${first_wires}")
unset(HEAD)
managed(0 static-values.nmf base.nms static-values.nms --emit-patch static-values.patch.json)
ledger(static-values.nms bridge=active)
if(NOT region_bridge MATCHES "pin Threshold: int = 7" OR
   NOT region_bridge MATCHES "pout Label: str = \"Gate\"" OR
   NOT region_bridge MATCHES "const Expected: int = 5")
    message(FATAL_ERROR "The saved region did not resolve its block arguments and dependencies")
endif()
file(REMOVE "${SCRATCH}/static-values.nmf" "${SCRATCH}/static-values-library.nmf")
run(0 apply-patch static-values.patch.json base.nms -o static-values-replayed.nms MATCHES "patch replay matched")
same_file(static-values.nms static-values-replayed.nms)
same_region_state(static-values.nms static-values-replayed.nms)

# Save only the selected overloads and their definition-site constants.
file(WRITE "${SCRATCH}/region-ops.nmf" [=[
const Limit = 16777216;
operation Above { (n: int) -> bool = n > Limit; }
export operation Gate { (n: int) -> bool = Above(n); (n: int) -> int = 77; }
operation Unused { () -> int = 42; }
]=])
string(REPLACE "BODY" "let permit: bool = lib.Gate(n); if permit { emit Done; }" body "${compare}")
set(HEAD "import \"./region-ops.nmf\" as lib;\nconst Limit = 42;\noperation Above { (n: int) -> bool = n < Limit; }\n${body}")
overlay(operation-bridge.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 operation-bridge.nmf base.nms operation-managed.nms --emit-patch operation.patch.json)
ledger(operation-managed.nms bridge=active)
if(NOT region_bridge MATCHES "operation NmfRegionOp1" OR
   NOT region_bridge MATCHES "n > 16777216" OR
   NOT region_bridge MATCHES "= NmfRegionOp2\\(n\\)" OR
   region_bridge MATCHES "region-ops|lib\\.Gate|Above|Limit|Unused|-> int = 77")
    message(FATAL_ERROR "Not a closed operation region: ${region_bridge}")
endif()
set(original_closure "${region_bridge}")
# Unused declarations and overloads do not change a region's reuse identity.
file(READ "${SCRATCH}/region-ops.nmf" ops)
string(REPLACE "-> int = 77" "-> int = 400" unused_changed "${ops}")
file(WRITE "${SCRATCH}/region-ops.nmf" "${unused_changed}")
managed(0 operation-bridge.nmf operation-managed.nms operation-again.nms MATCHES "region reused")
same_file(operation-managed.nms operation-again.nms)
same_region_state(operation-managed.nms operation-again.nms)

# A second region can use the very same private names with different
# definitions. Adding it must not re-resolve the first region's calls.
string(REPLACE "16777216" "16777218" next_ops "${unused_changed}")
file(WRITE "${SCRATCH}/region-ops.nmf" "${next_ops}")
set(second_refs [=[
    ref src2: node<Nop> = path("Source2"); ref dst2: graph = path("Target2");
    ref old2: edge = edge(src2.out[0], dst2.in[0], initial_delay: 0, current_delay: 0); delete old2;
]=])
string(REPLACE "graph bridge" "graph bridge2" next_graph "${instance}")
string(REPLACE "toggle" "otherToggle" next_graph "${next_graph}")
set(HEAD "import \"./region-ops.nmf\" as lib;\n${body}")
overlay(operation-second.nmf "${second_refs}${next_graph}    src2.out[0] -> bridge2.in[0]; bridge2.out[0] -> dst2.in[0];\n")
unset(HEAD)
managed(0 operation-second.nmf operation-managed.nms operation-pair.nms --emit-patch pair.patch.json)
ledger(operation-pair.nms bridge=active bridge2=active)
if(NOT region_bridge STREQUAL original_closure OR
   NOT region_bridge2 MATCHES "operation NmfRegionOp1" OR NOT region_bridge2 MATCHES "n > 16777218")
    message(FATAL_ERROR "Region operation scopes were merged or rebound")
endif()

# Rebuild without even the entry or imported file in the original directory.
file(REMOVE "${SCRATCH}/region-ops.nmf" "${SCRATCH}/operation-bridge.nmf" "${SCRATCH}/operation-second.nmf")
run(0 recover operation-managed.nms --dry-run)
run(0 apply-patch operation.patch.json base.nms -o operation-replayed.nms MATCHES "patch replay matched")
same_file(operation-managed.nms operation-replayed.nms)
same_region_state(operation-managed.nms operation-replayed.nms)
run(0 apply-patch pair.patch.json operation-managed.nms -o pair-replayed.nms MATCHES "patch replay matched")
same_file(operation-pair.nms pair-replayed.nms)
same_region_state(operation-pair.nms pair-replayed.nms)
overlay(operation-drop.nmf "    delete region \"bridge\";\n")
managed(0 operation-drop.nmf operation-pair.nms operation-dropped.nms)
ledger(operation-dropped.nms bridge=deleted bridge2=active)
run(0 recover operation-dropped.nms --dry-run)

# The lowered graph orders its nodes by priority, and the export says so.
run(0 decompile --inline-raw toggle.nms -o toggle-back.nmf)
file(READ "${SCRATCH}/toggle-back.nmf" lowered)
if(NOT lowered MATCHES "\"priority\": 1[0-9],")
    message(SEND_ERROR "Expected node priorities in the export of a lowered behavior")
endif()
run(0 check toggle-back.nmf toggle.nms)
# A timer needs a later ledger, which the same region moves to.
managed(0 timed.nmf toggle.nms timed.nms)
ledger(timed.nms bridge=active)
managed(0 timed.nmf base.nms timed-fresh.nms --emit-patch timed.patch.json)
run(0 apply-patch timed.patch.json base.nms -o timed-replayed.nms MATCHES "patch replay matched")
same_file(timed-fresh.nms timed-replayed.nms)

string(REPLACE "out Done;" "out Done; pin Delay: time = 6ms;" time_pin "${module}")
string(REPLACE "BODY }" "after wait(Delay); }\n    timer wait: time { emit Done; }" HEAD "${time_pin}")
string(REPLACE "node toggle: Toggle;" [=[local supplied: time = 7ms;
        node toggle: Toggle(pin["Delay"]: supplied);]=] timed_input "${instance}")
overlay(timed-input.nmf "${first}${timed_input}${first_wires}")
unset(HEAD)
managed(0 timed-input.nmf base.nms timed-input.nms --emit-patch timed-input.patch.json)
ledger(timed-input.nms bridge=active)
run(0 apply-patch timed-input.patch.json base.nms -o timed-input-replayed.nms MATCHES "patch replay matched")
same_file(timed-input.nms timed-input-replayed.nms)
# The reception ledger freezes completed joins before dispatch.
string(REPLACE "in Run;" "in Run; in Extra;" join "${module}")
string(REPLACE "on Run as run" "on all(Run, Extra) as run" join "${join}")
string(REPLACE "BODY" "emit Done;" HEAD "${join}")
overlay(join.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 join.nmf base.nms join.nms --emit-patch join.patch.json)
ledger(join.nms bridge=active)
run(0 apply-patch join.patch.json base.nms -o join-replayed.nms MATCHES "patch replay matched")
same_file(join.nms join-replayed.nms)

# A state machine needs a later one still.
string(REPLACE "reg seen: bool = false;" "" machine "${module}")
string(REPLACE "on Run as run { seen = !seen; BODY }" [=[fsm phase(initial: Off) {
        state Off { on Run as rise { goto On; } }
        state On { on Run as fall { emit Done; goto Off; } }
    }]=] machine "${machine}")
string(REPLACE "rise(Run)" "run(Run)" machine "${machine}")
string(REPLACE "fall(Run)" "again(Run)" machine "${machine}")
set(HEAD "${machine}")
overlay(machine.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 machine.nmf base.nms machine.nms)
ledger(machine.nms bridge=active)

# Verify edge snapshots both alone and alongside a pulse union.
string(REPLACE "BODY }" "}\n    on rise(seen) as changed { emit Done; }" edges "${module}")
set(HEAD "${edges}")
overlay(edges.nmf "${first}${instance}${first_wires}")
managed(0 edges.nmf base.nms edges.nms)
ledger(edges.nms bridge=active)
string(REPLACE "in Run;" "in Run; in Extra;" unions "${edges}")
string(REPLACE "on Run as run" "on any(Run, Extra) as run" HEAD "${unions}")
overlay(unions.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 unions.nmf base.nms unions.nms --emit-patch unions.patch.json)
ledger(unions.nms bridge=active)
run(0 apply-patch unions.patch.json base.nms -o unions-replayed.nms MATCHES "patch replay matched")
same_file(unions.nms unions-replayed.nms)

string(REPLACE "on Run as run" "order changed < run;\n    on any(Run, Extra) as run" HEAD "${unions}")
overlay(ordered.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 ordered.nmf base.nms ordered.nms --emit-patch ordered.patch.json)
ledger(ordered.nms bridge=active)
run(0 apply-patch ordered.patch.json base.nms -o ordered-replayed.nms MATCHES "patch replay matched")
same_file(ordered.nms ordered-replayed.nms)

string(REPLACE "BODY }" [=[after first(0); }
    timer first: frames { after second(0); }
    timer second: frames { emit Done; }]=] HEAD "${module}")
overlay(timer-gate.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 timer-gate.nmf base.nms timer-gate.nms --emit-patch timer-gate.patch.json)
ledger(timer-gate.nms bridge=active)
run(0 apply-patch timer-gate.patch.json base.nms -o timer-gate-replayed.nms MATCHES "patch replay matched")
same_file(timer-gate.nms timer-gate-replayed.nms)

# ---- Generated regions ------------------------------------------------------
# Their declarations carry scoped names, which only the ledger may hold.
foreach(bound IN ITEMS 0 1 2)
    file(WRITE "${SCRATCH}/routes${bound}.nmf" "
const Sources = [\"Source\", \"Source2\"];
const Targets = [\"Target\", \"Target2\"];
block Relay {
    in Activate; out Done;
    node relay: Nop { in In; out Out; }
    Activate -> relay.in[0]; relay.out[0] -> Done;
}
overlay Edit for script(\"Main\") {
    generate routes for i in 0 .. ${bound} {
        ref src: node<Nop> = path(Sources[i]); ref dst: graph = path(Targets[i]);
        ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;
        node bridge: Relay;
        src.out[0] -> bridge.in[0]; bridge.out[0] -> dst.in[0];
    }
}
")
endforeach()
managed(0 routes2.nmf base.nms routes.nms MATCHES "region created")
ledger(routes.nms "routes[0].bridge=active" "routes[1].bridge=active")
set(generated "${region_routes_1__bridge}")
if(NOT generated MATCHES "ref \"routes\\[1\\]\\.src\": node<Nop> = path\\(\"Source2\"\\);")
    message(SEND_ERROR "Expected scoped names in the region text:\n${generated}")
endif()
managed(0 routes2.nmf routes.nms routes-again.nms MATCHES "region reused")
same_file(routes.nms routes-again.nms)
# Shrinking the range removes the regions it no longer generates.
managed(0 routes1.nmf routes.nms fewer.nms)
ledger(fewer.nms "routes[0].bridge=active" "routes[1].bridge=deleted")
managed(0 routes2.nmf fewer.nms regrown.nms)
ledger(regrown.nms "routes[0].bridge=active" "routes[1].bridge=active")
same_file(routes.nms regrown.nms)
managed(0 routes0.nmf routes.nms none.nms)
ledger(none.nms "routes[0].bridge=deleted" "routes[1].bridge=deleted")
run(0 compare base.nms none.nms)
# A source may not write such a name itself.
overlay(scoped.nmf "${first}${relay}${first_wires}")
file(READ "${SCRATCH}/scoped.nmf" text)
string(REPLACE "graph bridge" "graph \"routes[0].bridge\"" text "${text}")
file(WRITE "${SCRATCH}/scoped.nmf" "${text}")
managed(2 scoped.nmf base.nms no.nms MATCHES "A declared name cannot contain")

# ---- A timed bridge can move from active time to a wall clock -------------
set(timer_bridge [=[
    graph bridge {
        in Activate; out Done;
        node timer: TimerProbe;
        Activate -> timer.in["Start"]; timer.out["Done"] -> Done;
    }
]=])
set(HEAD [=[
block TimerProbe {
    in Start; in Stop; out Done;
    lifecycle(start: Start, stop: Stop);
    on lifecycle.start as start { after work(2ms); }
    timer work: wall { emit Done; }
}
]=])
overlay(wall-timer.nmf "${first}${timer_bridge}${first_wires}")
string(REPLACE "work: wall" "work: time" HEAD "${HEAD}")
overlay(activity-timer.nmf "${first}${timer_bridge}${first_wires}")
unset(HEAD)
set(wall_profile --target nmo-ext --profile libnmo-wall-v1)
managed(0 activity-timer.nmf base.nms activity-timer.nms)
ledger(activity-timer.nms bridge=active)
managed(0 wall-timer.nmf activity-timer.nms wall-timer.nms ${wall_profile}
    --emit-patch wall-timer.patch.json)
# Changing from time to wall must not downgrade an existing ledger.
ledger(wall-timer.nms bridge=active)
managed(0 wall-timer.nmf base.nms wall-fresh.nms ${wall_profile})
ledger(wall-fresh.nms bridge=active)
run(0 apply-patch wall-timer.patch.json activity-timer.nms -o wall-timer-replayed.nms
    ${wall_profile} MATCHES "patch replay matched")
same_file(wall-timer.nms wall-timer-replayed.nms)
managed(0 wall-timer.nmf wall-timer.nms wall-timer-again.nms ${wall_profile} MATCHES "region reused")
same_file(wall-timer.nms wall-timer-again.nms)
overlay(wall-drop.nmf "    delete region \"bridge\";\n")
managed(0 wall-drop.nmf wall-timer.nms wall-timer-removed.nms ${wall_profile})
ledger(wall-timer-removed.nms bridge=deleted)
run(0 compare base.nms wall-timer-removed.nms ${wall_profile})

# ---- A raw source edits one stored value -----------------------------------
# The noncanonical bool keeps this fixture on the raw export path.
file(WRITE "${SCRATCH}/valued.nmf" [=[
script Valued {
    in Go; out Done;
    local Count: Integer = 1; local On: Boolean = true;
    local Raw: bool = bytes"02000000";
    node relay: Nop { in In; out Out; }
    Go -> relay.in[0]; relay.out[0] -> Done;
}
]=])
run(0 compile --new valued.nmf -o valued.nms)
run(0 decompile --inline-raw valued.nms -o valued-back.nmf)
run(0 check valued-back.nmf valued.nms MATCHES "base assertions matched")
file(READ "${SCRATCH}/valued-back.nmf" exported)
string(REGEX REPLACE "raw (io|parameter|behavior|operation|link) ([A-Za-z0-9_]+) ="
    "raw \\1 \"\\2\" =" quoted "${exported}")
# The relay's renamed pulses fill Nop's variable lanes, so it reads as Nop
# and its links are written by name.
if(NOT exported MATCHES "node relay: Logics.Nop;")
    message(FATAL_ERROR "The relay does not read as Logics.Nop:\n${exported}")
endif()
foreach(kind IN ITEMS io parameter)
    if(NOT quoted MATCHES "raw ${kind} \"")
        message(FATAL_ERROR "No quoted raw ${kind} in the roundtrip")
    endif()
endforeach()
file(WRITE "${SCRATCH}/quoted-raw.nmf" "${quoted}")
run(0 check quoted-raw.nmf valued.nms)
run(0 compile quoted-raw.nmf valued.nms -o quoted-raw.nms)
same_file(valued.nms quoted-raw.nms)
function(edited file from to)
    string(FIND "${exported}" "${from}" at)
    if(at EQUAL -1)
        message(SEND_ERROR "The export has no ${from}")
    endif()
    string(LENGTH "${from}" length)
    string(SUBSTRING "${exported}" 0 ${at} before)
    math(EXPR rest "${at} + ${length}")
    string(SUBSTRING "${exported}" ${rest} -1 after)
    file(WRITE "${SCRATCH}/${file}" "${before}${to}${after}")
endfunction()
edited(computed.nmf "\"schema\": 1" "\"schema\": 2 - 1")
run(0 check computed.nmf valued.nms MATCHES "base assertions matched")
run(0 compile computed.nmf valued.nms -o computed.nms)
same_file(valued.nms computed.nms)
edited(unresolved.nmf "\"schema\": 1" "\"schema\": Unknown")
run(2 check unresolved.nmf valued.nms MATCHES "not a constant")
edited(seven.nmf "bytes\"01000000\"" "bytes\"07000000\"")
run(0 check seven.nmf valued.nms MATCHES "1 changed, 0 created, 0 deleted")
run(0 compile seven.nmf valued.nms -o seven.nms)
run(0 decompile --inline-raw seven.nms -o seven-back.nmf)
file(READ "${SCRATCH}/seven-back.nmf" after)
if(NOT after MATCHES "bytes\"07000000\"" OR after STREQUAL exported)
    message(SEND_ERROR "The edited value was not written")
endif()
# Two Local deltas share the preimage. The Boolean is checked independently
# of the preceding Integer, and no other assertions become writable.
file(READ "${SCRATCH}/seven.nmf" seven_source)
string(REPLACE "bytes\"01000000\"" "bytes\"00000000\"" both "${seven_source}")
file(WRITE "${SCRATCH}/both.nmf" "${both}")
run(0 check both.nmf valued.nms MATCHES "2 changed, 0 created, 0 deleted")
run(0 compile both.nmf valued.nms -o both.nms)
run(0 decompile --inline-raw both.nms -o both-back.nmf)
file(READ "${SCRATCH}/both-back.nmf" both_back)
if(NOT both_back MATCHES "bytes\"07000000\"" OR NOT both_back MATCHES "bytes\"00000000\"" OR
   both_back MATCHES "bytes\"01000000\"")
    message(FATAL_ERROR "Expected both edited Local buffers after reload")
endif()
run(0 compile both-back.nmf both.nms -o both-again.nms)
same_file(both.nms both-again.nms)
string(REPLACE "bytes\"01000000\"" "bytes\"03000000\"" bad_bool "${seven_source}")
file(WRITE "${SCRATCH}/bad-bool.nmf" "${bad_bool}")
run(2 compile bad-bool.nmf valued.nms -o both.nms MATCHES "E_FLOW_VALUE: Boolean must be 0 or 1")
string(REPLACE "\"priority\": 0" "\"priority\": 1" bad_assert "${both}")
file(WRITE "${SCRATCH}/bad-assert.nmf" "${bad_assert}")
run(2 compile bad-assert.nmf valued.nms -o both.nms MATCHES "mismatch at .*priority")
same_file(both.nms both-again.nms)

# Exceed the fixed bridge edit vector and span two script roots.
set(many "")
foreach(root IN ITEMS First Second)
    string(APPEND many "script ${root} { local Raw: bool = bytes\"02000000\";")
    foreach(idx RANGE 1 8)
        string(APPEND many " local Count${idx}: int = 123;")
    endforeach()
    string(APPEND many " }\n")
endforeach()
file(WRITE "${SCRATCH}/many.nmf" "${many}")
run(0 compile --new many.nmf -o many.nms)
run(0 decompile --inline-raw many.nms -o many-back.nmf)
file(READ "${SCRATCH}/many-back.nmf" many_back)
string(REPLACE "bytes\"7b000000\"" "bytes\"7c000000\"" many_edit "${many_back}")
file(WRITE "${SCRATCH}/many-edit.nmf" "${many_edit}")
run(0 compile many-edit.nmf many.nms -o changed.nms MATCHES "16 changed, 0 created, 0 deleted")
run(0 decompile --inline-raw changed.nms -o changed-back.nmf)
file(READ "${SCRATCH}/changed-back.nmf" changed)
string(REGEX MATCHALL "bytes\"7c000000\"" values "${changed}")
list(LENGTH values value_count)
if(NOT value_count EQUAL 16)
    message(FATAL_ERROR "Only ${value_count} updated Local buffers survived")
endif()
# Everything else a complete source says asserts the base.
edited(wide.nmf "bytes\"01000000\"" "bytes\"0100000000\"")
run(2 check wide.nmf valued.nms MATCHES "E_FLOW_VALUE: Local [0-9]+ takes a value of its type's width")
edited(priority.nmf "\"priority\": 0" "\"priority\": 5")
run(2 check priority.nmf valued.nms
    MATCHES "mismatch at .*\\[source\\[1\\]\\.records\\[0\\]\\.data\\.priority \\(0 != 5\\)")
# The script is anchored by file ID, so another name is the source's own.
edited(name.nmf "script Valued" "script Renamed")
run(0 check name.nmf valued.nms)
edited(extra-field.nmf "\"has_flags\": 1," "\"has_flags\": 1, \"extra\": 1,")
run(2 check extra-field.nmf valued.nms MATCHES "mismatch at .*\\[source\\[1\\]\\.records\\[9\\]\\.data\\]")
edited(other-field.nmf "\"has_flags\": 1," "\"had_flags\": 1,")
run(2 check other-field.nmf valued.nms
    MATCHES "mismatch at .*\\[source\\[1\\]\\.records\\[9\\]\\.data\\.has_flags")
edited(missing-field.nmf "\"has_flags\": 1," "")
run(2 check missing-field.nmf valued.nms
    MATCHES "mismatch at .*\\[source\\[1\\]\\.records\\[9\\]\\.data\\.has_flags")

# The ledger must be self-contained even when a native operation came through
# an import alias and the source has disappeared before replay.
file(WRITE "${SCRATCH}/bound-lib.nmf" [=[
import operations as Math;
export block Calc {
    local N: int = 6; pin Output: int from Sub.pout[0];
    operation Sub: Math.Subtraction(int, int) -> int with {pin[0] from N; pin[1] from N;}
}
]=])
set(HEAD "import operations as O;\nimport \"./bound-lib.nmf\" as Lib;\n")
set(bound [=[
    graph bridge {
        in Go; out Done; target Actor: CKBeObject from Receiver;
        local Value: int = 7; pin Sum: int from Add.pout[0];
        operation Add: O.Addition(int, int) -> int with {pin[0] from Value; pin[1] from Value;}
        graph Inner with (target[0]: Receiver) {
            target Child: CKBeObject;
            operation Spare: O.Addition(int, int) -> int;
            node Nested: Lib.Calc;
        }
        local Receiver: CKBeObject = none;
        node Relay: Nop { in ""; out ""; }
        Go -> Relay.in[0]; Relay.out[0] -> Done;
    }
]=])
overlay(bound.nmf "${first}${bound}${first_wires}")
unset(HEAD)
run(0 check bound.nmf base.nms --managed)
managed(0 bound.nmf base.nms bound.nms --emit-patch bound.patch.json)
managed(0 bound.nmf bound.nms bound-again.nms)
same_file(bound.nms bound-again.nms)
file(READ "${SCRATCH}/bound.nms.flow-map.json" saved)
string(JSON canonical GET "${saved}" regions 0 region_source)
set(int_guid "5a5716fd-44e276d7")
foreach(pair IN ITEMS "Add:33cc6b49-3589282b" "Spare:33cc6b49-3589282b" "Sub:67641171-6499077a")
    string(REPLACE ":" ";" parts "${pair}")
    list(GET parts 0 name)
    list(GET parts 1 guid)
    string(FIND "${canonical}"
        "operation ${name}: \"${guid}\"(\"${int_guid}\", \"${int_guid}\") -> \"${int_guid}\";" at)
    if(at LESS 0)
        message(FATAL_ERROR "Incomplete saved signature for ${name}\n${canonical}")
    endif()
endforeach()
file(REMOVE "${SCRATCH}/bound.nmf" "${SCRATCH}/bound-lib.nmf")
run(0 apply-patch bound.patch.json base.nms -o bound-replay.nms)
same_file(bound.nms bound-replay.nms)
same_region_state(bound.nms bound-replay.nms)
run(0 decompile bound.nms --lift -o bound-back.nmf)
run(0 compile bound-back.nmf bound.nms -o bound-roundtrip.nms)
same_file(bound.nms bound-roundtrip.nms)

file(READ "${SCRATCH}/bound-back.nmf" lifted)
if(NOT lifted MATCHES "operations.Addition\\(int, int\\) -> int" OR
   NOT lifted MATCHES "operations.Subtraction\\(int, int\\) -> int")
    message(FATAL_ERROR "Lost an imported operation on reload\n${lifted}")
endif()

# A read-only query or an empty generator must honor the edit schema.
foreach(bad IN ITEMS "ref g: graph<Missing> = path(\"Target\");" "ref n: node = path(\"Source\");"
                     "generate empty for i in 0..0 { in Run; }")
    overlay(bad-edit.nmf "${bad}")
    run(2 check bad-edit.nmf base.nms --managed MATCHES "E_FLOW_STATIC")
    managed(2 bad-edit.nmf base.nms bad-edit.nms --emit-patch bad-edit.patch.json MATCHES "E_FLOW_STATIC")
    if(EXISTS "${SCRATCH}/bad-edit.nms" OR EXISTS "${SCRATCH}/bad-edit.nms.flow-map.json" OR
       EXISTS "${SCRATCH}/bad-edit.patch.json")
        message(FATAL_ERROR "Rejected edit published output")
    endif()
endforeach()
overlay(folded-path.nmf [=[ref g: graph = path({name: "Tar" + "get", occurrence: 1 - 1});]=])
run(0 check folded-path.nmf base.nms --managed)

# ---- Inline instances inside a region ---------------------------------------
# A graph an overlay adds is an ordinary graph: what it instantiates in place
# may take its pulses and may export a node.
set(HEAD [=[
inline block Hop(source from, sink next) {
    node hop: Nop { in In; out Out; }
    from -> hop.in[0];
    hop.out[0] -> next;
}
inline block Exported(sink next) {
    export node hop: Nop { in In; out Out; }
    hop.out[0] -> next;
}
inline block Copy(read from: int, write to: int) {
    node copy: Identity(from) writes to;
}
]=])
set(inline_pulses [=[
    graph bridge {
        in Activate; out Done;
        inline pass: Hop(from: Activate, next: Done);
    }
]=])
overlay(inline-pulses.nmf "${first}${inline_pulses}${first_wires}")
set(inline_export [=[
    graph bridge {
        in Activate; out Done;
        inline pass: Exported(next: Done);
        Activate -> pass.hop.in[0];
    }
]=])
overlay(inline-export.nmf "${first}${inline_export}${first_wires}")
set(inline_data [=[
    graph bridge {
        in Activate; out Done;
        local a: int = 1; local b: int = 0;
        node relay: Nop { in In; out Out; }
        inline move: Copy(from: a, to: write b);
        Activate -> relay.in[0]; relay.out[0] -> Done;
    }
]=])
overlay(inline-data.nmf "${first}${inline_data}${first_wires}")
foreach(case IN ITEMS pulses export data)
    run(0 check inline-${case}.nmf base.nms --managed)
    managed(0 inline-${case}.nmf base.nms inline-${case}.nms MATCHES "region created")
    ledger(inline-${case}.nms bridge=active)
    managed(0 inline-${case}.nmf inline-${case}.nms inline-${case}-again.nms MATCHES "region reused")
    same_file(inline-${case}.nms inline-${case}-again.nms)
endforeach()

# A position an instance is given is not a slot of the instance's node: the
# region's source finds it from the region's root.
file(READ "${SCRATCH}/inline-data.nms.flow-map.json" inline_map)
foreach(stored IN ITEMS
        [[physical data anchor\(bridge\.a\) -> \\"@move\.copy\\"\.pin\[\\"pIn 0\\"\];]]
        [[physical data \\"@move\.copy\\"\.pout\[\\"pOut 0\\"\] -> anchor\(bridge\.b\);]])
    if(NOT inline_map MATCHES "${stored}")
        message(SEND_ERROR "The region's records lack ${stored}")
    endif()
endforeach()

# An instance is known by its name, not by where it is written: text added
# before it leaves the roles of its members, and so the file, as they were.
file(READ "${SCRATCH}/inline-pulses.nms.flow-map.json" inline_map)
if(NOT inline_map MATCHES "graph/node:9:@pass\\.hop")
    message(SEND_ERROR "An inline member's role is not keyed by its instance's name")
endif()
set(inline_head "${HEAD}")
set(HEAD "// A line before the definitions.\n${inline_head}")
string(REPLACE "        inline pass" "        // A line before the instance.\n        inline pass"
    inline_moved "${inline_pulses}")
overlay(inline-moved.nmf "${first}${inline_moved}${first_wires}")
unset(HEAD)
managed(0 inline-moved.nmf inline-pulses.nms inline-moved.nms MATCHES "region reused")
same_file(inline-pulses.nms inline-moved.nms)
same_region_state(inline-pulses.nms inline-moved.nms)

# The key names a member in the region's own records. The file saves it under
# the name its block declares, as a script does; members of two instances
# and of a generated one are told apart by their keys alone.
set(HEAD [=[
inline block Keep(source from, sink next, start: int) {
    local count: int = start;
    @[priority: 5] node hop: Nop { in In; out Out; }
    from -> hop.in[0];
    hop.out[0] -> next;
}
]=])
set(inline_names [=[
    graph bridge {
        in Activate; out Done;
        node mid: Nop { in In; out Out; }
        inline a: Keep(from: Activate, next: mid.in[0], start: 3);
        generate lane for i in 0..1 {
            inline b: Keep(from: mid.out[0], next: Done, start: 4);
        }
    }
]=])
overlay(inline-names.nmf "${first}${inline_names}${first_wires}")
unset(HEAD)
managed(0 inline-names.nmf base.nms inline-names.nms MATCHES "region created")
file(READ "${SCRATCH}/inline-names.nms.flow-map.json" inline_map)
foreach(stored IN ITEMS
        [[@\[raw_name: \\"count\\"\] local \\"@a\.count\\": int = 3;]]
        [[@\[priority: 5, raw_name: \\"hop\\"\] node \\"@a\.hop\\": Nop]]
        [[@\[priority: 5, raw_name: \\"lane\[0\]\.hop\\"\] node \\"lane\[0\]\.@b\.hop\\": Nop]]
        "graph/node:6:@a\\.hop" "graph/node:14:lane\\[0\\]\\.@b\\.hop")
    if(NOT inline_map MATCHES "${stored}")
        message(SEND_ERROR "The region's records lack ${stored}")
    endif()
endforeach()
run(0 decompile inline-names.nms -o inline-names.back.nmf)
file(READ "${SCRATCH}/inline-names.back.nmf" inline_back)
if(NOT inline_back MATCHES "node hop: Nop;" OR NOT inline_back MATCHES "node \"lane\\[0\\]\\.hop\": Nop;" OR
   inline_back MATCHES "@a|@b")
    message(SEND_ERROR "A region saves an inline member under its key:\n${inline_back}")
endif()
managed(0 inline-names.nmf inline-names.nms inline-names-again.nms MATCHES "region reused")
same_file(inline-names.nms inline-names-again.nms)

# ---- Positions outside the graph of a route ---------------------------------
# A node reads and writes a slot of a nested graph, and a nested graph is given
# slots of the region's graph: each route finds the position from the root.
set(region_positions [=[
    graph bridge {
        in Activate; out Done;
        local seen: int = 0; local given: int = 2; local taken: int = 0;
        graph store { export inout local kept: int = 0; }
        graph inner(read from: int = given, write to: int = taken) {
            in In; out Out;
            node pass: Identity(from) writes to;
            In -> pass -> Out;
        }
        node set: Identity(1) writes store.kept;
        node get: Identity(store.kept) writes seen;
        Activate -> set -> get -> inner.in[0];
        inner.out[0] -> Done;
    }
]=])
overlay(region-positions.nmf "${first}${region_positions}${first_wires}")
run(0 check region-positions.nmf base.nms --managed)
managed(0 region-positions.nmf base.nms region-positions.nms MATCHES "region created")
ledger(region-positions.nms bridge=active)
file(READ "${SCRATCH}/region-positions.nms.flow-map.json" positions_map)
foreach(stored IN ITEMS
        [[physical data set\.pout\[\\"pOut 0\\"\] -> anchor\(bridge\.store\.kept\);]]
        [[physical data anchor\(bridge\.store\.kept\) -> get\.pin\[\\"pIn 0\\"\];]]
        [[physical data anchor\(bridge\.given\) -> pass\.pin\[\\"pIn 0\\"\];]]
        [[physical data pass\.pout\[\\"pOut 0\\"\] -> anchor\(bridge\.taken\);]]
        [[physical data get\.pout\[\\"pOut 0\\"\] -> seen;]])
    if(NOT positions_map MATCHES "${stored}")
        message(SEND_ERROR "The region's records lack ${stored}")
    endif()
endforeach()
run(0 decompile region-positions.nms --view -o region-positions.view.txt)
file(READ "${SCRATCH}/region-positions.view.txt" positions_view)
foreach(line IN ITEMS "kept = 1" "seen = kept" "taken = 2")
    if(NOT positions_view MATCHES "\n +${line}\n")
        message(SEND_ERROR "The region does not say ${line}:\n${positions_view}")
    endif()
endforeach()
managed(0 region-positions.nmf region-positions.nms region-positions-again.nms MATCHES "region reused")
same_file(region-positions.nms region-positions-again.nms)
