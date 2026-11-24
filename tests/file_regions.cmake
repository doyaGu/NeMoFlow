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
function(ledger graph kind)
    file(READ "${SCRATCH}/${graph}.flow-map.json" map)
    string(JSON actual GET "${map}" kind)
    if(NOT actual STREQUAL kind)
        message(SEND_ERROR "${graph}: expected a ${kind} ledger, got ${actual}")
    endif()
    # A single-bridge ledger holds its one region without a list.
    string(JSON count ERROR_VARIABLE none LENGTH "${map}" regions)
    set(regions "")
    if(NOT none AND count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(i RANGE ${last})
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
script Main on none {
    in Start;
    node Source: Nop { in In; out Out; }
    graph Target {
        in In; out Out;
        node inner: Nop { in In; out Out; }
        link In -> inner.in[0]; link inner.out[0] -> Out;
    }
    node Source2: Nop { in In; out Out; }
    graph Target2 {
        in In; out Out;
        node inner: Nop { in In; out Out; }
        link In -> inner.in[0]; link inner.out[0] -> Out;
    }
    link Start -> Source.in[0]; link Source.out[0] -> Target.in[0];
    link Start -> Source2.in[0]; link Source2.out[0] -> Target2.in[0];
}
]=])
run(0 compile --new base.nmf -o base.nms)

set(first [=[
    ref src: node<Nop> = path("Source"); ref dst: graph = path("Target");
    ref old: link = edge(src.out[0], dst.in[0], delay: 0, current_delay: 0); delete old;
]=])
set(first_wires "    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];\n")
set(relay [=[
    graph bridge {
        in Activate; out Done;
        node relay: Nop { in In; out Out; }
        link Activate -> relay.in[0]; link relay.out[0] -> Done;
    }
]=])
# The second region names its boundary ports by label.
set(second [=[
    ref src2: node<Nop> = path("Source2"); ref dst2: graph = path("Target2");
    ref old2: link = edge(src2.out[0], dst2.in[0], delay: 0, current_delay: 0); delete old2;
    graph bridge2 {
        in Activate; out Done;
        node a: Nop { in In; out Out; }
        node b: Nop { in In; out Out; }
        link Activate -> a.in[0]; link a.out[0] -> b.in[0]; link b.out[0] -> Done;
    }
    link src2.out[0] -> bridge2.in["Activate"]; link bridge2.out["Done"] -> dst2.in[0];
]=])
set(SCRIPT Main)
function(overlay file body)
    file(WRITE "${SCRATCH}/${file}" "${HEAD}overlay Edit on script(\"${SCRIPT}\") {\n${body}}\n")
endfunction()

# ---- One bridge: the single-region ledger --------------------------------
overlay(bridge.nmf "${first}${relay}${first_wires}")
string(REPLACE "relay" "hop" renamed "${relay}")
string(REPLACE "Activate" "Go" renamed "${renamed}")
overlay(renamed.nmf "${first}${renamed}${first_wires}")
overlay(empty.nmf "")
managed(0 bridge.nmf base.nms one.nms MATCHES "region created")
ledger(one.nms bridge.v1)
run(0 check bridge.nmf base.nms)
run(0 check bridge.nmf base.nms --managed)
run(0 compile bridge.nmf base.nms -o plain.nms MATCHES "1 changed, 10 created, 1 deleted")
same_file(one.nms plain.nms)

# File IDs must come from the origin export, not from allocation order.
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
function(base_id out hex)
    if(NOT exact MATCHES "raw behavior o_([0-9]+) = [{][^}]*\"raw_name\": bytes\"${hex}\"")
        message(FATAL_ERROR "Missing behavior name bytes ${hex} in base export")
    endif()
    set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()
if(NOT exact MATCHES "^@\\[file_id: ([0-9]+),")
    message(FATAL_ERROR "Missing script ID in base export")
