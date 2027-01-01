include("${CMAKE_CURRENT_LIST_DIR}/lift_helpers.cmake")

# Independently rebuild a second copy after renaming every local binding.
# These projections also use arg_N for operation and timer parameters.
set(renamed_dir "${SCRATCH}/alpha")
file(MAKE_DIRECTORY "${renamed_dir}/run")
file(WRITE "${renamed_dir}/scripts.list" "")
function(check_renamed case source scenario)
    string(REGEX MATCHALL "(let|for) [a-zA-Z_][a-zA-Z_0-9]*|arg_[0-9]+:" declarations "${source}")
    set(names "")
    foreach(declaration IN LISTS declarations)
        string(REGEX REPLACE "^(let|for) |:$" "" name "${declaration}")
        if(NOT name STREQUAL "_")
            list(APPEND names "${name}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES names)
    set(renamed "${source}")
    set(replacement "changed")
    foreach(name IN LISTS names)
        string(APPEND replacement "x")
        while(source MATCHES "(^|[^a-zA-Z_0-9])${replacement}([^a-zA-Z_0-9]|$)")
            string(APPEND replacement "x")
        endwhile()
        while(renamed MATCHES "(^|[^a-zA-Z_0-9])${name}([^a-zA-Z_0-9]|$)")
            string(REGEX REPLACE "(^|[^a-zA-Z_0-9])${name}([^a-zA-Z_0-9]|$)" "\\1${replacement}\\2" renamed "${renamed}")
        endwhile()
    endforeach()
    if(names AND renamed STREQUAL source)
        message(FATAL_ERROR "No local was renamed in ${case}")
    endif()
    set(path "${renamed_dir}/${case}")
    file(WRITE "${path}.nmf" "${renamed}")
    configure_file("${scenario}" "${path}.scn" COPYONLY)
    run(0 "" compile --new "${path}.nmf" -o "${path}.nms")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${SCRATCH}/${case}.nms" "${path}.nms"
                    COMMAND_ERROR_IS_FATAL ANY)
    file(APPEND "${renamed_dir}/scripts.list" "${path}.scn\t${scenario}\n")
endfunction()

# Require executable source for every host-independent scenario. A raw
# replay can pass anchored checks even if it lost the entire handler.
function(check_standalone case source scenario patterns)
    set(base "${SCRATCH}/${case}")
    run(0 "" compile --new "${source}" -o "${base}.nms")
    run(0 "" decompile "${base}.nms" --lift -o "${base}.lift.nmf")
    run(0 "" check "${base}.lift.nmf" "${base}.nms")
    file(READ "${base}.lift.nmf" lifted)
    # An expanded block retains its public identity as a string local.
    string(REPLACE "local \"$flow.block\": str" "" inspected "${lifted}")
    if(inspected MATCHES "\\$flow\\." OR lifted MATCHES "\n(import|document|raw) ")
        message(FATAL_ERROR "Standalone ${case} still depends on native records or imports")
    endif()
    foreach(pattern IN LISTS patterns)
        if(NOT lifted MATCHES "${pattern}")
            message(FATAL_ERROR "Missing standalone ${pattern} in ${case}")
        endif()
    endforeach()
    string(REGEX REPLACE "^// nmf raw sidecar sha256: [0-9a-f]+\n" "" program "${lifted}")
    # A saved public name can collide with a port. Detachment must
    # introduce a distinct declaration and preserve the public label.
    if(program MATCHES "^script ([a-zA-Z0-9_]+) ")
        set(label "${CMAKE_MATCH_1}")
        if(program MATCHES "\n    (in|out) ${label};" OR program MATCHES "\n    link ")
            run(0 "" decompile "${base}.nms" --objects --lift --no-import -o "${base}.independent.nmf")
            file(READ "${base}.independent.nmf" program)
        endif()
    endif()
    if(program MATCHES "let _ = 0;|if !*(true|false) *\\{[ \r\n]*\\}|// Preserve ")
        message(FATAL_ERROR "Lift inserted a slot reservation in ${case}")
    endif()
    string(REGEX REPLACE "^@\\[name: \"[^\"]+\"\\]\n" "" body "${program}")
    if(NOT body MATCHES "^script " OR body MATCHES "@\\[|//")
        message(FATAL_ERROR "${case} needs metadata after detaching the source")
    endif()
    # Count the actual operators in the recovered bodies, including extra
    # negations or Boolean work that would disappear during folding.
    set(expected_ops "")
    if(case MATCHES "^folded-(locals|between|guards|upper-bound|lower-bound)$")
        string(REGEX REPLACE "= -[0-9]+" "= literal" inspected "${program}")
        set(expected_ops "&&;!")
        if(case STREQUAL "folded-guards")
            set(expected_ops "&&;||;!")
        endif()
    elseif(case MATCHES "^(renamed-)?step-patterns$")
        string(REGEX REPLACE ".*on Const as action_4" "" inspected "${program}")
        string(REGEX REPLACE "on Over as action_5.*" "" inspected "${inspected}")
        set(expected_ops "&&;||;&&;||;!;!=")
    endif()
    if(expected_ops)
        # The arrow of a case arm is punctuation, not an operator.
        string(REPLACE " => {" " {" inspected "${inspected}")
        string(REGEX MATCHALL "&&|[|][|]|!=|==|[-+*/%?<>!]" operators "${inspected}")
        if(NOT operators STREQUAL expected_ops)
            message(FATAL_ERROR "Unexpected operators in ${case}: ${operators}\n${inspected}")
        endif()
    endif()
    queue_script("${case}-standalone" "${program}" "${scenario}")
    run(0 "" compile --new "${base}-standalone.nmf" -o "${base}.fresh.nms")
    # The first independent build must reproduce every byte, including
    # private slot numbers. No normalization and no second-generation base.
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}.nms" "${base}.fresh.nms"
                    COMMAND_ERROR_IS_FATAL ANY)
    check_renamed("${case}" "${program}" "${scenario}")
