# Forms a lifted script writes for what its bindings used to hold: slots a
# block adds for a setting, through the library that declares them; a
# Selector's input started from two places; a string with zero bytes; a
# case on a value of a graph around; a wire reading another graph's slot;
# and a block whose output a manager saves.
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
import operations as O;
import TT_Gravity_RT as TT_Gravity_RT;

document { format: 9; engine: 318906370; mode: 0; max_id: 1; product: 0; build: 0;
           compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 1; name: "Host"; members: []; }
script S for &host {
    in Start;
    in Stop;
    out Done;
    lifecycle(start: Start, stop: Stop);
    local count: int = 0;
    graph other(inout count: int = count) {
        in input;
        out output;
        export local total: int = 3;
        node setCount: Identity(2) writes count;
        flow input -> setCount -> output;
    }
    graph g(read count: int = count, read total: int = other.total) {
        in input;
        in again;
        out output;
        local blank: string = bytes"00000000";
        local picked: float = 0;
        wire label: str = O.Convert(total);
        local greeting: string = "";
        node chooseGreeting: Identity("Select the next challenge before starting the game") writes greeting;
        node speed: TT_Gravity_RT."TT SpeedOMeter" with {
            setting "Calculate relative speed?": bool = true;
            pin "Minimum Speed": float = 0;
            pin "Maximum Speed": float = 100;
            pout "Relative Speed": float as relative;
        }
        node font: TT_CreateFontEx with { pin "Font Name": string = label; }
        node copyLabel: Identity(label) writes blank;
        node pick: "Parameter Selector" with { pin "pIn 1": float = 0.5; pout Selected: float writes picked; }
        graph inner(read count: int = count) {
            in input;
            out output;
            node sw: "Switch On Parameter"(count, [0, 1]);
            flow input -> sw;
            flow sw {
                case 0 -> output;
                case 1 -> output;
                default -> output;
            }
        }
        flow [input, again] -> pick.in[1];
        link pick.out[0] -> speed.in[0];
        link speed.out[0] -> font.in[0];
        link font.out[0] -> inner.in[0];
        link inner.out[0] -> output;
    }
    link Start -> other.in[0];
    link other.out[0] -> g.in[0];
    link g.out[0] -> Done;
}
]=])
set(stem "${SCRATCH}/slots")
file(WRITE "${stem}.nmf" "${source}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nmo")
run_cli(0 "" decompile --objects --lift "${stem}.nmo" -o "${stem}.lift.nmf")
file(READ "${stem}.lift.nmf" lifted)
foreach(fragment IN ITEMS
        "import TT_Gravity_RT as TT_Gravity_RT;"
        "node speed: TT_Gravity_RT.\"TT SpeedOMeter\" with {"
        "setting \"Calculate relative speed?\": bool = true;"
        "pin \"Maximum Speed\": float = 100;"
        "local blank: string = bytes\"00000000\";"
        "wire fontNameOutput: str = O.Convert(&total);"
        "Identity(\"Select the next challenge before starting the game\")"
        "Identity(fontNameOutput) writes blank;"
        "Identity(2) writes &count"
        "\"Switch On Parameter\"(&count, [0, 1]);"
        "flow sw {" "case 0 -> output;" "case 1 -> output;" "default -> output;"
        "flow input -> pick.in[1];" "flow again -> pick.in[1];")
    string(FIND "${lifted}" "${fragment}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing '${fragment}' in ${stem}.lift.nmf")
    endif()
endforeach()
run_cli(0 "" compile --new "${stem}.lift.nmf" -o "${stem}.again.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.again.nmo"
    RESULT_VARIABLE differs)
if(differs)
    message(FATAL_ERROR "The lifted script did not rebuild the same file")
endif()

foreach(slot IN ITEMS "pin \"Minimum Speed\"" "pin \"Maximum Speed\"" "pout \"Relative Speed\"")
    string(FIND "${lifted}" "add ${slot}" added)
    string(FIND "${lifted}" "    ${slot}" declared)
    if(NOT added LESS 0 OR declared LESS 0)
        message(FATAL_ERROR "A setting-provided slot must be an override: ${slot}")
    endif()
endforeach()

# No wire imports O here. The only consumer of the sibling's local is
# a native node, which must still reference the declaration in other.
string(REPLACE "wire label: str = O.Convert(total);" [=[local label: string = "";
        node buildLabel: Op<Convert> with {
            pin p1: int = total;
            pin p2: none;
            pout res: string writes label;
        }]=] calls "${source}")