endif()
set(root_id "${CMAKE_MATCH_1}")
base_id(src_id 536f75726365) # Source
base_id(dst_id 546172676574) # Target
base_id(nested_id 696e6e6572) # inner is not a direct child (either match suffices)
file(SHA256 "${SCRATCH}/base.nms" origin)
set(HEAD "@[base_sha256: \"${origin}\"]\n")
string(REPLACE "path(\"Source\")" "path(file_id: ${src_id})" first_ids "${first}")
string(REPLACE "path(\"Target\")" "path(file_id: ${dst_id})" first_ids "${first_ids}")
set(bridge_ids "${first_ids}${relay}${first_wires}")
file(WRITE "${SCRATCH}/bridge-ids.nmf" "${HEAD}overlay Edit on script(file_id: ${root_id}) {\n${bridge_ids}}\n")
run(0 compile bridge-ids.nmf base.nms -o by-id.nms)
same_file(plain.nms by-id.nms)
managed(0 bridge-ids.nmf base.nms by-id-managed.nms MATCHES "region created")
same_file(plain.nms by-id-managed.nms)
managed(0 bridge-ids.nmf by-id-managed.nms by-id-again.nms MATCHES "region reused")
same_file(by-id-managed.nms by-id-again.nms)
file(WRITE "${SCRATCH}/empty-id.nmf" "${HEAD}overlay Edit on script(file_id: ${root_id}) {}\n")
managed(0 empty-id.nmf one.nms kept-by-id.nms MATCHES "region reused")
same_file(one.nms kept-by-id.nms)
managed(0 empty.nmf by-id-managed.nms kept-by-name.nms MATCHES "region reused")
same_file(by-id-managed.nms kept-by-name.nms)
file(WRITE "${SCRATCH}/empty-id-no-digest.nmf" "overlay Edit on script(file_id: ${root_id}) {}\n")
managed(2 empty-id-no-digest.nmf by-id-managed.nms no.nms MATCHES "requires the origin base_sha256")
file(WRITE "${SCRATCH}/not-root.nmf" "${HEAD}overlay Edit on script(file_id: ${src_id}) {\n${bridge_ids}}\n")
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
run(2 compile truncated-digest.nmf base.nms -o no.nms MATCHES "E_FLOW_PRECONDITION")
unset(HEAD)
foreach(path IN ITEMS "path([\"Target\", \"inner\"])" "path({ name: \"Source\", occurrence: 0 })")
    string(REPLACE "path(\"Source\")" "${path}" unsupported "${first}")
    overlay(unsupported-path.nmf "${unsupported}${relay}${first_wires}")
    run(2 compile unsupported-path.nmf base.nms -o no.nms MATCHES "path segments and occurrence are not supported")
endforeach()