endfunction()

file(STRINGS "${SCENARIOS}" cases)
set(standalone 0)
set(regions 0)
foreach(scenario IN LISTS cases)
    get_filename_component(case "${scenario}" NAME_WE)
    get_filename_component(folder "${scenario}" DIRECTORY)
    set(source "${folder}/${case}.nmf")
    file(READ "${source}" original)
    set(patterns "")
    foreach(pattern IN ITEMS "timer " "fsm " "for " "rise\\(" "fall\\(" "change\\("
                             "enter *\\{" "exit *\\{" "after " "cancel " "goto "
                             "case " "if let Ok" "if let Err" "call " "return[^a-zA-Z_0-9]" "pulse ")
        if(original MATCHES "${pattern}")
            list(APPEND patterns "${pattern}")
        endif()
    endforeach()
    set(base "${SCRATCH}/${case}")
    if(patterns)
        file(READ "${MANAGED}/${case}.lift.nmf" managed)
        string(FIND "${managed}" "graph Worker {" start)
        string(FIND "${managed}" "\n        }\n        Run ->" stop)
        if(start LESS 0 OR stop LESS start)
            message(FATAL_ERROR "Missing managed worker in ${case}")
        endif()
        string(LENGTH "graph Worker " prefix)
        math(EXPR start "${start}+${prefix}")
        math(EXPR length "${stop}-${start}")
        string(SUBSTRING "${managed}" ${start} ${length} body)
        foreach(pattern IN LISTS patterns)
            if(NOT body MATCHES "${pattern}")
                message(FATAL_ERROR "Missing managed ${pattern} in ${case}")
            endif()
        endforeach()
        queue_script("${case}-managed" "script Worker ${body}\n}\n" "${scenario}")
        math(EXPR regions "${regions}+1")
    endif()
    # These harnesses bind a host array or an entity. No standalone
    # document can create the referenced objects.
    if(case STREQUAL "array-results" OR case STREQUAL "early-exits")
        decompile_inline("${MANAGED}/${case}.nmo" "${base}.managed.nmf")
        reject_edit("${base}.managed.nmf" "${MANAGED}/${case}.nmo" "if let Ok(points)" "if let Err(points)")
        if(case STREQUAL "array-results")
            reject_edit("${base}.managed.nmf" "${MANAGED}/${case}.nmo" "Err(reason) = saved" "Err(reason) = found")
        else()
            reject_edit("${base}.managed.nmf" "${MANAGED}/${case}.nmo" "return;" "emit Late;")
        endif()
        continue()
    elseif(case STREQUAL "entity-position")
        continue()
    endif()

    list(APPEND patterns "\n +on [a-zA-Z_]")
    if(case STREQUAL "data-output")
        list(APPEND patterns "Valid && Result == 12" "Result = saved" "saved = Result")
    elseif(case STREQUAL "every-third")
        list(APPEND patterns "local \"\\$flow.block\"" "if hits == 3")
    elseif(case STREQUAL "int32-arithmetic")
        list(APPEND patterns "right != 0 && left / right == 0")
    elseif(case STREQUAL "int32-comparison")
        list(APPEND patterns "equal && left == 1 / 0")
    elseif(case STREQUAL "lazy-wire")
        list(APPEND patterns "wire .*Sample % -3" "-> Before" "-> After" "if After && Arithmetic")
    elseif(case STREQUAL "lifecycle-update")
        list(APPEND patterns "let .* = a" "a = b" "b = 1 / 0")
    elseif(case STREQUAL "linked-pin")
        list(APPEND patterns "Armed && level == Threshold")
    elseif(case STREQUAL "shared-local")
        list(APPEND patterns "local total: int = 5" "local wait: time = 10ms" "reg runs: int = 0" "order ")
    elseif(case STREQUAL "short-circuit")
        list(APPEND patterns "z != 1 && 10 /" "[?] count [+] 1 : count" "let .* = 10 /")
    elseif(case STREQUAL "source-operations")
        list(APPEND patterns "operation " "99, 1 / right" "right != 0 && .*1 / right" "stamp = 42"
                             "let argument = 5" "right, argument[)]")
    elseif(case STREQUAL "step-patterns")
        list(APPEND patterns "let flag = true" "if flag && x" "count = 5" "w = flag"
                             "let any_match = false [|][|] y" "let combined = x [|][|] y")
    elseif(case STREQUAL "for-loops")
        # Each range is one statement again, with its sampled bound in the
        # header. A folded step is named, and a range that made no trip is
        # kept for the slot of its index.
        list(APPEND patterns "let stride = -1" "in 3 [.][.]= 1 step stride" "in 0 [.][.] fuel % 4 [+] 2"
                             "in index_[0-9]+ [.][.]= index_[0-9]+ [+] 1" "for unused_1 in 0 [.][.] 0"
                             "in 0 [.][.] 0 step 1 / Divisor == 0 [?] 1 : 2")
    elseif(case STREQUAL "static-behavior-values")
        list(APPEND patterns "pout Label: str = \"Audit\"" "message\\(\"Audit\"\\)")
    elseif(case STREQUAL "update-order")
        list(APPEND patterns "b = 1 / [(]a - a[)];\n +c = 9" "a = 5")
    endif()
    check_standalone("${case}" "${source}" "${scenario}" "${patterns}")
    math(EXPR standalone "${standalone}+1")

    decompile_inline("${base}.nms" "${base}.inline.nmf")
    run(0 "" check "${base}.inline.nmf" "${base}.nms")
    if(case STREQUAL "step-patterns")
        reject_edit("${base}.inline.nmf" "${base}.nms" "count = 5" "count = 6")
        reject_edit("${base}.inline.nmf" "${base}.nms" "w = flag" "w = false")
        file(READ "${base}.inline.nmf" current)
        if(NOT current MATCHES "events[.]v15")
            message(FATAL_ERROR "Expected the current event projection")
        endif()
    elseif(case STREQUAL "for-loops")
        reject_edit("${base}.inline.nmf" "${base}.nms" "stride = -1" "stride = -2")
        reject_edit("${base}.inline.nmf" "${base}.nms" "return;" "emit Done;")
        decompile_inline("${MANAGED}/${case}.nmo" "${base}.managed.nmf")
        reject_edit("${base}.managed.nmf" "${MANAGED}/${case}.nmo" "step step" "step -2")
    elseif(case STREQUAL "source-operations")
        reject_edit("${base}.inline.nmf" "${base}.nms" "let argument = 5" "let argument = 6")
        reject_edit("${base}.inline.nmf" "${base}.nms" "arg_1 * arg_2" "arg_1 + arg_2")
        reject_edit("${base}.inline.nmf" "${base}.nms" "99, 1 / right" "99, 2 / right")
    elseif(case STREQUAL "lazy-wire")
        reject_edit("${base}.inline.nmf" "${base}.nms" "Sample % -3" "Sample % -2")
    elseif(case STREQUAL "static-behavior-values")
        reject_edit("${base}.inline.nmf" "${base}.nms" "str = \"Audit\"" "str = \"Other\"")
    elseif(case STREQUAL "every-third")
        reject_edit("${base}.inline.nmf" "${base}.nms" "4E4D4601-00000001" "4E4D4601-00000002")
    elseif(case STREQUAL "case-selection")
        reject_edit("${base}.inline.nmf" "${base}.nms" "1, 2 =>" "1, 4 =>")
        reject_edit("${base}.inline.nmf" "${base}.nms" "case sel == 3" "case sel == 4")
    elseif(case STREQUAL "sync-calls")
        reject_edit("${base}.inline.nmf" "${base}.nms" "expected: Expected" "expected: Actual")
        reject_edit("${base}.inline.nmf" "${base}.nms" "call callee_0()" "call callee_1()")
    elseif(case STREQUAL "update-shapes")
        reject_edit("${base}.inline.nmf" "${base}.nms" "return;" "emit Done;")
    elseif(case STREQUAL "internal-pulses")
        reject_edit("${base}.inline.nmf" "${base}.nms" "emit Reply;" "emit Delivery;")
        reject_edit("${base}.inline.nmf" "${base}.nms" "pulse Delivery;" "pulse Replacement;")
        reject_edit("${base}.inline.nmf" "${base}.nms" "Go -> Delivery;" "Go -> Reply;")
    elseif(case STREQUAL "timer-captures")
        reject_edit("${base}.inline.nmf" "${base}.nms" "arg_0: bool" "arg_0: int")
    elseif(case STREQUAL "frame-timer")
        reject_edit("${base}.inline.nmf" "${base}.nms" "timer_0(2)" "timer_0(3)")
        reject_edit("${base}.inline.nmf" "${base}.nms" "cancel timer_0;" "emit Done;")
    elseif(case STREQUAL "edge-sampling")
        reject_edit("${base}.inline.nmf" "${base}.nms" "rise(flag)" "fall(flag)")
    elseif(case STREQUAL "timer-phase-state")
        reject_edit("${base}.inline.nmf" "${base}.nms" "node relay: Nop;" "node relay: Other;")
    elseif(case STREQUAL "state-machine")
        reject_edit("${base}.inline.nmf" "${base}.nms" "left = true;" "left = false;")
        reject_edit("${base}.inline.nmf" "${base}.nms" "goto Busy;" "goto Idle;")
    endif()
