file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

function(object output id name type fields)
    set("${output}" "@[file_id: ${id}, base_sha256: \"${base_sha}\"]\nobject ${name}: ${type} {\n${fields}}\n" PARENT_SCOPE)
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
    message(FATAL_ERROR "Could not create the Entity3D mesh fixture: ${result}")
endif()

run_cli(0 "" decompile "${base}" -o "${source}")
file(READ "${source}" actual)
file(SHA256 "${base}" base_sha)
object(shared 1 Surface Mesh "")
object(decoy 2 Surface Mesh "")
object(detail 3 Detail Mesh "")
object(platform 4 Platform Entity3D [=[    "current_mesh": 1,
    "meshes": [2, 1, 1, none, {
            "raw_id": 7000,
            "state": 2,
        }],
]=])
set(wall_spatial [=[    "parent": 4,
    "world_position": [2.0, 3.0, 4.0],
]=])
object(wall 5 Wall Entity3D "${wall_spatial}    \"current_mesh\": 1,\n    \"meshes\": [1],\n")
object(preview 6 Preview Entity3D "    \"current_mesh\": 3,\n    \"meshes\": [2],\n")
object(empty 7 Empty Entity3D "    \"current_mesh\": none,\n    \"meshes\": [],\n")
object(plain 8 Plain Entity3D "")
object(pending 9 Pending Entity3D [=[    "current_mesh": {
        "raw_id": 7100,
        "state": 2,
    },
    "meshes": [],
]=])
if(NOT actual STREQUAL "${shared}${decoy}${detail}${platform}${wall}${preview}${empty}${plain}${pending}")
    message(FATAL_ERROR "Expected anchored mesh identities, current selection and ordered saved slots.\n${actual}")
endif()

run_cli(0 "" check "${source}" "${base}")
run_cli(0 "" compile "${source}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
run_cli(0 "" decompile "${rebuilt}" -o "${reexported}")
file(SHA256 "${rebuilt}" rebuilt_sha)
file(READ "${reexported}" again)
string(REPLACE "base_sha256: \"${rebuilt_sha}\"" "base_sha256: \"${base_sha}\"" again "${again}")
if(NOT again STREQUAL actual)
    message(FATAL_ERROR "Entity3D mesh assertions changed after reload")
endif()

set(old_source "${SCRATCH}/previous.nmf")
set(old_rebuilt "${SCRATCH}/previous.cmo")
object(old_platform 4 Platform Entity3D "")
object(old_wall 5 Wall Entity3D "${wall_spatial}")
object(old_preview 6 Preview Entity3D "")
object(old_empty 7 Empty Entity3D "")
object(old_pending 9 Pending Entity3D "")
file(WRITE "${old_source}" "${old_platform}${old_wall}${old_preview}${old_empty}${plain}${old_pending}")
run_cli(0 "" check "${old_source}" "${base}")
run_cli(0 "" compile "${old_source}" "${base}" -o "${old_rebuilt}")
file(SHA256 "${old_rebuilt}" old_sha)
if(NOT old_sha STREQUAL rebuilt_sha)
    message(FATAL_ERROR "Adding mesh assertions changed the saved document")
endif()

refuse_change(identity "\\.current_mesh" "\"current_mesh\": 1," "\"current_mesh\": 2,")
refuse_change(independent "\\.current_mesh" "\"current_mesh\": 3," "\"current_mesh\": 2,")
refuse_change(order "\\.meshes\\[0\\]" "[2, 1, 1, none," "[1, 2, 1, none,")
refuse_change(duplicate "\\.meshes\\[2\\]" "[2, 1, 1, none," "[2, 1, 2, none,")
refuse_change(raw_slot "\\.meshes\\[4\\]\\.raw_id" "\"raw_id\": 7000" "\"raw_id\": 7001")
refuse_change(raw_current "\\.current_mesh\\.raw_id" "\"raw_id\": 7100" "\"raw_id\": 7101")
refuse_change(empty "\\.current_mesh" "${empty}" "${old_empty}")
refuse_change(missing "\\.attrs\\.file_id" "${decoy}" "")
