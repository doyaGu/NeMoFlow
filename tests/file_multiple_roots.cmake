file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})
include("${CMAKE_CURRENT_LIST_DIR}/editor_rectangles.cmake")

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

set(simple [=[
script Ready on none {
    in Start;
    out Done;
    pin Source: int = 7;
    node Relay: Nop;
    link Start -> Relay.in[0];
    link Relay.out[0] -> Done;
}
]=])
file(WRITE "${SCRATCH}/first.nmf" "${simple}")
run_cli(0 "" compile --new "${SCRATCH}/first.nmf" -o "${SCRATCH}/first.nms")

# Ownerless roots use one transaction and one saved ID map, even when a
# later instance needs behavior synthesis and the first script does not.
set(batch [=[
block Timer {
    in Start; in Stop; out Done;
    lifecycle(start: Start, stop: Stop);
    on begin(lifecycle.start) { after report(2.5ms); }
    timer report: time { emit Done; }
}
script Timed on none = file.Timer;
]=])
file(WRITE "${SCRATCH}/batch.nmf" "${simple}${batch}")
run_cli(0 "" compile --new "${SCRATCH}/batch.nmf" -o "${SCRATCH}/batch.nms")
foreach(mode IN ITEMS plain lift)
    set(options "")
    if(mode STREQUAL "lift")
        set(options --lift)
    endif()
    run_cli(0 "" decompile --no-import --inline-raw ${options} "${SCRATCH}/batch.nms" -o "${SCRATCH}/batch-${mode}.nmf")
    file(READ "${SCRATCH}/batch-${mode}.nmf" back)
    string(REGEX MATCHALL "script [^\n]+ on " roots "${back}")
    list(LENGTH roots count)
    if(NOT count EQUAL 2)
        message(FATAL_ERROR "Expected both saved roots in ${mode}")
    endif()
    run_cli(0 "" compile "${SCRATCH}/batch-${mode}.nmf" "${SCRATCH}/batch.nms" -o "${SCRATCH}/batch-${mode}.nms")
    file(SHA256 "${SCRATCH}/batch.nms" original)
    file(SHA256 "${SCRATCH}/batch-${mode}.nms" built)
    if(NOT original STREQUAL built)
        message(FATAL_ERROR "Multiple root round trip differs in ${mode}")
    endif()
endforeach()
string(REPLACE "file.Timer" "Timer" ambiguous "${batch}")
file(WRITE "${SCRATCH}/ambiguous.nmf" "${simple}${ambiguous}")
run_cli(2 "Ambiguous script block.*file.Timer" compile --new "${SCRATCH}/ambiguous.nmf" -o "${SCRATCH}/batch.nms")
file(WRITE "${SCRATCH}/broken.nmf" "${simple}script Later on none { local x: int = 2; pin p: int; wire w: int = -x; link w -> p; }")
run_cli(2 "overflow" compile --new "${SCRATCH}/broken.nmf" -o "${SCRATCH}/batch.nms")
file(SHA256 "${SCRATCH}/batch.nms" unchanged)
if(NOT original STREQUAL unchanged)
    message(FATAL_ERROR "Failed batch replaced a valid document")
endif()

