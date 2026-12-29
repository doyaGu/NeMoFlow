file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})
set(graph "${SCRATCH}/merge.nms")
set(exported "${SCRATCH}/exported.nmf")

function(run_cli)
    execute_process(COMMAND "${CLI}" --library "${LIBRARY}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "nemoflow ${ARGN} failed: ${result}\n${output}${error}")
    endif()
    set(cli_output "${output}" PARENT_SCOPE)
endfunction()

function(expect_features)
    string(JSON features GET "${cli_output}" rtl features)
    foreach(feature IN LISTS ARGN)
        if(NOT features MATCHES "\"${feature}\"")
            message(FATAL_ERROR "Missing native feature ${feature} in ${features}")
        endif()
    endforeach()
endfunction()

run_cli(-f json compile --new "${SOURCE}" -o "${graph}")
expect_features(scalar any)
run_cli(decompile --no-import "${graph}" -o "${exported}")
file(READ "${exported}" raw)
string(REGEX MATCH "^// nmf raw sidecar sha256: ([a-f0-9]+)\n" header "${raw}")
set(digest "${CMAKE_MATCH_1}")
if(NOT header OR NOT raw MATCHES "script script_1" OR raw MATCHES "base_sha256|// nmf raw bytes:")
    message(FATAL_ERROR "Expected a Level 0 export of the merge example")
endif()
string(REGEX REPLACE "\\.nmf$" ".raw.nmf" merge_companion "${exported}")
file(READ "${merge_companion}" merge_raw)
if(NOT merge_raw MATCHES "base_sha256")
    message(FATAL_ERROR "The merge example's base anchor is missing")
endif()
run_cli(check "${exported}" "${graph}")
run_cli(compare "${graph}" "${graph}")

# The view follows each input of the script along its links, with
# assignments and ifs for the blocks that act as them, writes no companion
# file and takes none of the source forms' options.
set(view "${SCRATCH}/merge.view.txt")
file(GLOB stale "${view}*")
if(stale)
    file(REMOVE ${stale})
endif()
run_cli(decompile "${graph}" --view -o "${view}")
file(READ "${view}" view_text)
foreach(expected
        "^// merge\\.nms, for reading: this is not NMF source and does not compile\\.\n"
        "\nscript MergePulses \\(in Start, Stop, Left, Right; out Done\\)\n  on Start:\n"
        "\n  on Left:\n    [^\n]+ = true\n    goto "
        "\n +if [^\n]+:\n" "\n +else:\n"
        "\n +emit Done\n")
    if(NOT view_text MATCHES "${expected}")
        message(FATAL_ERROR "The merge view lacks ${expected}:\n${view_text}")
    endif()
endforeach()
file(GLOB view_files "${view}*")
list(LENGTH view_files view_file_count)
if(NOT view_file_count EQUAL 1)
    message(FATAL_ERROR "decompile --view wrote ${view_files}")
endif()
run_cli(decompile "${graph}" --view)
if(NOT cli_output STREQUAL view_text)
    message(FATAL_ERROR "decompile --view printed other text than it wrote")
endif()
# Values read as a reader writes them: enums by the names the types library
# gives (a comparison by its operator), keys by name, strings escaped. The
# two links of one output start together.
file(WRITE "${SCRATCH}/values.nmf" [=[
import Logics as L;
import Controllers as C;
import types as T;
script Values {
    in Start; out Same; out Other;
    local op: T."Comparison Operator" = 2;
    local key: T."Keyboard Key" = bytes"01000000";
    local note: str = "say \"hi\"\\";
    node wait: C."Key Waiter";
    node compare: L.Test;
    node scan: L."Scan String";
    link Start -> wait.in[0];
    link key -> wait.pin[0];
    link wait.out[0] -> compare.in[0];
    link op -> compare.pin[0];
    link compare.out[0] -> scan.in[0];
    link note -> scan.pin["Text"];
    link compare.out[0] -> Same;
    link compare.out[1] -> Other;
}
]=])
run_cli(compile --new "${SCRATCH}/values.nmf" -o "${SCRATCH}/values.nms")
run_cli(decompile "${SCRATCH}/values.nms" --view)
foreach(expected
        "\n    wait: Key Waiter\\(Key: key \"Esc\"\\)\n"
        "\n    if 0\\.0 != 0\\.0:\n      together:\n        scan: "
        "        scan: Scan String\\(Text: \"say \\\\\"hi\\\\\"\\\\\\\\\", Delimiter: \"\"\\)\n")
    if(NOT cli_output MATCHES "${expected}")
        message(FATAL_ERROR "The values view lacks ${expected}:\n${cli_output}")
    endif()
endforeach()

# Blocks that act as statements read as them: an Identity as assignment, a
# Binary Switch as if, a Delayer as wait, a Group Iterator as a loop whose
# way back is next, Get Cell and Set Cell as indexing that may not find the
# cell; a Nop leaves nothing to read. A read of a result the node writes to
# a parameter, which nothing else writes, names that parameter; one written
# to no parameter gets a short name from its output.
file(WRITE "${SCRATCH}/forms.nmf" [=[
import Logics as L;
import types as T;
script Forms {
    in Start; out Done;
    local flag: bool = true;
    local items: T.Group = none;
    local total: float = 0.0;
    node copy: L.Identity with { pin "pIn 0" = 6.25; }
    node check: L."Binary Switch";
    node pause: L.Delayer with { pin "Time to Wait" = 2ms; }
    node skip: L.Nop;
    node each: L."Group Iterator";
    node step: L.Identity;
    node read: L."Get Cell" with { pin "Row Index" = 2; pin "Column Index" = 3; }
    node write: L."Set Cell" with { pin "Row Index" = 4; }
    link Start -> copy.in[0];
    link copy.pout[0] -> total;
    link copy.pout[0] -> step.pin[0];
    link copy.out[0] -> skip.in[0];
    link skip.out[0] -> check.in[0];
    link flag -> check.pin[0];
    link check.out[0] -> pause.in[0];
    link check.out[1] -> Done;
    link pause.out[0] -> each.in[0];
    link items -> each.pin[0];
    link each.out[1] -> step.in[0];
    link step.out[0] -> each.in[1];
    link each.out[0] -> read.in[0];
    link read.out[0] -> write.in[0];
    link read.out[1] -> Done;
    link read.pout[0] -> write.pin[2];
    link write.out[0] -> Done;
}
]=])
run_cli(compile --new "${SCRATCH}/forms.nmf" -o "${SCRATCH}/forms.nms")
run_cli(decompile "${SCRATCH}/forms.nms" --view)
set(expected_forms [=[
  on Start:
    total = 6.25
    if true:
      wait 2ms
      for each each.Element in none:
        step.pOut 0 = total
        next
      if cellValue = _[2, 3]:
        if _[4, 0] = cellValue:
          emit Done
      else:
        emit Done
    else:
      emit Done
]=])
string(FIND "${cli_output}" "${expected_forms}" at)
if(at EQUAL -1 OR cli_output MATCHES "skip|Nop")
    message(FATAL_ERROR "The forms view does not read as statements:\n${cli_output}")
endif()

# A Switch On Parameter reads as a switch on what Test reads, a case for
# each output labeled by its pin, and default for None.
file(WRITE "${SCRATCH}/switch.nmf" [=[
import Logics as L;
@[name: "Pick"] script PickScript {
    in Start; out One; out Other;
    node choose: L."Switch On Parameter" with { pin Test = 3.0; pin "Pin 1" = 2.0; }
    link Start -> choose.in[0];
    link choose.out[1] -> One;
    link choose.out[0] -> Other;
}
]=])
run_cli(compile --new "${SCRATCH}/switch.nmf" -o "${SCRATCH}/switch.nms")
run_cli(decompile "${SCRATCH}/switch.nms" --view)
string(FIND "${cli_output}" "  on Start:\n    switch 3.0:\n      case 2.0:\n        emit One\n      default:\n        emit Other\n" at)
if(at EQUAL -1)
    message(FATAL_ERROR "The switch view does not read as a switch:\n${cli_output}")
endif()

# A named encoding reads text that is not UTF-8; one the system cannot
# convert is refused, and the option belongs to the view alone.
run_cli(decompile "${graph}" --view --encoding GBK)
if(NOT cli_output STREQUAL view_text)
    message(FATAL_ERROR "decompile --view --encoding GBK changed an ASCII view")
endif()
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" decompile "${graph}" --view --encoding no-such-encoding
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(result EQUAL 0 OR NOT error MATCHES "cannot read text in the encoding 'no-such-encoding'")
    message(FATAL_ERROR "An unknown encoding was accepted: ${result}\n${error}")
endif()

foreach(misuse "decompile;--encoding;GBK" "decompile;--view;--lift" "decompile;--view;--import;Logics" "decompile;--view;--no-import"
        "decompile;--view;--objects" "decompile;--view;--records" "decompile;--view;--inline-raw"
        "check;--view")
    execute_process(COMMAND "${CLI}" --library "${LIBRARY}" ${misuse} "${graph}"
        RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
    if(result EQUAL 0 OR NOT error MATCHES "Usage: nemoflow")
        message(FATAL_ERROR "nemoflow ${misuse} was accepted: ${result}\n${error}")
    endif()
endforeach()

# An explicit GUID bypasses the source block named Nop. All three node forms
# build the same graph as their catalog-qualified equivalents.
set(guid_source [=[
block Nop { in Stub; out Exit; link Stub -> Exit; }
script Selected {
    in Run; out Done;
    node relay: RELAY;
    node exact: RELAY { in "In 0"; out "Out 0"; }
    node copy: COPY with { pin "pIn 0" = 3.5; }
    link Run -> relay.in[0]; link relay.out[0] -> exact.in[0];
    link exact.out[0] -> copy.in[0]; link copy.out[0] -> Done;
}
]=])
string(REPLACE "RELAY" "virtools.Nop" named_source "${guid_source}")
string(REPLACE "COPY" "virtools.Identity" named_source "${named_source}")
file(WRITE "${SCRATCH}/prototype-named.nmf" "${named_source}")
string(REPLACE "RELAY" "prototype<guid\"302561C4-0D282980\">" guided_source "${guid_source}")
string(REPLACE "COPY" "prototype<guid\"15151652-AEEFFFD5\">" guided_source "${guided_source}")
file(WRITE "${SCRATCH}/prototype-guid.nmf" "${guided_source}")
foreach(kind IN ITEMS named guid)
    run_cli(compile --new "${SCRATCH}/prototype-${kind}.nmf" -o "${SCRATCH}/prototype-${kind}.nms")
    file(SHA256 "${SCRATCH}/prototype-${kind}.nms" ${kind}_sha)
endforeach()
if(NOT named_sha STREQUAL guid_sha)
    message(FATAL_ERROR "Selecting prototypes by GUID changed the saved graph")
endif()
run_cli(decompile --no-import "${SCRATCH}/prototype-guid.nms" -o "${SCRATCH}/prototype-guid.back.nmf")
run_cli(check "${SCRATCH}/prototype-guid.back.nmf" "${SCRATCH}/prototype-guid.nms")
run_cli(compile "${SCRATCH}/prototype-guid.back.nmf" "${SCRATCH}/prototype-guid.nms"
    -o "${SCRATCH}/prototype-guid.again.nms")
file(SHA256 "${SCRATCH}/prototype-guid.again.nms" replayed_sha)
if(NOT replayed_sha STREQUAL guid_sha)
    message(FATAL_ERROR "The graph selected by GUID changed on roundtrip")
endif()
string(REPLACE "302561C4-0D282980" "01234567-89abcdef" unknown_guid "${guided_source}")
file(WRITE "${SCRATCH}/prototype-guid-missing.nmf" "${unknown_guid}")
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" compile --new "${SCRATCH}/prototype-guid-missing.nmf"
    -o "${SCRATCH}/prototype-guid.nms" RESULT_VARIABLE result ERROR_VARIABLE error)
file(SHA256 "${SCRATCH}/prototype-guid.nms" refused_sha)
if(NOT result EQUAL 2 OR NOT error MATCHES "no native prototype with GUID 01234567-89abcdef"
   OR NOT refused_sha STREQUAL guid_sha)
    message(FATAL_ERROR "Expected unknown prototype GUID to fail before writing: ${result} ${error}")
endif()

# Source operation declarations are checked but are not graph objects.
set(native_operation [=[
import operations as ops;
script Sample {
    local Left: int = 2; local Right: int = 3;
    operation sum: ops.Addition(int, int) -> int;
    link Left -> sum.pin[0]; link Right -> sum.pin[1];
}
]=])
file(WRITE "${SCRATCH}/native-operation.nmf" "${native_operation}")
file(WRITE "${SCRATCH}/source-ops.nmf" "export operation Square { (x: int) -> int = x * x; }\n")
file(WRITE "${SCRATCH}/source-operation.nmf"
    "import \"./source-ops.nmf\" as lib;\n${native_operation}\noperation Answer { () -> int = 42; }\n")
foreach(mode native-operation source-operation)
    run_cli(compile --new "${SCRATCH}/${mode}.nmf" -o "${SCRATCH}/${mode}.nms")
    file(SHA256 "${SCRATCH}/${mode}.nms" ${mode}_sha)
endforeach()
if(NOT native-operation_sha STREQUAL source-operation_sha)
    message(FATAL_ERROR "Unused source operation declarations changed the graph")
endif()
file(WRITE "${SCRATCH}/invalid-operation.nmf" [=[
import "./source-ops.nmf" as lib;
script Sample { operation made: lib.Square(int) -> int; }
]=])
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" compile --new
    "${SCRATCH}/invalid-operation.nmf" -o "${SCRATCH}/source-operation.nms"
    RESULT_VARIABLE result ERROR_VARIABLE error)
