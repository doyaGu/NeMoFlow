file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

function(anchored output id declaration)
    set("${output}" "@[file_id: ${id}, base_sha256: \"${base_sha}\"]\n${declaration}" PARENT_SCOPE)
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

set(stone [=[object Stone: Material {
    "textures": [1, none, 2, none],
}
]=])
set(polished [=[object Polished: Material {
    "textures": [1, 1, none, {
            "raw_id": 4000,
            "state": 2,
        }],
}
]=])
set(script [=[script Motion on object(file_id: 5) {
    in Start;
    out Done;
    link Start -> Done;
}

]=])

foreach(mode IN ITEMS resources mixed)
    set(base "${SCRATCH}/${mode}.cmo")
    set(source "${SCRATCH}/${mode}.nmf")
    set(rebuilt "${SCRATCH}/${mode}.rebuilt.cmo")
    set(reexported "${SCRATCH}/${mode}.rebuilt.nmf")
    set(option)
    if(mode STREQUAL mixed)
        set(option script)
    endif()
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" ${option}
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not create the ${mode} texture fixture: ${result}")
    endif()
    run_cli(0 "" decompile "${base}" -o "${source}")
    file(READ "${source}" actual)
    file(SHA256 "${base}" base_sha)
    anchored(shared 1 "object \"Stone Texture\": Texture {\n}\n")
    anchored(other 2 "object \"Stone Texture\": Texture {\n}\n")
    anchored(first 3 "${stone}")
    anchored(second 4 "${polished}")
    set(legacy "")
    if(mode STREQUAL mixed)
        anchored(host 5 "object Platform: Entity3D {\n}\n")
        anchored(motion 6 "${script}")
        set(legacy "${host}${motion}")
    endif()
    if(NOT actual STREQUAL "${shared}${other}${first}${second}${legacy}")
        message(FATAL_ERROR "Expected ordered texture references and a shared identity.\n${actual}")
    endif()

    run_cli(0 "" check "${source}" "${base}")
    run_cli(0 "" compile "${source}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    run_cli(0 "" decompile "${rebuilt}" -o "${reexported}")
    file(SHA256 "${rebuilt}" rebuilt_sha)
    file(READ "${reexported}" again)
    string(REPLACE "base_sha256: \"${rebuilt_sha}\"" "base_sha256: \"${base_sha}\"" again "${again}")
    if(NOT again STREQUAL actual)
        message(FATAL_ERROR "The material or texture assertions changed after reload")
    endif()

    if(mode STREQUAL resources)
        refuse_change(identity "\\.textures\\[0\\]" "[1, none, 2, none]" "[2, none, 2, none]")
        refuse_change(order "\\.textures\\[1\\]" "[1, none, 2, none]" "[1, 2, none, none]")
        refuse_change(unresolved "\\.raw_id" "\"raw_id\": 4000" "\"raw_id\": 4001")
        refuse_change(missing "source\\[1\\]" "${other}" "")
    else()
        set(before_resources "${SCRATCH}/legacy.nmf")
        set(legacy_rebuilt "${SCRATCH}/legacy.cmo")
        file(WRITE "${before_resources}" "${legacy}")
        run_cli(0 "" check "${before_resources}" "${base}")
        run_cli(0 "" compile "${before_resources}" "${base}" -o "${legacy_rebuilt}")
        file(SHA256 "${legacy_rebuilt}" legacy_sha)
        if(NOT legacy_sha STREQUAL rebuilt_sha)
            message(FATAL_ERROR "Adding resource assertions changed the saved document")
        endif()
    endif()
endforeach()
