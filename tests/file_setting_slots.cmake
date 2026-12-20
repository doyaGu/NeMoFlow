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
script S on host {
    in Start;
    in Stop;
    out Done;
    lifecycle(start: Start, stop: Stop);
    local count: int = 0;
    graph other {
        in input;
        out output;
        local total: int = 3;
        node setCount: Identity;
        on (input) {
            count = 2 via setCount then { emit output; }
        }
    }
    graph g {
        in input;
        in again;
        out output;
        local blank: string = bytes"00000000";
        local picked: float = 0;
        wire label: str = O.Convert(other.total);
        node speed: TT_Gravity_RT."TT SpeedOMeter" with {
            setting "Calculate relative speed?": bool = true;
            pin "Minimum Speed": float = 0;
            pin "Maximum Speed": float = 100;
            pout "Relative Speed": float as relative;
        }
        node font: TT_CreateFontEx with { pin "Font Name": string = label; }
        node pick: "Parameter Selector";
        graph inner {
            in input;
            out output;
            node sw: "Switch On Parameter" with { pin Test: int; }
            on (input) {
                case count via sw {
                    0: { emit output; }
                    1: { emit output; }
                    default: { emit output; }
                }
            }
        }
        on (input) {
            picked = 0.5 via pick.in[1];
        }
        on (again) {
            picked = 0.5 via pick.in[1];
        }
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
        "wire fontNameOutput: str = O.Convert(other.total);"
        "case count via sw {"
        "on (any(input, again)) {")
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

# A setting adds its slots only while it says so, and the two starts of a
# Selector's input give it the same value.
function(refused name from to message)
    string(REPLACE "${from}" "${to}" bad "${source}")
    file(WRITE "${SCRATCH}/${name}.nmf" "${bad}")
    run_cli(2 "${message}" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nmo")
endfunction()
refused(setting_off "\"Calculate relative speed?\": bool = true;" "\"Calculate relative speed?\": bool = false;"
        "No data slot in this lane matches the override")
refused(selector_differs "        on (again) {\n            picked = 0.5" "        on (again) {\n            picked = 0.25"
        "Two via statements give 'pIn 1' of 'pick'")
