file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(body [=[
script "Saved targets" on none {
    in Start;
    out Done;
    pin SharedActor: CK3dEntity;
    local DirectActor: CK3dEntity = none;
    target "Root receiver": CKBeObject;
    graph Direct {
        in Start;
        out Done;
        target "Child receiver": CK3dEntity;
        link Start -> Done;
    }
    graph Unbound {
        in Start;
        out Done;
        target "Spare receiver": CKBeObject;
        link Start -> Done;
    }
    link Start -> Direct.in[0];
    link Direct.out[0] -> Unbound.in[0];
    link Unbound.out[0] -> Done;
    link SharedActor -> "Root receiver";
    link DirectActor -> Direct.target[0];
}
]=])
# New scripts do not synthesize targetable graphs. The fixture attaches the
# targets to the saved root and children, including their actual sources.
string(REGEX REPLACE "[ \t]+target [^\n]+\n|[ \t]+link (SharedActor|DirectActor) [^\n]+\n" "" seed "${body}")
file(WRITE "${SCRATCH}/seed.nmf" "${seed}")
run_cli(0 "" compile --new "${SCRATCH}/seed.nmf" -o "${SCRATCH}/seed.nms")

function(refuse_change name from to)
    string(REPLACE "${from}" "${to}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion did not change")
    endif()
    set(source "${SCRATCH}/changed-${name}.nmf")
    file(WRITE "${source}" "${changed}")
    run_cli(2 "E_FLOW_PRECONDITION" check "${source}" "${base}")
    run_cli(2 "E_FLOW_PRECONDITION" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL sha)
        message(FATAL_ERROR "Changing the ${name} assertion overwrote the result")
    endif()
endfunction()

foreach(mode IN ITEMS plain disabled duplicate)
    set(base "${SCRATCH}/${mode}.nms")
    set(exported "${SCRATCH}/${mode}.back.nmf")
    set(rebuilt "${SCRATCH}/${mode}.again.nms")
    set(reexported "${SCRATCH}/${mode}.again.nmf")
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${SCRATCH}/seed.nms" "${base}" "${mode}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not create the ${mode} target fixture: ${result}")
    endif()
    run_cli(0 "" decompile --inline-raw "${base}" -o "${exported}")
    file(READ "${exported}" actual)
    file(SHA256 "${base}" sha)
    if(mode STREQUAL plain)
        set(expected "@[file_id: 1, base_sha256: \"${sha}\"]\n${body}\n")
        if(NOT actual STREQUAL expected)
            message(FATAL_ERROR "Expected ordinary target declarations and saved links. Got\n${actual}")
        endif()
    elseif(mode STREQUAL disabled)
        foreach(pattern IN ITEMS "graph Unbound [{]\n        raw self" "\"disabled\": 1"
                "target \"Root receiver\": CKBeObject" "target \"Child receiver\": CK3dEntity")
            if(NOT actual MATCHES "${pattern}")
                message(FATAL_ERROR "Expected ${pattern} in the mixed target export")
            endif()
        endforeach()
        if(actual MATCHES "target \"Spare receiver\"")
            message(FATAL_ERROR "A disabled target lost its raw representation")
        endif()
    elseif(NOT actual MATCHES "@\\[file_id: ([1-9][0-9]*), raw_name: \"Done\"\\] target target_([1-9][0-9]*): CKBeObject;"
            OR actual MATCHES "raw self")
        message(FATAL_ERROR "Expected an ordinary target with a reversible name assertion")
    endif()
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "The ${mode} target graph changed on a roundtrip")
    endif()
    run_cli(0 "" decompile --inline-raw "${rebuilt}" -o "${reexported}")
    file(READ "${reexported}" again)
    if(NOT again STREQUAL actual)
        message(FATAL_ERROR "The ${mode} target declarations changed after reload")
    endif()
    if(mode STREQUAL plain)
        refuse_change(name "target \"Spare receiver\":" "target Changed:")
        refuse_change(type "\"Root receiver\": CKBeObject" "\"Root receiver\": CK3dEntity")
        refuse_change(shared "link SharedActor -> \"Root receiver\";" "link DirectActor -> \"Root receiver\";")
        refuse_change(direct "link DirectActor -> Direct.target[0];" "link SharedActor -> Direct.target[0];")
        refuse_change(binding "Direct.target[0]" "Direct.target[1]")
        refuse_change(unbound "    link DirectActor -> Direct.target[0];\n"
            "    link DirectActor -> Direct.target[0];\n    link SharedActor -> Unbound.target[0];\n")
    endif()
endforeach()