endforeach()
if(standalone LESS 53 OR regions LESS 38)
    message(FATAL_ERROR "Protocol coverage decreased")
endif()
message(STATUS "Lifted protocols: ${standalone} standalone, ${regions} managed")
# Run these corpus sources through the same two backends as the scenarios.
# The reference interpreter looks up the original .nmf beside its .scn.
configure_file("${CMAKE_CURRENT_LIST_DIR}/corpus/accept-behavior-beside-state.nmf"
               "${SCRATCH}/beside-state.nmf" COPYONLY)
file(WRITE "${SCRATCH}/beside-state.scn" [=[
visit 1 0 Start
visit 2 0 Go
visit 3 0
visit 4 0 Go
visit 5 0 Stop
visit 6 0 Start
visit 7 0 Go
]=])
check_standalone("beside-state" "${SCRATCH}/beside-state.nmf" "${SCRATCH}/beside-state.scn"
                 "fsm ;Go -> relay")
configure_file("${CMAKE_CURRENT_LIST_DIR}/corpus/scratch-051.nmf" "${SCRATCH}/joined-message.nmf" COPYONLY)
file(WRITE "${SCRATCH}/joined-message.scn" [=[
visit 1 0 Start
visit 2 0 A
visit 3 0 B
send " Custom Ping "
visit 4 0
visit 5 5
visit 6 5
visit 7 0 A B
visit 8 0 Stop
]=])
check_standalone("joined-message" "${SCRATCH}/joined-message.nmf" "${SCRATCH}/joined-message.scn"
                 "timer ;message\\(;all\\(")

