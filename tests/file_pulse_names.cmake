file(MAKE_DIRECTORY "${SCRATCH}/lib")
unset(ENV{NMO_DATA_DIR})
include("${CMAKE_CURRENT_LIST_DIR}/editor_rectangles.cmake")
file(WRITE "${SCRATCH}/lib/names.nmf" [=[
@[guid: guid"4E4D4601-00000007", version: 1]
export block Relay {
    in Enter;
    out Exit;
    node no_op: Nop;
    link Enter -> no_op.in[0];
    link no_op.out[0] -> Exit;
}
]=])

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" --library "${SCRATCH}/lib" --library "${CMAKE_CURRENT_LIST_DIR}/../library" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(source "${SCRATCH}/names.nmf")
set(seed "${SCRATCH}/names.seed.nms")
set(base "${SCRATCH}/names.nms")
set(exported "${SCRATCH}/names.back.nmf")
set(rebuilt "${SCRATCH}/names.again.nms")
file(WRITE "${source}" [=[
import names as names;
script PulseNames {
    in First;
    in Second;
    in Third;
    in Reserved;
    out Main;
    out Empty;
    out Other;
    node Native: Nop;
    node Inline: names.Relay;
    node Blank: Nop;
    link First -> Native.in[0];
    link Second -> Inline.in[0];
    link Third -> Blank.in[0];
    link Reserved -> Other;
    link Native.out[0] -> Main;
    link Inline.out[0] -> Main;
    link Blank.out[0] -> Empty;
}
]=])
run_cli(0 "" compile --new "${source}" -o "${seed}")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${seed}" "${base}"
    RESULT_VARIABLE result OUTPUT_VARIABLE ids OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not prepare the original names: ${result}")
endif()
list(GET ids 0 script)
list(GET ids 1 first)
list(GET ids 2 second)
list(GET ids 3 third)
list(GET ids 5 main)
list(GET ids 6 empty)
list(GET ids 8 native)
list(GET ids 9 inline)
list(GET ids 10 blank)

run_cli(0 "" decompile "${base}" --import names -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
string(CONCAT expected
    "import names as names;\n"
    "@[file_id: ${script}, base_sha256: \"${base_sha}\", raw_name: bytes\"526f6f74e080af\"]\n"
    "script script_${script} {\n"
    "    @[file_id: ${first}, raw_name: \"Shared\"] in in_${first}_1;\n"
    "    @[file_id: ${second}, raw_name: \"Shared\"] in in_${second};\n"
    "    @[file_id: ${third}, raw_name: bytes\"41fe\"] in in_${third};\n"
    "    in in_${first};\n"
    "    @[file_id: ${main}, raw_name: \"Shared\"] out out_${main};\n"
    "    @[file_id: ${empty}, raw_name: none] out out_${empty};\n"
    "    out \"Café\";\n"
    "    @[file_id: ${native}, raw_name: \"Shared\"] node node_${native}: Nop;\n"
    "    @[file_id: ${inline}, raw_name: bytes\"ff81\"] node node_${inline}: names.Relay;\n"
    "    @[file_id: ${blank}, raw_name: none] node node_${blank}: Nop;\n"
    "    link in_${first}_1 -> node_${native}.in[0];\n"
    "    link in_${second} -> node_${inline}.in[0];\n"
    "    link in_${third} -> node_${blank}.in[0];\n"
    "    link in_${first} -> \"Café\";\n"
    "    link node_${native}.out[0] -> out_${main};\n"
    "    link node_${inline}.out[0] -> out_${main};\n"
    "    link node_${blank}.out[0] -> out_${empty};\n}\n\n")
without_editor_rectangles(topology "${actual}")
if(NOT topology STREQUAL expected)
    message(FATAL_ERROR "Expected stable symbols and exact original names. Got\n${actual}")
endif()

run_cli(0 "" check "${exported}" "${base}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The saved names changed on a roundtrip")
endif()
run_cli(0 "" decompile "${rebuilt}" --import names -o "${SCRATCH}/names.again.nmf")
file(READ "${SCRATCH}/names.again.nmf" reexported)
if(NOT reexported STREQUAL actual)
    message(FATAL_ERROR "The symbols or assertions changed when exported again after reload")
endif()

function(refuse_change name diagnostic old new)
    string(REPLACE "${old}" "${new}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    set(source "${SCRATCH}/names-${name}.nmf")
    file(WRITE "${source}" "${changed}")
    run_cli(2 "${diagnostic}" check "${source}" "${base}")
    run_cli(2 "${diagnostic}" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL base_sha)
        message(FATAL_ERROR "A rejected assertion overwrote the output")
    endif()
endfunction()
refuse_change(root E_FLOW_PRECONDITION "bytes\"526f6f74e080af\"" "bytes\"526f6f74e080ae\"")
refuse_change(original E_FLOW_PRECONDITION "raw_name: \"Shared\"] in" "raw_name: \"Other\"] in")
refuse_change(bytes E_FLOW_PRECONDITION "bytes\"ff81\"" "bytes\"ff82\"")
refuse_change(empty E_FLOW_PRECONDITION "raw_name: none] out" "raw_name: \"Filled\"] out")
refuse_change(id E_FLOW_PRECONDITION "@[file_id: ${first}, raw_name" "@[file_id: ${second}, raw_name")
refuse_change(endpoint E_FLOW_PRECONDITION "link in_${first}_1 ->" "link in_${second} ->")
refuse_change(duplicate-symbol E_FLOW_SYNTAX "in in_${first}_1;" "in in_${first};")
