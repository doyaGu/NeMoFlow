# Scripts without handler models. Keep the code under test structural.
# The interpreter runs an independent reference for the observed routes.
set(dir "${CMAKE_CURRENT_BINARY_DIR}/structural-corpus")
file(MAKE_DIRECTORY "${dir}/lib" "${dir}/shared")
configure_file("${samples}/design-019.nmf" "${dir}/lib/relays.nmf" COPYONLY)
configure_file("${samples}/cli-imports-001.nmf" "${dir}/lib/routes.nmf" COPYONLY)
configure_file("${samples}/cli-templates-000.nmf" "${dir}/shared/chain parts.nmf" COPYONLY)
file(WRITE "${dir}/Script.nmf" [=[
script Script {
    in Go; out End; out End2;
    node Source: Nop; graph Target { in A; out B; link A -> B; }
    node Source2: Nop; graph Target2 { in A; out B; link A -> B; }
    node Sink: Nop; node Sink2: Nop;
    link Go -> Source.in[0]; link Source.out[0] -> Target.in[0];
    link Target.out[0] -> Sink.in[0]; link Sink.out[0] -> End;
    link Go -> Source2.in[0]; link Source2.out[0] -> Target2.in[0];
    link Target2.out[0] -> Sink2.in[0]; link Sink2.out[0] -> End2;
}
]=])
file(WRITE "${dir}/Gameplay_Energy.nmf" [=[
script Gameplay_Energy {
    in Go; out End;
    node Delayer: Delayer with { pin "Time to Wait" = 0ms; }
    graph "sub Life" { in A; out B; link A -> B; }
    node Sink: Nop;
    link Go -> Delayer.in[0]; link Delayer.out["Out"] -> "sub Life".in[0];
    link "sub Life".out[0] -> Sink.in[0]; link Sink.out[0] -> End;
}
]=])

# Build the saved state that a delete-only edit expects.
read_sample(schedule-000 add)
string(REPLACE "AddBridge" "NativeEdit" add "${add}")
string(REPLACE "bridge" "nativeRegion" add "${add}")
file(WRITE "${dir}/add-script.nmf" "${add}")
read_sample(native-sync-004 unit)
read_sample(native-sync-005 overlay)
file(WRITE "${dir}/add-game.nmf" "${unit}\n${overlay}")

configure_file("${samples}/cli-imports-002.nmf" "${dir}/native.nmf" COPYONLY)
# Restore the libraries from the import and patch fixtures. Each entry
# below still imports its original path relative to the entry directory.
configure_file("${samples}/cli-templates-002.nmf" "${dir}/leaf.nmf" COPYONLY)
configure_file("${samples}/cli-imports-002.nmf" "${dir}/nodes.nmf" COPYONLY)
read_sample(cli-imports-008 inner)
read_sample(cli-templates-001 wrapper)
read_sample(cli-templates-002 relay)
string(REPLACE "Chain(count: count)" "inner.Relay" wrapper "${wrapper}")
file(WRITE "${dir}/lib.nmf" "${inner}\n${wrapper}")
file(WRITE "${dir}/wrapper.nmf" "${inner}\n${relay}")