# Vary the literals and occupy the preferred local names. The reference
# interpreter runs the changed source, including the opposite Boolean value.
foreach(example IN ITEMS step-patterns for-loops source-operations)
    file(READ "${CMAKE_CURRENT_LIST_DIR}/scenarios/${example}.nmf" changed)
    string(REGEX REPLACE "script [A-Za-z]+" "script Anonymous" changed "${changed}")
    if(example STREQUAL "step-patterns")
        string(REPLACE "2 + 3;" "8 + 3;" changed "${changed}")
        string(REPLACE "five == 5" "five == 11" changed "${changed}")
        string(REPLACE "2ms > 1ms" "2ms < 1ms" changed "${changed}")
        string(REPLACE "count" "signed_value" changed "${changed}")
        set(patterns "let flag = false;any_match = flag [|][|] y;signed_value = 11;w = flag")
        set(trace "visit 2 0 Const\nvisit 3 0 Const\n")
    elseif(example STREQUAL "for-loops")
        string(REPLACE "3..=1 step step" "6..=2 step step" changed "${changed}")
        string(REPLACE "let step = -1" "let step = -2" changed "${changed}")
        string(REPLACE "fuel" "stride" changed "${changed}")
        set(patterns "let stride_1 = -2;in 6 [.][.]= 2 step stride_1")
        set(trace "visit 2 0 Loop\nvisit 3 0 Span\n")
    else()
        string(REPLACE "right, 5" "right, 17" changed "${changed}")
        string(REPLACE "stamp" "argument" changed "${changed}")
        set(patterns "let argument_1 = 17;right, argument_1[)]")
        set(trace "visit 2 0 Calculate\nvisit 3 0 Overflow\nvisit 4 0 Calculate\n")
    endif()
    set(path "${SCRATCH}/renamed-${example}")
    file(WRITE "${path}.nmf" "${changed}")
    file(WRITE "${path}.scn" "visit 1 0 Start\n${trace}")
    check_standalone("renamed-${example}" "${path}.nmf" "${path}.scn" "${patterns}")
