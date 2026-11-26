file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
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

set(unresolved [=[{
        "raw_id": 6000,
        "state": 2,
    }]=])
set(declaration [=[object "Demo Level": Level {
    "default_scene": ${default_scene},
    "current_scene": ${current_scene},
    "scenes": [3, 2, 3, none, {
            "raw_id": 6000,
            "state": 2,
        }],
    "has_embedded_scene": ${embedded},
}
]=])

foreach(mode IN ITEMS bound sparse)
    set(base "${SCRATCH}/${mode}.cmo")
    set(source "${SCRATCH}/${mode}.nmf")
    set(rebuilt "${SCRATCH}/${mode}.rebuilt.cmo")
    set(reexported "${SCRATCH}/${mode}.rebuilt.nmf")
    if(mode STREQUAL bound)
        set(option)
        set(default_scene 2)
        set(current_scene 3)
        set(embedded true)
    else()
        set(option sparse)
        set(default_scene "${unresolved}")
        set(current_scene none)
        set(embedded false)
    endif()
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" ${option} RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not create the ${mode} Level fixture: ${result}")
    endif()
    run_cli(0 "" decompile "${base}" -o "${source}")
    file(READ "${source}" actual)
    file(SHA256 "${base}" base_sha)
    string(CONFIGURE "${declaration}" body)
    set(level "@[file_id: 1, base_sha256: \"${base_sha}\"]\n${body}")
    string(FIND "${actual}" "${level}" prefix)
    if(NOT prefix EQUAL 0 OR NOT actual MATCHES "object Backdrop: Texture")
        message(FATAL_ERROR "Expected Level scene references in saved order alongside scene and resource declarations.\n${actual}")
    endif()

    run_cli(0 "" check "${source}" "${base}")
    run_cli(0 "" compile "${source}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    run_cli(0 "" decompile "${rebuilt}" -o "${reexported}")
    file(SHA256 "${rebuilt}" rebuilt_sha)
    file(READ "${reexported}" again)
    string(REPLACE "base_sha256: \"${rebuilt_sha}\"" "base_sha256: \"${base_sha}\"" again "${again}")
    if(NOT again STREQUAL actual)
        message(FATAL_ERROR "The Level assertions changed after reload")
    endif()

    if(mode STREQUAL bound)
        refuse_change(default "\\.default_scene" "\"default_scene\": 2," "\"default_scene\": 3,")
        refuse_change(current "\\.current_scene" "\"current_scene\": 3," "\"current_scene\": 2,")
        refuse_change(order "\\.scenes\\[0\\]" "[3, 2, 3, none," "[2, 3, 3, none,")
        refuse_change(duplicate "\\.scenes\\[2\\]" "[3, 2, 3, none," "[3, 2, 2, none,")
        refuse_change(embedded "\\.has_embedded_scene" "\"has_embedded_scene\": true" "\"has_embedded_scene\": false")

        # Earlier exports of this same base contain the Scene, Entity3D and
        # Texture declarations. Their replay must retain the Level as well.
        string(LENGTH "${level}" level_size)
        string(SUBSTRING "${actual}" ${level_size} -1 previous)
        set(legacy "${SCRATCH}/legacy.nmf")
        set(legacy_rebuilt "${SCRATCH}/legacy.cmo")
        file(WRITE "${legacy}" "${previous}")
        run_cli(0 "" check "${legacy}" "${base}")
        run_cli(0 "" compile "${legacy}" "${base}" -o "${legacy_rebuilt}")
        file(SHA256 "${legacy_rebuilt}" legacy_sha)
        if(NOT legacy_sha STREQUAL rebuilt_sha)
            message(FATAL_ERROR "Adding Level assertions changed the saved document")
        endif()
    else()
        refuse_change(unresolved "\\.default_scene" "\"default_scene\": ${unresolved}" "\"default_scene\": none")
        refuse_change(absent "\\.current_scene" "\"current_scene\": none" "\"current_scene\": 3")
    endif()
endforeach()