managed(0 bridge.nmf one.nms again.nms MATCHES "region reused")
same_file(one.nms again.nms)
managed(0 empty.nmf one.nms kept.nms MATCHES "region reused")
same_file(one.nms kept.nms)
# New labels are an update of the same region, not a new one.
managed(0 renamed.nmf one.nms labels.nms MATCHES "region reused.*Delta: 2 changed, 0 created, 0 deleted")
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
malformed(delayed.nmf "delay: 0, current_delay: 0" "delay: 1, current_delay: 0")
run(2 compile delayed.nmf base.nms -o no.nms MATCHES "${shape}")
malformed(lingering.nmf "delay: 0, current_delay: 0" "delay: 0, current_delay: 1")
run(2 compile lingering.nmf base.nms -o no.nms MATCHES "${shape}")
malformed(second-input.nmf "bridge.in[0]" "bridge.in[1]")
run(2 compile second-input.nmf base.nms -o no.nms MATCHES "${shape}")
malformed(other-source.nmf "link src.out[0] -> bridge" "link src.in[0] -> bridge")
run(2 compile other-source.nmf base.nms -o no.nms MATCHES "${shape}")
malformed(other-removed.nmf "delete old;" "delete src;")
run(2 compile other-removed.nmf base.nms -o no.nms MATCHES "${shape}")
malformed(typed-relay.nmf "node relay: Nop {" "node relay: Identity {")
run(2 compile typed-relay.nmf base.nms -o no.nms MATCHES "${shape}")
# The edge has to exist: Source has one output.
file(READ "${SCRATCH}/bridge.nmf" text)
string(REPLACE "src.out[0]" "src.out[1]" text "${text}")
file(WRITE "${SCRATCH}/no-port.nmf" "${text}")
run(2 compile no-port.nmf base.nms -o no.nms MATCHES "E_FLOW_BINDING: control port selector must be unique")
run(2 compile --new bridge.nmf -o no.nms MATCHES "E_FLOW_NEW: --new requires a script")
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
ledger(two.nms regions.v3 bridge=active bridge2=active)
set(HEAD "@[base_sha256: \"${origin}\"]\n")
file(WRITE "${SCRATCH}/two-ids.nmf" "${HEAD}overlay Edit on script(file_id: ${root_id}) {\n${bridge_ids}${second}}\n")
unset(HEAD)
managed(0 two-ids.nmf base.nms two-by-id.nms MATCHES "region created")
same_file(two.nms two-by-id.nms)
managed(0 two-ids.nmf two-by-id.nms two-by-id-again.nms MATCHES "region reused")
same_file(two-by-id.nms two-by-id-again.nms)
managed(0 two.nmf two.nms two-again.nms MATCHES "region reused")
same_file(two.nms two-again.nms)
managed(0 drop.nmf two.nms dropped.nms)
ledger(dropped.nms regions.v3 bridge=active bridge2=deleted)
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
managed(2 inverted.nmf base.nms no.nms MATCHES "region requires explicit boundary connections")
string(REPLACE "edge(src2.out[0], dst2.in[0]," "edge(src2.out[0], dst.in[0]," elsewhere "${second}")
overlay(elsewhere.nmf "${first}${relay}${first_wires}${elsewhere}")
managed(2 elsewhere.nmf base.nms no.nms MATCHES "unbound region endpoint or consumed anchor")
set(SCRIPT Nowhere)
overlay(nowhere.nmf "${first}${relay}${first_wires}${second}")
set(SCRIPT Main)
managed(2 nowhere.nmf base.nms no.nms MATCHES "script selector must match exactly one root")
managed(0 two.nmf dropped.nms restored.nms)
ledger(restored.nms regions.v3 bridge=active bridge2=active)
same_file(two.nms restored.nms)
# A single-region ledger is taken over when a second region arrives.
managed(0 two.nmf one.nms upgraded.nms)
ledger(upgraded.nms regions.v3 bridge=active bridge2=active)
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
        link Activate -> id.in[0]; link id.out[0] -> Done;
    }
]=])
overlay(native.nmf "${first}${identity}${first_wires}")
managed(0 native.nmf base.nms native.nms)
ledger(native.nms regions.v4 bridge=active)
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
        link Activate -> relay.in[0]; link relay.out[0] -> Done;
    }
]=])
overlay(stored.nmf "${first}${locals}${first_wires}")
managed(0 stored.nmf base.nms stored-fresh.nms)
ledger(stored-fresh.nms regions.v4 bridge=active)
managed(0 stored.nmf native.nms stored.nms)
ledger(stored.nms regions.v4 bridge=active)
if(NOT region_bridge MATCHES "local Note: String = \"hi\";")
    message(SEND_ERROR "Expected the stored value in the region text:\n${region_bridge}")
endif()
# Going back to a plain relay keeps the ledger the region has reached.
managed(0 bridge.nmf stored.nms plain-again.nms)
ledger(plain-again.nms regions.v4 bridge=active)

# Resolve both kinds of saved values against an independent origin document.
file(READ "${SCRATCH}/base.nmf" with_seed)
string(REPLACE "in Start;" "in Start; local FixtureSeed: int = 314;" with_seed "${with_seed}")
file(WRITE "${SCRATCH}/storage-base.nmf" "${with_seed}")
run(0 compile --new storage-base.nmf -o storage-base.nms)
run(0 decompile storage-base.nms -o storage-base-exact.nmf)
file(READ "${SCRATCH}/storage-base-exact.nmf" exact)
base_id(storage_src_id 536f75726365)
if(NOT exact MATCHES "raw parameter o_([0-9]+) = [{][^}]*\"raw_name\": bytes\"4669787475726553656564\"")
    message(FATAL_ERROR "Missing saved parameter in base export")
endif()
set(seed_id "${CMAKE_MATCH_1}")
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