endforeach()

function(check_variant name body patterns)
    set(path "${SCRATCH}/${name}")
    file(WRITE "${path}.nmf" "script Variant {
        in Begin; in End; in Next; out Fire;
        lifecycle(start: Begin, stop: End);
        reg n: int = 0; reg val: int = 4; reg b: bool = false;
        ${body}
    }\n")
    set(trace "visit 1 0 Begin\nvisit 2 0 Next\nvisit 3 0\nvisit 4 0 Next\nvisit 5 0\n")
    if(ARGC GREATER 3)
        string(APPEND trace "${ARGV3}")
    endif()
    file(WRITE "${path}.scn" "${trace}")
    check_standalone("${name}" "${path}.nmf" "${path}.scn" "${patterns}")
endfunction()
# Different placements distinguish the lexical slot prefix from
# temporaries allocated in reverse statement order.
check_variant("folded-locals"
    "on Next as work { if true && b { emit Fire; }
        let c = 1; let d = 2; if c == d { n = 3; } b = !b; }"
    "let condition = true && b;if condition;let inverted = !b;b = inverted")
check_variant("folded-between"
    "on Next as work { case b { true => { n = 5; } }
        if true && b { emit Fire; } if 3 * 4 == 12 { n = 4; } b = !b; }"
    "case b;let condition = true && b;if condition;n = 4;b = !b")