string(REPLACE "import operations as O;" "" calls "${calls}")
foreach(version IN ITEMS 8 9)
    string(REPLACE "format: 9;" "format: ${version};" input "${calls}")
    set(prefix "${SCRATCH}/calls-${version}")
    file(WRITE "${prefix}.nmf" "${input}")
    run_cli(0 "" compile --new "${prefix}.nmf" -o "${prefix}.nmo")
    run_cli(0 "" decompile --objects --lift "${prefix}.nmo" -o "${prefix}.lift.nmf")
    file(READ "${prefix}.lift.nmf" result)
    string(FIND "${result}" "node buildLabel: Op(O.Convert(&total))" at)
    if(NOT result MATCHES "local total: int = 3;" OR at LESS 0)
        message(FATAL_ERROR "Lost the named operation or its cross-graph input in ${prefix}.lift.nmf")
    endif()
    run_cli(0 "" compile --new "${prefix}.lift.nmf" -o "${prefix}.again.nmo")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${prefix}.nmo" "${prefix}.again.nmo"
        COMMAND_ERROR_IS_FATAL ANY)
endforeach()

# The lookup name used by Activate Script need not be a source identifier.
string(REPLACE "script S for &host" [=[@[name: "Level_Init script"] script S for &host]=] public "${source}")
string(REPLACE "node setCount:" [=[@[name: "Reset Counter"] node setCount:]=] public "${public}")
file(WRITE "${stem}.public.nmf" "${public}")
run_cli(0 "" compile --new "${stem}.public.nmf" -o "${stem}.public.nmo")
run_cli(0 "" decompile --objects "${stem}.public.nmo" -o "${stem}.public.objects")
file(READ "${stem}.public.objects" named)
if(NOT named MATCHES [=[name: "Level_Init script"]=] OR NOT named MATCHES [=[name: "Reset Counter"]=])
    message(FATAL_ERROR "Missing public script name")
endif()
string(REPLACE "Level_Init script" "" invalid "${public}")
file(WRITE "${stem}.invalid.nmf" "${invalid}")
run_cli(2 "A public name requires" compile --new "${stem}.invalid.nmf" -o "${stem}.invalid.nmo")

# A bound switch must validate labels even before its saved choice routes are checked.
string(REPLACE "(&count, [0, 1])" "(&count, [0, 0])" duplicate "${lifted}")
file(WRITE "${stem}.duplicate.nmf" "${duplicate}")
run_cli(2 "Duplicate switch label" compile --new "${stem}.duplicate.nmf" -o "${stem}.duplicate.nmo")

