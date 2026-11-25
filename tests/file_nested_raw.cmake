file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(template [=[
script Mixed on none {
    in Start;
    out Done;
    graph Pipeline {
        in Start;
        out Done;
        local Feed: int = 8;
        graph First {
            in Start;
            out Done;
            link Start -> Done;
        }
        graph "Saved options" {
            in Start;
            out Done;
            pin Value: int;
            pout Result: int = 9;
            setting Options: int = 3;
            graph "Private relay" {
                in Start;
                out Done;
                link Start -> Done;
            }
            link Start -> "Private relay".in[0];
            link "Private relay".out[0] -> Done;
        }
        graph Last {
            in Start;
            out Done;
            link Start -> Done;
        }
        link Start -> First.in[0];
        link First.out[0] -> Last.in[0];
        link Last.out[0] -> Done;
    }
    link Start -> Pipeline.in[0];
    link Pipeline.out[0] -> Done;
}
]=])

foreach(mode IN ITEMS closed control data-read data-write)
    set(source "${SCRATCH}/${mode}.nmf")
    set(base "${SCRATCH}/${mode}.nms")
    set(exported "${SCRATCH}/${mode}.back.nmf")
    set(rebuilt "${SCRATCH}/${mode}.again.nms")
    set(body "${template}")
    if(mode STREQUAL control)
        string(REPLACE "link Start -> First.in[0];" "link Start -> \"Saved options\".in[0];" body "${body}")
    elseif(mode STREQUAL data-read)
        string(REPLACE "link Start -> First.in[0];"
            "link Feed -> \"Saved options\".pin[0];\n        link Start -> First.in[0];" body "${body}")
    elseif(mode STREQUAL data-write)
        string(REPLACE "link Start -> First.in[0];"
            "link \"Saved options\".pout[0] -> Feed;\n        link Start -> First.in[0];" body "${body}")
    endif()
    file(WRITE "${source}" "${body}")
    run_cli(0 "" compile --new "${source}" -o "${base}")
    run_cli(0 "" decompile "${base}" -o "${exported}")
    file(READ "${exported}" actual)
    if(mode STREQUAL closed)
        set(expected [=[
script Mixed on none {
    in Start;
    out Done;
    graph Pipeline {
        in Start;
        out Done;
        local Feed: int = 8;
        graph First {
            in Start;
            out Done;
            link Start -> Done;
        }
        graph "Saved options" {
            raw self = {
]=])
        string(FIND "${actual}" "${expected}" prefix)
        string(FIND "${actual}" [=[
        graph Last {
            in Start;
            out Done;
            link Start -> Done;
        }
        link Start -> First.in[0];
        link First.out[0] -> Last.in[0];
        link Last.out[0] -> Done;
    }
    link Start -> Pipeline.in[0];
    link Pipeline.out[0] -> Done;
}
]=] suffix)
        string(REGEX MATCHALL "raw self" selves "${actual}")
        list(LENGTH selves raw_count)
        if(prefix LESS 0 OR suffix LESS 0 OR NOT raw_count EQUAL 1
           OR NOT actual MATCHES "\"is_setting\": 1" OR NOT actual MATCHES "raw behavior o_")
            message(FATAL_ERROR "Expected only the closed child to retain its complete raw subtree")
        endif()
    elseif(NOT actual MATCHES "script script_[0-9]+ on none" OR NOT actual MATCHES "raw self"
           OR actual MATCHES "graph Pipeline")
        message(FATAL_ERROR "A ${mode} link across the child boundary must keep the whole root raw")
    endif()
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    file(SHA256 "${base}" before)
    file(SHA256 "${rebuilt}" after)
    if(NOT before STREQUAL after)
        message(FATAL_ERROR "${mode}: saved graph changed")
    endif()
    run_cli(0 "" decompile "${rebuilt}" -o "${SCRATCH}/${mode}.again.nmf")
    file(READ "${SCRATCH}/${mode}.again.nmf" again)
    if(NOT actual STREQUAL again)
        message(FATAL_ERROR "${mode}: export changed after reload")
    endif()
    if(mode STREQUAL closed)
        string(REPLACE "\"is_setting\": 1" "\"is_setting\": 0" changed "${actual}")
        set(forged "${SCRATCH}/changed-setting.nmf")
        file(WRITE "${forged}" "${changed}")
        set(diagnostic "E_FLOW_PRECONDITION.*records.*is_setting")
        run_cli(2 "${diagnostic}" check "${forged}" "${base}")
        run_cli(2 "${diagnostic}" compile "${forged}" "${base}" -o "${rebuilt}")
        file(SHA256 "${rebuilt}" after)
        if(NOT before STREQUAL after)
            message(FATAL_ERROR "Changing a nested raw assertion overwrote the result")
        endif()
    endif()
endforeach()
