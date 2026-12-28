# The corpus still tests the isolated source first. Exercise the missing
# context separately, keeping each result distinct from the original.
set(controls "${hosts}/controls")
file(MAKE_DIRECTORY "${controls}")
function(control name text)
    file(WRITE "${controls}/${name}.nmf" "${text}")
    set_property(DIRECTORY APPEND PROPERTY NMF_CORPUS_CONTROLS "${name}")
endfunction()

# Add an explicit partial order to the conflicting programs. Never
# infer a scheduling order for the original program in the compiler.
function(ordered_control name before)
    read_sample("${name}" body)
    set(edges "")
    foreach(edge IN LISTS ARGN)
        string(APPEND edges "order ${edge}; ")
    endforeach()
    string(REPLACE "${before}" "${edges}${before}" result "${body}")
    if(result STREQUAL body)
        message(FATAL_ERROR "Missing insertion point in ${name}")
    endif()
    control("${name}" "${result}")
endfunction()
ordered_control(accept-block-declarations "on Hit as hit" "hit < heard")
ordered_control(design-028 "on message(" "hit < pong")
ordered_control(design-029 "fsm Mode("
    "Mode.Listening.advance < Mode.Listening.pair"
    "Mode.Listening.pair < Mode.Listening.heard"
    "Mode.Listening.heard < Mode.Listening.timed"
    "Mode.Listening.timed < Mode.Listening.ticked")
ordered_control(reject-behavior-local-unordered "on Go as go" "go < up")
ordered_control(scratch-043 "on Work as toggle" "toggle < up")
ordered_control(scratch-045 "fsm Mode(" "Mode.Cold.toggle < Mode.Cold.down" "Mode.Hot.toggle < Mode.Hot.down")

# These corpus extracts stop at a C string / macro boundary. Require the
# source prefix to match before appending the corresponding current body.
function(complete_prefix name file)
    read_sample("${name}" prefix)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
    file(READ "${file}" body)
    string(STRIP "${prefix}" prefix)
    string(FIND "${body}" "${prefix}" offset)
    if(NOT offset EQUAL 0)
        message(FATAL_ERROR "Wrong companion for ${name}: ${file}")
    endif()
    string(LENGTH "${prefix}" len)
    string(SUBSTRING "${body}" ${len} -1 tail)
    control("${name}" "${prefix}${tail}")
endfunction()
set(witnesses "${CMAKE_CURRENT_SOURCE_DIR}/scenarios")
complete_prefix(any-cases-000 "${witnesses}/any-pulses.nmf")
complete_prefix(edge-cases-000 "${witnesses}/edge-sampling.nmf")
complete_prefix(frame-cases-000 "${witnesses}/frame-timer.nmf")
complete_prefix(fsm-cases-000 "${witnesses}/state-machine.nmf")
complete_prefix(reception-cases-000 "${witnesses}/message-join.nmf")
complete_prefix(native-sync-003 "${samples}/native-sync-004.nmf")

read_sample(cli-patch-005 prefix)
read_sample(scratch-050 witness)
string(FIND "${witness}" " on message(" start)
string(FIND "${witness}" "overlay " end)
if(start LESS 0 OR end LESS start)
    message(FATAL_ERROR "Missing Receives handler body")
endif()
math(EXPR len "${end} - ${start}")
string(SUBSTRING "${witness}" ${start} ${len} tail)
control(cli-patch-005 "${prefix}${tail}")

# The original inputs have no lifecycle. Test the body in isolation with
# explicit start/stop inputs, keeping the original diagnostics and unused
# nested declaration under their own corpus tests.
set(lifecycle "in Start; in Stop; lifecycle(start: Start, stop: Stop);")
foreach(key IN ITEMS accept-block-closed accept-block-identity-declaration-hides-extern accept-block-identity-let)
    read_sample("${key}" body)
    set(extra "")
    if(key STREQUAL "accept-block-closed")
        # The handler local also collides with the file's extern object.
        string(REPLACE "let level = n + 1; n = level;" "let next = n + 1; n = next;" body "${body}")
        set(extra "order go < hit;")
    elseif(key STREQUAL "accept-block-identity-let")
        string(FIND "${body}" "block A {" start)
        string(SUBSTRING "${body}" ${start} -1 body)
        string(REGEX REPLACE "\\}[ \n]*\\}[ \n]*$" "" body "${body}")
        set(extra "order t < u;")
    endif()
    string(REPLACE "block A {" "block A { ${lifecycle} ${extra}" body "${body}")
    control("${key}" "${body}")
endforeach()

get_property(control_names DIRECTORY PROPERTY NMF_CORPUS_CONTROLS)
list(SORT control_names)
list(SORT expected_controls)
if(NOT "${control_names}" STREQUAL "${expected_controls}")
    message(FATAL_ERROR "Missing or duplicate corpus controls: ${control_names} vs ${expected_controls}")
endif()
set(control_list "")
set(control_required "")
foreach(name IN LISTS control_names)
    string(APPEND control_list "${controls}/${name}.nmf\n")
    string(APPEND control_required "${name}\n")
endforeach()
file(WRITE "${controls}/cases.list" "${control_list}")
file(WRITE "${controls}/required" "${control_required}")
file(APPEND "${hosts}/variants.list" "${control_list}")
# The behavior interpreter observes the handoff to back.in[0]. Check the
# downstream Not and Binary Switch at the physical Done port as well.
configure_file("${samples}/accept-operation-beside-behavior.nmf" "${hosts}/not-gate.nmf" COPYONLY)
file(WRITE "${hosts}/not-gate.scn" [=[
visit 1 0 Start
expect sinks
visit 2 0 Go
expect sinks
visit 3 0 Go
expect sinks Done
visit 4 0 Go
expect sinks
]=])
file(APPEND "${hosts}/variants.list" "${hosts}/not-gate.scn\n")
foreach(seed IN ITEMS first second)
    file(MAKE_DIRECTORY "${controls}/${seed}")
    add_test(NAME nmf_file_corpus_controls_${seed}
        COMMAND test_nmf_engine "${libnmo_DATA_DIR}" "${controls}/${seed}"
            "${controls}/cases.list" "${controls}/required" ${seed})
endforeach()