# A setting adds its slots only while it says so, and the two starts of a
# Selector's input give it the same value.
function(refused name from to message)
    string(REPLACE "${from}" "${to}" bad "${source}")
    file(WRITE "${SCRATCH}/${name}.nmf" "${bad}")
    run_cli(2 "${message}" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nmo")
endfunction()
refused(setting_off "\"Calculate relative speed?\": bool = true;" "\"Calculate relative speed?\": bool = false;"
        "No data slot in this lane matches the override")
refused(selector_differs "pin \"pIn 1\": float = 0.5;"
        "pin \"pIn 1\": float = 0.5; pin \"pIn 1\": float = 0.25;" "twice|duplicate|already")

# A child's pin the graph lists as its own, CK's exported parameter, lifts
# as `expose`; other children read it by that name, with or without the
# document's bindings.
set(exposed [=[
document { format: 9; engine: 318906370; mode: 0; max_id: 1; product: 0; build: 0;
           compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 1; name: "Host"; members: []; }
script S for &host {
    in Start;
    in Stop;
    out Done;
    lifecycle(start: Start, stop: Stop);
    graph secure {
        in input;
        out output;
        node onKeyEnter: "Key Event" with {
            pin "Key Waited": "Keyboard Key" = key("Enter");
        }
        expose onKeyEnter.pin["Key Waited"] as pin waited;
        node other: "Key Event" with {
            pin "Key Waited": "Keyboard Key" = waited;
        }
        link input -> onKeyEnter.in[0];
        link onKeyEnter.out[0] -> other.in[0];
        link other.out[0] -> output;
    }
    link Start -> secure.in[0];
    link secure.out[0] -> Done;
}
]=])
set(stem "${SCRATCH}/exposed")
file(WRITE "${stem}.nmf" "${exposed}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nmo")
run_cli(0 "" decompile --objects --lift "${stem}.nmo" -o "${stem}.lift.nmf")
file(READ "${stem}.lift.nmf" lifted)
# The source's alias is not saved: the lift names the pin after its own name.
foreach(fragment IN ITEMS
        "expose onKeyEnter.pin[\"Key Waited\"] as pin keyWaitedInput;"
        "pin \"Key Waited\": \"Keyboard Key\" = keyWaitedInput;")
    string(FIND "${lifted}" "${fragment}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing '${fragment}' in ${stem}.lift.nmf")
    endif()
endforeach()
run_cli(0 "" compile --new "${stem}.lift.nmf" -o "${stem}.again.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.again.nmo"
    RESULT_VARIABLE differs)
if(differs)
    message(FATAL_ERROR "The lifted expose did not rebuild the same file")
endif()

# A node saved without some of its block's pins says so with `without`; the
# rest keep their block names. A wire reads a node's output by the name its
# with gives, and int arithmetic on parameters calls the operation, which
# wraps as CK's does. Several outputs may write one graph output, which a
# sibling graph reads by its graph's path.
set(lacking [=[
import operations as O;
document { format: 9; engine: 318906370; mode: 0; max_id: 1; product: 0; build: 0;
           compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 1; name: "Host"; members: []; }
script S for &host {
    in Start;
    in Stop;
    out Done;
    lifecycle(start: Start, stop: Stop);
    graph g {
        in input;
        out output;
        local one: int = 1;
        wire row: int = O.Subtraction(cellValue, one);
        node props: "Set Font Properties" with {
            without pin "Shadow Distance";
            pin "Shadow Size": vector2 = vector2(4, 0);
        }
        node get: "Get Cell" with {
            pin "Row Index": int = row;
            pin "Column Index": int = 0;
            pout "Cell Value": int as cellValue;
        }
        link input -> props.in[0];
        link props.out[0] -> get.in[0];
        link get.out[0] -> output;
    }
    graph pick {
        in input;
        out output;
        pin flag: bool = true;
        pout chosen: float = 0;
        node first: Calculator with { pin expression: string = "a"; pin a: float = 1; pout x: float writes chosen; }
        node second: Calculator with { pin expression: string = "a"; pin a: float = 2; pout x: float writes chosen; }
        link input -> first.in[0];
        link first.out[0] -> second.in[0];
        link second.out[0] -> output;
    }
    graph show(read sample: float = pick.chosen) {
        in input;
        out output;
        pin seen: float = sample;
        link input -> output;
    }
    link Start -> g.in[0];
    link g.out[0] -> pick.in[0];
    link pick.out[0] -> show.in[0];
    link show.out[0] -> Done;
}
]=])
set(stem "${SCRATCH}/lacking")
file(WRITE "${stem}.nmf" "${lacking}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nmo")
run_cli(0 "" decompile --objects --lift "${stem}.nmo" -o "${stem}.lift.nmf")
file(READ "${stem}.lift.nmf" lifted)
foreach(fragment IN ITEMS
        "without pin \"Shadow Distance\";"
        "pin \"Shadow Size\": vector2 = vector2(4, 0);"
        "O.Subtraction("
        "= &chosenOutput;")
    string(FIND "${lifted}" "${fragment}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing '${fragment}' in ${stem}.lift.nmf")
    endif()
endforeach()
run_cli(0 "" compile --new "${stem}.lift.nmf" -o "${stem}.again.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.again.nmo"
    RESULT_VARIABLE differs)
if(differs)
    message(FATAL_ERROR "The lifted without did not rebuild the same file")
endif()
# Leaving out a slot the block lacks, or one a line also gives, is an error.
string(REPLACE "without pin \"Shadow Distance\";" "without pin Missing;" wrong "${lacking}")
file(WRITE "${stem}.wrong.nmf" "${wrong}")
run_cli(2 "has no pin 'Missing' to leave out" compile --new "${stem}.wrong.nmf" -o "${stem}.wrong.nmo")
string(REPLACE "without pin \"Shadow Distance\";"
               "pin \"Shadow Distance\": float = 1;\n            without pin \"Shadow Distance\";"
               both "${lacking}")
file(WRITE "${stem}.both.nmf" "${both}")
run_cli(2 "both gives and leaves out" compile --new "${stem}.both.nmf" -o "${stem}.both.nmo")