file(WRITE "${SCRATCH}/topology-input.nmf" [=[
script Ready on none {
    in Start;
    out Done;
    graph "Saved flow" {
        in Request;
        out Reply;
        out Spare;
        node "Native step": Nop;
        link Request -> "Native step".in[0];
        link "Native step".out[0] -> Reply;
        link Request -> Spare;
        link "Native step".out[0] -> Spare;
    }
    link Start -> "Saved flow".in[0];
    link "Saved flow".out[0] -> Done;
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/topology-input.nmf" -o "${SCRATCH}/topology-input.nms")

file(WRITE "${SCRATCH}/native-input.nmf" [=[
import Logics as Logics;
script Ready on none {
    in Start;
    out Done;
    local Wait: time = 250ms;
    local Earlier: time = 0ms;
    local Later: time = 0ms;
    node "Pulse delay": Logics.Delayer;
    node "Delay copy": Logics.Delayer;
    node "Wrong version": Logics.Delayer;
    node "Wrong shape": Logics.Delayer;
    node "Wrong type": Logics.Delayer;
    link Start -> "Pulse delay".in[0];
    link "Pulse delay".out[0] -> "Delay copy".in[0];
    link "Delay copy".out[0] -> Done;
    link Wait -> "Pulse delay".pin[0];
    link "Pulse delay".pout[0] -> "Delay copy".pin[0];
    link "Delay copy".pout[0] -> Later;
    link "Delay copy".pout[0] -> Earlier;
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/native-input.nmf" -o "${SCRATCH}/native-input.nms")

file(WRITE "${SCRATCH}/op-input.nmf" [=[
import Logics as Logics;
script Ready on none {
    in Start;
    out Done;
    local Left: float = 1.0;
    local Right: float = 2.0;
    local Sink: float = 0.0;
    local Key: str = "example";
    node Sum: Logics.Op;
    node Lookup: Logics.Op;
    node Op: Logics.Op;
    node "Wrong signature": Logics.Op;
    node "Unknown operation": Logics.Op;
    node Use: Logics.Identity;
    link Start -> Sum.in[0];
    link Sum.out[0] -> Lookup.in[0];
    link Lookup.out[0] -> Use.in[0];
    link Lookup.pout[0] -> Use.pin[0];
    link Use.out[0] -> Done;
    link Left -> Sum.pin[0];
    link Right -> Sum.pin[1];
    link Sum.pout[0] -> Sink;
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/op-input.nmf" -o "${SCRATCH}/op-input.nms")

set(cell_seed [=[
import types as T;
script Ready on none {
    in Start;
    out Done;
    local Table: T.Array = none;
    local Row: int = 1;
    local Column: int = 2;
]=])
foreach(name IN ITEMS Read Write "Wrong target" "Wrong index" "Wrong value")
    string(APPEND cell_seed "    graph \"${name}\" {\n" [=[
        in In;
        out Found;
        out "Not Found";
        pin "Row Index": int;
        pin "Column Index": int;
]=])
    if(name MATCHES "^(Write|Wrong target)$")
        string(APPEND cell_seed "        pin Value: int;\n")
    else()
        string(APPEND cell_seed "        pout \"Cell Value\": int = 0;\n")
    endif()
    string(APPEND cell_seed "    }\n")
endforeach()
string(APPEND cell_seed [=[
    link Start -> Read.in[0];
    link Read.out[0] -> Write.in[0];
    link Write.out[0] -> Done;
    link Row -> Read.pin[0];
    link Column -> Read.pin[1];
    link Read.pout[0] -> Write.pin[2];
}
]=])
file(WRITE "${SCRATCH}/cells-input.nmf" "${cell_seed}")
run_cli(0 "" compile --new "${SCRATCH}/cells-input.nmf" -o "${SCRATCH}/cells-input.nms")

set(message_seed [=[
import types as T;
script Ready on none {
    in Start;
    out Done;
    local Notice: T.Message = "OnClick";
    local Recipient: T."Behavioral Object" = none;
    local Sender: T."Behavioral Object" = none;
]=])
foreach(name IN ITEMS Notify Explicit "Wrong type" "Wrong flags")
    string(APPEND message_seed "    graph \"${name}\" {\n" [=[
        in In;
        out Out;
        pin Message: T.Message;
]=])
    if(name STREQUAL "Wrong type")
        string(APPEND message_seed "        pin Dest: int;\n")
    else()
        string(APPEND message_seed "        pin Dest: T.\"Behavioral Object\";\n")
    endif()
    string(APPEND message_seed "    }\n")
endforeach()
string(APPEND message_seed [=[
    link Start -> Notify.in[0];
    link Notify.out[0] -> Explicit.in[0];
    link Explicit.out[0] -> Done;
    link Notice -> Notify.pin[0];
    link Recipient -> Notify.pin[1];
}
]=])
file(WRITE "${SCRATCH}/message-input.nmf" "${message_seed}")
run_cli(0 "" compile --new "${SCRATCH}/message-input.nmf" -o "${SCRATCH}/message-input.nms")

# Constant pin values, saved under their pins' names as the editor does.
file(WRITE "${SCRATCH}/pins-input.nmf" [=[
import Logics as L;
script Ready on none {
    in Start;
    out Done;
    node Switch: L."Binary Switch" with { pin Condition = false; }
    node Again: L.Counter with { pin Count = 3; pin "Start Index" = 5; pin Step = 2; }
    node Mixed: L.Counter with { pin Count = 4; pin "Start Index" = 2; pin Step = 1; }
    node Wait: L.Delayer with { pin "Time to Wait" = 250ms; }
    node Half: L.Identity with { pin "pIn 0" = 0.1; }
    link Start -> Switch.in[0];
    link Switch.out[0] -> Again.in[0];
    link Again.out[0] -> Mixed.in[0];
    link Mixed.out[0] -> Wait.in[0];
    link Wait.out[0] -> Half.in[0];
    link Half.out[0] -> Done;
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/pins-input.nmf" -o "${SCRATCH}/pins-input.nms")

# The fixture makes Pause and Total read the script's Wait and Outer, and
# renames Outer to Total, a name the node itself has. It makes Peek read the
# sibling graph's Mark, and Borrow and Echo the other script's Shared, which
# the node Elsewhere hides from Echo. Parameter operations read Wait and the
# nested Delay and write Label and the nested Shown.
file(WRITE "${SCRATCH}/outer-input.nmf" [=[
import Logics as L;
import Narratives as R;
import operations as O;
import types as T;
script Ready on none {
    in Start;
    out Done;
    local Wait: time = 250ms;
    local Back: str = bytes"5a7572fc636b00";
    local Deps: T."Delete Dependencies";
    local Outer: float = 3.5;
    local Label: str = "";
    operation describe: O.Convert(time) -> str;
    link Wait -> describe.pin[0];
    link describe.pout[0] -> Label;
    graph Inner {
        in Go;
        out Went;
        local Pending: time = 0ms;
        local Seed: float = 0.0;
        local Delay: time = 5ms;
        local Shown: str = "";
        node Pause: L.Delayer;
        node Total: L.Identity;
        node Hold: L.Delayer;
        node Peek: L.Delayer;
        node Echo: L.Delayer;
        node Elsewhere: L.Identity;
        operation show: O.Convert(time) -> str;
        link Go -> Pause.in[0];
        link Pause.out[0] -> Total.in[0];
        link Total.out[0] -> Went;
        link Pending -> Pause.pin[0];
        link Seed -> Total.pin[0];
        link Delay -> Hold.pin[0];
        link Delay -> show.pin[0];
        link show.pout[0] -> Shown;
        link Pending -> Peek.pin[0];
        link Pending -> Echo.pin[0];
    }
    graph Other {
        local Mark: time = 7ms;
        node Keep: L.Delayer;
        link Mark -> Keep.pin[0];
    }
    node Borrow: L.Delayer;
    node Drop: R."Object Delete";
    node Say: L."Array Save";
    link Wait -> Borrow.pin[0];
    link Deps -> Drop.pin[1];
    link Back -> Say.pin[0];
    link Start -> Inner.in[0];
    link Inner.out[0] -> Done;
}
script Elsewhere on none {
    local Shared: time = 9ms;
    node Lend: L.Delayer;
    link Shared -> Lend.pin[0];
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/outer-input.nmf" -o "${SCRATCH}/outer-input.nms")

set(wait_seed [=[
import types as T;
script Ready on none {
    in Start;
    in Cancel;
    out Done;
    local Notice: T.Message = "OnClick";
    local Listener: T."Behavioral Object" = none;
]=])
foreach(name IN ITEMS Listen Explicit "Wrong order" "Wrong type")
    string(APPEND wait_seed "    graph \"${name}\" {\n")
    if(name STREQUAL "Wrong order")
        string(APPEND wait_seed "        in Stop;\n        in In;\n")
    else()
        string(APPEND wait_seed "        in In;\n        in Stop;\n")
    endif()
    string(APPEND wait_seed "        out Out;\n")
    if(name STREQUAL "Wrong type")
        string(APPEND wait_seed "        pin Message: int;\n")
    else()
        string(APPEND wait_seed "        pin Message: T.Message;\n")
    endif()
    string(APPEND wait_seed "    }\n")
endforeach()
string(APPEND wait_seed [=[
    link Start -> Listen.in[0];
    link Cancel -> Listen.in[1];
    link Listen.out[0] -> Explicit.in[0];
    link Explicit.out[0] -> Done;
    link Notice -> Listen.pin[0];
    link Notice -> Explicit.pin[0];
}
]=])
file(WRITE "${SCRATCH}/wait-input.nmf" "${wait_seed}")
run_cli(0 "" compile --new "${SCRATCH}/wait-input.nmf" -o "${SCRATCH}/wait-input.nms")

set(activation_seed [=[
import types as T;
script Ready on none {
    in Start;
    out Done;
    local Reset: bool = true;
    local Runnable: T.Script = none;
]=])
foreach(name IN ITEMS Missing Stored "Wrong local" "Wrong order")
    string(APPEND activation_seed "    graph \"${name}\" {\n        in In;\n        out Out;\n")
    if(name STREQUAL "Wrong order")
        string(APPEND activation_seed "        pin Script: T.Script;\n        pin \"Reset ?\": bool;\n")
    else()
        string(APPEND activation_seed "        pin \"Reset ?\": bool;\n        pin Script: T.Script;\n")
    endif()
    if(name STREQUAL Stored)
        string(APPEND activation_seed "        local \"Awake Object\": bool = false;\n")
    elseif(name STREQUAL "Wrong local")
        string(APPEND activation_seed "        local \"Awake Object\": int = 1;\n")
    endif()
    string(APPEND activation_seed "    }\n")
endforeach()
string(APPEND activation_seed [=[
    link Start -> Missing.in[0];
    link Missing.out[0] -> Stored.in[0];
    link Stored.out[0] -> Done;
    link Reset -> Missing.pin[0];
    link Reset -> Stored.pin[0];
    link Runnable -> Missing.pin[1];
    link Runnable -> Stored.pin[1];
}
]=])
file(WRITE "${SCRATCH}/activation-input.nmf" "${activation_seed}")
run_cli(0 "" compile --new "${SCRATCH}/activation-input.nmf" -o "${SCRATCH}/activation-input.nms")

set(execution_seed [=[
import types as T;
script Ready on none {
    in Start;
    out Done;
    local Reset: bool = false;
    local Runnable: T.Script = none;
    local Receiver: T."Behavioral Object" = none;
]=])
foreach(name IN ITEMS Run "Wrong script" "Wrong awake" "Unexpected target")
    string(APPEND execution_seed "    graph \"${name}\" {\n        in In;\n        out Out;\n")
    string(APPEND execution_seed "        pin \"Reset ?\": bool;\n")
    if(name STREQUAL "Wrong script")
        string(APPEND execution_seed "        pin Script: int;\n")
    else()
        string(APPEND execution_seed "        pin Script: T.Script;\n")
    endif()
    if(name STREQUAL "Wrong awake")
        string(APPEND execution_seed "        local \"Awake Object\": int = 1;\n")
    else()
        string(APPEND execution_seed "        local \"Awake Object\": bool = false;\n")
    endif()
    string(APPEND execution_seed "    }\n")
endforeach()
string(APPEND execution_seed [=[
    link Start -> Run.in[0];
    link Run.out[0] -> Done;
    link Reset -> Run.pin[0];
    link Runnable -> Run.pin[1];
}
]=])
file(WRITE "${SCRATCH}/execute-input.nmf" "${execution_seed}")
run_cli(0 "" compile --new "${SCRATCH}/execute-input.nmf" -o "${SCRATCH}/execute-input.nms")

set(iterator_seed [=[
import types as T;
script Ready on none {
    in Start;
    in Again;
    out Done;
    local Table: T.Array = none;
    local RuntimeTable: T.Array = none;
    local FirstRow: int = 0;
    local LastRow: int = -1;
    local Reverse: bool = false;
    local RowNumber: int = 0;
    local TextValue: str = "";
    local EnabledValue: bool = false;
]=])
foreach(name IN ITEMS Fixed Dynamic "Wrong column" "Wrong width" "Wrong target")
    string(APPEND iterator_seed "    graph \"${name}\" {\n" [=[
        in In;
        in "Loop In";
        out Out;
        out "Loop Out";
        pin "Starting Row": int;
        pin "Ending Row": int;
        pin Backward: bool;
        pout "Row Index": int;
]=])
    if(name STREQUAL Dynamic)
        string(APPEND iterator_seed "        pout Transform: T.Matrix;\n        pout Object: T.\"3D Entity\";\n")
    else()
        string(APPEND iterator_seed "        pout Text: str;\n")
        if(name STREQUAL "Wrong column")
            string(APPEND iterator_seed "        pout Enabled: int;\n")
        elseif(NOT name STREQUAL "Wrong width")
            string(APPEND iterator_seed "        pout Enabled: bool;\n")
        endif()
    endif()
    string(APPEND iterator_seed "    }\n")
endforeach()
string(APPEND iterator_seed [=[
    link Start -> Fixed.in[0];
    link Again -> Fixed.in[1];
    link Fixed.out[0] -> Done;
    link Fixed.out[1] -> Dynamic.in[0];
    link FirstRow -> Fixed.pin[0];
    link LastRow -> Fixed.pin[1];
    link Reverse -> Fixed.pin[2];
    link Fixed.pout[0] -> RowNumber;
    link Fixed.pout[1] -> TextValue;
    link Fixed.pout[2] -> EnabledValue;
}
]=])
file(WRITE "${SCRATCH}/iterator-input.nmf" "${iterator_seed}")
run_cli(0 "" compile --new "${SCRATCH}/iterator-input.nmf" -o "${SCRATCH}/iterator-input.nms")

file(WRITE "${SCRATCH}/identity-input.nmf" [=[
script Ready on none {
    in Start;
    out Done;
    local Count: int = 3;
    local Toggle: bool = true;
    local Value: int = 0;
    local State: bool = false;
    graph Single {
        in In;
        out Out;
        pin "pIn 0": int;
        pout "pOut 0": int;
    }
    graph Pair {
        in In;
        out Out;
        pin "pIn 0": int;
        pin "Pin 1": bool;
        pout "pOut 0": int;
        pout "pOut 1": bool;
    }
    graph "Wrong count" {
        in In;
        out Out;
        pin "pIn 0": int;
        pin "Pin 1": bool;
        pout "pOut 0": int;
    }
    graph "Wrong type" {
        in In;
        out Out;
        pin "pIn 0": int;
        pout "pOut 0": bool;
    }
    link Start -> Single.in[0];
    link Single.out[0] -> Pair.in[0];
    link Pair.out[0] -> Done;
    link Count -> Single.pin[0];
    link Single.pout[0] -> Pair.pin[0];
    link Toggle -> Pair.pin[1];
    link Pair.pout[0] -> Value;
    link Pair.pout[1] -> State;
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/identity-input.nmf" -o "${SCRATCH}/identity-input.nms")

set(comparison_seed [=[
import types as T;
script Ready on none {
    in Start;
    out Done;
    out Missed;
    local Mode: T."Comparison Operator" = 3;
    local Left: int = 5;
    local Right: int = 7;
    local ClassA: T."Registered Class" = 19;
    local ClassB: T."Registered Class" = 33;
]=])
foreach(name IN ITEMS Compare Classify "Wrong operands" "Wrong operator" "Wrong ports")
    string(APPEND comparison_seed "    graph \"${name}\" {\n        in In;\n")
    if(name STREQUAL "Wrong ports")
        string(APPEND comparison_seed "        out False;\n        out True;\n")
    else()
        string(APPEND comparison_seed "        out True;\n        out False;\n")
    endif()
    if(name STREQUAL "Wrong operator")
        string(APPEND comparison_seed "        pin Test: int;\n")
    else()
        string(APPEND comparison_seed "        pin Test: T.\"Comparison Operator\";\n")
    endif()
    if(name STREQUAL Classify)
        string(APPEND comparison_seed "        pin A: T.\"Registered Class\";\n        pin B: T.\"Registered Class\";\n")
    elseif(name STREQUAL "Wrong operands")
        string(APPEND comparison_seed "        pin A: int;\n        pin B: bool;\n")
    else()
        string(APPEND comparison_seed "        pin A: int;\n        pin iB: int;\n")
    endif()
    string(APPEND comparison_seed "    }\n")
endforeach()
string(APPEND comparison_seed [=[
    link Start -> Compare.in[0];
    link Compare.out[0] -> Classify.in[0];
    link Compare.out[1] -> Missed;
    link Classify.out[0] -> Done;
    link Classify.out[1] -> Missed;
    link Mode -> Compare.pin[0];
    link Left -> Compare.pin[1];
    link Right -> Compare.pin[2];
    link Mode -> Classify.pin[0];
    link ClassA -> Classify.pin[1];
    link ClassB -> Classify.pin[2];
}
]=])
file(WRITE "${SCRATCH}/test-block-input.nmf" "${comparison_seed}")
run_cli(0 "" compile --new "${SCRATCH}/test-block-input.nmf" -o "${SCRATCH}/test-block-input.nms")

set(sequencer_seed [=[
script Ready on none {
    in Restart;
    in Start;
    out ResetDone;
    out FirstDone;
    out ThirdDone;
    local CurrentValue: int = 0;
]=])
foreach(name IN ITEMS Sequence "Wrong current" "Wrong direction")
    string(APPEND sequencer_seed "    graph \"${name}\" {\n" [=[
        in Reset;
        in In;
        out "Exit Reset";
        out "Out 1";
        out "Out 3";
]=])
    if(name STREQUAL "Wrong current")
        string(APPEND sequencer_seed "        pout Current: bool;\n")
    else()
        string(APPEND sequencer_seed "        pout Current: int;\n")
    endif()
    string(APPEND sequencer_seed "    }\n")
endforeach()
string(APPEND sequencer_seed [=[
    link Restart -> Sequence.in[0];
    link Start -> Sequence.in[1];
    link Sequence.out[0] -> ResetDone;
    link Sequence.out[1] -> FirstDone;
    link Sequence.out[2] -> ThirdDone;
    link Sequence.pout[0] -> CurrentValue;
}
]=])
file(WRITE "${SCRATCH}/sequencer-input.nmf" "${sequencer_seed}")
run_cli(0 "" compile --new "${SCRATCH}/sequencer-input.nmf" -o "${SCRATCH}/sequencer-input.nms")

set(selector_seed [=[
import types as T;
script Ready on none {
    in ChooseText;
    in ChooseArray;
    out TextReady;
    out ArrayReady;
    local TextA: str = "first";
    local TextB: str = "second";
    local TextSink: str = "";
    local ArrayA: T.Array = none;
    local ArrayB: T.Array = none;
    local ArrayC: T.Array = none;
    local ArraySink: T.Array = none;
]=])
foreach(name IN ITEMS Pair Expanded "Wrong width" "Wrong type" "Wrong direction")
    string(APPEND selector_seed "    graph \"${name}\" {\n        in \"In 0\";\n        in \"In 1\";\n")
    set(type T.Array)
    if(name STREQUAL Pair)
        set(type str)
    else()
        string(APPEND selector_seed "        in \"In 2\";\n")
    endif()
    string(APPEND selector_seed "        out Out;\n        pin \"pIn 0\": ${type};\n        pin \"pIn 1\": ${type};\n")
    if(name STREQUAL "Wrong type")
        string(APPEND selector_seed "        pin \"pIn 2\": int;\n")
    elseif(NOT name MATCHES "^(Pair|Wrong width)$")
        string(APPEND selector_seed "        pin \"pIn 2\": ${type};\n")
    endif()
    string(APPEND selector_seed "        pout Selected: ${type};\n    }\n")
endforeach()
string(APPEND selector_seed [=[
    link ChooseText -> Pair.in[1];
    link ChooseArray -> Expanded.in[2];
    link Pair.out[0] -> TextReady;
    link Expanded.out[0] -> ArrayReady;
    link TextA -> Pair.pin[0];
    link TextB -> Pair.pin[1];
    link ArrayA -> Expanded.pin[0];
    link ArrayB -> Expanded.pin[1];
    link ArrayC -> Expanded.pin[2];
    link Pair.pout[0] -> TextSink;
    link Expanded.pout[0] -> ArraySink;
}
]=])
file(WRITE "${SCRATCH}/selector-input.nmf" "${selector_seed}")
run_cli(0 "" compile --new "${SCRATCH}/selector-input.nmf" -o "${SCRATCH}/selector-input.nms")

file(WRITE "${SCRATCH}/text-display-input.nmf" [=[
import Interface as UI;
import types as T;
script Ready on none {
    in Show;
    in Hide;
    out Shown;
    out Hidden;
    local Position: T."Vector 2D" = T."Vector 2D"(2, 4);
    local Tint: T.Color = T.Color(1, 1, 1, 1);
    local Align: T."Sprite Text Alignment" = 2;
    local PointSize: int = 12;
    local Caption: str = "Saved text";
    node Display: UI."Text Display";
    node "Wrong size": UI."Text Display";
    node "Wrong text": UI."Text Display";
    link Show -> Display.in[0];
    link Hide -> Display.in[1];
    link Display.out[0] -> Shown;
    link Display.out[1] -> Hidden;
    link Position -> Display.pin[0];
    link Tint -> Display.pin[1];
    link Align -> Display.pin[2];
    link PointSize -> Display.pin[3];
    link Caption -> Display.pin[4];
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/text-display-input.nmf" -o "${SCRATCH}/text-display-input.nms")

function(make_row_condition_seed mode plain typed key_type key_value result)
    set(seed [=[
import types as T;
script Ready on none {
    in Start;
    out Removed;
    out NoMatch;
    local Table: T.Array = none;
    local IndexColumn: int = 0;
    local FlagColumn: int = 1;
    local CompareOp: T."Comparison Operator" = 1;
    local IndexKey: int = 3;
]=])
    string(APPEND seed "    local FlagKey: ${key_type} = ${key_value};\n    local Count: int = 0;\n")
    set(first_slot "")
    set(first_link "")
    set(op_index 1)
    set(key_index 2)
    if(mode STREQUAL row-search)
        string(APPEND seed "    local FirstRow: int = 2;\n")
        set(first_slot "        pin \"First Search Row\": int;\n")
        set(op_index 2)
        set(key_index 3)
    endif()
    foreach(name IN ITEMS "${plain}" "${typed}" "Wrong key" "Wrong array" "Wrong port")
        set(type int)
        set(column IndexColumn)
        set(key IndexKey)
        if(name STREQUAL typed)
            set(type "${key_type}")
            set(column FlagColumn)
            set(key FlagKey)
        endif()
        if(mode STREQUAL row-search)
            set(first_link "    link FirstRow -> \"${name}\".pin[1];\n")
        endif()
        string(APPEND seed
            "    graph \"${name}\" {\n"
            "        in In;\n"
            "        out Found;\n"
            "        out \"Not Found\";\n"
            "        pin Column: int;\n"
            "${first_slot}"
            "        pin Operation: T.\"Comparison Operator\";\n"
            "        pin \"Reference Value\": ${type};\n"
            "        pout \"${result}\": int;\n"
            "    }\n"
            "    link ${column} -> \"${name}\".pin[0];\n"
            "${first_link}"
            "    link CompareOp -> \"${name}\".pin[${op_index}];\n"
            "    link ${key} -> \"${name}\".pin[${key_index}];\n")
    endforeach()
    string(APPEND seed
        "    link Start -> ${plain}.in[0];\n"
        "    link ${plain}.out[0] -> Removed;\n"
        "    link ${plain}.out[1] -> \"${typed}\".in[0];\n"
        "    link \"${typed}\".out[1] -> NoMatch;\n"
        "    link ${plain}.pout[0] -> Count;\n}\n")
    file(WRITE "${SCRATCH}/${mode}-input.nmf" "${seed}")
    run_cli(0 "" compile --new "${SCRATCH}/${mode}-input.nmf" -o "${SCRATCH}/${mode}-input.nms")
endfunction()

make_row_condition_seed(remove-row Remove "Remove by flag" bool true "Number Removed")
make_row_condition_seed(row-search Search "Search by key" "T.\"Keyboard Key\"" "bytes\"1e000000\"" "First Row Found")

# The export names each saved parameter its links reach by file ID in a ref.
# Write the names back as file_id(N) so the checks below can compare IDs.
function(with_file_ids out source)
    set(text "${source}")
    string(REGEX MATCHALL "\n *ref [^\n;]*: parameter(<[^\n;>]*>)? = parameter\\(file_id: [0-9]+\\)" refs "${source}")
    foreach(ref IN LISTS refs)
        string(REGEX MATCH "ref (.*): parameter(<[^>]*>)? = parameter\\(file_id: ([0-9]+)\\)" ignored "${ref}")
        set(name "${CMAKE_MATCH_1}")
        set(id "${CMAKE_MATCH_3}")
        string(REPLACE "${ref};" "" text "${text}")
        string(REPLACE "link ${name} -> " "link file_id(${id}) -> " text "${text}")
        string(REPLACE " -> ${name};" " -> file_id(${id});" text "${text}")
    endforeach()
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

function(expect_count pattern count)
    string(REGEX MATCHALL "${pattern}" matches "${topology_view}")
    list(LENGTH matches found)
    if(NOT found EQUAL count)
        message(FATAL_ERROR "${mode}: expected ${count} occurrences of ${pattern}, found ${found}")
    endif()
endfunction()

foreach(mode IN ITEMS compact mixed opaque cross orphan active active-opaque topology native op cells message wait
                      activation execute iterator identity identity-alias test-block sequencer selector text-display
                      remove-row row-search pins outer)
    set(base "${SCRATCH}/${mode}.nms")
    set(exported "${SCRATCH}/${mode}.nmf")
    set(rebuilt "${SCRATCH}/${mode}.again.nms")
    set(seed "${SCRATCH}/first.nms")
    set(imports --no-import)
    set(export_format --inline-raw)
    if(mode MATCHES "^(wait|test-block|execute|iterator|sequencer|selector|text-display|remove-row|row-search|pins|outer)$")
        unset(export_format)
    endif()
    if(mode MATCHES "^(topology|native|op|cells|message|wait|activation|execute|iterator|identity|test-block|sequencer|selector|text-display|remove-row|row-search|pins|outer)$")
        set(seed "${SCRATCH}/${mode}-input.nms")
        if(mode MATCHES "^(native|op|cells|message|wait|iterator|identity|test-block|sequencer|selector|remove-row|row-search|pins|outer)$")
            set(imports --import Logics)
        elseif(mode MATCHES "^(activation|execute)$")
            set(imports --import Narratives)
        elseif(mode STREQUAL text-display)
            set(imports --import Interface)
        endif()
    endif()
    if(mode STREQUAL identity-alias)
        set(seed "${SCRATCH}/identity-input.nms")
        set(imports --import Logics)
    elseif(mode STREQUAL outer)
        set(imports --import Logics --import Narratives --import operations)
    endif()
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${seed}" "${mode}" "${base}"
        RESULT_VARIABLE result ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not make the ${mode} fixture: ${result}\n${error}")
    endif()
    run_cli(0 "" decompile ${export_format} "${base}" ${imports} -o "${exported}")
    file(READ "${exported}" actual)
    set(main_source "${actual}")
    file(SHA256 "${base}" sha)
    if(NOT export_format)
        string(REGEX MATCH "^// nmf raw sidecar sha256: ([a-f0-9]+)\n" header "${actual}")
        set(digest "${CMAKE_MATCH_1}")
        without_editor_rectangles(readable_topology "${actual}")
        # A raw record the readable text names keeps its declaration there,
        # `raw parameter o_N;`; its body is always in the companion.
        if(NOT header OR readable_topology MATCHES "raw self|raw (behavior|parameter|io|operation) [^;\n]*=|// nmf raw bytes:|@\\[")
            message(FATAL_ERROR "Expected the ${mode} export to detach raw records and anchors")
        endif()
        string(REGEX REPLACE "\\.nmf$" ".raw.nmf" companion "${exported}")
        file(READ "${companion}" raw)
        set(exact "${SCRATCH}/${mode}.exact.nmf")
        run_cli(0 "" decompile --inline-raw "${base}" ${imports} -o "${exact}")
        file(READ "${exact}" actual)
    endif()
    without_editor_rectangles(topology_view "${actual}")
    with_file_ids(topology_view "${topology_view}")
    if(mode MATCHES "^(remove-row|row-search)$")
        if(mode STREQUAL row-search)
            set(plain Search)
            set(typed "\"Search by key\"")
            set(block "Row Search")
            expect_count("link FirstRow -> Search.pin\\[1\\]" 1)
            expect_count("link FirstRow -> \"Search by key\".pin\\[1\\]" 1)
            expect_count("link IndexKey -> Search.pin\\[3\\]" 1)
            # A Keyboard Key Local reads as the key's name.
            expect_count("local FlagKey: \"Keyboard Key\" = key\\(\"A\"\\)" 1)
            expect_count("link FlagKey -> \"Search by key\".pin\\[3\\]" 1)
            set(compare_pin 2)
        else()
            set(plain Remove)
            set(typed "\"Remove by flag\"")
            set(block "Remove Row If")
            expect_count("link IndexKey -> Remove.pin\\[2\\]" 1)
            expect_count("link FlagKey -> \"Remove by flag\".pin\\[2\\]" 1)
            set(compare_pin 1)
        endif()
        expect_count("@\\[file_id: [0-9]+\\] node (${plain}|${typed}): Logics.\"${block}\"" 2)
        expect_count("link Start -> ${plain}.in\\[0\\]" 1)
        expect_count("link ${plain}.out\\[0\\] -> Removed" 1)
        expect_count("link ${plain}.out\\[1\\] -> ${typed}.in\\[0\\]" 1)
        expect_count("link ${typed}.out\\[1\\] -> NoMatch" 1)
        expect_count("link IndexColumn -> ${plain}.pin\\[0\\]" 1)
        expect_count("link FlagColumn -> ${typed}.pin\\[0\\]" 1)
        # The script's comparison reads as its member's name.
        expect_count("local CompareOp: \"Comparison Operator\" = \"Equal\"" 1)
        foreach(name IN ITEMS "${plain}" "${typed}")
            expect_count("link CompareOp -> ${name}.pin\\[${compare_pin}\\]" 1)
            expect_count("link Table -> ${name}.target\\[0\\]" 1)
        endforeach()
        expect_count("link ${plain}.pout\\[0\\] -> Count" 1)
        foreach(name IN ITEMS "Wrong key" "Wrong array" "Wrong port")
            if(NOT raw MATCHES "raw behavior \"${name}\"")
                message(FATAL_ERROR "Expected ${name} to retain its raw ${block} interface")
            endif()
        endforeach()
    elseif(mode STREQUAL text-display)
        expect_count("@\\[file_id: [0-9]+\\] node Display: Interface.\"Text Display\"" 1)
        expect_count("link Show -> Display.in\\[0\\]" 1)
        expect_count("link Hide -> Display.in\\[1\\]" 1)
        expect_count("link Display.out\\[0\\] -> Shown" 1)
        expect_count("link Display.out\\[1\\] -> Hidden" 1)
        # Numbers read by their type's constructor, an enum by its member.
        expect_count("local Position: \"Vector 2D\" = \"Vector 2D\"\\(2.0, 4.0\\)" 1)
        expect_count("local Tint: Color = Color\\(1.0, 1.0, 1.0, 1.0\\)" 1)
        expect_count("local Align: \"Sprite Text Alignment\" = \"Left\"" 1)
        expect_count("link (Position|Tint|Align) -> Display.pin\\[[012]\\]" 3)
        expect_count("@\\[file_id: [0-9]+\\] local PointSize: int = 12" 1)
        expect_count("@\\[file_id: [0-9]+\\] local Caption: str = \"Saved text\"" 1)
        expect_count("link PointSize -> Display.pin\\[3\\]" 1)
        expect_count("link Caption -> Display.pin\\[4\\]" 1)
        expect_count("Display.target\\[" 0)
        if(NOT raw MATCHES "raw behavior \"Wrong text\"")
            message(FATAL_ERROR "Expected Wrong text to retain its raw Text Display interface")
        endif()
        # Its only setting is saved as an ordinary Local, as older Virtools
        # saves every setting, so it reads as its block whatever the value.
        expect_count("node \"Wrong size\": Interface.\"Text Display\"" 1)
    elseif(mode STREQUAL pins)
        # A local that only gives one pin its value, under that pin's name,
        # is written in its node's with; one that does more stays a local.
        set(anchor "@\\[file_id: [0-9]+\\] ")
        foreach(pattern IN ITEMS
                "node Switch: Logics.\"Binary Switch\" with { ${anchor}pin Condition = false\\; }\n"
                "node Again: Logics.Counter with {\n +${anchor}pin Count = 3\\;\n +${anchor}pin \"Start Index\" = 5\\;\n +${anchor}pin Step = 2\\;\n +}\n")
            if(NOT topology_view MATCHES "${pattern}")
                message(FATAL_ERROR "pins: expected ${pattern}")
            endif()
        endforeach()
        expect_count("node Mixed: Logics.Counter" 1)
        expect_count("node Mixed: Logics.Counter with" 0)
        expect_count("raw_name: \"Start Index\"\\] local Start_Index_[0-9]+: int = 2" 1)
        expect_count("local Other: int = 4" 1)
        expect_count("link Other -> Mixed.pin\\[0\\]" 1)
        expect_count("link Start_Index_[0-9]+ -> Mixed.pin\\[[12]\\]" 2)
        # Floats and times read as the shortest decimal naming the saved float.
        expect_count("node Wait: Logics.Delayer with { ${anchor}pin \"Time to Wait\" = 250ms" 1)
        expect_count("node Half: Logics.Identity with { ${anchor}pin \"pIn 0\" = 0.1" 1)
        expect_count(" with {" 4)
        expect_count("local (Condition|Count|Step)" 0)
        # The main text names no file IDs; the with anchors go to the sidecar.
        if(NOT main_source MATCHES "node Switch: Logics.\"Binary Switch\" with { pin Condition = false; }\n")
            message(FATAL_ERROR "Expected the detached export to write the with value without its anchor")
        endif()
        # A with value is edited in place; a local of another type refuses it.
        string(REPLACE "pin Condition = false;" "pin Condition = true;" edited "${actual}")
        string(REPLACE "pin Step = 2;" "pin Step = -7;" edited "${edited}")
        string(REGEX REPLACE "(local Start_Index_[0-9]+: int = )2" "\\16" edited "${edited}")
        string(REPLACE "pin \"Time to Wait\" = 250ms;" "pin \"Time to Wait\" = 1.5s;" edited "${edited}")
        string(REPLACE "pin \"pIn 0\" = 0.1;" "pin \"pIn 0\" = -2.5;" edited "${edited}")
        file(WRITE "${SCRATCH}/pins.edited.nmf" "${edited}")
        run_cli(0 "" compile "${SCRATCH}/pins.edited.nmf" "${base}" -o "${SCRATCH}/pins.edited.nms")
        run_cli(0 "" decompile --inline-raw "${SCRATCH}/pins.edited.nms" ${imports} -o "${SCRATCH}/pins.back.nmf")
        file(READ "${SCRATCH}/pins.back.nmf" back)
        foreach(written IN ITEMS "pin Condition = true" "pin Step = -7" ": int = 6"
                "pin \"Time to Wait\" = 1500ms" "pin \"pIn 0\" = -2.5")
            string(FIND "${back}" "${written}" found)
            if(found EQUAL -1)
                message(FATAL_ERROR "The edited value ${written} did not reach the file")
            endif()
        endforeach()
        string(REPLACE "pin Condition = false;" "pin Condition = 2;" refused "${actual}")
        file(WRITE "${SCRATCH}/pins.refused.nmf" "${refused}")
        run_cli(2 "E_FLOW_VALUE: Local [0-9]+ takes true or false" check "${SCRATCH}/pins.refused.nmf" "${base}")
        string(REPLACE "pin \"pIn 0\" = 0.1;" "pin \"pIn 0\" = 1e39;" refused "${actual}")
        file(WRITE "${SCRATCH}/pins.refused.nmf" "${refused}")
        run_cli(2 "E_FLOW_VALUE: Local [0-9]+ takes a finite number a float can hold"
            check "${SCRATCH}/pins.refused.nmf" "${base}")
        # Other digits for the same float leave the file as it was.
        string(REPLACE "pin \"pIn 0\" = 0.1;" "pin \"pIn 0\" = 0.100000001;" same "${actual}")
        file(WRITE "${SCRATCH}/pins.same.nmf" "${same}")
        run_cli(0 "" compile "${SCRATCH}/pins.same.nmf" "${base}" -o "${SCRATCH}/pins.same.nms")
        file(SHA256 "${SCRATCH}/pins.same.nms" same_sha)
        if(NOT same_sha STREQUAL sha)
            message(FATAL_ERROR "Other digits for the same float changed the file")
        endif()
        # The same value written as a local and a link, where the export
        # writes locals and data links, still asserts the base.
        string(REGEX MATCH "with { @\\[file_id: ([0-9]+)\\] pin Condition = false; }" folded "${actual}")
        set(condition "${CMAKE_MATCH_1}")
        string(REPLACE "${folded}" "" unfolded "${actual}")
        string(REGEX REPLACE "\n( +)(@\\[file_id: [0-9]+\\] local Other: int = 4;)"
            "\n\\1@[file_id: ${condition}] local Condition: bool = false;\n\\1\\2" unfolded "${unfolded}")
        string(REGEX REPLACE "\n( +)link Other -> Mixed.pin\\[0\\];"
            "\n\\1link Condition -> Switch.pin[0];\n\\1link Other -> Mixed.pin[0];" unfolded "${unfolded}")
        string(REPLACE "node Switch: Logics.\"Binary Switch\" \n" "node Switch: Logics.\"Binary Switch\";\n"
            unfolded "${unfolded}")
        file(WRITE "${SCRATCH}/pins.unfolded.nmf" "${unfolded}")
        run_cli(0 "" check "${SCRATCH}/pins.unfolded.nmf" "${base}")
    elseif(mode STREQUAL outer)
        # A Local the nested graph reads is declared in the script, which
        # holds that graph, and read there by name.
        expect_count("\n    @\\[file_id: [0-9]+\\] local Wait: time = 250ms" 1)
        expect_count("\n    @\\[file_id: [0-9]+\\] local Total: float = 3.5" 1)
        expect_count("\n        link Wait -> Pause.pin\\[0\\]" 1)
        # Operations, named after what they compute, stay in the script body
        # and read and write its Locals by name, the nested Delay a graph link reads by file ID, and the nested
        # Shown that only an operation writes by its raw record.
        expect_count("\n    @\\[file_id: [0-9]+\\] local Label: str = \"\"" 1)
        expect_count("\n    link Wait -> [a-z][A-Za-z0-9_]*.pin\\[0\\]" 1)
        expect_count("\n    link [a-z][A-Za-z0-9_]*.pout\\[0\\] -> Label" 1)
        expect_count("\n        @\\[file_id: [0-9]+\\] local Delay: time = 5ms" 1)
        expect_count("\n        link Delay -> Hold.pin\\[0\\]" 1)
        expect_count("\n    link [a-z][A-Za-z0-9_]*.pout\\[0\\] -> o_[0-9]+" 1)
        expect_count("local Shown" 0)
        # A Local a link cannot name by itself is named by the shortest path
        # that reaches it: through the script whose Total the node Total
        # hides, the sibling graph, the other script, or the nested graph
        # from the operations in the script body.
        expect_count("\n        link Ready.Total -> Total.pin\\[0\\]" 1)
        expect_count("\n        link Other.Mark -> Peek.pin\\[0\\]" 1)
        expect_count("\n    link Elsewhere.Shared -> Borrow.pin\\[0\\]" 1)
        expect_count("\n    link Inner.Delay -> [a-z][A-Za-z0-9_]*.pin\\[0\\]" 1)
        # A port of a node in another graph reads by a path to the node.
        expect_count("\n    link Ready.Borrow.pout\\[0\\] -> Lend.pin\\[0\\]" 1)
        expect_count("\n    @\\[file_id: [0-9]+\\] local Shared: time = 9ms" 1)
        # A string saved in another encoding is written as its bytes, and a
        # value kept as a chunk as subchunk(bytes"..."); a source may change
        # both.
        expect_count("\n    @\\[file_id: [0-9]+\\] local Back: str = bytes\"5a7572fc636b00\"" 1)
        expect_count("\n    @\\[file_id: [0-9]+\\] local Deps: \"Delete Dependencies\" = subchunk\\(bytes\"00000700020000006687241200000000\"\\)" 1)
        string(REPLACE "local Back: str = bytes\"5a7572fc636b00\"" "local Back: str = bytes\"5a7572fc636b0000\"" twice "${actual}")
        file(WRITE "${SCRATCH}/outer.bytes.nmf" "${twice}")
        run_cli(2 "E_FLOW_VALUE: Local [0-9]+ takes a string, or bytes ending at their only zero byte"
            check "${SCRATCH}/outer.bytes.nmf" "${base}")
        string(REPLACE "local Back: str = bytes\"5a7572fc636b00\"" "local Back: str = \"Longer back text\"" changed "${actual}")
        string(REPLACE "subchunk(bytes\"00000700020000006687241200000000\")" "subchunk(bytes\"00000700020000006787241200000000\")"
            changed "${changed}")
        file(WRITE "${SCRATCH}/outer.bytes.nmf" "${changed}")
        run_cli(0 "" compile "${SCRATCH}/outer.bytes.nmf" "${base}" -o "${SCRATCH}/outer.bytes.nms")
        run_cli(0 "" decompile --inline-raw "${SCRATCH}/outer.bytes.nms" ${imports} -o "${SCRATCH}/outer.bytes.back.nmf")
        file(READ "${SCRATCH}/outer.bytes.back.nmf" bytes_back)
        if(NOT bytes_back MATCHES "local Back: str = \"Longer back text\";" OR
           NOT bytes_back MATCHES "subchunk\\(bytes\"00000700020000006787241200000000\"\\)")
            message(FATAL_ERROR "The edited string and chunk did not reach the file")
        endif()
        # The node Elsewhere hides the script from Echo, so that read stays a
        # typed ref.
        expect_count("link Elsewhere.Shared -> Echo" 0)
        if(NOT actual MATCHES "\n    ref ([^:\n]+): parameter<time> = parameter\\(file_id: [0-9]+\\);\n")
            message(FATAL_ERROR "outer: expected Echo's read of Shared as a ref of type time")
        endif()
        set(kept "${CMAKE_MATCH_1}")
        string(REGEX REPLACE "^\"(.*)\"$" "\\1" kept_pattern "${kept}")
        # A ref's type is checked by GUID; leaving it out still checks.
        string(REPLACE "${kept}: parameter<time>" "${kept}: parameter<int>" retyped "${actual}")
        file(WRITE "${SCRATCH}/outer.retyped.nmf" "${retyped}")
        run_cli(2 "E_FLOW_PRECONDITION: ref .*${kept_pattern}.* gives parameter [0-9]+ the type int, but it is saved as time"
            check "${SCRATCH}/outer.retyped.nmf" "${base}")
        string(REPLACE "${kept}: parameter<time>" "${kept}: parameter" untyped "${actual}")
        file(WRITE "${SCRATCH}/outer.untyped.nmf" "${untyped}")
        run_cli(0 "" check "${SCRATCH}/outer.untyped.nmf" "${base}")
        # The other script's Local is edited where it is declared.
        string(REPLACE "local Shared: time = 9ms;" "local Shared: time = 2s;" shared_edit "${actual}")
        file(WRITE "${SCRATCH}/outer.shared.nmf" "${shared_edit}")
        run_cli(0 "" compile "${SCRATCH}/outer.shared.nmf" "${base}" -o "${SCRATCH}/outer.shared.nms")
        run_cli(0 "" decompile --inline-raw "${SCRATCH}/outer.shared.nms" ${imports} -o "${SCRATCH}/outer.shared.back.nmf")
        file(READ "${SCRATCH}/outer.shared.back.nmf" shared_back)
        if(NOT shared_back MATCHES "local Shared: time = 2000ms;" OR NOT shared_back MATCHES "link Elsewhere.Shared -> Borrow")
            message(FATAL_ERROR "The edited Local read from another script did not reach the file")
        endif()
        # The script's Local is edited where it is declared.
        string(REPLACE "local Wait: time = 250ms;" "local Wait: time = 1.5s;" edited "${actual}")
        file(WRITE "${SCRATCH}/outer.edited.nmf" "${edited}")
        run_cli(0 "" compile "${SCRATCH}/outer.edited.nmf" "${base}" -o "${SCRATCH}/outer.edited.nms")
        run_cli(0 "" decompile --inline-raw "${SCRATCH}/outer.edited.nms" ${imports} -o "${SCRATCH}/outer.back.nmf")
        file(READ "${SCRATCH}/outer.back.nmf" back)
        if(NOT back MATCHES "local Wait: time = 1500ms;")
            message(FATAL_ERROR "The edited outer Local did not reach the file")
        endif()
        # The form an older decompile wrote, a raw read where the export now
        # writes a name, is a mismatch that says to decompile again.
        string(REGEX MATCH "@\\[file_id: ([0-9]+)\\] local Wait" ignored "${actual}")
        string(REPLACE "link Wait -> Pause.pin[0];" "link file_id(${CMAKE_MATCH_1}) -> Pause.pin[0];" older "${actual}")
        file(WRITE "${SCRATCH}/outer.older.nmf" "${older}")
        # The message names the script, the graph and the record, and what
        # the source and the base write there.
        run_cli(2 "E_FLOW_PRECONDITION: mismatch at script Ready > graph Inner, record [0-9]+: the source has link file_id\\(${CMAKE_MATCH_1}\\) -> Pause.pin\\[0\\] where the base has link Wait -> Pause.pin\\[0\\] \\[source.*a source from an older decompile must be decompiled again"
            check "${SCRATCH}/outer.older.nmf" "${base}")
    elseif(mode STREQUAL selector)
        expect_count("@\\[file_id: [0-9]+\\] node (Pair|Expanded): Logics.\"Parameter Selector\"" 2)
        expect_count("link ChooseText -> Pair.in\\[1\\]" 1)
        expect_count("link ChooseArray -> Expanded.in\\[2\\]" 1)
        expect_count("link Pair.out\\[0\\] -> TextReady" 1)
        expect_count("link Expanded.out\\[0\\] -> ArrayReady" 1)
        expect_count("link TextA -> Pair.pin\\[0\\]" 1)
        expect_count("link TextB -> Pair.pin\\[1\\]" 1)
        expect_count("local Array[ABC]: Array = none" 3)
        expect_count("link Array[ABC] -> Expanded.pin\\[[012]\\]" 3)
        expect_count("link Pair.pout\\[0\\] -> TextSink" 1)
        expect_count("link Expanded.pout\\[0\\] -> ArraySink" 1)
        foreach(name IN ITEMS "Wrong width" "Wrong type" "Wrong direction")
            if(NOT raw MATCHES "raw behavior \"${name}\"")
                message(FATAL_ERROR "Expected ${name} to retain its raw Parameter Selector interface")
            endif()
        endforeach()
        # The view writes a selector as the choice for the input it is
        # entered on: In 1 sets what pIn 1 reads.
        execute_process(COMMAND "${CLI}" decompile "${base}" --view
            RESULT_VARIABLE result OUTPUT_VARIABLE view ERROR_VARIABLE error)
        foreach(expected
                "\n  on ChooseText:\n    TextSink = \"second\"\n    emit TextReady\n"
                "\n  on ChooseArray:\n    ArraySink = none\n    emit ArrayReady\n")
            if(NOT result EQUAL 0 OR NOT view MATCHES "${expected}")
                message(FATAL_ERROR "The selector view lacks ${expected}: ${result}\n${view}${error}")
            endif()
        endforeach()
    elseif(mode STREQUAL sequencer)
        expect_count("@\\[file_id: [0-9]+\\] node Sequence: Logics.Sequencer" 1)
        expect_count("link Restart -> Sequence.in\\[0\\]" 1)
        expect_count("link Start -> Sequence.in\\[1\\]" 1)
        expect_count("link Sequence.out\\[0\\] -> ResetDone" 1)
        expect_count("link Sequence.out\\[1\\] -> FirstDone" 1)
        expect_count("link Sequence.out\\[2\\] -> ThirdDone" 1)
        expect_count("link Sequence.pout\\[0\\] -> CurrentValue" 1)
        foreach(name IN ITEMS "Wrong current" "Wrong direction")
            if(NOT raw MATCHES "raw behavior \"${name}\"")
                message(FATAL_ERROR "Expected ${name} to retain its raw Sequencer interface")
            endif()
        endforeach()
    elseif(mode STREQUAL iterator)
        expect_count("@\\[file_id: [0-9]+\\] node (Fixed|Dynamic): Logics.Iterator" 2)
        expect_count("link Start -> Fixed.in\\[0\\]" 1)
        expect_count("link Again -> Fixed.in\\[1\\]" 1)
        expect_count("link Fixed.out\\[0\\] -> Done" 1)
        expect_count("link Fixed.out\\[1\\] -> Dynamic.in\\[0\\]" 1)
        expect_count("local Table: Array = object\\(\"Saved table\"\\)" 1)
        expect_count("local RuntimeTable: Array = none" 1)
        expect_count("link Table -> Fixed.target\\[0\\]" 1)
        expect_count("link RuntimeTable -> Dynamic.target\\[0\\]" 1)
        expect_count("link FirstRow -> Fixed.pin\\[0\\]" 1)
        expect_count("link LastRow -> Fixed.pin\\[1\\]" 1)
        expect_count("link Reverse -> Fixed.pin\\[2\\]" 1)
        expect_count("link Fixed.pout\\[0\\] -> RowNumber" 1)
        expect_count("link Fixed.pout\\[1\\] -> TextValue" 1)
        expect_count("link Fixed.pout\\[2\\] -> EnabledValue" 1)
        foreach(name IN ITEMS "Wrong column" "Wrong width" "Wrong target")
            if(NOT raw MATCHES "raw behavior \"${name}\"")
                message(FATAL_ERROR "Expected ${name} to retain its raw Iterator interface")
            endif()
        endforeach()
    elseif(mode STREQUAL execute)
        expect_count("@\\[file_id: [0-9]+\\] node Run: Narratives.\"Execute Script\"" 1)
        expect_count("link Start -> Run.in\\[0\\]" 1)
        expect_count("link Run.out\\[0\\] -> Done" 1)
        expect_count("link Reset -> Run.pin\\[0\\]" 1)
        expect_count("local Runnable: Script = object\\(\"Second\"\\)" 1)
        expect_count("link Runnable -> Run.pin\\[1\\]" 1)
        expect_count("Run.target\\[" 0)
        foreach(name IN ITEMS "Wrong script" "Wrong awake" "Unexpected target")
            if(NOT raw MATCHES "raw behavior \"${name}\"")
                message(FATAL_ERROR "Expected ${name} to retain its raw Execute Script interface")
            endif()
        endforeach()
    elseif(mode STREQUAL test-block)
        expect_count("@\\[file_id: [0-9]+\\] node (Compare|Classify): Logics.Test" 2)
        expect_count("link Start -> Compare.in\\[0\\]" 1)
        expect_count("link Compare.out\\[0\\] -> Classify.in\\[0\\]" 1)
        expect_count("link Compare.out\\[1\\] -> Missed" 1)
        expect_count("link Classify.out\\[0\\] -> Done" 1)
        expect_count("link Classify.out\\[1\\] -> Missed" 1)
        # An enum Local reads as its member's name.
        expect_count("local Mode: \"Comparison Operator\" = \"Less than\"" 1)
        expect_count("local ClassA: \"Registered Class\" = \"Behavioral Object\"" 1)
        expect_count("link Mode -> Compare.pin\\[0\\]" 1)
        expect_count("link Left -> Compare.pin\\[1\\]" 1)
        expect_count("link Right -> Compare.pin\\[2\\]" 1)
        expect_count("link (Mode|ClassA|ClassB) -> Classify.pin\\[[012]\\]" 3)
        foreach(name IN ITEMS "Wrong operands" "Wrong operator")
            if(NOT raw MATCHES "raw behavior \"${name}\"")
                message(FATAL_ERROR "Expected ${name} to retain its raw Test interface")
            endif()
        endforeach()
        # Swapped output labels are only labels: True is still the first output.
        expect_count("node \"Wrong ports\": Logics.Test" 1)
    elseif(mode STREQUAL wait)
        if(NOT raw MATCHES "raw behavior \"Wrong type\"")
            message(FATAL_ERROR "Expected incompatible Wait Message interfaces to stay raw")
        endif()
        # Swapped labels are only labels: the pulses keep their positions.
        expect_count("node \"Wrong order\": Logics.\"Wait Message\"" 1)
        expect_count("@\\[file_id: [0-9]+\\] node (Listen|Explicit): Logics.\"Wait Message\"" 2)
        expect_count("link Start -> Listen.in\\[0\\]" 1)
        expect_count("link Cancel -> Listen.in\\[1\\]" 1)
        expect_count("link Listen.out\\[0\\] -> Explicit.in\\[0\\]" 1)
        expect_count("local Listener: \"Behavioral Object\" = none" 1)
        expect_count("link Listener -> Explicit.target\\[0\\]" 1)
        expect_count("Listen.target\\[" 0)
        # Both read the one saved Message Local, by its name.
        expect_count("local Notice: Message = message\\(\"OnClick\"\\)" 1)
        expect_count("link Notice -> Listen.pin\\[0\\]" 1)
        expect_count("link Notice -> Explicit.pin\\[0\\]" 1)
    elseif(mode STREQUAL identity-alias)
        string(REGEX MATCH "@\\[file_id: ([0-9]+), raw_name: \"Count\"\\] local Count_3: bool = true"
            alias_decl "${topology_view}")
        if(NOT alias_decl)
            message(FATAL_ERROR "Expected the renamed Local to skip Count_2, which another Local has")
        endif()
        expect_count("local Count_2: int = 0" 1)
        expect_count("link Count -> Single.pin\\[0\\]" 1)
        expect_count("link Count_3 -> Pair.pin\\[1\\]" 1)
        expect_count("link Pair.pout\\[0\\] -> Count_2" 1)
    elseif(mode STREQUAL identity)
        expect_count("@\\[file_id: [0-9]+\\] node (Single|Pair): Logics.Identity" 2)
        expect_count("raw behavior \"Wrong count\"" 1)
        expect_count("raw behavior \"Wrong type\"" 1)
        expect_count("link Start -> Single.in\\[0\\]" 1)
        expect_count("link Single.out\\[0\\] -> Pair.in\\[0\\]" 1)
        expect_count("@\\[file_id: [0-9]+\\] local Toggle: bool = true" 1)
        expect_count("link Count -> Single.pin\\[0\\]" 1)
        expect_count("link Single.pout\\[0\\] -> Pair.pin\\[0\\]" 1)
        expect_count("link Toggle -> Pair.pin\\[1\\]" 1)
        expect_count("link Pair.pout\\[0\\] -> Value" 1)
        expect_count("link Pair.pout\\[1\\] -> State" 1)
    elseif(mode STREQUAL activation)
        expect_count("@\\[file_id: [0-9]+\\] node (Missing|Stored): Narratives.\"Activate Script\"" 2)
        expect_count("raw behavior \"Wrong local\"" 1)
        expect_count("raw behavior \"Wrong order\"" 1)
        expect_count("link Start -> Missing.in\\[0\\]" 1)
        expect_count("link Missing.out\\[0\\] -> Stored.in\\[0\\]" 1)
        expect_count("(Missing|Stored).target\\[" 0)
        expect_count("link Reset -> (Missing|Stored).pin\\[0\\]" 2)
        # The Script Local reads as the script it holds.
        expect_count("local Runnable: Script = object\\(\"Second\"\\)" 1)
        expect_count("link Runnable -> (Missing|Stored).pin\\[1\\]" 2)
    elseif(mode STREQUAL message)
        expect_count("@\\[file_id: [0-9]+\\] node Notify: Logics.\"Send Message\"" 1)
        expect_count("node Explicit: Logics.\"Send Message\"" 1)
        expect_count("raw behavior \"Wrong type\"" 1)
        expect_count("raw behavior \"Wrong flags\"" 1)
        expect_count("link Start -> Notify.in\\[0\\]" 1)
        expect_count("link Notify.out\\[0\\] -> Explicit.in\\[0\\]" 1)
        # Locals read as their values: a Message by its name, an object as
        # none or the object it holds.
        expect_count("local Notice: Message = message\\(\"OnClick\"\\)" 1)
        expect_count("link Notice -> Notify.pin\\[0\\]" 1)
        expect_count("local Recipient: \"Behavioral Object\" = none" 1)
        expect_count("local Sender: \"Behavioral Object\" = none" 1)
        expect_count("link Recipient -> Notify.pin\\[1\\]" 1)
        expect_count("Notify.target\\[" 0)
        expect_count("link Sender -> Explicit.target\\[0\\]" 1)
        # A Message value names a message of the file.
        string(REPLACE "message(\"OnClick\")" "message(\"Other\")" renamed "${actual}")
        file(WRITE "${SCRATCH}/message.renamed.nmf" "${renamed}")
        run_cli(2 "E_FLOW_VALUE: Local [0-9]+ takes message" check "${SCRATCH}/message.renamed.nmf" "${base}")
    elseif(mode STREQUAL cells)
        expect_count("cell_type: guid\"1ad52a8e-5e741920\"" 2)
        expect_count("node Read: Logics.\"Get Cell\"" 1)
        expect_count("node Write: Logics.\"Set Cell\"" 1)
        expect_count("raw behavior \"Wrong target\"" 1)
        expect_count("raw behavior \"Wrong index\"" 1)
        expect_count("raw behavior \"Wrong value\"" 1)
        expect_count("link Start -> Read.in\\[0\\]" 1)
        expect_count("link Read.out\\[0\\] -> Write.in\\[0\\]" 1)
        expect_count("link Row -> Read.pin\\[0\\]" 1)
        expect_count("link Column -> Read.pin\\[1\\]" 1)
        expect_count("link Read.pout\\[0\\] -> Write.pin\\[2\\]" 1)
        # The Array Local both cells target reads as the object it holds.
        expect_count("local Table: Array = object\\(\"Saved table\"\\)" 1)
        expect_count("link Table -> Read.target\\[0\\]" 1)
        expect_count("link Table -> Write.target\\[0\\]" 1)
        # An object Local cannot be cleared.
        string(REPLACE "object(\"Saved table\")" "none" other "${actual}")
        file(WRITE "${SCRATCH}/cells.object.nmf" "${other}")
        run_cli(2 "E_FLOW_CAPABILITY: Local [0-9]+ holds an object, which an edit may change to another object but not to none"
            check "${SCRATCH}/cells.object.nmf" "${base}")
    elseif(mode STREQUAL op)
        expect_count("operation: [{]" 3)
        expect_count("node Sum: Logics.Op" 1)
        expect_count("node Lookup: Logics.Op" 1)
        # An Op still called "Op" reads as its operation; the saved name is
        # asserted beside it.
        expect_count("raw_name: \"Op\", operation: [{][^}]*guid\"33cc6b49-3589282b\"[^}]*[}]\\][^\n]* node addition: Logics.Op;" 1)
        expect_count("\"guid\": guid\"33cc6b49-3589282b\"" 2)
        expect_count("\"guid\": guid\"599203f6-23b06096\"" 1)
        expect_count("\"inputs\": \\[guid\"6bd010e2-115617ea\", guid\"1cb10760-419f50c5\"\\]" 1)
        expect_count("\"result\": guid\"7ea4176d-1b405d30\"" 1)
        expect_count("raw behavior \"Wrong signature\"" 1)
        expect_count("raw behavior \"Unknown operation\"" 1)
        expect_count("link Start -> Sum.in\\[0\\]" 1)
        expect_count("link Sum.out\\[0\\] -> Lookup.in\\[0\\]" 1)
        expect_count("link Left -> Sum.pin\\[0\\]" 1)
        expect_count("link Right -> Sum.pin\\[1\\]" 1)
        expect_count("link Sum.pout\\[0\\] -> Sink" 1)
        expect_count("link Key -> Lookup.pin\\[0\\]" 1)
        # The view writes an Op whose result one node reads right after it
        # where that node reads it; one that writes a parameter assigns it.
        execute_process(COMMAND "${CLI}" decompile "${base}" --view
            RESULT_VARIABLE result OUTPUT_VARIABLE view ERROR_VARIABLE error)
        set(expected_view "\n    Sink = [^\n]+ \\+ [^\n]+\n    Use.pOut 0 = Get Object By Name\\(\"example\"\\)\n    emit Done\n")
        if(NOT result EQUAL 0 OR NOT view MATCHES "${expected_view}" OR view MATCHES "Lookup")
            message(FATAL_ERROR "The op view does not write operations where they are read: ${result}\n${view}${error}")
        endif()
    elseif(mode STREQUAL native)
        expect_count("import Logics as Logics" 1)
        expect_count("@\\[file_id: [0-9]+\\] node \"Pulse delay\": Logics.Delayer" 1)
        # The second node of a name takes the next number after it.
        string(REGEX MATCH "@\\[file_id: ([0-9]+), raw_name: \"Pulse delay\"\\] node Pulse_delay_2: Logics.Delayer"
            alias_decl "${topology_view}")
        set(copy_id "${CMAKE_MATCH_1}")
        set(copy_name "Pulse_delay_2")
        expect_count("node ${copy_name}: Logics.Delayer" 1)
        expect_count("raw behavior \"Wrong version\"" 1)
        # A renamed slot is only a label: the node still reads as its block.
        expect_count("node \"Wrong shape\": Logics.Delayer" 1)
        expect_count("raw behavior \"Wrong type\"" 1)
        expect_count("link Start -> \"Pulse delay\".in\\[0\\]" 1)
        expect_count("link \"Pulse delay\".out\\[0\\] -> ${copy_name}.in\\[0\\]" 1)
        expect_count("link Wait -> \"Pulse delay\".pin\\[0\\]" 1)
        # The export writes the saved time Local by its saved name and value.
        if(NOT actual MATCHES "\n    @\\[file_id: [0-9]+\\] local Wait: time = 250ms;\n" OR
           NOT actual MATCHES "\n    link Wait -> \"Pulse delay\".pin\\[0\\];\n" OR
           actual MATCHES "link file_id\\(")
            message(FATAL_ERROR "native: expected the links to name the saved parameter Wait")
        endif()
        expect_count("link \"Pulse delay\".pout\\[0\\] -> ${copy_name}.pin\\[0\\]" 1)
        expect_count("link ${copy_name}.pout\\[0\\] -> (Earlier|Later)" 2)
        expect_count("local (Earlier|Later): time = 0ms" 2)
    elseif(mode STREQUAL topology)
        expect_count("script Ready on none" 1)
        expect_count("@\\[file_id: [0-9]+\\] graph \"Saved flow\"" 1)
        expect_count("raw behavior \"Native step\"" 1)
        expect_count("        @\\[file_id: [0-9]+\\] in Request" 1)
        expect_count("link Start -> \"Saved flow\".in\\[0\\]" 1)
        expect_count("link \"Native step\".out\\[0\\] -> Reply" 1)
        expect_count("link (now|wait[0-9]+)(_[0-9]+)? = Request -> \"Native step\".in\\[0\\]" 2)
        expect_count("current_delay: 2, initial_delay: 7" 1)
        expect_count("        raw link o_" 1)
        expect_count("raw parameter " 1)
    elseif(mode STREQUAL cross)
        expect_count("raw self" 2)
        expect_count("script Independent on none" 1)
        expect_count("script Ready on none" 0)
        expect_count("script Second on none" 0)
        expect_count("\"is_shared\": 1" 1)
    elseif(mode STREQUAL orphan)
        expect_count("raw self" 1)
        expect_count("script Second on none" 1)
        expect_count("\"raw_name\": bytes\"556e6f776e6564\"" 1)
    else()
        string(FIND "${topology_view}" "@[file_id: 1, base_sha256: \"${sha}\"]\n${simple}" first)
        if(NOT first EQUAL 0)
            message(FATAL_ERROR "${mode}: first root should retain its ordinary NMF")
        endif()
        if(mode STREQUAL active-opaque)
            expect_count("script Second on none [{]\n    @\\[file_id: [0-9]+, saved_active: true\\] in Accept"
                         1)
            expect_count("script Third on none [{]\n    @\\[file_id: [0-9]+\\] in Accept" 1)
            expect_count("    @\\[file_id: [0-9]+, saved_active: true\\] out Finish" 1)
            expect_count("raw self" 2)
            expect_count("raw io " 0)
            expect_count("raw link " 2)
            expect_count("raw parameter " 2)
        elseif(mode STREQUAL opaque)
            expect_count("raw self" 1)
            expect_count("raw io " 2)
            expect_count("raw link " 1)
            expect_count("raw parameter " 1)
            expect_count("\"is_setting\": 1" 1)
            expect_count("bytes\"0100c07f\"" 1)
        else()
            expect_count("script Second on none" 1)
            expect_count("raw " 0)
            if(mode STREQUAL mixed)
                expect_count("    setting Options: int = 3" 1)
            endif()
            if(mode STREQUAL active)
                expect_count("    @\\[file_id: [0-9]+, saved_active: true\\] in Accept" 1)
                expect_count("    link Accept -> Finish" 1)
            endif()
        endif()
    endif()
    run_cli(0 "" check "${exported}" "${base}")
    run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
    run_cli(0 "" compare "${base}" "${rebuilt}")
    file(SHA256 "${rebuilt}" saved_sha)
    if(NOT sha STREQUAL saved_sha)
        message(FATAL_ERROR "${mode}: saved file changed")
    endif()
    run_cli(0 "" decompile ${export_format} "${rebuilt}" ${imports} -o "${SCRATCH}/${mode}.again.nmf")
    file(READ "${SCRATCH}/${mode}.again.nmf" again)
    if(NOT main_source STREQUAL again)
        message(FATAL_ERROR "${mode}: the export changed after reload")
    endif()
    if(mode STREQUAL opaque)
        foreach(assertion IN ITEMS compact raw)
            if(assertion STREQUAL compact)
                string(REPLACE "link Relay.out[0] -> Done" "link Start -> Done" edited "${actual}")
            else()
                string(REPLACE "\"is_setting\": 1" "\"is_setting\": 0" edited "${actual}")
            endif()
            if(edited STREQUAL actual)
                message(FATAL_ERROR "Did not exercise the ${assertion} assertion")
            endif()
            set(source "${SCRATCH}/changed-${assertion}.nmf")
            file(WRITE "${source}" "${edited}")
            run_cli(2 "E_FLOW_PRECONDITION" check "${source}" "${base}")
            run_cli(2 "E_FLOW_PRECONDITION" compile "${source}" "${base}" -o "${rebuilt}")
            file(SHA256 "${rebuilt}" after)
            if(NOT after STREQUAL sha)
                message(FATAL_ERROR "A rejected ${assertion} assertion overwrote the result")
            endif()
        endforeach()
    endif()
    if(mode MATCHES "^active")
        set(edited "${SCRATCH}/${mode}.inactive.nmf")
        string(REPLACE ", saved_active: true" "" inactive "${actual}")
        file(WRITE "${edited}" "${inactive}")
        run_cli(2 "E_FLOW_PRECONDITION: mismatch at .*\\.saved_active" check "${edited}" "${base}")
        run_cli(2 "E_FLOW_PRECONDITION: mismatch at .*\\.saved_active" compile "${edited}" "${base}" -o "${rebuilt}")
        file(SHA256 "${rebuilt}" after)
        if(NOT after STREQUAL sha)
            message(FATAL_ERROR "A rejected saved_active assertion overwrote the result")
        endif()
    endif()
    if(mode STREQUAL topology)
        foreach(assertion IN ITEMS delay endpoint)
            if(assertion STREQUAL delay)
                string(REPLACE "current_delay: 2, initial_delay: 7" "current_delay: 2, initial_delay: 6"
                    changed "${actual}")
            else()
                string(REPLACE "link \"Native step\".out[0] -> Reply" "link \"Native step\".out[0] -> Spare"
                    changed "${actual}")
            endif()
            if(changed STREQUAL actual)
                message(FATAL_ERROR "Did not exercise the nested ${assertion} assertion")
            endif()
            set(edited "${SCRATCH}/topology.${assertion}.nmf")
            file(WRITE "${edited}" "${changed}")
            run_cli(2 "E_FLOW_PRECONDITION" check "${edited}" "${base}")
            run_cli(2 "E_FLOW_PRECONDITION" compile "${edited}" "${base}" -o "${rebuilt}")
            file(SHA256 "${rebuilt}" after)
            if(NOT after STREQUAL sha)
                message(FATAL_ERROR "A rejected nested ${assertion} overwrote the result")
            endif()
        endforeach()
    endif()
    if(mode STREQUAL native)
        set(raw_source "${SCRATCH}/native-raw.nmf")
        run_cli(0 "" decompile --no-import "${base}" -o "${raw_source}")
        run_cli(0 "" check "${raw_source}" "${base}")
        # Told of no library, decompile imports the bundled ones.
        set(bundled_source "${SCRATCH}/native-bundled.nmf")
        run_cli(0 "" decompile "${base}" -o "${bundled_source}")
        file(READ "${bundled_source}" bundled)
        if(NOT bundled MATCHES "\nimport Logics as Logics;\n" OR
           NOT bundled MATCHES "node \"Pulse delay\": Logics.Delayer;")
            message(FATAL_ERROR "The bundled libraries were not imported:\n${bundled}")
        endif()
        run_cli(0 "" check "${bundled_source}" "${base}")
        # A bundled library that cannot be read leaves the graph unimported.
        file(MAKE_DIRECTORY "${SCRATCH}/broken-library")
        file(WRITE "${SCRATCH}/broken-library/Logics.nmf" "not a library\n")
        set(fallback_source "${SCRATCH}/native-fallback.nmf")
        run_cli(0 "Note: decompiled without libraries.*\\(in Logics\\)" --library "${SCRATCH}/broken-library"
            decompile "${base}" -o "${fallback_source}")
        file(STRINGS "${raw_source}" unimported REGEX "^[^/]")
        file(STRINGS "${fallback_source}" fell_back REGEX "^[^/]")
        if(NOT fell_back STREQUAL unimported)
            message(FATAL_ERROR "The fallback differs from a decompile with --no-import")
        endif()
        run_cli(1 "Usage" decompile --no-import --import Logics "${base}" -o "${fallback_source}")
        run_cli(1 "Usage" check --no-import "${raw_source}" "${base}")
        string(REPLACE "${copy_name}" "o_${copy_id}" wrong_alias "${actual}")
        file(WRITE "${SCRATCH}/changed-alias.nmf" "${wrong_alias}")
        # The node is anchored by file ID, so any name it is given, its
        # raw symbol among them, names the same node.
        run_cli(0 "" check "${SCRATCH}/changed-alias.nmf" "${base}")
        string(REGEX MATCHALL "link ${copy_name}.pout\\[0\\] -> [^;\n]+" writes "${actual}")
        list(GET writes 0 first)
        list(GET writes 1 second)
        foreach(assertion IN ITEMS prototype parameter writes)
            if(assertion STREQUAL prototype)
                string(REPLACE "node \"Pulse delay\": Logics.Delayer" "node \"Pulse delay\": Logics.Nop"
                    changed "${actual}")
            elseif(assertion STREQUAL parameter)
                string(REPLACE "-> \"Pulse delay\".pin[0]" "-> \"Pulse delay\".pin[1]" changed "${actual}")
            else()
                string(REPLACE "${first};\n    ${second};" "${second};\n    ${first};"
                    changed "${actual}")
            endif()
            if(changed STREQUAL actual)
                message(FATAL_ERROR "Did not exercise the native ${assertion} assertion")
            endif()
            set(edited "${SCRATCH}/native.${assertion}.nmf")
            file(WRITE "${edited}" "${changed}")
            run_cli(2 "E_FLOW_PRECONDITION" check "${edited}" "${base}")
            run_cli(2 "E_FLOW_PRECONDITION" compile "${edited}" "${base}" -o "${rebuilt}")
            file(SHA256 "${rebuilt}" after)
            if(NOT after STREQUAL sha)
                message(FATAL_ERROR "A rejected native ${assertion} overwrote the result")
            endif()
        endforeach()
    endif()
    if(mode STREQUAL identity)
        # A readable Local's value is edited in place; a value its type
        # cannot hold is refused and leaves the result alone.
        string(REPLACE "local Toggle: bool = true" "local Toggle: bool = false" edited_value "${actual}")
        if(edited_value STREQUAL actual)
            message(FATAL_ERROR "Did not exercise the readable Local value")
        endif()
        set(edited "${SCRATCH}/identity-edited.nmf")
        file(WRITE "${edited}" "${edited_value}")
        run_cli(0 "" compile "${edited}" "${base}" -o "${SCRATCH}/identity-edited.nms")
        run_cli(0 "" decompile --inline-raw "${SCRATCH}/identity-edited.nms" ${imports}
            -o "${SCRATCH}/identity-edited.back.nmf")
        file(READ "${SCRATCH}/identity-edited.back.nmf" back)
        if(NOT back MATCHES "local Toggle: bool = false")
            message(FATAL_ERROR "The edited Local value did not reach the file")
        endif()
        string(REPLACE "local Toggle: bool = true" "local Toggle: bool = 2" refused "${actual}")
        file(WRITE "${edited}" "${refused}")
        run_cli(2 "E_FLOW_VALUE" compile "${edited}" "${base}" -o "${rebuilt}")
        file(SHA256 "${rebuilt}" after)
        if(NOT after STREQUAL sha)
            message(FATAL_ERROR "A refused Local value overwrote the result")
        endif()
    endif()
    if(mode STREQUAL op)
        foreach(assertion IN ITEMS guid result binding local)
            set(diagnostic "E_FLOW_PRECONDITION")
            if(assertion STREQUAL guid)
                string(REPLACE "guid\"33cc6b49-3589282b\"" "guid\"67641171-6499077a\"" changed "${actual}")
            elseif(assertion STREQUAL result)
                string(REPLACE "\"result\": guid\"7ea4176d-1b405d30\"" "\"result\": guid\"30ec20ab-6df6517d\""
                    changed "${actual}")
            elseif(assertion STREQUAL binding)
                string(REPLACE "-> Sum.pin[1]" "-> Sum.pin[0]" changed "${actual}")
            else()
                string(REPLACE "\"buffer\": bytes\"496bcc33\"" "\"buffer\": bytes\"71416467\""
                    changed "${actual}")
                set(diagnostic "E_FLOW_PRECONDITION.*stores an asserted Op operation GUID")
            endif()
            if(changed STREQUAL actual)
                message(FATAL_ERROR "Did not exercise the Op ${assertion} assertion")
            endif()
            set(edited "${SCRATCH}/op.${assertion}.nmf")
            file(WRITE "${edited}" "${changed}")
            run_cli(2 "${diagnostic}" check "${edited}" "${base}")
            run_cli(2 "${diagnostic}" compile "${edited}" "${base}" -o "${rebuilt}")
            file(SHA256 "${rebuilt}" after)
            if(NOT after STREQUAL sha)
                message(FATAL_ERROR "A rejected Op ${assertion} overwrote the result")
            endif()
        endforeach()
    endif()
    if(mode STREQUAL cells)
        foreach(assertion IN ITEMS type target ordinal)
            if(assertion STREQUAL type)
                string(REPLACE "cell_type: guid\"1ad52a8e-5e741920\"" "cell_type: guid\"5a5716fd-44e276d7\""
                    changed "${actual}")
            elseif(assertion STREQUAL target)
                string(REPLACE "-> Read.target[0]" "-> Read.target[1]" changed "${actual}")
            else()
                string(REPLACE "-> Write.pin[2]" "-> Write.pin[1]" changed "${actual}")
            endif()
            if(changed STREQUAL actual)
                message(FATAL_ERROR "Did not exercise the Cell ${assertion} assertion")
            endif()
            set(edited "${SCRATCH}/cells.${assertion}.nmf")
            file(WRITE "${edited}" "${changed}")
            run_cli(2 "E_FLOW_PRECONDITION" check "${edited}" "${base}")
            run_cli(2 "E_FLOW_PRECONDITION" compile "${edited}" "${base}" -o "${rebuilt}")
            file(SHA256 "${rebuilt}" after)
            if(NOT after STREQUAL sha)
                message(FATAL_ERROR "A rejected Cell ${assertion} overwrote the result")
            endif()
        endforeach()
    endif()
endforeach()