file(SHA256 "${SCRATCH}/source-operation.nms" refused_sha)
if(NOT result EQUAL 2 OR NOT error MATCHES "Source operation 'Square' cannot be instantiated"
   OR NOT refused_sha STREQUAL source-operation_sha)
    message(FATAL_ERROR "Expected source operation instantiation to fail before writing: ${result} ${error}")
endif()

# Body checking also applies to imported overloads that no script calls.
file(WRITE "${SCRATCH}/bad-body.nmf" "operation Bad { () -> bool = 42; }\n")
file(WRITE "${SCRATCH}/unused-bad-body.nmf" "import \"./bad-body.nmf\" as lib;\n${native_operation}")
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" compile --new
    "${SCRATCH}/unused-bad-body.nmf" -o "${SCRATCH}/source-operation.nms"
    RESULT_VARIABLE result ERROR_VARIABLE error)
file(SHA256 "${SCRATCH}/source-operation.nms" refused_sha)
if(NOT result EQUAL 2 OR NOT error MATCHES "Operation result is declared bool but the body is int"
   OR NOT error MATCHES "bad-body\\.nmf:1:"
   OR NOT refused_sha STREQUAL source-operation_sha)
    message(FATAL_ERROR "Expected a definition-site error before writing: ${result} ${error}")