check_variant("folded-guards"
    "on Next as work { if true && b { emit Fire; } if 1 < 2 { n = 1; }
        if false || b { n = 4; } if 10 / 2 == 5 { n = 3; } b = !b; }"
    "let condition = true && b;let any_match = false [|][|] b;n = 1;n = 4;n = 3;b = !b")
foreach(name IN ITEMS folded-locals folded-between folded-guards)
    set(base "${SCRATCH}/${name}")
    decompile_inline("${base}.nms" "${base}.inline.nmf")
    run(0 "" check "${base}.inline.nmf" "${base}.nms")
endforeach()
reject_edit("${SCRATCH}/folded-locals.inline.nmf" "${SCRATCH}/folded-locals.nms"
            "inverted" "other_value")
reject_edit("${SCRATCH}/folded-between.inline.nmf" "${SCRATCH}/folded-between.nms"
            "n = 4;" "n = 5;")
reject_edit("${SCRATCH}/folded-guards.inline.nmf" "${SCRATCH}/folded-guards.nms"
            "n = 1;" "n = 2;")
reject_edit("${SCRATCH}/folded-guards.inline.nmf" "${SCRATCH}/folded-guards.nms"
            "false || b" "true || b")

# Local names are independent of storage order.
file(READ "${SCRATCH}/folded-locals-standalone.nmf" named)
string(REPLACE "condition" "@GATE@" named "${named}")
string(REPLACE "inverted" "@FLIP@" named "${named}")
function(check_names GATE FLIP)
    string(CONFIGURE "${named}" candidate @ONLY)
    file(WRITE "${SCRATCH}/ordinary-names.nmf" "${candidate}")
    run(0 "" compile --new "${SCRATCH}/ordinary-names.nmf" -o "${SCRATCH}/ordinary-names.nms")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                    "${SCRATCH}/folded-locals.nms" "${SCRATCH}/ordinary-names.nms" COMMAND_ERROR_IS_FATAL ANY)
endfunction()
check_names(gate flip)
check_names(guard_11 negate_3)

# Keep both signed endpoints verbatim, without a new fault path.
check_variant("folded-upper-bound"
    "on Next as work { case b { true => { n = 2147483647; } }
        if true && b { emit Fire; } if 3 * 4 == 12 { n = 2147483646; } b = !b; }"
    "n = 2147483647;n = 2147483646;b = !b")
check_variant("folded-lower-bound"
    "on Next as work { case b { true => { n = -2147483648; } }
        if true && b { emit Fire; } if 3 * 4 == 12 { n = -2147483647; } b = !b; }"
    "n = -2147483648;n = -2147483647;b = !b")
check_variant("descending-edge"
    "on Next as ready { for i in 4..1 step -1 { n += i; emit Fire; } }
     on change(n % 5) as changed { emit Fire; }" "step -1;change\\(")
check_variant("sampled-bound"
    "on Next as ready { for i in 0..(val % 7) { n += 1; emit Fire; } }" "for ;val % 7")
check_variant("state-range"
    "fsm Mode(initial: Idle) { state Idle { on Next as ready {
         for i in 1..4 { n += i; emit Fire; }
     } } }" "fsm ;for ")
check_variant("timer-range"
    "on Next as ready { after cb(0); }
     timer cb: frames { for i in 0..3 { n += 1; emit Fire; } }" "timer ;for ")

# Two inputs also match older frame/message projections. They must not
# erase an early exit or claim a format that cannot read it back.
file(WRITE "${SCRATCH}/frame-exit.nmf" "script Guard {
    in Begin; in End; out Fire;
    lifecycle(start: Begin, stop: End);
    reg b: bool = false;
    on frame as tick { if b { return; } b = true; emit Fire; }
}\n")
file(WRITE "${SCRATCH}/frame-exit.scn" "visit 1 0 Begin\nvisit 2 0\nvisit 3 0\n")
check_standalone("frame-exit" "${SCRATCH}/frame-exit.nmf" "${SCRATCH}/frame-exit.scn" "return")
decompile_inline("${SCRATCH}/frame-exit.nms" "${SCRATCH}/frame-exit.inline.nmf")
run(0 "" check "${SCRATCH}/frame-exit.inline.nmf" "${SCRATCH}/frame-exit.nms")
reject_edit("${SCRATCH}/frame-exit.inline.nmf" "${SCRATCH}/frame-exit.nms" "return;" "emit Fire;")

check_variant("case-remainder"
    "on Next as pick { case n % 3 { 0, 2 => { n += 1; } default => { n += 2; } } emit Fire; }"
    "case n % 3;0, 2 =>;default =>")
check_variant("case-nested"
    "on Next as choose { case n {
        0 => { case b { false => { b = true; emit Fire; } true => { n += 1; } } }
        default => { b = false; }
    } }" "case n;case b;false =>;true =>" "visit 6 0 Next\n")
