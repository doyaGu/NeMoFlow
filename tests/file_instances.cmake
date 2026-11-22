# Inline instances of blocks with identity through the command line: a new
# file decompiles back to `node n: Alias.Block;` for the libraries named with
# --import, the source checks and compiles against the file, and a file that
# is not what the block builds stays raw.
file(REMOVE_RECURSE "${SCRATCH}")
file(MAKE_DIRECTORY "${SCRATCH}/lib" "${SCRATCH}/changed")
unset(ENV{NMO_DATA_DIR})

set(gate [=[
@[guid: guid"4E4D4601-00000002", version: 1]
block Gate {
    in Start; in Stop; in Go; out Done; out Skipped;
    pin Open: bool = true;
    setting Limit: int = 2;
    lifecycle(start: Start, stop: Stop);
    reg mode: int = 0;
    on go(Go) {
        if Open && mode == Limit { mode = 0; emit Done; } else { mode = 2; emit Skipped; }
    }
}
]=])
file(WRITE "${SCRATCH}/lib/gates.nmf" "${gate}")
string(REPLACE "Limit: int = 2" "Limit: int = 3" changed "${gate}")
file(WRITE "${SCRATCH}/changed/gates.nmf" "${changed}")
file(WRITE "${SCRATCH}/lib/pairs.nmf" [=[
import gates as G;
@[guid: guid"4E4D4601-00000003", version: 1]
block Pair {
    in Start; in Stop; in Go; out Done;
    node x: G.Gate;
    connect Start -> x.in[0];
    connect Stop -> x.in[1];
    connect Go -> x.in[2];
    connect x.out[0] -> Done;
}
]=])
file(WRITE "${SCRATCH}/lib/lamps.nmf" [=[
@[guid: guid"4E4D4601-00000004", version: 1]
block Lamp {
    in Start; in Stop; in Go; out Lit;
    pin On: bool;
    lifecycle(start: Start, stop: Stop);
    on go(Go) { if On { emit Lit; } }
}
]=])
file(WRITE "${SCRATCH}/wired.nmf" [=[
import lamps as L;
script Wired on none {
    in Start; in Stop; in Go; out Shown;
    local lit: bool = true;
    node wired: L.Lamp;
    node loose: L.Lamp;
    connect lit -> wired.pin[0];
    connect Start -> wired.in[0];
    connect Stop -> wired.in[1];
    connect Go -> wired.in[2];
    connect wired.out[0] -> loose.in[2];
    connect loose.out[0] -> Shown;
}
]=])
file(WRITE "${SCRATCH}/demo.nmf" [=[
import gates as G;
script Demo on none {
    in Start; in Stop; in Go; out Finished; out Missed;
    node a: G.Gate;
    node b: G.Gate;
    connect Start -> a.in[0];
    connect Stop -> a.in[1];
    connect Go -> a.in[2];
    connect a.out[0] -> b.in[2];
    connect Start -> b.in[0];
    connect Stop -> b.in[1];
    connect b.out[0] -> Finished;
    connect a.out[1] -> Missed;
}
]=])
file(WRITE "${SCRATCH}/nest.nmf" [=[
import pairs as P;
script Nest on none {
    in Start; in Stop; in Go; out Finished;
    node p: P.Pair;
    connect Start -> p.in[0];
    connect Stop -> p.in[1];
    connect Go -> p.in[2];
    connect p.out[0] -> Finished;
}
]=])