endif()

# Bind the caller's arguments and the callee's constants/calls in different files.
file(WRITE "${SCRATCH}/ops-lib.nmf" [=[
const Bias = 8;
operation Offset { (x: int) -> int = x + Bias; }
export operation Mix { (x: int) -> int = Offset(x); }
]=])
set(caller [=[
const Bias = 2;
operation Offset { (x: int) -> int = x - Bias; }
script Sample {
    in Start; in Stop; in Go; out Done;
    reg result: int = 0;
    lifecycle(start: Start, stop: Stop);
    on Go as run {
        let Bias = 3;
        result = CALLEE(Offset(Bias));
        emit Done;
    }
}
]=])
string(REPLACE "CALLEE" "lib.Mix" imported "${caller}")
file(WRITE "${SCRATCH}/call-import.nmf" "import \"./ops-lib.nmf\" as lib;\n${imported}")
string(REPLACE "CALLEE" "Mix" local "${caller}")
file(WRITE "${SCRATCH}/call-local.nmf"
    "operation PlusEight { (x: int) -> int = x + 8; }\noperation Mix { (x: int) -> int = PlusEight(x); }\n${local}")
foreach(mode call-import call-local)
    run_cli(compile --new "${SCRATCH}/${mode}.nmf" -o "${SCRATCH}/${mode}.nms")
    file(SHA256 "${SCRATCH}/${mode}.nms" ${mode}_sha)
endforeach()
if(NOT call-import_sha STREQUAL call-local_sha)
    message(FATAL_ERROR "Imported body bound an argument, constant or nested call in the wrong scope")
endif()
set(inlined "${SCRATCH}/call-expanded.nmf")
run_cli(decompile "${SCRATCH}/call-import.nms" --import operations -o "${inlined}")
file(READ "${inlined}" expanded)
if(expanded MATCHES "ops-lib|lib\\.Mix|operation Mix|operation Offset")
    message(FATAL_ERROR "Level 0 should describe the expanded graph, not source operations")
endif()
run_cli(check "${inlined}" "${SCRATCH}/call-import.nms")
run_cli(compile "${inlined}" "${SCRATCH}/call-import.nms" -o "${SCRATCH}/call-roundtrip.nms")
file(SHA256 "${SCRATCH}/call-roundtrip.nms" roundtrip_sha)
if(NOT call-import_sha STREQUAL roundtrip_sha)
    message(FATAL_ERROR "Expanded graph did not round trip")
endif()

file(WRITE "${SCRATCH}/ambiguous-call.nmf" [=[
operation Pick { (x: int) -> int = x; (x: int) -> bool = x != 0; }
script Sample { in Go; on Go as run { let value = Pick(1); } }
]=])
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" compile --new
    "${SCRATCH}/ambiguous-call.nmf" -o "${SCRATCH}/call-import.nms"
    RESULT_VARIABLE result ERROR_VARIABLE error)
file(SHA256 "${SCRATCH}/call-import.nms" refused_sha)
if(NOT result EQUAL 2 OR NOT error MATCHES "Call to 'Pick' is ambiguous"
   OR NOT refused_sha STREQUAL call-import_sha)
    message(FATAL_ERROR "Expected ambiguity before writing: ${result} ${error}")
endif()

# The checker and native lowering must assign the same boundary slots to a
# host prototype's named ports and numeric indices, even when both are used.
set(sibling_source [=[
script S {
    in Start; in Stop; in Go; in Extra; out Done;
    lifecycle(start: Start, stop: Stop);
    node relay: Nop;
    graph back { in Take; out Then; link Take -> Then; }
    link Go -> relay.in[0]; link back.out[0] -> Done;
    on EVENT as ready { emit back.in[0]; emit back.in[SINK]; }
}
]=])
foreach(form single any all)
    if(form STREQUAL single)
        set(event "relay.out[PORT]")
    else()
        set(event "${form}(relay.out[PORT], Extra)")
    endif()
    string(REPLACE "EVENT" "${event}" template "${sibling_source}")
    string(REPLACE "PORT" "0" indexed "${template}")
    string(REPLACE "SINK" "0" indexed "${indexed}")
    string(REPLACE "PORT" "\"Out 0\"" named "${template}")
    string(REPLACE "SINK" "\"Take\"" named "${named}")
    foreach(style indexed named)
        file(WRITE "${SCRATCH}/${style}.nmf" "${${style}}")
        run_cli(compile --new "${SCRATCH}/${style}.nmf" -o "${SCRATCH}/${style}.nms")
        file(SHA256 "${SCRATCH}/${style}.nms" ${style}_sha)
    endforeach()
    if(NOT indexed_sha STREQUAL named_sha)
        message(FATAL_ERROR "Named and indexed ${form} events produced different graphs")
    endif()
