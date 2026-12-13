# Pin the phase and location even when regenerating the corpus snapshots.
# A single local correction must make each original input pass analysis.
function(check_repair name diagnostic before after)
    set(input "${CMAKE_CURRENT_LIST_DIR}/corpus/${name}.nmf")
    execute_process(COMMAND "${SEMANTICS}" analyze "${input}"
        RESULT_VARIABLE status ERROR_VARIABLE error ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT status STREQUAL "1" OR NOT error STREQUAL "${input}: E_FLOW_STATIC ${diagnostic}")
        message(FATAL_ERROR "${name}: expected E_FLOW_STATIC ${diagnostic}, got ${status} ${error}")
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

check_repair(cli-base-001 "1:44: A saved node reference requires an asserted type"
    "node =" "node<Nop> =")
check_repair(cli-templates-004 "2:7: 'delay' is not declared in this graph"
    "delay.out[0]" "Activate")
check_repair(reject-pin-link-given
    "9:5: parameter has multiple producers or a value plus an explicit source"
    " = false" "")
check_repair(reject-type-contract-derives "2:42: integer storage requires an int32 value for 'p'"
    "0.5" "1")
