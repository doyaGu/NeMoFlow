include("${CMAKE_CURRENT_LIST_DIR}/file_graph_cases.cmake")

# For the detached lift, neither the original graph nor a sidecar is supplied.
function(lift name)
    run(decompile --objects --lift short.nms -o lift.nmf)
    file(READ "${SCRATCH}/lift.nmf" text)
    string(REGEX REPLACE "^// nmf raw sidecar sha256: [a-f0-9]+\n" "" text "${text}")
    file(WRITE "${SCRATCH}/detached.nmf" "${text}")
    run(compile --new detached.nmf -o detached.nms)
    file(SHA256 "${SCRATCH}/short.nms" original)
    file(SHA256 "${SCRATCH}/detached.nms" lifted)
    if(NOT original STREQUAL lifted)
        message(FATAL_ERROR "${name}: detached lift changed physical graph")
    endif()
endfunction()

set(pre "in Go; in Alt; out Done; out Other; node a: Nop; node b: Nop; node t: Test;")
set(five "Go -> a.in[0]; a.out[0] -> b.in[0]; a.out[0] -> t.in[0];
    a.out[0] -> Other; b.out[0] -> Done;")
equivalent(fork "Go -> a; a -> [b,t,Other]; b -> Done;" "${five}")
lift(fork)
equivalent(spellings [=[Go -> a; a.out["Out 0"] -> b; a.out[0] -> [t,Other]; b -> Done;]=] "${five}")
equivalent(mixed "Go -> a; a -> b; a.out[0] -> t.in[0]; a -> Other; b -> Done;" "${five}")
equivalent(grouped "[Go, Alt] -> a -> b -> [Done, Other];"
    "Go -> a.in[0]; Alt -> a.in[0]; a.out[0] -> b.in[0];
     b.out[0] -> Done; b.out[0] -> Other;")
equivalent(product "[Go, Alt] -> [a, b];"
    "Go -> a.in[0]; Go -> b.in[0]; Alt -> a.in[0]; Alt -> b.in[0];")
equivalent(generated "generate lane for i in 0..2 {node n: Nop; Go -> n;}"
    "generate lane for i in 0..2 {node n: Nop;} Go -> lane[0].n.in[0]; Go -> lane[1].n.in[0];")
equivalent(graph "graph g { in A; out B; A -> B; } Go -> g -> Done;"
    "graph g { in A; out B; A -> B; } Go -> g.in[0]; g.out[0] -> Done;")
equivalent(singlePortLinks
    "Go -> a delay visits(2) as later;
     a -> b; a.out[0] -> Other; b -> Done;"
    "Go -> a.in[0] delay visits(2) as later;
     a.out[0] -> b.in[0]; a.out[0] -> Other; b.out[0] -> Done;")
lift(singlePortLinks)
equivalent(onlyLinks "Go -> a; a -> Done;" "Go -> a.in[0]; a.out[0] -> Done;")
reject(linkMulti "t -> Done;" "one pulse output")
reject(queueMulti "t -> Done; t -> Other;" "one pulse output")
reject(linkNoInput "graph g { out Ok; } Go -> g;" "one pulse input")
set(door [=[graph door { in open; in "close door"; out closed; out opened; }]=])
equivalent(actions [=[graph door { in open; in "close door"; out closed; out opened; }
    Go -> door.open; Alt -> door."close door";
    door.opened -> a; door.opened -> b;
    door.closed -> Done delay visits(2) as next;]=]
    "${door} Go -> door.in[0]; Alt -> door.in[1];
     door.out[1] -> a.in[0]; door.out[1] -> b.in[0];
     door.out[0] -> Done delay visits(2) as next;")
equivalent(events "${door} local ready: bool; node reopen: \"Binary Switch\"(ready); door.closed -> reopen; reopen.True -> door.open;"
    "${door} local ready: bool; node reopen: \"Binary Switch\"(ready); door.out[0] -> reopen; reopen.out[\"True\"] -> door.in[0];")
reject(wrongInput "${door} Go -> door.closed;" "pulse input")
reject(wrongOutput "${door} door.open -> Done;" "pulse output")
reject(sameLabel "${door} [door.closed,door.out[0]] -> Done;" "Repeated pulse")
equivalent(pulseAliases [=[node latch: "Binary Memory" with {
        in "In 0" as enable; in "In 1" as disable; out "Out 0" as enabled; out "Out 1" as disabled;
    }
    Go -> latch.enable; Alt -> latch.in["disable"];
    latch.enabled -> a; latch.enabled -> b;
    latch.disabled -> Done delay visits(1) as later;]=]
    [=[node latch: "Binary Memory"; Go -> latch.in[0]; Alt -> latch.in[1];
    latch.out[0] -> a; latch.out[0] -> b;
    latch.out[1] -> Done delay visits(1) as later;]=])
equivalent(extraLane [=[node n: Nop with { add in again as repeatInput; }
    Go -> n.repeatInput;]=]
    "node n: Nop with { add in again; } Go -> n.in[1];")
reject(samePulse [=[node n: Nop with { in "In 0" as activate; }
    Go -> [n.activate,n.in[0]];]=] "Repeated pulse")
reject(aliasTwice [=[node m: "Binary Memory" with { in "In 0" as setIt; in "In 1" as setIt; }]=]
    "Duplicate pulse name")
reject(shadowLabel [=[node m: "Binary Memory" with { in "In 0" as "In 1"; }]=] "Duplicate pulse name")
reject(fakeInput [=[node m: "Binary Memory" with { in missing as enable; }]=] "has no input pulse")
reject(notLoop "Go -> a loops;" "nothing 'a' starts leads back")
reject(unmarked "Go -> a; a -> b; b -> a;" "E_FLOW_ZERO_DELAY")
equivalent(feedback "Go -> a; a -> b; b -> a loops;")
reject(multi "t -> Done;" "one pulse output")
reject(duplicate [=[[a.out[0], a.out["Out 0"]] -> b;]=] "Repeated pulse")
reject(duplicateIn "Go -> [a,a.in[0]];" "Repeated pulse")
reject(badIndex "Go -> a.in[1];" "out-of-range")
reject(direction "Done -> Go;" "graph pulse")
equivalent(relay "pulse p; Go -> p; p -> Done;" "pulse p; Go -> p; p -> Done;")
reject(otherStart "Go -> a -> b; Alt -> a.in[0];" "exclusive start")
reject(otherReader "Go -> a -> b; a -> Done;" "exclusive start")
reject(listener "Go -> a -> Done; on a.out[0] as seen {emit Other;}" "exclusive start")
reject(thenStart "Go -> a; on Alt as run {emit a.in[0] then out[0] {emit Done;}}" "exactly one start")
reject(thenReader "a -> Done; on Alt as run {emit a.in[0] then out[0] {emit Other;}}" "no other reader")
reject(thenCapture "on Go as run {let x = true; emit a.in[0] then out[0] {if x {emit Done;}}}" "cannot read")

set(pre "in Go; in Alt; local x: int = 7; local y: int;
         node copy: Identity(2) as saved writes x; node peek: Identity(x) writes y;")
equivalent(causal "Go -> copy -> peek;" "Go -> copy.in[0]; copy.out[0] -> peek.in[0];")
reject(parallel "Go -> [copy, peek];" "Pulse conflict.*access 'x'")
reject(overlap "[Go, Alt] -> copy; Alt -> peek;" "Pulse conflict on 'Alt'")
reject(explicit "Go -> copy; Go -> peek.in[0];" "Pulse conflict")
# Explicit activation orders name all immediate destinations. They must
# preserve interleaving with other sources and cannot imply completion.
equivalent(interleaved "node a: Nop; node b: Nop;
    Go -> a; Alt -> b; Go -> b; Alt -> a;
    activation Go: a < b; activation Alt: b < a;"
    "node a: Nop; node b: Nop;
    Go -> b; Alt -> a; Go -> a; Alt -> b;")
set(queue "Go -> [copy, peek]; activation Go: copy < peek;")
equivalent(serial "Go -> copy; Go -> peek; activation Go: copy < peek;" "${queue}")
reject(unclosed "Go -> copy; activation Go: copy < peek;" "immediate")
reject(wrongSource "Go -> copy; Alt -> peek; activation Go: copy < peek;" "immediate")
reject(duplicateClose "${queue} activation Go: copy < peek;" "activation")
reject(afterClose "node n: Nop; ${queue} Go -> n;" "omitted")
reject(earlyMixed "node n: Nop; Go -> n; ${queue}" "omitted")
reject(aliased [=[node n: Nop; node a: Nop;
    n.out[0] -> copy.in[0]; n.out["Out 0"] -> peek.in[0];
    activation n: copy < peek; n.out["Out 0"] -> a.in[0];]=] "omitted")
reject(data "x -> peek.pin[0];" "Use named")
reject(handlerQueue "${queue} on Alt as run {let read = x;}" "Pulse conflict")
reject(queuedDelay "Go -> copy; Go -> peek delay visits(1); activation Go: copy < peek;" "immediate")
reject(outerFork "node a: Nop; node read: Identity(x) writes y;
    Go -> [a, read]; a.out[0] -> copy.in[0]; a.out[0] -> peek.in[0];" "Pulse conflict")
reject(relayed "pulse p; Go -> p; p -> copy.in[0]; Go -> peek;" "Pulse conflict")
reject(descendant "node a: Nop; Go -> [copy, a]; a -> peek;" "Pulse conflict")
reject(alias "node read: Identity(saved) writes y; Go -> [copy,read];" "access 'pOut 0'")
reject(lazy "wire w: int = x + 1; node read: Identity(w) writes y; Go -> [copy,read];" "access 'x'")
equivalent(deadArm "wire w: int = false ? x : 1; node r: Identity(w) writes y; Go -> [copy,r];")
equivalent(deadRHS [=[wire w: bool = true || (x > 1);
    node r: "Binary Switch" with {pin Condition: bool from w;} Go -> [copy,r];]=])
reject(qualifiedWrite "graph g(inout dest: int = y) {in Start; export inout local dst: int; node a: Identity(dst) writes dest; Start -> a;}
    node b: Identity(1) writes g.dst; Go -> [g,b];" "access 'dst'")
reject(qualifiedRead "graph g {in Start; export local dst: int; node a: Identity(3) writes dst; Start -> a;}
    node b: Identity(g.dst) writes y; Go -> [g,b];" "access 'dst'")
reject(transitive "graph g with (pout[0]: writes x) {in Start; pout res: int; node a: Identity(3) writes res; Start -> a;}
    Go -> [g,peek];" "access 'x'")
reject(exposed "graph g with (pout[0]: writes x) {in Start; node a: Identity(3) with {pin[0]: int;}
    expose a.pout[0] as pout res; Start -> a;} Go -> [g,peek];" "access 'x'")
reject(writers "node reset: Identity(0) writes x; Go -> [copy,reset];" "access 'x'")
set(wait "Go -> copy.in[0] delay visits(1) as wait;")
reject(delayed "${wait} Go -> peek;" "Pulse conflict on delayed")
reject(immediate "Go -> copy.in[0] as wait; Go -> peek;" "Pulse conflict")
equivalent(disjoint "node t: Test; Go -> t; t.out[0] -> copy; t.out[1] -> peek;"
    "node t: Test; Go -> t.in[0]; t.out[0] -> copy.in[0]; t.out[1] -> peek.in[0];")

reject(postEmit "on Go as run {emit copy.in[0]; let q = x;}" "Pulse conflict.*access 'x'")
reject(backEdge "on Go as run {for i in 0..2 {let q = x; emit copy.in[0];}}" "Pulse conflict")
equivalent(oneTrip "on Go as run {for i in 0..1 {let q = x; emit copy.in[0];}}")
equivalent(emptyLoop "on Go as run {for i in 0..0 {emit copy.in[0];} let q = x;}")
equivalent(unselected "on Go as run {case (0) {1 => {emit copy.in[0];} default => {}} let q = x;}")
reject(coemit "on Go as run {emit copy.in[0]; emit peek.in[0];}" "Pulse conflict")
reject(indirect "pulse p; p -> copy.in[0]; on Go as run {emit p; let q = x;}" "Pulse conflict")
reject(join "on Go as run {if x == 2 {emit copy.in[0];} let q = x;}" "Pulse conflict")
reject(handler "Go -> copy; on any(Go, Alt) as run {let q = x;}" "Pulse conflict")
reject(latched "on Go as run {y = 1; emit copy.in[0];} on copy.out[0] as next {let q = y;}" "without ordering")
equivalent(continuation "on Go as run {emit copy.in[0] then out[0] {let q = x;}}"
    "on Go as run {emit copy.in[0];} on copy.out[0] as next {let q = x;}")
set(exclusive "on Go as run {if x == 2 {emit copy.in[0];} else {emit peek.in[0];}}")
equivalent(arms "${exclusive}")
set(early "on Go as run {if x == 2 {emit copy.in[0]; return;} let q = x;}")
equivalent(exit "${early}")

foreach(stem IN ITEMS ordered-dispatch timer-slots-cycle)
    run(compile --new "${CMAKE_CURRENT_LIST_DIR}/scenarios/${stem}.nmf" -o short.nms)
    lift("${stem}")
    file(READ "${SCRATCH}/detached.nmf" restored)
    # A timer order already implied by declaration order leaves no distinct edge.
    if(NOT restored MATCHES "timer " OR
       (stem STREQUAL "ordered-dispatch" AND NOT restored MATCHES "order ") OR
       (stem STREQUAL "timer-slots-cycle" AND NOT restored MATCHES "on relay.out"))
        message(FATAL_ERROR "${stem}: dispatch did not lift back to source")
    endif()
endforeach()

# Run the same probes on the creation graph and the two reloaded exports.
function(exercise name source)
    equivalent("${name}" "${source}")
    lift("${name}")
    run(decompile --lift --inline-raw short.nms -o anchored.nmf)
    run(compile anchored.nmf short.nms -o readable.nms)
    file(SHA256 "${SCRATCH}/short.nms" original)
    foreach(form IN ITEMS short back readable detached)
        file(SHA256 "${SCRATCH}/${form}.nms" rebuilt)
        if(NOT rebuilt STREQUAL original)
            message(FATAL_ERROR "${name}: ${form} changed the graph")
        endif()
        execute_process(COMMAND "${DISPATCH_TEST}" "${DATA_DIR}" "${form}.nms" ordinary "${name}"
            WORKING_DIRECTORY "${SCRATCH}" COMMAND_ERROR_IS_FATAL ANY)
    endforeach()
endfunction()

set(pre "in Go; local choice: int; local total: int = 7;")
exercise(menu [=[
    node work: "Switch On Parameter"(choice, [0, 1, 2, 3, 4]);
    node a: Identity(10) writes total;
    node b: Identity(11) writes total;
    node c: Identity(12) writes total;
    node d: Identity(13) writes total;
    node e: Identity(14) writes total;
    Go -> work;
    work -> {
        case 0 -> a;
        case 1 -> b;
        case 2 -> c;
        case 3 -> d;
        case 4 -> e;
        default -> _;
    }
]=])
exercise(gameplay [=[
    in Alt;
    node work: "Switch On Parameter"(choice, [1, 2]);
    node a: Identity(10) writes total;
    node b: Identity(11) writes total;
    node c: Identity(12) writes total;
    node join: Nop with {add in "In 1"; add in "In 2";}
    Go -> work;
    work -> {
        case 1 -> b -> join.in[1];
        case 2 -> c -> join.in[2];
        default -> a -> join.in[0];
    }
]=])
set(pre "in Go; local total: int = 7;")
set(pick [=[node work: "Parameter Selector" with {
    pin "pIn 0": int = 11; pin "pIn 1": int = 22;
    pout Selected: int writes total;
}]=])
exercise(pending "${pick} Go -> [work.in[0], work.in[1]];")
exercise(again "@[priority: 9] ${pick} node n: Nop; Go -> [n, work.in[0]]; n -> work.in[1];")
# A handler may observe initialized storage after Out. It must see the
# old 7 rather than the node's saved 9 or an invented successful copy.
set(pre "in Go; out Done; local total: int = 7; local seen: int = 4;")
exercise(follow [=[
    node work: Identity {in In; out Out; pin "pIn 0": int; pout "pOut 0": int = 9 writes total;}
    on Go as run {emit work.in[0] then out[0] {seen = total; emit Done;}}
]=])
file(READ "${SCRATCH}/detached.nmf" split)
if(NOT split MATCHES "on work.out" OR split MATCHES "then out")
    message(FATAL_ERROR "An independent outlet handler was lost or fused without evidence")
endif()
set(pre "in Go; local total: int = 7;")
exercise(failure [=[
    out Done;
    node work: Identity {in In; out Out; pin "pIn 0": int; pout "pOut 0": int = 9 writes total;}
    Go -> work -> Done;
]=])

# In a base-backed lift the reconstructed node body is part of the proof.
file(READ "${SCRATCH}/anchored.nmf" failure)
string(REPLACE "int = 9 writes" "int = 8 writes" changed "${failure}")
file(WRITE "${SCRATCH}/lift.nmf" "${changed}")
execute_process(COMMAND ${tool} compile lift.nmf short.nms -o modified.nms
    WORKING_DIRECTORY "${SCRATCH}" RESULT_VARIABLE status ERROR_VARIABLE error)
if(status EQUAL 0 OR NOT error MATCHES "E_FLOW_PRECONDITION.*node work")
    message(FATAL_ERROR "Modified Identity output escaped the slot proof: ${error}")
endif()