endforeach()

# A with body changes values, not the declaration order or kind of slots.
set(slot_source [=[
block Template(n: int) {
    pin Count: int = n; local First: int = 2; setting Mask: int = 3; local Last: int = 4;
}
script S {
    local Feed: int = 12;
    node x: Template(n: 1) BODY
    LINKS
}
]=])
string(REPLACE "BODY" "with { pin[0]: int = 8; local[1] = 9; setting Mask = 7; }" with_slots "${slot_source}")
string(REPLACE "BODY" "{ pin Count: int = 8; local First: int = 2; setting Mask: int = 7; local Last: int = 9; }" exact_slots "${slot_source}")
foreach(mode with_slots exact_slots)
    string(REPLACE "LINKS" "" input "${${mode}}")
    file(WRITE "${SCRATCH}/${mode}.nmf" "${input}")
    run_cli(compile --new "${SCRATCH}/${mode}.nmf" -o "${SCRATCH}/${mode}.nms")
    file(SHA256 "${SCRATCH}/${mode}.nms" ${mode}_sha)
endforeach()
if(NOT with_slots_sha STREQUAL exact_slots_sha)
    message(FATAL_ERROR "Slot overrides and the equivalent exact body produced different graphs")
endif()
string(REPLACE "LINKS" "link Feed -> x.pin[\"Count\"];" conflict "${with_slots}")
file(WRITE "${SCRATCH}/with-conflict.nmf" "${conflict}")
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" compile --new
    "${SCRATCH}/with-conflict.nmf" -o "${SCRATCH}/conflict.nms"
    RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 2 OR NOT error MATCHES "cannot have an explicit data source")
    message(FATAL_ERROR "Expected override/connection conflict: ${result} ${error}")
endif()
string(REPLACE "pin[0]: int = 8; " "" linked_default "${conflict}")
file(WRITE "${SCRATCH}/linked-default.nmf" "${linked_default}")
run_cli(compile --new "${SCRATCH}/linked-default.nmf" -o "${SCRATCH}/linked-default.nms")

set(header "script S { node c: ")
set(host_body "with { pin Step = 3; pout[0]: Integer = 16; } }")
set(host_exact [=[
Counter {
    in In; in "Loop In"; out Out; out "Loop Out";
    pin Count: int = 10; pin "Start Index": int = 1; pin Step: int = 3; pout Value: int = 16;
} }
]=])
file(WRITE "${SCRATCH}/host-with.nmf" "${header}Counter ${host_body}")
file(WRITE "${SCRATCH}/extern-with.nmf" "import Logics as L;\n${header}L.Counter ${host_body}")
file(WRITE "${SCRATCH}/host-exact.nmf" "${header}${host_exact}")
foreach(mode host-with extern-with host-exact)
    run_cli(compile --new "${SCRATCH}/${mode}.nmf" -o "${SCRATCH}/${mode}.nms")
    file(SHA256 "${SCRATCH}/${mode}.nms" ${mode}_sha)
endforeach()
if(NOT host-with_sha STREQUAL host-exact_sha OR NOT extern-with_sha STREQUAL host-exact_sha)
    message(FATAL_ERROR "Catalog and extern overrides must match the exact native body")
endif()

set(unsupported "${SCRATCH}/unsupported.nmf")
file(WRITE "${unsupported}" [=[
script WallWitness {
    in Start; in Stop; out Done;
    lifecycle(start: Start, stop: Stop);
    on lifecycle.start as boot { after timer(250ms); }
    timer timer: wall { emit Done; }
}
]=])
file(SHA256 "${graph}" before)
execute_process(COMMAND "${CLI}" --library "${LIBRARY}" --data-dir "${DATA_DIR}" compile --new "${unsupported}" -o "${graph}"
    RESULT_VARIABLE result ERROR_VARIABLE error)
file(SHA256 "${graph}" after)
if(NOT result EQUAL 2 OR NOT error MATCHES "behavior\\.native-wall\\.v1" OR NOT before STREQUAL after)
    message(FATAL_ERROR "Expected wall-clock preflight to fail without writing: ${result} ${error}")
endif()
set(wall_profile --target nmo-ext --profile libnmo-wall-v1)
run_cli(-f json compile --new "${unsupported}" -o "${SCRATCH}/wall.nms" ${wall_profile})
expect_features(scalar timers wall)
run_cli(decompile --no-import "${SCRATCH}/wall.nms" -o "${SCRATCH}/wall-back.nmf" ${wall_profile})
run_cli(compile "${SCRATCH}/wall-back.nmf" "${SCRATCH}/wall.nms"
    -o "${SCRATCH}/wall-again.nms" ${wall_profile})
file(SHA256 "${SCRATCH}/wall.nms" wall_sha)
file(SHA256 "${SCRATCH}/wall-again.nms" wall_again_sha)
if(NOT wall_sha STREQUAL wall_again_sha)
    message(FATAL_ERROR "Wall timer graph changed on roundtrip")
endif()