check_variant("case-negation"
    "on Next as pick { case !b { true => { emit Fire; b = true; } false => { n += 1; } } }"
    "case !b;false =>;true =>")
check_variant("case-shared-tail"
    "on Next as pick { case n {
        0 => { emit Fire; n = 1; return; }
        1 => { n += 1; }
        default => { n = 0; }
    } b = true; }"
    "case n;return;default =>" "visit 6 0 Next\n")
check_variant("case-guard"
    "on Next as pick { case n {
        0 => { if b { return; } n = 1; }
        default => { n = 0; }
    } b = true; emit Fire; }"
    "case n;if b;return" "visit 6 0 Next\n")
check_variant("case-exit"
    "on Next as select { n += 1; case n { 1 => { return; } default => { n += 2; } } emit Fire; }"
    "case n;return")
check_variant("return-after-store"
    "on Next as stepper { if b { n = 2; return; } b = true; emit Fire; }" "n = 2;return")
check_variant("return-nested"
    "on Next as nested { if b { if n == 1 { return; } n = 1; } b = true; emit Fire; }"
    "if n == 1;return" "visit 6 0 Next\n")
check_variant("guard-call"
    "node check: \"NeMoFlow Check Int v1\";
     on Next as verify { if b { return; } call check(actual: val + 1, expected: 5); emit Fire; b = true; }"
    "return;call ;actual: val [+] 1")