# ---- A behavior inside a region --------------------------------------------
set(HEAD [=[
block Toggle {
    in Start; in Stop; in Run; out Done;
    reg seen: bool = false;
    lifecycle(start: Start, stop: Stop);
    on run(Run) { seen = !seen; BODY }
}
]=])
set(instance [=[
    graph bridge {
        in Activate; out Done;
        node toggle: Toggle;
        link Activate -> toggle.in["Start"]; link Activate -> toggle.in["Run"];
        link toggle.out["Done"] -> Done;
    }
]=])
set(module "${HEAD}")
string(REPLACE "BODY" "if (seen) { emit Done; }" HEAD "${module}")
overlay(toggle.nmf "${first}${instance}${first_wires}")
string(REPLACE "BODY }" "after wait(2); }\n    timer wait: frames { emit Done; }" HEAD "${module}")
overlay(timed.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 toggle.nmf base.nms toggle.nms MATCHES "Phase 2A")
ledger(toggle.nms regions.v28 bridge=active)
managed(0 toggle.nmf toggle.nms toggle-again.nms MATCHES "region reused")
same_file(toggle.nms toggle-again.nms)

# The same scalar ledger can contain a lazy parameter operation. Its inputs,
# result and operation object must all survive the region's role replay.
string(REPLACE "reg seen: bool = false;" "reg seen: bool = false; reg n: int = 16777217;" compare "${module}")
string(REPLACE "BODY" "if (n > 16777216) { emit Done; }" HEAD "${compare}")
overlay(compare.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 compare.nmf base.nms compare.nms --emit-patch compare.patch.json)
ledger(compare.nms regions.v28 bridge=active)
run(0 apply-patch compare.patch.json base.nms -o compare-replayed.nms MATCHES "patch replay matched")
same_file(compare.nms compare-replayed.nms)

string(REPLACE "BODY" "n += 1; if (n % 3 == 0) { emit Done; }" HEAD "${compare}")
overlay(arithmetic.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 arithmetic.nmf base.nms arithmetic.nms --emit-patch arithmetic.patch.json)
ledger(arithmetic.nms regions.v28 bridge=active)
run(0 apply-patch arithmetic.patch.json base.nms -o arithmetic-replayed.nms MATCHES "patch replay matched")
same_file(arithmetic.nms arithmetic-replayed.nms)

# Save only the selected overloads and their definition-site constants.
file(WRITE "${SCRATCH}/region-ops.nmf" [=[
const Limit = 16777216;
operation Above { (n: int) -> bool = n > Limit; }
operation Gate { (n: int) -> bool = Above(n); (n: int) -> int = 77; }
operation Unused { () -> int = 42; }
]=])
string(REPLACE "BODY" "let permit: bool = lib.Gate(n); if permit { emit Done; }" body "${compare}")
set(HEAD "import \"region-ops.nmf\" as lib;\nconst Limit = 42;\noperation Above { (n: int) -> bool = n < Limit; }\n${body}")
overlay(operation-bridge.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 operation-bridge.nmf base.nms operation-managed.nms --emit-patch operation.patch.json)
ledger(operation-managed.nms regions.v28 bridge=active)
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
    ref old2: link = edge(src2.out[0], dst2.in[0], delay: 0, current_delay: 0); delete old2;
]=])
string(REPLACE "graph bridge" "graph bridge2" next_graph "${instance}")
string(REPLACE "toggle" "otherToggle" next_graph "${next_graph}")
set(HEAD "import \"region-ops.nmf\" as lib;\n${body}")
overlay(operation-second.nmf "${second_refs}${next_graph}    link src2.out[0] -> bridge2.in[0]; link bridge2.out[0] -> dst2.in[0];\n")
unset(HEAD)
managed(0 operation-second.nmf operation-managed.nms operation-pair.nms --emit-patch pair.patch.json)
ledger(operation-pair.nms regions.v28 bridge=active bridge2=active)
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
ledger(operation-dropped.nms regions.v28 bridge=deleted bridge2=active)
run(0 recover operation-dropped.nms --dry-run)

# The lowered graph orders its nodes by priority, and the export says so.
run(0 decompile toggle.nms -o toggle-back.nmf)
file(READ "${SCRATCH}/toggle-back.nmf" lowered)
if(NOT lowered MATCHES "\"priority\": 1[0-9],")
    message(SEND_ERROR "Expected node priorities in the export of a lowered behavior")
