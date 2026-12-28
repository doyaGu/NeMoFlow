# Pin the phase and location even when regenerating the corpus snapshots.
# A single local correction must make each original input pass analysis.
function(check_repair name diagnostic before after)
    set(code E_FLOW_STATIC)
    if(ARGC GREATER 4)
        set(code "${ARGV4}")
    endif()
    set(input "${CMAKE_CURRENT_LIST_DIR}/corpus/${name}.nmf")
    execute_process(COMMAND "${SEMANTICS}" analyze "${input}"
        RESULT_VARIABLE status ERROR_VARIABLE error ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT status STREQUAL "1" OR NOT error STREQUAL "${input}: ${code} ${diagnostic}")
        message(FATAL_ERROR "${name}: expected ${code} ${diagnostic}, got ${status} ${error}")
    endif()

    file(READ "${input}" source)
    string(REPLACE "${before}" "${after}" repaired "${source}")
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${name}-repaired.nmf")
    file(WRITE "${output}" "${repaired}")
    execute_process(COMMAND "${SEMANTICS}" analyze "${output}"
        RESULT_VARIABLE status ERROR_VARIABLE error)
    if(NOT status STREQUAL "0")
        message(FATAL_ERROR "${name}: repair failed: ${error}")
    endif()
endfunction()

check_repair(cli-base-001 "1:45: A saved node reference requires an asserted type"
    "node =" "node<Nop> =")
check_repair(cli-templates-004 "2:7: 'delay' is not declared in this graph"
    "delay.out[0]" "Activate")
check_repair(reject-pin-link-given
    "9:5: parameter has multiple producers or a value plus an explicit source"
    " = false" "")
check_repair(reject-type-contract-derives "2:34: integer storage requires an int32 value for 'p'"
    "0.5" "1")

check_repair(reject-then-output-linked
    "5:36: A then requires exactly one start and no other reader of 'relay' on this outlet"
    "link relay.out[0] -> Other;" "")
check_repair(reject-then-started-twice
    "12:36: A then requires exactly one start and no other reader of 'relay' on this outlet"
    "flow Alt -> relay.in[0];" "")
check_repair(reject-then-own-output "6:29: then follows a statement that starts a child node"
    " then out[0] { emit Other; }" ";")
check_repair(reject-unnamed-handler-behavior
    "6:16: Expected a graph pulse or direct child in flow; use link for an internal pulse"
    "Go -> lit" "Go -> Done")
check_repair(reject-unnamed-handler-event "5:10: 'all' is not declared in this graph"
    "flow all" "flow [A, B]")
check_repair(reject-unnamed-handler-order "7:11: Unknown handler or timer 'A' in order"
    "order A < h;" "" E_FLOW_RTL)