check_variant("case-call"
    "node check: \"NeMoFlow Check Int v1\";
     on Next as select { case n {
         0 => { call check(actual: val, expected: 4); n = 1; }
         default => { call check(actual: n, expected: 0); }
     } emit Fire; }" "case n;call ;actual: val;actual: n")
check_variant("pulse-chain"
    "pulse Hop; pulse Reply; Next -> Hop; Hop -> Reply;
     on Reply as receive { n += 1; emit Fire; }"
    "pulse Hop;pulse Reply;Hop -> Reply" "visit 6 0 Reply\n")
check_variant("pulse-delays"
    "pulse Hop;
     Next -> Hop delay visits(3) as Primary;
     Next -> Hop as Also;
     on Hop as receive { emit Fire; }"
    "pulse Hop;current_delay: 3, initial_delay: 3;current_delay: 0, initial_delay: 0" "visit 6 0 Hop\n")
include("${CMAKE_CURRENT_LIST_DIR}/saved_countdowns.cmake")
save_countdowns("${SCRATCH}/pulse-delays.nms" 3 2)
decompile_inline("${SCRATCH}/pulse-delays.nms" "${SCRATCH}/delays.inline.nmf")
reject_edit("${SCRATCH}/delays.inline.nmf" "${SCRATCH}/pulse-delays.nms" "initial_delay: 3" "initial_delay: 4")

# Strict evaluation survives inlining. The first visit succeeds and
# sets the divisor to zero. The second must fail before either commit.
function(check_program name source patterns)
    set(path "${SCRATCH}/${name}")
    file(WRITE "${path}.nmf" "${source}\n")
    # Inputs supply the interpreter oracle only. The engine reads the actual wire.
    file(WRITE "${path}.scn" "${ARGN}visit 1 0 Begin\nvisit 2 0 Next\nvisit 3 0 Next\n")
    check_standalone("${name}" "${path}.nmf" "${path}.scn" "${patterns}")
endfunction()

check_program("folded-argument" [=[
script Strict {
    in Begin; in End; in Next; out Fire;
    lifecycle(start: Begin, stop: End);
    reg n: int = 0; reg val: int = 2; reg stamp: int = 0;
    on Next as work { update { stamp = 17; n = First(-9, 10 / val); } val = 0; emit Fire; }
}
operation First { (x: int, y: int) -> int = x; }
]=] "operation ;update ;[-]9, 10 / val")
check_program("strict-guard" [=[
script Guard {
    in Begin; in End; in Next; out Fire;
    lifecycle(start: Begin, stop: End);
    reg val: int = 2;
    on Next as work { if val == 0 || Check(10 / val) { emit Fire; } val = 0; }
}
operation Check { (x: int) -> bool = x > 2; }
]=] "operation ;val == 0 [|][|] .*10 / val")
check_program("guarded-fault" [=[
script Guard {
    in Begin; in End; in Next; out Fire;
    lifecycle(start: Begin, stop: End);
    reg val: int = 2; reg good: bool = true;
    on Next as work { if good || val != 10 / 0 { emit Fire; } good = false; }
}
]=] "good [|][|] val == 10 / 0")
# Unconditional arithmetic failures preserve the actual operator and literal
# operands in native guards, including otherwise indistinguishable faults.
foreach(kind IN ITEMS division remainder add sub multiply negate time-add)
    if(kind STREQUAL "division")
        set(expression "23 / 0")
        set(pattern "23 / 0")
    elseif(kind STREQUAL "remainder")
        set(expression "-2147483648 % -1")
        set(pattern "2147483648 % -1")
    elseif(kind STREQUAL "add")
        set(expression "2147483647 + 1")
        set(pattern "2147483647 [+] 1")
    elseif(kind STREQUAL "sub")
        set(expression "-2147483648 - 1")
        set(pattern "2147483648 - 1")
    elseif(kind STREQUAL "multiply")
        set(expression "2147483647 * 2")
        set(pattern "2147483647 [*] 2")
    elseif(kind STREQUAL "time-add")
        set(expression "3e38ms + 3e38ms")
        set(pattern "ms [+] .*ms")
    else()
        set(expression "-(-2147483648)")
        set(pattern "2147483648")
    endif()
    check_program("literal-fault-${kind}" "script ConstantFault {
        in Begin; in End; in Next; out Fire;
        lifecycle(start:Begin,stop:End);
        on Next as run { let _ = ${expression}; }
    }" "${pattern}")
endforeach()

check_program("lazy-choice" [=[
script Choice {
    in Begin; in End; in Next; out Fire;
    lifecycle(start: Begin, stop: End);
    pin matched: bool from Which; pout number: int = 1;
    wire Selected: int = number > 0 ? number : 1;
    wire Which: bool = Selected == 1;
    on Next as work { if matched { emit Fire; } number = -number; }
}
]=] "wire ;[?] number : 1;-> matched;if matched" "input matched 1\n")

file(STRINGS "${list}" executed)
list(FILTER executed INCLUDE REGEX "-standalone[.]scn")
list(LENGTH executed detached)
if(detached LESS 84)
    message(FATAL_ERROR "Only ${detached} detached scripts queued for interpreter comparison")
endif()
message(STATUS "Detached ordinary source: ${detached} byte-exact first builds")
execute_process(COMMAND "${RUNTIME}" "${DATA_DIR}" "${SCRATCH}/run" "${list}" COMMAND_ERROR_IS_FATAL ANY)
file(STRINGS "${renamed_dir}/scripts.list" renamed_scripts)
list(LENGTH renamed_scripts renamed_count)
if(NOT renamed_count EQUAL detached)
    message(FATAL_ERROR "Missing renamed programs")
endif()
message(STATUS "Renamed locals: ${renamed_count} byte-exact first builds")
execute_process(COMMAND "${RUNTIME}" "${DATA_DIR}" "${renamed_dir}/run" "${renamed_dir}/scripts.list"
                COMMAND_ERROR_IS_FATAL ANY)