endif()
run(0 check toggle-back.nmf toggle.nms)
# A timer needs a later ledger, which the same region moves to.
managed(0 timed.nmf toggle.nms timed.nms)
ledger(timed.nms regions.v44 bridge=active)
managed(0 timed.nmf base.nms timed-fresh.nms --emit-patch timed.patch.json)
run(0 apply-patch timed.patch.json base.nms -o timed-replayed.nms MATCHES "patch replay matched")
same_file(timed-fresh.nms timed-replayed.nms)

# The reception ledger freezes completed joins before dispatch.
string(REPLACE "in Run;" "in Run; in Extra;" join "${module}")
string(REPLACE "on run(Run)" "on run(all(Run, Extra))" join "${join}")
string(REPLACE "BODY" "emit Done;" HEAD "${join}")
overlay(join.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 join.nmf base.nms join.nms --emit-patch join.patch.json)
ledger(join.nms regions.v38 bridge=active)
run(0 apply-patch join.patch.json base.nms -o join-replayed.nms MATCHES "patch replay matched")
same_file(join.nms join-replayed.nms)

# A state machine needs a later one still.
string(REPLACE "reg seen: bool = false;" "" machine "${module}")
string(REPLACE "on run(Run) { seen = !seen; BODY }" [=[fsm phase(initial: Off) {
        state Off { on rise(Run) { goto On; } }
        state On { on fall(Run) { emit Done; goto Off; } }
    }]=] machine "${machine}")
string(REPLACE "rise(Run)" "run(Run)" machine "${machine}")
string(REPLACE "fall(Run)" "again(Run)" machine "${machine}")
set(HEAD "${machine}")
overlay(machine.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 machine.nmf base.nms machine.nms)
ledger(machine.nms regions.v39 bridge=active)

# The pre-dispatch edge snapshot has its own artifact contract, including
# when a pulse union selects the higher protocol for the same graph.
string(REPLACE "BODY }" "}\n    on changed(rise(seen)) { emit Done; }" edges "${module}")
set(HEAD "${edges}")
overlay(edges.nmf "${first}${instance}${first_wires}")
managed(0 edges.nmf base.nms edges.nms)
ledger(edges.nms regions.v40 bridge=active)
string(REPLACE "in Run;" "in Run; in Extra;" unions "${edges}")
string(REPLACE "on run(Run)" "on run(any(Run, Extra))" HEAD "${unions}")
overlay(unions.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 unions.nmf base.nms unions.nms --emit-patch unions.patch.json)
ledger(unions.nms regions.v41 bridge=active)
run(0 apply-patch unions.patch.json base.nms -o unions-replayed.nms MATCHES "patch replay matched")
same_file(unions.nms unions-replayed.nms)

string(REPLACE "on run(Run)" "order changed < run;\n    on run(any(Run, Extra))" HEAD "${unions}")
overlay(ordered.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 ordered.nmf base.nms ordered.nms --emit-patch ordered.patch.json)
ledger(ordered.nms regions.v42 bridge=active)
run(0 apply-patch ordered.patch.json base.nms -o ordered-replayed.nms MATCHES "patch replay matched")
same_file(ordered.nms ordered-replayed.nms)

string(REPLACE "BODY }" [=[after first(0); }
    timer first: frames { after second(0); }
    timer second: frames { emit Done; }]=] HEAD "${module}")
overlay(timer-gate.nmf "${first}${instance}${first_wires}")
unset(HEAD)
managed(0 timer-gate.nmf base.nms timer-gate.nms --emit-patch timer-gate.patch.json)
ledger(timer-gate.nms regions.v44 bridge=active)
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
    link Activate -> relay.in[0]; link relay.out[0] -> Done;
}
overlay Edit on script(\"Main\") {
    generate routes for i in 0 .. ${bound} {
        ref src: node<Nop> = path(Sources[i]); ref dst: graph = path(Targets[i]);
        ref old: link = edge(src.out[0], dst.in[0], delay: 0, current_delay: 0); delete old;
        node bridge: Relay;
        link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];
    }
}
")
endforeach()
managed(0 routes2.nmf base.nms routes.nms MATCHES "region created")
ledger(routes.nms regions.v3 "routes[0].bridge=active" "routes[1].bridge=active")
set(generated "${region_routes_1__bridge}")
if(NOT generated MATCHES "ref \"routes\\[1\\]\\.src\": node<Nop> = path\\(\"Source2\"\\);")
    message(SEND_ERROR "Expected scoped names in the region text:\n${generated}")