set(cases "")
foreach(key IN LISTS structural ITEMS qualified-nop qualified-relay)
    if(key STREQUAL "qualified-nop")
        read_sample(accept-import-library source)
        string(REPLACE "node own: Nop;" "node own: file.Nop;" source "${source}")
    elseif(key STREQUAL "qualified-relay")
        read_sample(scratch-011 source)
        string(REPLACE "bb." "virtools." source "${source}")
    else()
        read_sample("${key}" source)
    endif()
    if(key STREQUAL "cli-regions-001")
        read_sample(schedule-000 bridge)
        string(FIND "${bridge}" "${source}" offset)
        if(NOT offset EQUAL 0)
            message(FATAL_ERROR "Bridge prefix no longer matches")
        endif()
        string(LENGTH "${source}" start)
        string(SUBSTRING "${bridge}" ${start} -1 tail)
        string(APPEND source "${tail}")
    elseif(key STREQUAL "cli-native-000")
        # The original Data template substitutes the Counter body here.
        string(REPLACE "COUNTER" [=[node counter: Counter {
            in In; in "Loop In"; out Out; out "Loop Out";
            pin Count: int; pin "Start Index": int = 1; pin Step: int = 1;
            pout Value: int = 0;
        }]=] source "${source}")
    endif()
    set(script Probe)
    set(entry Entry)
    set(sink Sink)
    set(reference relay)
    set(previous -)
    set(block "")
    if(key STREQUAL "cli-imports-007")
        set(block lib.Wrapper)
    elseif(key STREQUAL "cli-imports-008")
        set(block inner.Relay)
    elseif(key STREQUAL "cli-storage-000")
        # Restore Stored from the multi-storage template. message_origin
        # reserves IDs 99..102 for the two curves, buffer and message.
        set(script Script)
        set(entry Source)
        set(reference stored)
        string(APPEND source [=[
    in Activate; out Done;
    local actor: "Behavioral Object" = object(file_id: 1);
    local ping: Message = message("Custom Ping");
    local attribute_id: Attribute = attribute("Energy");
    local buffer: Buffer = bytes"010203";
    local borrowed: Buffer = saved_value(file_id: 101);
    local curve: "2D Curve" = saved_value(file_id: 99);
    local refs: "2D Curve" = saved_value(file_id: 100);
    local literal: "2D Curve" = subchunk(bytes"000007000400000034120000000000000000A03F000020C0");
    local copied_message: Message = saved_value(file_id: 102);
    node listener: "Wait Message" {
        target Target: "Behavioral Object";
        in In; in Stop; out Out; pin Message: Message;
    }
    link actor -> listener.target[0];
    link ping -> listener.pin[0];
    link Activate -> listener.in[0];
    link listener.out[0] -> Done;
}
]=])
        # The storage integration test instantiated the generated(2)
        # template with Stored instead of Relay.
        read_sample(cli-templates-011 route)
        string(REPLACE "SCOPE" "banks" route "${route}")
        string(REPLACE "INTERVAL" "0..2" route "${route}")
        string(REPLACE "bridge: Relay" "bridge: Stored" route "${route}")
        string(APPEND source "${route}")
    elseif(key MATCHES "^cli-imports-02[012]$")
        set(block lib.Relay)
    elseif(key MATCHES "^(cli-imports-00[23]|cli-patch-004|design-018)$")
        set(script Script)
        set(entry Source)
        set(reference message)
        if(NOT key STREQUAL "design-018")
            set(listener Listener)
            if(key MATCHES "^(cli-imports-003|cli-patch-004)$")
                set(listener nodes.Listener)
            endif()
            string(APPEND source "\noverlay Listen for script(\"Script\") {
                ref src: node<Nop> = path(\"Source\");
                ref dst: graph = path(\"Target\");
                ref old: link = edge(src.out[0],dst.in[0],initial_delay:0,current_delay:0);
                delete old;
                node bridge: ${listener};
                link src.out[0] -> bridge.in[0];
                link bridge.out[0] -> dst.in[0];
            }\n")
        endif()
    elseif(source MATCHES "overlay [^ ]+ for script")
        if(source MATCHES "Gameplay_Energy")
            set(script Gameplay_Energy)
            set(entry Delayer)
        else()
            set(script Script)
            set(entry Source)
            set(reference both)
        endif()
        if(key STREQUAL "native-sync-007")
            set(previous add-game)
        elseif(key STREQUAL "scratch-003")
            set(previous add-script)
        elseif(key STREQUAL "design-014")
            set(previous design-013)
        elseif(key MATCHES "^(scratch-023|cli-managed-000)$")
            set(previous schedule-000)
        elseif(key STREQUAL "design-017")
            set(reference second)
            set(entry counter)
        endif()
    elseif(key MATCHES "^scratch-06[23]$")
        set(script SequenceWitness)
        set(sink done)
        set(entry groups)
        set(bindings "local Team: Group = none; link Team -> groups.pin[0];")
        if(key STREQUAL "scratch-063")
            set(entry rows)
            string(APPEND bindings "local Table: Array = none; link Table -> rows.target[0];")
        endif()
        string(REGEX REPLACE "\\}[ \n]*$" "${bindings} }" source "${source}")
    elseif(key MATCHES "^cli-imports-00[01]$")
        if(key STREQUAL "cli-imports-001")
            set(source "import \"./lib/routes.nmf\" as routes;")
        endif()
        set(block routes.Chain)
    elseif(source MATCHES "script [A-Za-z_]+ = ([A-Za-z_]+);")
        set(block "${CMAKE_MATCH_1}")
        string(REGEX REPLACE "script [A-Za-z_]+ = [A-Za-z_]+;" "" source "${source}")
    elseif(source MATCHES "script [A-Za-z_]+ *\\{")
        string(REGEX REPLACE "script [A-Za-z_]+ *\\{" "block Subject {" source "${source}")
        set(block Subject)
        if(key STREQUAL "accept-wire-conditional")
            set(reference wire)
            string(REGEX REPLACE "\\}[ \n]*$" "
                in Go; out Done; local Captured: int = -1;
                node tally: Counter with { pin Count = 1; }
                link w -> tally.pin[1]; link Go -> tally.in[0];
                link tally.pout[0] -> Captured; link tally.out[1] -> Done; }" source "${source}")
        endif()
        if(key STREQUAL "accept-block-identity-instance")
            string(REGEX REPLACE "\\}[ \n]*$" "out Unused; link a.out[0] -> Unused; }" source "${source}")
        endif()
        if(key MATCHES "^accept-(block-|pin-)")
            set(reference quiet)
        endif()
    elseif(source MATCHES "block ([A-Za-z_]+)")
        set(block "file.${CMAKE_MATCH_1}")
        if(key MATCHES "^cli-templates-00[16]$")
            read_sample(cli-templates-000 chain)
            set(source "${chain}\n${source}")
        elseif(key STREQUAL "design-016")
            read_sample(design-015 chain)
            string(FIND "${chain}" "const Sources" end)
            string(SUBSTRING "${chain}" 0 ${end} chain)
            set(source "${chain}\n${source}")
        endif()
    else()
        message(FATAL_ERROR "Missing structural driver for ${key}")
    endif()
    if(key STREQUAL "cli-native-000")
        set(reference counter)
    endif()
    if(block)
        string(APPEND source "\nscript Probe {
            in Go; node Entry: virtools.Nop; node Unit: ${block}; node Sink: virtools.Nop;
            link Go -> Entry.in[0]; link Entry.out[0] -> Unit.in[0];
            link Unit.out[0] -> Sink.in[0];")
        if(key STREQUAL "accept-pin-link-library-default")
            string(APPEND source "node Sink2: virtools.Nop; link Unit.out[1] -> Sink2.in[0];")
        endif()
        string(APPEND source "\n}\n")
    endif()
    file(WRITE "${dir}/${key}.nmf" "${source}")
    string(APPEND cases "${key} ${script} ${previous} ${entry} ${sink} ${reference}\n")
endforeach()
file(WRITE "${dir}/cases.list" "${cases}")

# Some type and port contracts can only be refused by the real catalog.
# Check those diagnostics even though the behavior driver sees no model.
set(refusals "")
foreach(key IN LISTS host_checks ITEMS cli-imports-009 accept-operation-beside-behavior)
    read_sample("${key}" source)
    if(key IN_LIST declarations)
        set(diagnostic "E_FLOW_NEW expected")
    elseif(key IN_LIST anchored)
        set(diagnostic "E_FLOW_LINK anchor")
    elseif(key STREQUAL "accept-block-identity-in-place")
        set(diagnostic "E_FLOW_STATIC 4E4D4601-00000001")
    elseif(key STREQUAL "accept-operation-beside-behavior")
        set(diagnostic "E_FLOW_STATIC 6DF3B5E2-4EE45A4B")
    elseif(key STREQUAL "accept-operation-items")
        set(diagnostic "E_FLOW_STATIC 4E4D4607-00000001")
    elseif(key STREQUAL "accept-type-empty-member")
        set(diagnostic "E_FLOW_STATIC 4E4D4605-00000001")
    elseif(key STREQUAL "accept-node-body")
        set(diagnostic "E_FLOW_STRUCTURE omits")
    elseif(key STREQUAL "accept-import-library")
        set(diagnostic "E_FLOW_STATIC file.Nop")
    elseif(key STREQUAL "cli-imports-009")
        set(diagnostic "E_FLOW_IMPORT duplicate")
    elseif(key STREQUAL "reject-type-contract-absent")
        set(diagnostic "E_FLOW_STATIC 4E4D4602-00000009")
    elseif(key STREQUAL "reject-type-contract-saver")
        set(diagnostic "E_FLOW_STATIC 466A0FAC-00000000")
    elseif(key MATCHES "^reject-type-contract-(kept|member|size|slot)$")
        set(diagnostic "E_FLOW_STATIC ${CMAKE_MATCH_1}")
    else()
        message(FATAL_ERROR "Missing host diagnostic for ${key}")
    endif()
    file(WRITE "${dir}/${key}.nmf" "${source}")
    string(APPEND refusals "${key} ${diagnostic}\n")
endforeach()
# Recreate the failure under the intended environment. A missing file is
# not evidence of a cycle, size violation or inaccessible namespace.
configure_file("${samples}/cli-imports-015.nmf" "${dir}/source.nmf" COPYONLY)
file(WRITE "${dir}/loop.nmf" "import \"./loop.nmf\" as loop;\n")
string(REPEAT "x" 1048576 excess)
file(WRITE "${dir}/large.nmf" "//${excess}")
unset(excess)
file(WRITE "${dir}/bad.nmf" "block Bad( {")
configure_file("${samples}/schedule-000.nmf" "${dir}/overlay.nmf" COPYONLY)
if(UNIX)
    file(CREATE_LINK "leaf.nmf" "${dir}/link.nmf" SYMBOLIC)
    configure_file("${samples}/cli-imports-012.nmf" "${dir}/cli-imports-012.nmf" COPYONLY)
    string(APPEND refusals "cli-imports-012 E_FLOW_IMPORT symlinks\n")
endif()
foreach(num IN ITEMS 015 016 017 018 019 020 021 022)
    set(key "cli-imports-${num}")
    read_sample("${key}" source)
    # Declaration cycles are permitted. A cyclic module still cannot
    # introduce the same import alias twice.
    if(num STREQUAL "015" OR num STREQUAL "016")
        string(APPEND source "\n${source}")
    endif()
    set(diagnostic "E_FLOW_IMPORT duplicate")
    if(num STREQUAL "017")
        set(diagnostic "E_FLOW_IMPORT limit")
    elseif(num STREQUAL "018")
        set(diagnostic "E_FLOW_SYNTAX Expected")
    elseif(num STREQUAL "019")
        set(diagnostic "E_FLOW_IMPORT only")
    elseif(num MATCHES "^02")
        # The same valid imports also occur with intentionally invalid uses.
        set(instance lib.inner.Relay)
        set(diagnostic "E_FLOW_NAME inner")
        if(num STREQUAL "021")
            set(instance lib.Nop)
            set(diagnostic "E_FLOW_NAME Nop")
        elseif(num STREQUAL "022")
            set(instance Relay)
            set(diagnostic "E_FLOW_STATIC neither")
        endif()
        string(APPEND source "\nscript Probe { node bad: ${instance}; }")
        string(APPEND key "-private")
    endif()
    file(WRITE "${dir}/${key}.nmf" "${source}")
    string(APPEND refusals "${key} ${diagnostic}\n")
endforeach()
file(WRITE "${dir}/refusals.list" "${refusals}")
set(no_events "")
foreach(key IN LISTS passive)
    configure_file("${samples}/${key}.nmf" "${dir}/${key}.nmf" COPYONLY)
    string(APPEND no_events "${key}\n")
endforeach()
file(WRITE "${dir}/passive.list" "${no_events}")
# Compile the unmodified inputs against their own catalog first. Only the
# operation probe adds consumers for otherwise idle inputs.
set(plugin_cases "")
foreach(key IN LISTS plugin_inputs)
    string(APPEND plugin_cases "${key}\n")
endforeach()
file(WRITE "${dir}/plugins.list" "${plugin_cases}operations\n")
read_sample(accept-operation-items operations)
# Parameter operations publish only on demand. Force the nested result
# before sampling the parent graph's output.
string(REPLACE "block Twice {" [=[block Twice {
    in Run; out Ready;
    node read: Counter with { pin Count = 1; }
    link Run -> read.in[0]; link double.pout[0] -> read.pin[1];
    link read.out[1] -> Ready;]=] operations "${operations}")
string(REGEX REPLACE "\\}[ \n]*$" [=[
    in Go;
    node observe: prototype<guid"4E4D46AA-00000001">;
    link Go -> twice.in[0]; link twice.out[0] -> observe.in[0];
    link sum.pout[0] -> observe.pin[0];
    link negative.pout[0] -> observe.pin[1];
    link pick.pout[0] -> observe.pin[2];
    link scaled.pout[0] -> observe.pin[3];
    link twice.pout[0] -> observe.pin[4];
}
]=] operations "${operations}")
file(WRITE "${dir}/operations.nmf" "${operations}")
add_executable(test_nmf_structural_corpus structural_corpus_test.c engine_harness.c corpus_plugins.c)
target_link_libraries(test_nmf_structural_corpus PRIVATE nmf::libnmo_engine nmo::bb_virtools)
target_compile_features(test_nmf_structural_corpus PRIVATE c_std_17)
add_test(NAME nmf_file_structural_corpus
    COMMAND test_nmf_structural_corpus "${libnmo_DATA_DIR}" WORKING_DIRECTORY "${dir}")
