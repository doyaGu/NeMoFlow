file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

function(entity output id name parent)
    set(header "@[file_id: ${id}, base_sha256: \"${base_sha}\"]\nobject ${name}: Entity3D {\n")
    set(field "")
    if(NOT parent STREQUAL "")
        set(field "    \"parent\": ${parent},\n")
    endif()
    if(ARGC GREATER 4)
        string(APPEND field "    \"world_position\": ${ARGV4},\n")
    endif()
    set("${output}" "${header}${field}}\n" PARENT_SCOPE)
    set("${output}_old" "${header}}\n" PARENT_SCOPE)
endfunction()

function(refuse_change name path from to)
    string(REPLACE "${from}" "${to}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion did not change")
    endif()
    set(edited "${SCRATCH}/changed-${name}.nmf")
    file(WRITE "${edited}" "${changed}")
    run_cli(2 "E_FLOW_PRECONDITION: mismatch at .*${path}" check "${edited}" "${base}")
    run_cli(2 "E_FLOW_PRECONDITION: mismatch at .*${path}" compile "${edited}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL rebuilt_sha)
        message(FATAL_ERROR "Changing the ${name} assertion overwrote the result")
    endif()
endfunction()

set(base "${SCRATCH}/base.cmo")
set(source "${SCRATCH}/base.nmf")
set(rebuilt "${SCRATCH}/rebuilt.cmo")
set(reexported "${SCRATCH}/rebuilt.nmf")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not create the hierarchy fixture: ${result}")
endif()

run_cli(0 "" decompile "${base}" -o "${source}")
file(READ "${source}" actual)
file(SHA256 "${base}" base_sha)
set(raw_parent [=[{
        "raw_id": 7000,
        "state": 2,
    }]=])
entity(mount 1 Mount "")
entity(decoy 2 Mount "")
entity(left 3 Left 1)
entity(right 4 Right 1)
entity(tip 5 Tip 3 "[1.5, 3.0, -2.0]")
entity(legacy 6 Legacy 2 "[-4.0, 1.0, 0.5]")
entity(unresolved 7 Unresolved "${raw_parent}")
entity(explicit_null 8 ExplicitNull none)
set(scene_body [=[object Preview: Scene {
    "members": [{
            "file_id": 4,
            "flags": 1,
            "initial_condition": none,
            "reserved": none,
        }],
}
]=])
set(scene "@[file_id: 9, base_sha256: \"${base_sha}\"]\n${scene_body}")
if(NOT actual STREQUAL "${mount}${decoy}${left}${right}${tip}${legacy}${unresolved}${explicit_null}${scene}")
    message(FATAL_ERROR "Expected saved parent identities, object order and separate Scene membership.\n${actual}")
endif()

run_cli(0 "" check "${source}" "${base}")
run_cli(0 "" compile "${source}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
run_cli(0 "" decompile "${rebuilt}" -o "${reexported}")
file(SHA256 "${rebuilt}" rebuilt_sha)
file(READ "${reexported}" again)
string(REPLACE "base_sha256: \"${rebuilt_sha}\"" "base_sha256: \"${base_sha}\"" again "${again}")
if(NOT again STREQUAL actual)
    message(FATAL_ERROR "Entity hierarchy assertions changed after reload")
endif()

set(old_source "${SCRATCH}/previous.nmf")
set(old_rebuilt "${SCRATCH}/previous.cmo")
file(WRITE "${old_source}" "${mount_old}${decoy_old}${left_old}${right_old}${tip_old}${legacy_old}${unresolved_old}${explicit_null_old}${scene}")
run_cli(0 "" check "${old_source}" "${base}")
run_cli(0 "" compile "${old_source}" "${base}" -o "${old_rebuilt}")
file(SHA256 "${old_rebuilt}" old_sha)
if(NOT old_sha STREQUAL rebuilt_sha)
    message(FATAL_ERROR "Adding Entity3D parent assertions changed the saved document")
endif()

refuse_change(identity "\\.parent" "object Left: Entity3D {\n    \"parent\": 1," "object Left: Entity3D {\n    \"parent\": 2,")
refuse_change(nested "\\.parent" "\"parent\": 3," "\"parent\": 1,")
refuse_change(order "\\.attrs\\.file_id" "${left}${right}" "${right}${left}")
refuse_change(raw "\\.parent\\.raw_id" "\"raw_id\": 7000" "\"raw_id\": 7001")
refuse_change(null "\\.fields" "${explicit_null}" "${explicit_null_old}")