# Locals of an enum, flags, a key, a vector or a Registered Parameter type are
# written with their values: an enum by its member's name, flags by theirs
# joined by " | ", a key by its name and a Registered Parameter by the word of
# the type it holds, which a source may change, and a vector by its numbers,
# which it may not.
file(WRITE "${SCRATCH}/values.nmf" [=[
import Logics as L;
import Controllers as C;
import _3DTransfo as X;
import Interface as I;
import types as T;
script Ready {
    in Go;
    out Went;
    local Look: T."Render Options" = 49;
    local Op: T."Comparison Operator" = "Less than";
    local Wanted: T."Keyboard Key" = key("Space");
    local Spot: vec3 = vec3(1.0, 2.5, -3.0);
    local Kind: T."Registered Parameter" = bool;
    node Check: L.Test;
    node Watch: C."Key Event";
    node Move: X.Translate;
    node View: I."Additional View";
    node Add: L."Insert Column";
    link Kind -> Add.pin[3];
    link Look -> View.pin[1];
    link Go -> Check.in[0];
    link Check.out[0] -> Went;
    link Op -> Check.pin[0];
    link Wanted -> Watch.pin[0];
    link Spot -> Move.pin[0];
}
]=])
run_cli(compile --new "${SCRATCH}/values.nmf" -o "${SCRATCH}/values.nms")
run_cli(decompile --inline-raw "${SCRATCH}/values.nms" -o "${SCRATCH}/values-back.nmf")
file(READ "${SCRATCH}/values-back.nmf" values_back)
foreach(line IN ITEMS "local Look: \"Render Options\" = \"Background Sprites | Clear ZBuffer | Clear Back Buffer\";"
                      "local Op: \"Comparison Operator\" = \"Less than\";"
                      "local Wanted: \"Keyboard Key\" = key(\"Space\");"
                      "local Spot: vec3 = vec3(1.0, 2.5, -3.0);"
                      "local Kind: \"Registered Parameter\" = bool;")
    string(FIND "${values_back}" "${line}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "Expected the decompiled values to read ${line}")
    endif()
endforeach()
string(REPLACE "\"Less than\";" "2;" values_edited "${values_back}")
string(REPLACE "key(\"Space\")" "key(\"A\")" values_edited "${values_edited}")
string(REPLACE "\"Registered Parameter\" = bool;" "\"Registered Parameter\" = int;" values_edited "${values_edited}")
string(REPLACE "\"Background Sprites | Clear ZBuffer | Clear Back Buffer\"" "\"Foreground Sprites|Background Sprites\""
    values_edited "${values_edited}")
file(WRITE "${SCRATCH}/values-edited.nmf" "${values_edited}")
run_cli(compile "${SCRATCH}/values-edited.nmf" "${SCRATCH}/values.nms" -o "${SCRATCH}/values-edited.nms")
run_cli(decompile --inline-raw "${SCRATCH}/values-edited.nms" -o "${SCRATCH}/values-again.nmf")
file(READ "${SCRATCH}/values-again.nmf" values_again)
if(NOT values_again MATCHES "local Look: \"Render Options\" = \"Background Sprites \\| Foreground Sprites\";" OR
   NOT values_again MATCHES "local Op: \"Comparison Operator\" = \"Not Equal\";" OR
   NOT values_again MATCHES "local Wanted: \"Keyboard Key\" = key\\(\"A\"\\);" OR
   NOT values_again MATCHES "local Kind: \"Registered Parameter\" = int;")
    message(FATAL_ERROR "The edited flags, enum, key and type values did not reach the file")
endif()
# With the default companion, an edit may write a value in another form:
# the records after it stay where they were.
run_cli(decompile "${SCRATCH}/values.nms" -o "${SCRATCH}/values-split.nmf")
file(READ "${SCRATCH}/values-split.nmf" values_split)
string(REPLACE "\"Less than\";" "2;" values_split "${values_split}")
string(REPLACE "key(\"Space\")" "30" values_split "${values_split}")
file(WRITE "${SCRATCH}/values-split.nmf" "${values_split}")
run_cli(compile "${SCRATCH}/values-split.nmf" "${SCRATCH}/values.nms" -o "${SCRATCH}/values-split.nms")
run_cli(decompile --inline-raw "${SCRATCH}/values-split.nms" -o "${SCRATCH}/values-split-back.nmf")
file(READ "${SCRATCH}/values-split-back.nmf" values_split_back)
if(NOT values_split_back MATCHES "local Op: \"Comparison Operator\" = \"Not Equal\";" OR
   NOT values_split_back MATCHES "local Wanted: \"Keyboard Key\" = key\\(\"A\"\\);")
    message(FATAL_ERROR "Edits that change a value's form did not reach the file through the companion")
endif()
# A vector takes other numbers.
string(REPLACE "vec3(1.0, 2.5, -3.0)" "vec3(0.5, 2.5, -3.0)" values_moved "${values_back}")
file(WRITE "${SCRATCH}/values-moved.nmf" "${values_moved}")
run_cli(compile "${SCRATCH}/values-moved.nmf" "${SCRATCH}/values.nms" -o "${SCRATCH}/values-moved.nms")
run_cli(decompile --inline-raw "${SCRATCH}/values-moved.nms" -o "${SCRATCH}/values-moved-back.nmf")
file(READ "${SCRATCH}/values-moved-back.nmf" values_moved_back)
string(FIND "${values_moved_back}" "local Spot: vec3 = vec3(0.5, 2.5, -3.0);" at)
if(at EQUAL -1)
    message(FATAL_ERROR "The edited vector did not reach the file")
endif()
# An angle and a time read in their own units, and take others.
file(WRITE "${SCRATCH}/units.nmf" [=[
script Ready {
    in Go;
    out Went;
    local Turn: angle = 90deg;
    local Wait: time = 1.5s;
    node Spin: "Rotate";
    node Hold: "Delayer";
    link Turn -> Spin.pin["Angle Of Rotation"];
    link Wait -> Hold.pin["Time to Wait"];
    link Go -> Spin.in[0];
    link Spin.out[0] -> Hold.in[0];
    link Hold.out[0] -> Went;
}
]=])
run_cli(compile --new "${SCRATCH}/units.nmf" -o "${SCRATCH}/units.nms")
run_cli(decompile --inline-raw "${SCRATCH}/units.nms" -o "${SCRATCH}/units-back.nmf")
file(READ "${SCRATCH}/units-back.nmf" units_back)
if(NOT units_back MATCHES "local Turn: [^=]* = 90deg;" OR NOT units_back MATCHES "local Wait: [^=]* = 1500ms;")
    message(FATAL_ERROR "The angle and time do not read in their units:\n${units_back}")
endif()
string(REPLACE "= 90deg;" "= -45deg;" units_edited "${units_back}")
string(REPLACE "= 1500ms;" "= 2s;" units_edited "${units_edited}")
file(WRITE "${SCRATCH}/units-edited.nmf" "${units_edited}")
run_cli(compile "${SCRATCH}/units-edited.nmf" "${SCRATCH}/units.nms" -o "${SCRATCH}/units-edited.nms")
run_cli(decompile --inline-raw "${SCRATCH}/units-edited.nms" -o "${SCRATCH}/units-again.nmf")
file(READ "${SCRATCH}/units-again.nmf" units_again)
if(NOT units_again MATCHES "local Turn: [^=]* = -45deg;" OR NOT units_again MATCHES "local Wait: [^=]* = 2000ms;")
    message(FATAL_ERROR "The edited angle and time did not reach the file:\n${units_again}")
endif()
# Other digits for the same floats are no change.
string(REPLACE "vec3(1.0, 2.5, -3.0)" "vec3(1, 2.50000001, -3)" values_same "${values_back}")
file(WRITE "${SCRATCH}/values-same.nmf" "${values_same}")
run_cli(check "${SCRATCH}/values-same.nmf" "${SCRATCH}/values.nms")
foreach(case IN ITEMS "\"Less than\"|\"Bogus\"|E_FLOW_VALUE: Local [0-9]+ takes a member name"
                      "key(\"Space\")|key(\"Nope\")|E_FLOW_VALUE: Local [0-9]+ takes key"
                      "vec3(1.0, 2.5, -3.0)|vec3(0.0, 2.5)|E_FLOW_VALUE: Local [0-9]+ takes its type's numbers")
    string(REPLACE "|" ";" parts "${case}")
    list(GET parts 0 from)
    list(GET parts 1 to)
    list(GET parts 2 why)
    string(REPLACE "${from}" "${to}" refused "${values_back}")
    file(WRITE "${SCRATCH}/values-refused.nmf" "${refused}")
    execute_process(COMMAND "${CLI}" --library "${LIBRARY}" check "${SCRATCH}/values-refused.nmf"
        "${SCRATCH}/values.nms" RESULT_VARIABLE result ERROR_VARIABLE error)
    if(NOT result EQUAL 2 OR NOT error MATCHES "${why}")
        message(FATAL_ERROR "Expected ${to} to be refused with ${why}: ${result} ${error}")
    endif()
endforeach()

# A nested graph of a new source reads a Local of a graph around it by name;
# a nearer declaration of the name hides it.
file(WRITE "${SCRATCH}/outer.nmf" [=[
import Logics as L;
script Ready {
    in Start;
    out Done;
    local Wait: time = 250ms;
    graph Inner(read Wait: time = Wait) {
        in Go;
        out Went;
        graph Deeper(read Wait: time = Wait) {
            in Go2;
            out Went2;
            node Pause: L.Delayer;
            link Go2 -> Pause.in[0];
            link Pause.out[0] -> Went2;
            link Wait -> Pause.pin[0];
        }
        link Go -> Deeper.in[0];
        link Deeper.out[0] -> Went;
    }
    link Start -> Inner.in[0];
    link Inner.out[0] -> Done;
}
]=])
run_cli(compile --new "${SCRATCH}/outer.nmf" -o "${SCRATCH}/outer.nms")
run_cli(decompile --inline-raw "${SCRATCH}/outer.nms" -o "${SCRATCH}/outer-back.nmf")
file(READ "${SCRATCH}/outer-back.nmf" outer_back)
if(NOT outer_back MATCHES "\n            link anchor\\(Ready.Wait\\) -> Pause.pin\\[0\\];" OR
   NOT outer_back MATCHES "\n    @\\[file_id: [0-9]+\\] local Wait: time = 250ms;")
    message(FATAL_ERROR "The nested graph did not read the outer Local by name:\n${outer_back}")
endif()
run_cli(check "${SCRATCH}/outer-back.nmf" "${SCRATCH}/outer.nms")
file(READ "${SCRATCH}/outer.nmf" outer_source)
foreach(case IN ITEMS "graph Inner(read Wait: time = Wait) {|graph Inner(read Wait: time = Wait) {\n        node Wait: L.Delayer;"
                      "local Wait: time = 250ms;|node Wait: L.Delayer;")
    string(REPLACE "|" ";" parts "${case}")
    list(GET parts 0 from)
    list(GET parts 1 to)
    string(REPLACE "${from}" "${to}" hidden "${outer_source}")
    file(WRITE "${SCRATCH}/outer-hidden.nmf" "${hidden}")
    execute_process(COMMAND "${CLI}" --library "${LIBRARY}" compile --new "${SCRATCH}/outer-hidden.nmf"
        -o "${SCRATCH}/outer-hidden.nms" RESULT_VARIABLE result ERROR_VARIABLE error)
    if(result EQUAL 0)
        message(FATAL_ERROR "Expected Wait to be hidden by ${to}")
    endif()
endforeach()

# A value a new source gives in a node's with reads back there, and the
# with changes it.
file(WRITE "${SCRATCH}/fold.nmf" [=[
import Logics as L;
script Fold {
    in Start;
    out Done;
    node Pause: L.Delayer with { pin "Time to Wait" = 500ms; }
    link Start -> Pause.in[0];
    link Pause.out[0] -> Done;
}
]=])
run_cli(compile --new "${SCRATCH}/fold.nmf" -o "${SCRATCH}/fold.nms")
run_cli(decompile --inline-raw "${SCRATCH}/fold.nms" -o "${SCRATCH}/fold-back.nmf")
file(READ "${SCRATCH}/fold-back.nmf" fold_back)
if(NOT fold_back MATCHES "node Pause: Logics.Delayer with [{] @\\[file_id: [0-9]+\\] pin \"Time to Wait\" = 500ms; [}]" OR
   fold_back MATCHES "local \"graph/")
    message(FATAL_ERROR "The with value did not read back in the with:\n${fold_back}")
endif()
string(REPLACE "= 500ms;" "= 2s;" fold_edit "${fold_back}")
file(WRITE "${SCRATCH}/fold-edit.nmf" "${fold_edit}")
run_cli(compile "${SCRATCH}/fold-edit.nmf" "${SCRATCH}/fold.nms" -o "${SCRATCH}/fold-edit.nms")
run_cli(decompile --inline-raw "${SCRATCH}/fold-edit.nms" -o "${SCRATCH}/fold-edit-back.nmf")
file(READ "${SCRATCH}/fold-edit-back.nmf" fold_edit_back)
if(NOT fold_edit_back MATCHES "pin \"Time to Wait\" = 2000ms; [}]")
    message(FATAL_ERROR "The edited with value did not reach the file:\n${fold_edit_back}")
endif()

# Branches that run on into the same node meet after their statement, where
# that node is written once.
file(WRITE "${SCRATCH}/join.nmf" [=[
import Logics as L;
script Meet {
    in Start; out Done;
    node check: L.Test with { pin Test = "Less than"; pin A = 1.0; pin B = 2.0; }
    node left: L.Identity;
    node right: L.Identity;
    node meet: L.Identity;
    link Start -> check.in[0];
    link check.out[0] -> left.in[0];
    link check.out[1] -> right.in[0];
    link left.out[0] -> meet.in[0];
    link right.out[0] -> meet.in[0];
    link meet.out[0] -> Done;
}
]=])
run_cli(compile --new "${SCRATCH}/join.nmf" -o "${SCRATCH}/join.nms")
run_cli(decompile "${SCRATCH}/join.nms" --view)
string(FIND "${cli_output}" "    if 1.0 < 2.0:\n      left.pOut 0 = 0.0\n    else:\n      right.pOut 0 = 0.0\n    meet.pOut 0 = 0.0  // meet\n    emit Done\n" at)
if(at EQUAL -1 OR cli_output MATCHES "goto")
    message(FATAL_ERROR "The branches do not meet after the if:\n${cli_output}")
endif()

# Key Event from On reads as watching its key, Send Message as send, Wait
# Message from In as a wait, a Sequencer as a switch on its next step and a
# Counter as a loop over its count. A Local that nothing writes and several
# inputs read is written once as a const of its graph and read by its name.
file(WRITE "${SCRATCH}/talk.nmf" [=[
import Logics as L;
import Controllers as C;
import types as T;
script Talk {
    in Start; in Halt; out Done;
    local who: T."Behavioral Object" = none;
    node key: C."Key Event" with { pin "Key Waited" = key("Space"); }
    node tell: L."Send Message" with { pin Message = message("Ready"); }
    node leave: L."Send Message" with { pin Message = message("Bye"); }
    node hear: L."Wait Message" with { pin Message = message("Go"); }
    node turn: L.Sequencer;
    node count: L.Counter with { pin Count = 3; pin "Start Index" = 1; pin Step = 2; }
    node show: L.Nop;
    link Start -> key.in[0];
    link Halt -> key.in[1];
    link who -> tell.pin[1];
    link who -> leave.pin[1];
    link key.out[0] -> tell.in[0];
    link key.out[1] -> leave.in[0];
    link leave.out[0] -> Done;
    link tell.out[0] -> hear.in[0];
    link hear.out[0] -> turn.in[1];
    link turn.out[1] -> count.in[0];
    link count.out[1] -> show.in[0];
    link back = show.out[0] -> count.in[1] { current_delay: 1, initial_delay: 1 };
    link count.out[0] -> Done;
}
]=])
# A node entered again on another input reads as a call on that input;
# what its outputs start stays where it was first written.
run_cli(compile --new "${SCRATCH}/talk.nmf" -o "${SCRATCH}/talk.nms")
run_cli(decompile "${SCRATCH}/talk.nms" --view)
set(expected_talk [=[
script Talk (in Start, Halt; out Done)
  const who = none
  on Start:
    watch key "Space"  // key
      Pressed:
        send message "Ready" to who
        wait message "Go"
        switch next step of turn:
          case 1:
            for _ from 1 to 3 step 2:
              after 1 frame: next
            emit Done
      Released:
        send message "Bye" to who
        emit Done
  on Halt:
    key: Key Event on Off(Key Waited: key "Space")  // outputs as above
]=])
string(FIND "${cli_output}" "${expected_talk}" at)
if(at EQUAL -1)
    message(FATAL_ERROR "The talk view does not read as statements:\n${cli_output}")
endif()

# A node the file calls by its block's name is named after the value it is
# given, or else what its target or first input reads; a node the file names
# itself keeps that name, as does one nothing tells about.
file(WRITE "${SCRATCH}/named.nmf" [=[
import Logics as L;
import Controllers as C;
script Named {
    in Start; out Done;
    local Score: float = 0;
    node "Key Event": C."Key Event" with { pin "Key Waited" = key("Space"); }
    node "Send Message": L."Send Message" with { pin Message = message("Menu_Load"); }
    node Identity: L.Identity;
    node Nop: L.Nop;
    node tell: L."Send Message" with { pin Message = message("Bye"); }
    link Start -> "Key Event".in[0];
    link "Key Event".out[0] -> "Send Message".in[0];
    link "Send Message".out[0] -> Identity.in[0];
    link Score -> Identity.pin[0];
    link Identity.out[0] -> Nop.in[0];
    link Nop.out[0] -> tell.in[0];
    link tell.out[0] -> Done;
}
]=])
run_cli(compile --new "${SCRATCH}/named.nmf" -o "${SCRATCH}/named.nms")
run_cli(decompile "${SCRATCH}/named.nms" -o "${SCRATCH}/named.back.nmf")
file(READ "${SCRATCH}/named.back.nmf" named)
foreach(line IN ITEMS "node onKeySpace:" "node sendMenuLoad:" "node setScore:" "node Nop:" "node tell:"
        "link onKeySpace.out[0] -> sendMenuLoad.in[0];")
    string(FIND "${named}" "${line}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "Expected ${line} in the decompile:\n${named}")
    endif()
endforeach()
run_cli(check "${SCRATCH}/named.back.nmf" "${SCRATCH}/named.nms")
run_cli(compile "${SCRATCH}/named.back.nmf" "${SCRATCH}/named.nms" -o "${SCRATCH}/named.again.nms")
file(SHA256 "${SCRATCH}/named.nms" named_sha)
file(SHA256 "${SCRATCH}/named.again.nms" named_again_sha)
if(NOT named_sha STREQUAL named_again_sha)
    message(FATAL_ERROR "Naming nodes changed the file they are built into")
endif()

# A Sequencer whose Exit Reset goes straight into its In, entered on Reset,
# reads as its steps in turn: a link back into its In is the next step, and
# a link into its Reset from elsewhere starts its steps over. One whose Exit
# Reset runs nothing is only taken back before its first step.
file(WRITE "${SCRATCH}/steps.nmf" [=[
import Logics as L;
script Steps {
    in Start; in Again; in Tick; in Clear; out Beat;
    node turn: L.Sequencer;
    node pause: L.Nop;
    node beat: L.Sequencer;
    link Start -> turn.in[0];
    link Again -> turn.in[0];
    link turn.out[0] -> turn.in[1];
    link turn.out[1] -> pause.in[0];
    link back = pause.out[0] -> turn.in[1] { current_delay: 1, initial_delay: 1 };
    link Tick -> beat.in[1];
    link beat.out[1] -> Beat;
    link Clear -> beat.in[0];
}
]=])
run_cli(compile --new "${SCRATCH}/steps.nmf" -o "${SCRATCH}/steps.nms")
run_cli(decompile "${SCRATCH}/steps.nms" --view)
set(expected_steps [=[
script Steps (in Start, Again, Tick, Clear; out Beat)
  on Start:
    steps:  // turn
      step 1:
        after 1 frame: next step
  on Again:
    restart turn
  on Tick:
    switch next step of beat:  // beat
      case 1:
        emit Beat
  on Clear:
    reset beat
]=])
string(FIND "${cli_output}" "${expected_steps}" at)
if(at EQUAL -1)
    message(FATAL_ERROR "The steps view does not read as steps:\n${cli_output}")
endif()

# Arms meet where every way on from each reaches the same node, through
# statements of their own, and that node follows them once; when it was
# written before, one goto follows them. A switch whose None runs nothing
# keeps what its case reaches inside the case.
file(WRITE "${SCRATCH}/meet.nmf" [=[
import Logics as L;
script Nested {
    in Start; out Done;
    local flag: bool = true;
    node outer: L."Binary Switch";
    node inner: L."Binary Switch";
    node a: L.Identity;
    node b: L.Identity;
    node c: L.Identity;
    node meet: L.Identity;
    link Start -> outer.in[0];
    link flag -> outer.pin[0];
    link flag -> inner.pin[0];
    link outer.out[0] -> inner.in[0];
    link outer.out[1] -> c.in[0];
    link inner.out[0] -> a.in[0];
    link inner.out[1] -> b.in[0];
    link a.out[0] -> meet.in[0];
    link b.out[0] -> meet.in[0];
    link c.out[0] -> meet.in[0];
    link meet.out[0] -> Done;
}
script Quiet {
    in Start; out Done;
    node choose: L."Switch On Parameter" with { pin Test = 3.0; pin "Pin 1" = 2.0; }
    node one: L.Identity;
    node meet: L.Identity;
    link Start -> choose.in[0];
    link choose.out[1] -> one.in[0];
    link one.out[0] -> meet.in[0];
    link meet.out[0] -> Done;
}
script Again {
    in Start; in Retry; out Done;
    local flag: bool = true;
    node check: L."Binary Switch";
    node a: L.Identity;
    node b: L.Identity;
    node meet: L.Identity;
    link Start -> meet.in[0];
    link Retry -> check.in[0];
    link flag -> check.pin[0];
    link check.out[0] -> a.in[0];
    link check.out[1] -> b.in[0];
    link a.out[0] -> meet.in[0];
    link b.out[0] -> meet.in[0];
    link meet.out[0] -> Done;
}
]=])
run_cli(compile --new "${SCRATCH}/meet.nmf" -o "${SCRATCH}/meet.nms")
run_cli(decompile "${SCRATCH}/meet.nms" --view)
foreach(expected [=[
script Nested (in Start; out Done)
  const flag = true
  on Start:
    if flag:
      if flag:
        a.pOut 0 = 0.0
      else:
        b.pOut 0 = 0.0
    else:
      c.pOut 0 = 0.0
    meet.pOut 0 = 0.0  // meet
    emit Done
]=] [=[
  on Start:
    switch 3.0:
      case 2.0:
        one.pOut 0 = 0.0
        meet.pOut 0 = 0.0
        emit Done
]=] [=[
  on Retry:
    if true:
      a.pOut 0 = 0.0
    else:
      b.pOut 0 = 0.0
    goto meet
]=])
    string(FIND "${cli_output}" "${expected}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "The meet view lacks\n${expected}\n${cli_output}")
    endif()
endforeach()

# D2. The first integer and decimal would both round up via double.
set(rounding [=[
const large: float = 9223373686122217471;
script R {
    in A; out B;
    local stored: float = large;
    local decimal: float = 9223373686122217471.0;
    local tie: float = 9223373686122217472;
    local limit: float = -18446744073709551615;
    local positive: float = -0;
    local negative: float = -0.0;
    local components: vec3 = vec3(9223373686112255999, 16777217, +3000000000);
    link A -> B;
}
]=])
set(root "${SCRATCH}/rounding")
file(WRITE "${root}.nmf" "${rounding}")
run_cli(compile --new "${root}.nmf" -o "${root}.nms")
run_cli(decompile "${root}.nms" -o "${root}.saved.nmf")
file(READ "${root}.saved.nmf" saved)
foreach(value IN ITEMS "stored: float = 9223373136366404000.0" "decimal: float = 9223373136366404000.0"
        "tie: float = 9223374235878031000.0" "limit: float = -18446744073709552000.0"
        "positive: float = 0.0" "negative: float = -0.0"
        "vec3(9223373136366404000.0, 16777216.0, 3000000000.0)")
    string(FIND "${saved}" "${value}" found)
    if(found LESS 0)
        message(FATAL_ERROR "Missing rounded value ${value} in ${saved}")
    endif()
endforeach()
# Only a Local with a physical anchor is editable. Make the two inputs
# visible in the native projection, then compare equal and adjacent values.
string(REPLACE "link A -> B;" "node test: Test; link A->test.in[0]; link test.out[0]->B;
    link stored->test.pin[1]; link tie->test.pin[2];" native "${rounding}")
file(WRITE "${root}.native.nmf" "${native}")
run_cli(compile --new "${root}.native.nmf" -o "${root}.native.nms")
run_cli(decompile --inline-raw "${root}.native.nms" -o "${root}.native.saved.nmf")
file(READ "${root}.native.saved.nmf" saved)
string(REPLACE "9223373000000000000.0" "9223373686122217471" same "${saved}")
file(WRITE "${root}.same.nmf" "${same}")
run_cli(compile "${root}.same.nmf" "${root}.native.nms" -o "${root}.same.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${root}.native.nms" "${root}.same.nms"
                COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "tie: float = 9223374000000000000.0" "tie: float = 9223373686122217471.0" edit "${saved}")
file(WRITE "${root}.edit.nmf" "${edit}")
run_cli(compile "${root}.edit.nmf" "${root}.native.nms" -o "${root}.edit.nms")
run_cli(decompile --inline-raw "${root}.edit.nms" -o "${root}.changed.nmf")
file(READ "${root}.changed.nmf" changed)
if(NOT changed MATCHES "tie: float = 9223373000000000000.0")
    message(FATAL_ERROR "A one-ULP local edit was lost")
endif()
