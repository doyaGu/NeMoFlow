file(MAKE_DIRECTORY "${SCRATCH}")
set(graph "${SCRATCH}/compare.nms")
set(exported "${SCRATCH}/exported.nmf")

function(run_cli)
    execute_process(COMMAND "${CLI}" --library "${LIBRARY}" --data-dir "${DATA_DIR}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "nemoflow ${ARGN} failed: ${result}\n${output}${error}")
    endif()
    set(cli_output "${output}" PARENT_SCOPE)
endfunction()

run_cli(-f json compile --new "${SOURCE}" -o "${graph}")
if(NOT cli_output MATCHES "\"behavior\\.native-int-comparison\\.v1\":\"verified\"")
    message(FATAL_ERROR "Expected the native integer comparison capability in the compile report")
endif()
run_cli(decompile "${graph}" --import operations -o "${exported}")
file(READ "${exported}" text)
foreach(operation IN ITEMS Equal "\"Not Equal\"" Inferior "\"Inferior or Equal\"" Superior "\"Superior or Equal\"")
    if(NOT text MATCHES "operation [^:]+: operations\\.${operation}\\(int, int\\) -> bool;")
        message(FATAL_ERROR "Expected one saved ${operation}(int, int) -> bool")
    endif()
endforeach()
# Omit the semicolon because it also separates CMake list items.
string(REGEX MATCHALL "operation [^:\n]+: operations\\.[^\n]+\\(int, int\\) -> bool" comparisons "${text}")
list(LENGTH comparisons count)
if(NOT count EQUAL 12)
    message(FATAL_ERROR "Expected six source comparisons and six division guards, got ${count}")
endif()
# Two unconditional divisions retain their actual operands and three
# checked-arithmetic comparisons each. Neither faulting RHS may acquire
# the source comparison that would follow a successful division.
string(REGEX MATCHALL "operation [^:\n]+: operations\\.Equal\\(int, int\\) -> bool" equals "${text}")
list(LENGTH equals equal_count)
string(REGEX MATCHALL "operation [^:\n]+: operations\\.Division\\(int, int\\) -> int" divisions "${text}")
list(LENGTH divisions division_count)
if(NOT equal_count EQUAL 7 OR NOT division_count EQUAL 2)
    message(FATAL_ERROR "Expected one source equality plus six guards and two retained divisions; got ${equal_count}/${division_count}")
endif()
if(text MATCHES "4c42aace[- ]1da45635")
    message(FATAL_ERROR "Integer comparisons must not use Switch On Parameter")
endif()
run_cli(check "${exported}" "${graph}")

# Keep the operation, its other overloads, and its two int operands. Change
# only the selected result type: a name, GUID or arity check alone would pass.
set(reduced "${SCRATCH}/wrong-result")
file(MAKE_DIRECTORY "${reduced}")
file(GLOB catalogs "${DATA_DIR}/virtools_*.json")
file(COPY ${catalogs} DESTINATION "${reduced}")
set(functions "${reduced}/virtools_operation_functions.json")
file(READ "${functions}" original)
string(REGEX MATCH "\"function\":[ \t]*\"CKBoolInfIntInt\"[^}]+" entry "${original}")
string(REPLACE "0x1AD52A8E-0x5E741920" "0x5A5716FD-0x44E276D7" wrong "${entry}")
if(entry STREQUAL wrong)
    message(FATAL_ERROR "Could not change the integer comparison signature in the test catalog")
endif()
string(REPLACE "${entry}" "${wrong}" modified "${original}")
file(WRITE "${functions}" "${modified}")

file(SHA256 "${graph}" before)
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" --data-dir "${reduced}" compile --new "${SOURCE}" -o "${graph}"
    RESULT_VARIABLE result ERROR_VARIABLE error OUTPUT_QUIET)
file(SHA256 "${graph}" after)
if(NOT result EQUAL 2 OR NOT error MATCHES "behavior\\.native-int-comparison\\.v1.*74A36EF4-61262B24 \\(int, int\\) -> bool"
   OR NOT before STREQUAL after)
    message(FATAL_ERROR "Expected preflight to reject a wrong signature without a write: ${result} ${error}")
endif()