endif()
managed(0 routes2.nmf routes.nms routes-again.nms MATCHES "region reused")
same_file(routes.nms routes-again.nms)
# Shrinking the range removes the regions it no longer generates.
managed(0 routes1.nmf routes.nms fewer.nms)
ledger(fewer.nms regions.v3 "routes[0].bridge=active" "routes[1].bridge=deleted")
managed(0 routes2.nmf fewer.nms regrown.nms)
ledger(regrown.nms regions.v3 "routes[0].bridge=active" "routes[1].bridge=active")
same_file(routes.nms regrown.nms)
managed(0 routes0.nmf routes.nms none.nms)
ledger(none.nms regions.v3 "routes[0].bridge=deleted" "routes[1].bridge=deleted")
run(0 compare base.nms none.nms)
# A source may not write such a name itself.
overlay(scoped.nmf "${first}${relay}${first_wires}")
file(READ "${SCRATCH}/scoped.nmf" text)
string(REPLACE "graph bridge" "graph \"routes[0].bridge\"" text "${text}")
file(WRITE "${SCRATCH}/scoped.nmf" "${text}")
managed(2 scoped.nmf base.nms no.nms MATCHES "A declared name cannot contain")

# ---- A complete source edits one stored value -------------------------------
file(WRITE "${SCRATCH}/valued.nmf" [=[
script Valued on none {
    in Go; out Done;
    local Count: Integer = 1; local On: Boolean = true;
    node relay: Nop { in In; out Out; }
    link Go -> relay.in[0]; link relay.out[0] -> Done;
}
]=])
run(0 compile --new valued.nmf -o valued.nms)
run(0 decompile valued.nms -o valued-back.nmf)
run(0 check valued-back.nmf valued.nms MATCHES "base assertions matched")
file(READ "${SCRATCH}/valued-back.nmf" exported)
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
edited(seven.nmf "bytes\"01000000\"" "bytes\"07000000\"")
run(0 check seven.nmf valued.nms MATCHES "1 changed, 0 created, 0 deleted")
run(0 compile seven.nmf valued.nms -o seven.nms)
run(0 decompile seven.nms -o seven-back.nmf)
file(READ "${SCRATCH}/seven-back.nmf" after)
if(NOT after MATCHES "bytes\"07000000\"" OR after STREQUAL exported)
    message(SEND_ERROR "The edited value was not written")
endif()
# Everything else a complete source says asserts the base.
edited(wide.nmf "bytes\"01000000\"" "bytes\"0100000000\"")
run(2 check wide.nmf valued.nms MATCHES "one fixed int/bool Local buffer edit")
edited(priority.nmf "\"priority\": 0" "\"priority\": 5")
run(2 check priority.nmf valued.nms
    MATCHES "mismatch at source\\[0\\]\\.records\\[0\\]\\.data\\.priority \\(0 != 5\\)")
edited(name.nmf "script_" "renamed_")
run(2 check name.nmf valued.nms MATCHES "mismatch at source\\[0\\]\\.name")
edited(extra-field.nmf "\"has_flags\": 1," "\"has_flags\": 1, \"extra\": 1,")
run(2 check extra-field.nmf valued.nms MATCHES "mismatch at source\\[0\\]\\.records\\[1\\]\\.data;")
edited(other-field.nmf "\"has_flags\": 1," "\"had_flags\": 1,")
run(2 check other-field.nmf valued.nms
    MATCHES "mismatch at source\\[0\\]\\.records\\[1\\]\\.data\\.has_flags")
edited(missing-field.nmf "\"has_flags\": 1," "")
run(2 check missing-field.nmf valued.nms
    MATCHES "mismatch at source\\[0\\]\\.records\\[1\\]\\.data\\.has_flags")