# Run the command line with the scratch libraries first; `expected` is its
# exit status.
function(run_cli expected libraries)
    execute_process(COMMAND "${CLI}" --library "${libraries}" --library "${LIBRARY}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected)
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, not ${expected}\n${output}${error}")
    endif()
    set(cli_error "${error}" PARENT_SCOPE)
endfunction()
# The import roots and node records of a Level 0 export.
function(nodes path out)
    file(STRINGS "${path}" lines REGEX "^(import |    node )")
    # A line's own semicolons are escaped in the list; the others part lines.
    string(REPLACE "\\;" "@semicolon@" lines "${lines}")
    string(REPLACE ";" "\n" lines "${lines}")
    string(REPLACE "@semicolon@" ";" lines "${lines}")
    set(${out} "${lines}" PARENT_SCOPE)
endfunction()

set(lib "${SCRATCH}/lib")
run_cli(0 "${lib}" compile --new "${SCRATCH}/demo.nmf" -o "${SCRATCH}/demo.nms")
run_cli(0 "${lib}" compile --new "${SCRATCH}/nest.nmf" -o "${SCRATCH}/nest.nms")

# Without --import every object is a raw record.
run_cli(0 "${lib}" decompile "${SCRATCH}/demo.nms" -o "${SCRATCH}/raw.nmf")
nodes("${SCRATCH}/raw.nmf" found)
if(NOT found STREQUAL "")
    message(FATAL_ERROR "A plain export wrote nodes:\n${found}")
endif()

# With it, each instance is one node, and the source rebuilds the file.
run_cli(0 "${lib}" decompile "${SCRATCH}/demo.nms" --import gates -o "${SCRATCH}/demo.back.nmf")
nodes("${SCRATCH}/demo.back.nmf" found)
set(want "import gates as gates;\n    node a: gates.Gate;\n    node b: gates.Gate;")
if(NOT found STREQUAL want)
    message(FATAL_ERROR "Expected\n${want}\nbut the export has\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms")
run_cli(0 "${lib}" compile "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms"
    -o "${SCRATCH}/demo.again.nms")
run_cli(0 "${lib}" compare "${SCRATCH}/demo.nms" "${SCRATCH}/demo.again.nms")

# An instance inside another is written by the outer one's node; alone, the
# inner block is found where it is.
run_cli(0 "${lib}" decompile "${SCRATCH}/nest.nms" --import pairs --import gates
    -o "${SCRATCH}/nest.back.nmf")
nodes("${SCRATCH}/nest.back.nmf" found)
if(NOT found STREQUAL "import pairs as pairs;\n    node p: pairs.Pair;")
    message(FATAL_ERROR "Expected only the outer instance:\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/nest.back.nmf" "${SCRATCH}/nest.nms")
run_cli(0 "${lib}" decompile "${SCRATCH}/nest.nms" --import gates -o "${SCRATCH}/inner.nmf")
nodes("${SCRATCH}/inner.nmf" found)
if(NOT found STREQUAL "import gates as gates;\n    node x: gates.Gate;")
    message(FATAL_ERROR "Expected the inner instance:\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/inner.nmf" "${SCRATCH}/nest.nms")

# A pin wired from beside an instance is more than its node says: that
# instance stays raw records, the other one is a node.
run_cli(0 "${lib}" compile --new "${SCRATCH}/wired.nmf" -o "${SCRATCH}/wired.nms")
run_cli(0 "${lib}" decompile "${SCRATCH}/wired.nms" --import lamps -o "${SCRATCH}/wired.back.nmf")
nodes("${SCRATCH}/wired.back.nmf" found)
if(NOT found STREQUAL "import lamps as lamps;\n    node loose: lamps.Lamp;")
    message(FATAL_ERROR "Expected only the unwired instance:\n${found}")
endif()
run_cli(0 "${lib}" check "${SCRATCH}/wired.back.nmf" "${SCRATCH}/wired.nms")

# A block that no longer builds what the file has: the export stays raw and
# a node written for it is refused by name.
set(other "${SCRATCH}/changed")
run_cli(0 "${other}" decompile "${SCRATCH}/demo.nms" --import gates -o "${SCRATCH}/stale.nmf")
file(SHA256 "${SCRATCH}/raw.nmf" raw_sha)
file(SHA256 "${SCRATCH}/stale.nmf" stale_sha)
if(NOT raw_sha STREQUAL stale_sha)
    message(FATAL_ERROR "An export for a changed block is not the plain export")
endif()
run_cli(2 "${other}" check "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms")
if(NOT cli_error MATCHES "node a at source\\[1\\]\\.records\\[[0-9]+\\] is not an instance of gates\\.Gate")
    message(FATAL_ERROR "Expected the stale node to be named: ${cli_error}")
endif()

# A library the path does not have, and --import where nothing is exported.
run_cli(2 "${lib}" decompile "${SCRATCH}/demo.nms" --import absent -o "${SCRATCH}/absent.nmf")
if(NOT cli_error MATCHES "no library has this name: absent")
    message(FATAL_ERROR "Expected an unknown library to be refused: ${cli_error}")
endif()
run_cli(1 "${lib}" check "${SCRATCH}/demo.back.nmf" "${SCRATCH}/demo.nms" --import gates)
