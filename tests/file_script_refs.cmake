# Document objects that refer to what a script builds: the script's own
# behavior by the script's name, a node's pulse by its path. A new document
# has no records for them yet, so the compiler fills them in once the script
# is built.
file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(source [=[
document { format: 9; engine: 318906370; mode: 0; max_id: 4; product: 0; build: 0;
           compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 1; name: "Host"; members: []; }
object ownScript: Parameter {
    id: 2;
    name: "Own script";
    parameter: {type: guid"7ea4176d-1b405d30", reference: &s};
}
object startPulse: Parameter {
    id: 3;
    name: "Start pulse";
    parameter: {type: guid"30ec20ab-6df6517d", reference: &s.g.wait.in["In"]};
}
object noEntity: Parameter {
    id: 4;
    name: "No entity";
    parameter: {
        type: guid"724b7421-07213add",
        state: {
            class: 0,
            type: 305432421,
            parameters: [
                {type: guid"7dbc28f5-3f161e80", value: 2},
                {type: guid"5b8a05d5-31ea28d4", reference: none}
            ]
        }
    };
}
script s for &host {
    in Start;
    out Done;
    graph g {
        in input;
        out output;
        node wait: Delayer;
        link input -> wait.in[0];
        link wait.out[0] -> output;
    }
    link Start -> g.in[0];
    link g.out[0] -> Done;
}
]=])
set(stem "${SCRATCH}/refs")
file(WRITE "${stem}.nmf" "${source}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nmo")
run_cli(0 "" decompile --objects --lift "${stem}.nmo" -o "${stem}.lift.nmf")
file(READ "${stem}.lift.nmf" lifted)
# The references come back as written, and a parameter nested in a state
# chunk refers to none.
foreach(fragment IN ITEMS
        "reference: &s}"
        "reference: &s.g.wait.in[\"In\"]}"
        "{type: guid\"5b8a05d5-31ea28d4\", reference: none}")
    string(FIND "${lifted}" "${fragment}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing '${fragment}' in ${stem}.lift.nmf")
    endif()
endforeach()
if(lifted MATCHES "stand-in")
    message(FATAL_ERROR "A stand-in record was left in ${stem}.nmo")
endif()
run_cli(0 "" compile --new "${stem}.lift.nmf" -o "${stem}.again.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.again.nmo"
    RESULT_VARIABLE differs)
if(differs)
    message(FATAL_ERROR "The lifted references did not rebuild the same file")
endif()

# One document has both a literal object called "s.g" and the graph g of s.
# The saved parameter must point to the selected identity after a reload.
string(REPLACE "max_id: 4" "max_id: 5" both "${source}")
string(APPEND both [=[object "s.g": Group { id: 5; name: "Other"; members: []; }]=])
function(check_reference name program expected)
    set(file "${SCRATCH}/${name}")
    file(WRITE "${file}.nmf" "${program}")
    run_cli(0 "" compile --new "${file}.nmf" -o "${file}.nmo")
    run_cli(0 "" decompile --objects --lift "${file}.nmo" -o "${file}.lift.nmf")
    file(READ "${file}.lift.nmf" result)
    string(FIND "${result}" "reference: ${expected}}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing ${expected} after reloading ${name}")
    endif()
endfunction()
string(REPLACE "reference: &s}" "reference: &s.g}" qualified "${both}")
string(REPLACE "reference: &s}" [=[reference: &"s.g"}]=] single "${both}")
check_reference(qualified "${qualified}" "&s.g")
check_reference(single "${single}" "&other")
string(REPLACE "script s for" [=[script "s.0" for]=] dots "${qualified}")
string(REPLACE "graph g {" [=[graph "g.y" {]=] dots "${dots}")
string(REPLACE "&s.g" [=[&"s.0"."g.y"]=] dots "${dots}")
string(REPLACE "g.in[" [=["g.y".in[]=] dots "${dots}")
string(REPLACE "g.out[" [=["g.y".out[]=] dots "${dots}")
check_reference(dots "${dots}" [=[&s0.gY.wait.in["In"]]=])

# A path names a node and a pulse the script has. A parameter nested in a
# state chunk keeps an object as the ID it had when saved, not as an object
# of the file.
function(refused name from to message)
    string(REPLACE "${from}" "${to}" bad "${source}")
    file(WRITE "${SCRATCH}/${name}.nmf" "${bad}")
    run_cli(2 "${message}" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nmo")
endfunction()
refused(no_node [=[&s.g.wait.in["In"]]=] [=[&s.g.missing.in["In"]]=]
        "script 's' has no behavior at g.missing input \"In\"")
refused(no_pulse [=[&s.g.wait.in["In"]]=] [=[&s.g.wait.in["Out"]]=]
        "script 's' has no behavior at g.wait input \"Out\"")
refused(nested_object "reference: none}" "reference: &host}"
        "a nested parameter's object is the ID it was saved with, or none")
# A parameter's type limits what it can hold: a behavior parameter cannot
# hold a pulse.
refused(pulse_as_behavior [=[guid"30ec20ab-6df6517d", reference: &s.g.wait]=]
        [=[guid"286b19db-21185d4f", reference: &s.g.wait]=]
        "a document object refers to what a script builds, but its type takes another kind of object")
# A reference to a non-script child behavior (&s.g) round-trips through lift and bound recompile.
string(REPLACE "reference: &s}" "reference: &s.g}" sub_ref "${source}")
file(WRITE "${SCRATCH}/sub_ref.nmf" "${sub_ref}")
run_cli(0 "" compile --new "${SCRATCH}/sub_ref.nmf" -o "${SCRATCH}/sub_ref.nmo")
run_cli(0 "" decompile --objects --lift "${SCRATCH}/sub_ref.nmo" -o "${SCRATCH}/sub_ref.lift.nmf")
file(READ "${SCRATCH}/sub_ref.lift.nmf" sub_lifted)
string(FIND "${sub_lifted}" "reference: &s.g}" sub_at)
if(sub_at LESS 0)
    message(FATAL_ERROR "Missing 'reference: &s.g}' in ${SCRATCH}/sub_ref.lift.nmf")
endif()
run_cli(0 "" compile --new "${SCRATCH}/sub_ref.lift.nmf" -o "${SCRATCH}/sub_ref.again.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${SCRATCH}/sub_ref.nmo" "${SCRATCH}/sub_ref.again.nmo"
    RESULT_VARIABLE sub_differs)
if(sub_differs)
    message(FATAL_ERROR "The lifted sub-behavior reference did not rebuild the same file")
endif()
