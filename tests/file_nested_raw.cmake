file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})
include("${CMAKE_CURRENT_LIST_DIR}/editor_rectangles.cmake")

# Writes text byte for byte. file(WRITE) opens in text mode, which on
# Windows turns each \n into \r\n, and a raw companion is named by the
# SHA-256 of its bytes. @ stands for itself through file(CONFIGURE).
function(write_exact path content)
    set(at "@")
    string(REPLACE "@" "@at@" content "${content}")
    file(CONFIGURE OUTPUT "${path}" CONTENT "${content}" @ONLY NEWLINE_STYLE LF)
endfunction()

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

function(refuse_change name diagnostic old new)
    string(REPLACE "${old}" "${new}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "${mode}: did not exercise the ${name} assertion")
    endif()
    set(forged "${SCRATCH}/${mode}-changed-${name}.nmf")
    file(WRITE "${forged}" "${changed}")
    run_cli(2 "${diagnostic}" check "${forged}" "${base}")
    run_cli(2 "${diagnostic}" compile "${forged}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT before STREQUAL after)
        message(FATAL_ERROR "Changing the ${name} assertion overwrote the result")
    endif()
endfunction()

# A private local keeps the child retained even when its settings can be printed.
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
            local "$flow.retained": int = 0;
            local Writable: int = 123;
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

set(parent_links [=[
        link Start -> First.in[0];
        link First.out[0] -> Last.in[0];
        link Last.out[0] -> Done;
]=])

foreach(mode IN ITEMS closed control through delayed data-read data-write shared ordered interleaved private)
    set(source "${SCRATCH}/${mode}.nmf")
    set(base "${SCRATCH}/${mode}.nms")
    set(exported "${SCRATCH}/${mode}.back.nmf")
    set(rebuilt "${SCRATCH}/${mode}.again.nms")
    set(body "${template}")
    set(links "${parent_links}")
    set(extra_slots "")
    set(projected_data "")
    if(mode STREQUAL control)
        string(REPLACE "link Start -> First.in[0];" "link Start -> \"Saved options\".in[0];" links "${links}")
    elseif(mode MATCHES "^(through|delayed)$")
        string(REPLACE "            pin Value: int;" "            in Alternate;\n            out Spare;\n            pin Value: int;" body "${body}")
        set(links [=[
        link Start -> First.in[0];
        link First.out[0] -> "Saved options".in[1];
        link "Saved options".out[1] -> Last.in[0];
        link Last.out[0] -> Done;
]=])
        if(mode STREQUAL delayed)
            set(links [=[
        link Start -> "Saved options".in[1];
        link Start -> First.in[0];
        link "Saved options".out[1] -> Last.in[0];
        link First.out[0] -> "Saved options".in[1];
        link Last.out[0] -> Done;
]=])
        endif()
    elseif(mode STREQUAL data-read)
        set(projected_data "        link Feed -> \"Saved options\".pin[0];\n")
        string(REPLACE "link Start -> First.in[0];"
            "link Feed -> \"Saved options\".pin[0];\n        link Start -> First.in[0];" links "${links}")
    elseif(mode STREQUAL data-write)
        set(projected_data "        link \"Saved options\".pout[0] -> Feed;\n")
        string(REPLACE "link Start -> First.in[0];"
            "link \"Saved options\".pout[0] -> Feed;\n        link Start -> First.in[0];" links "${links}")
    elseif(mode STREQUAL shared)
        set(extra_slots "        pin Source: int = 6;\n        pin FromChild: int;\n")
        string(APPEND links [=[
        link "Saved options".pin[0] -> FromChild;
        link Source -> "Saved options".pin[0];
]=])
    elseif(mode MATCHES "^(ordered|interleaved|private)$")
        string(REPLACE "            setting Options: int = 3;"
            "            local Inner: int = 0;\n            setting Options: int = 3;" body "${body}")
        if(NOT mode STREQUAL private)
            set(extra_slots "        local SecondSink: int = 0;\n")
            string(REPLACE "            link Start -> \"Private relay\".in[0];"
                "            link Result -> Inner;\n            link Start -> \"Private relay\".in[0];" body "${body}")
            set(first_write "        link \"Saved options\".pout[0] -> SecondSink;")
            set(second_write "        link \"Saved options\".pout[0] -> Feed;")
            string(APPEND links "${first_write}\n${second_write}\n")
        else()
            set(extra_slots "        pout Output: int = 2;\n")
            string(APPEND links "        link Output -> \"Saved options\".local[0];\n")
        endif()
    endif()
    string(REPLACE "        local Feed: int = 8;" "${extra_slots}        local Feed: int = 8;" body "${body}")
    string(REPLACE "${parent_links}" "${links}" body "${body}")
    file(WRITE "${source}" "${body}")
    if(mode STREQUAL delayed)
        set(seed "${SCRATCH}/delayed.seed.nms")
        run_cli(0 "" compile --new "${source}" -o "${seed}")
        execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${seed}" "${base}" Pipeline
            RESULT_VARIABLE result OUTPUT_VARIABLE edge_ids OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Could not prepare delayed parent edges: ${result}")
        endif()
        list(GET edge_ids 0 parallel_first)
        list(GET edge_ids 1 parallel_second)
        list(GET edge_ids 2 initial)
        list(GET edge_ids 3 current)
        set(first "        @[file_id: ${parallel_first}] link edge_${parallel_first} = Start -> \"Saved options\".in[1] { current_delay: 0, initial_delay: 0 };")
        set(second "        @[file_id: ${parallel_second}] link edge_${parallel_second} = Start -> \"Saved options\".in[1] { current_delay: 0, initial_delay: 0 };")
        string(CONCAT links "${first}\n${second}\n"
            "        @[file_id: ${initial}] link edge_${initial} = \"Saved options\".out[1] -> Last.in[0] { current_delay: 0, initial_delay: 7 };\n"
            "        @[file_id: ${current}] link edge_${current} = First.out[0] -> \"Saved options\".in[1] { current_delay: 2, initial_delay: 0 };\n"
            "        link Last.out[0] -> Done;\n")
    elseif(mode STREQUAL interleaved)
        execute_process(COMMAND "${DATA_FIXTURE}" "${DATA_DIR}" "${SCRATCH}/ordered.nms" "${base}"
            RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Could not prepare the interleaved destinations: ${result}")
        endif()
    else()
        run_cli(0 "" compile --new "${source}" -o "${base}")
    endif()
    run_cli(0 "" decompile --inline-raw "${base}" -o "${exported}")
    file(READ "${exported}" actual)
    without_editor_rectangles(topology "${actual}")
    if(mode MATCHES "^data-")
        set(links "${parent_links}${projected_data}")
    endif()
    if(NOT mode MATCHES "^(private|interleaved)$")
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
        string(REPLACE "        local Feed: int = 8;" "${extra_slots}        local Feed: int = 8;" expected "${expected}")
        string(FIND "${topology}" "${expected}" prefix)
        set(tail [=[
        graph Last {
            in Start;
            out Done;
            link Start -> Done;
        }
]=])
        string(APPEND tail "${links}" [=[
    }
    link Start -> Pipeline.in[0];
    link Pipeline.out[0] -> Done;
}
]=])
        string(FIND "${topology}" "${tail}" suffix)
        string(REGEX MATCHALL "raw self" selves "${actual}")
        list(LENGTH selves raw_count)
        if(prefix LESS 0 OR suffix LESS 0 OR NOT raw_count EQUAL 1
           OR NOT actual MATCHES "\"is_setting\": 1" OR NOT actual MATCHES "raw behavior o_")
            message(FATAL_ERROR "${mode}: expected nested raw records and the saved parent links")
        endif()
    elseif(NOT actual MATCHES "script Mixed on none"
           OR NOT topology MATCHES "    @\\[file_id: [0-9]+\\] graph Pipeline [{]\n        raw self"
           OR NOT actual MATCHES "    link Start -> Pipeline.in\\[0\\]"
           OR NOT actual MATCHES "raw parameter " OR actual MATCHES "link \"Saved options\".pout")
        message(FATAL_ERROR "${mode}: expected named control structure with the data references retained")
    endif()
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    file(SHA256 "${base}" before)
    file(SHA256 "${rebuilt}" after)
    if(NOT before STREQUAL after)
        message(FATAL_ERROR "${mode}: saved graph changed")
    endif()
    run_cli(0 "" decompile --inline-raw "${rebuilt}" -o "${SCRATCH}/${mode}.again.nmf")
    file(READ "${SCRATCH}/${mode}.again.nmf" again)
    if(NOT actual STREQUAL again)
        message(FATAL_ERROR "${mode}: export changed after reload")
    endif()
    if(mode STREQUAL closed)
        string(REPLACE "bytes\"7b000000\"" "bytes\"7c000000\"" edited "${actual}")
        file(WRITE "${SCRATCH}/nested-edit.nmf" "${edited}")
        run_cli(0 "" compile "${SCRATCH}/nested-edit.nmf" "${base}" -o "${SCRATCH}/nested-edit.nms")
        run_cli(0 "" decompile --inline-raw "${SCRATCH}/nested-edit.nms" -o "${SCRATCH}/nested-back.nmf")
        file(READ "${SCRATCH}/nested-back.nmf" nested)
        if(NOT nested MATCHES "bytes\"7c000000\"" OR nested MATCHES "bytes\"7b000000\"")
            message(FATAL_ERROR "Nested Local edit did not survive reload")
        endif()
        refuse_change(setting_buffer E_FLOW_CAPABILITY "bytes\"03000000\"" "bytes\"04000000\"")
        refuse_change(setting "E_FLOW_PRECONDITION.*records.*is_setting" "\"is_setting\": 1" "\"is_setting\": 0")
    elseif(mode STREQUAL through)
        refuse_change(port E_FLOW_PRECONDITION "link First.out[0] -> \"Saved options\".in[1];"
            "link First.out[0] -> \"Saved options\".in[0];")
    elseif(mode STREQUAL delayed)
        refuse_change(order E_FLOW_PRECONDITION "${first}\n${second}" "${second}\n${first}")
        refuse_change(delay E_FLOW_PRECONDITION "initial_delay: 7" "initial_delay: 6")
    elseif(mode STREQUAL shared)
        refuse_change(mode E_FLOW_PRECONDITION "link Source -> \"Saved options\".pin[0];"
            "link Feed -> \"Saved options\".pin[0];")
        refuse_change(source E_FLOW_PRECONDITION "link \"Saved options\".pin[0] -> FromChild;"
            "link Source -> FromChild;")
    elseif(mode STREQUAL ordered)
        refuse_change(order E_FLOW_PRECONDITION "${first_write}\n${second_write}"
            "${second_write}\n${first_write}")
    elseif(mode STREQUAL interleaved)
        set(destinations [=[        "destinations": [{
                "state": 1,
                "id": 7,
            }, {
                "state": 1,
                "id": 18,
            }, {
                "state": 1,
                "id": 8,
            }],]=])
        string(FIND "${actual}" "${destinations}" ordered)
        if(ordered LESS 0)
            message(FATAL_ERROR "The interleaved destination order was not preserved")
        endif()
    endif()
endforeach()

# Exercise the split export through the normal file-based roundtrip.
set(split "${SCRATCH}/readable.nmf")
run_cli(0 "" decompile "${base}" -o "${split}")
file(READ "${split}" readable)
string(REGEX MATCH "^// nmf raw sidecar sha256: ([a-f0-9]+)\n" header "${readable}")
set(digest "${CMAKE_MATCH_1}")
without_editor_rectangles(readable_topology "${readable}")
if(NOT header OR readable_topology MATCHES "raw (self|behavior|parameter|io|link) |@\\[|// nmf raw bytes:"
   OR NOT readable MATCHES "graph Pipeline" OR NOT readable MATCHES "link Start -> Pipeline.in")
    message(FATAL_ERROR "Expected a readable source containing references to detached records")
endif()
string(REGEX REPLACE "\\.nmf$" ".raw.nmf" companion "${split}")
file(GLOB stale "${split}.*.raw.nmf")  # Companions named after their digest, from older runs.
if(stale)
    file(REMOVE ${stale})
endif()
file(READ "${companion}" exact)
file(SHA256 "${companion}" actual_digest)
if(NOT actual_digest STREQUAL digest OR NOT exact MATCHES "^// nmf raw map v3\n"
   OR NOT exact MATCHES "raw parameter " OR NOT exact MATCHES "base_sha256")
    message(FATAL_ERROR "Expected mapped records and anchors in the companion")
endif()
run_cli(0 "" check "${split}" "${base}")
run_cli(0 "" check "${split}" "${base}" --managed)
run_cli(0 "" compile "${split}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
set(reloaded "${SCRATCH}/readable.again.nmf")
run_cli(0 "" decompile "${rebuilt}" -o "${reloaded}")
file(READ "${reloaded}" again)
if(NOT again STREQUAL readable)
    message(FATAL_ERROR "Detached source changed after reload")
endif()

string(REPLACE "\n    " "\n\t" reformatted "${readable}")
string(REPLACE "graph Pipeline {" "graph Pipeline\n\t{\n\t// Rewrapped graph" reformatted "${reformatted}")
file(WRITE "${split}" "${reformatted}")
run_cli(0 "" check "${split}" "${base}")
string(REPLACE "link Start -> Pipeline.in[0];" "link Start -> Pipeline.in[1];" changed_link "${readable}")
file(WRITE "${split}" "${changed_link}")
run_cli(2 "E_FLOW_PRECONDITION" check "${split}" "${base}")
file(WRITE "${split}" "${readable}")

file(RENAME "${companion}" "${companion}.saved")
run_cli(2 E_FLOW_RAW_SIDECAR check "${split}" "${base}")
file(RENAME "${companion}.saved" "${companion}")
file(APPEND "${companion}" "\n// unexpected\n")
run_cli(2 "E_FLOW_RAW_SIDECAR.*SHA-256 mismatch" compile "${split}" "${base}" -o "${rebuilt}")
write_exact("${companion}" "${exact}")
string(REGEX MATCH "// nmf raw range: [0-9]+ " first_range "${exact}")
string(REPLACE "${first_range}" "// nmf raw range: 999999999 " broken "${exact}")
string(SHA256 broken_digest "${broken}")
write_exact("${companion}" "${broken}")
string(REPLACE "${digest}" "${broken_digest}" broken_source "${readable}")
file(WRITE "${split}" "${broken_source}")
run_cli(2 "E_FLOW_RAW_SIDECAR.*invalid byte ranges" check "${split}" "${base}")
# A companion an older decompile wrote says to decompile again.
string(REPLACE "// nmf raw map v3\n" "// nmf raw map v2\n" older "${exact}")
string(SHA256 older_digest "${older}")
write_exact("${companion}" "${older}")
string(REPLACE "${digest}" "${older_digest}" older_source "${readable}")
file(WRITE "${split}" "${older_source}")
run_cli(2 "E_FLOW_RAW_SIDECAR: .* comes from an older decompile; decompile again" check "${split}" "${base}")
file(WRITE "${split}" "${readable}")
write_exact("${companion}" "${exact}")
# A companion an older decompile named after its digest is still found.
file(RENAME "${companion}" "${split}.${digest}.raw.nmf")
run_cli(0 "" check "${split}" "${base}")
file(RENAME "${split}.${digest}.raw.nmf" "${companion}")
# A source may be kept in several files: an include line stands for the
# text of the file it names, relative to the source, so the companion
# still finds every declaration where the decompile put it.
string(FIND "${readable}" "\n" header_end)
math(EXPR body_start "${header_end} + 1")
string(SUBSTRING "${readable}" 0 ${body_start} header)
string(SUBSTRING "${readable}" ${body_start} -1 body)
get_filename_component(split_dir "${split}" DIRECTORY)
file(MAKE_DIRECTORY "${split_dir}/parts")
file(WRITE "${split_dir}/parts/body.nmf" "${body}")
file(WRITE "${split}" "${header}include \"parts/body.nmf\";\n")
run_cli(0 "" check "${split}" "${base}")
file(WRITE "${split_dir}/parts/body.nmf" "include \"other.nmf\";\n${body}")
run_cli(2 "E_FLOW_INCLUDE: .*body.nmf includes a file itself" check "${split}" "${base}")
file(WRITE "${split}" "${header}include \"/parts/body.nmf\";\n")
run_cli(2 "E_FLOW_INCLUDE: include \"/parts/body.nmf\" must name a file relative" check "${split}" "${base}")
file(WRITE "${split}" "${header}include \"parts/missing.nmf\";\n")
run_cli(2 "E_FLOW_INCLUDE: cannot read .*missing.nmf" check "${split}" "${base}")
# A use line stands for the body of the template file it names, found
# relative to its file or to a folder above it, with each $Name replaced by
# its argument; graphs that are alike are kept once.
file(MAKE_DIRECTORY "${split_dir}/lib")
file(WRITE "${split_dir}/lib/Relay.nmf" [=[
// A graph that passes its start straight on.
template Relay(Name) {
    graph $Name {
        in Start;
        out Done;
        link Start -> Done;
    }
}
]=])
set(relay_body "${body}")
foreach(graph IN ITEMS First Last)
    string(REPLACE "        graph ${graph} {\n            in Start;\n            out Done;\n            link Start -> Done;\n        }\n"
        "        use \"lib/Relay.nmf\"(Name: ${graph});\n" relay_body "${relay_body}")
endforeach()
string(REGEX MATCHALL "use \"lib/Relay.nmf\"" uses "${relay_body}")
list(LENGTH uses use_count)
if(NOT use_count EQUAL 2)
    message(FATAL_ERROR "Expected two graphs to become use lines:\n${relay_body}")
endif()
file(WRITE "${split_dir}/parts/body.nmf" "${relay_body}")
file(WRITE "${split}" "${header}include \"parts/body.nmf\";\n")
run_cli(0 "" check "${split}" "${base}")
string(REPLACE "(Name: Last)" "()" missing_argument "${relay_body}")
file(WRITE "${split_dir}/parts/body.nmf" "${missing_argument}")
run_cli(2 "E_FLOW_USE: .*a template parameter has no argument" check "${split}" "${base}")
string(REPLACE "(Name: Last)" "(Name: Last, Extra: 1)" extra_argument "${relay_body}")
file(WRITE "${split_dir}/parts/body.nmf" "${extra_argument}")
run_cli(2 "E_FLOW_USE: .*an argument names no parameter" check "${split}" "${base}")
string(REPLACE "lib/Relay.nmf\"(Name: Last)" "lib/Missing.nmf\"(Name: Last)" missing_template "${relay_body}")
file(WRITE "${split_dir}/parts/body.nmf" "${missing_template}")
run_cli(2 "E_FLOW_USE: .*no such file here or in a folder above" check "${split}" "${base}")
file(WRITE "${split_dir}/parts/body.nmf" "${relay_body}")
file(WRITE "${split_dir}/lib/Relay.nmf" "template Relay(Name) {\n    graph $Name {\n        in $Start;\n    }\n}\n")
run_cli(2 "E_FLOW_USE: .*names a parameter it does not declare" check "${split}" "${base}")
file(WRITE "${split_dir}/lib/Relay.nmf" "template Relay(Name) {\n    use \"lib/Relay.nmf\"(Name: $Name);\n}\n")
run_cli(2 "E_FLOW_USE: .*may not include or use another file" check "${split}" "${base}")
file(REMOVE_RECURSE "${split_dir}/lib")
file(WRITE "${split}" "${readable}")
file(SHA256 "${rebuilt}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "A rejected raw companion overwrote the compiled graph")
endif()
