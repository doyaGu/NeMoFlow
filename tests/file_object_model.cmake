file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(base "${SCRATCH}/base.cmo")
set(source "${SCRATCH}/base.nmf")
set(rebuilt "${SCRATCH}/rebuilt.cmo")
set(reexported "${SCRATCH}/rebuilt.nmf")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not create the object model fixture: ${result}")
endif()

run_cli(0 "" decompile "${base}" -o "${source}")
file(READ "${source}" actual)
file(SHA256 "${base}" base_sha)
set(entity "@[file_id: 1, base_sha256: \"${base_sha}\"]\nobject \"Moving Platform\": Entity3D {\n}\n")
set(script [=[script Motion on object(file_id: 1) {
    in Start;
    out Done;
    link Start -> Done;
}

]=])
set(script "@[file_id: 4, base_sha256: \"${base_sha}\"]\n${script}")

function(scene output id name flags position)
    set(body [=[object ${name}: Scene {
    "members": [{
            "file_id": 1,
            "flags": ${flags},
            "initial_condition": {
                "class_id": 33,
                "data_version": 10,
                "chunk_version": 7,
                "chunk_class_id": 33,
                "options": 520,
                "data": [1048576, 0, 0, 262155, 1065353216, 0, 0, 0, 1065353216, 0, 0, 0, 1065353216, ${position}, 0, 0],
                "ids": [],
                "chunk_refs": [],
                "managers": [],
                "chunks": [],
            },
            "reserved": none,
        }],
}
]=])
    string(CONFIGURE "${body}" body)
    set("${output}" "@[file_id: ${id}, base_sha256: \"${base_sha}\"]\n${body}" PARENT_SCOPE)
endfunction()

# Scene-local initial positions are stored as binary32 words for 2.0 and 4.0.
scene(gameplay 2 Gameplay 65 1073741824)
scene(preview 3 Preview 72 1082130432)
if(NOT actual STREQUAL "${entity}${gameplay}${preview}${script}")
    message(FATAL_ERROR "Expected one shared entity, two scene descriptors and one hosted script.\n${actual}")
endif()

run_cli(0 "" check "${source}" "${base}")
run_cli(0 "" compile "${source}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
run_cli(0 "" decompile "${rebuilt}" -o "${reexported}")
file(SHA256 "${rebuilt}" rebuilt_sha)
file(READ "${reexported}" again)
string(REPLACE "base_sha256: \"${rebuilt_sha}\"" "base_sha256: \"${base_sha}\"" again "${again}")
if(NOT again STREQUAL actual)
    message(FATAL_ERROR "Object and relation assertions changed after reload\n${again}")
endif()

# Script-only sources emitted before object declarations remain replayable.
set(legacy "${SCRATCH}/legacy.nmf")
set(legacy_rebuilt "${SCRATCH}/legacy.cmo")
file(WRITE "${legacy}" "${script}")
run_cli(0 "" check "${legacy}" "${base}")
run_cli(0 "" compile "${legacy}" "${base}" -o "${legacy_rebuilt}")
file(SHA256 "${legacy_rebuilt}" legacy_sha)
if(NOT legacy_sha STREQUAL rebuilt_sha)
    message(FATAL_ERROR "Object assertions changed the saved artifact")
endif()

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

refuse_change(class "\\.type" "Entity3D {" "Scene {")
refuse_change(member "\\.file_id" "\"file_id\": 1," "\"file_id\": 3,")
refuse_change(flags "\\.flags" "\"flags\": 65," "\"flags\": 72,")
refuse_change(initial_condition "\\.initial_condition" "1073741824" "1082130432")
refuse_change(host "\\.owner" "on object(file_id: 1)" "on object(file_id: 2)")
refuse_change(missing "source\\[2\\]" "${preview}" "")
