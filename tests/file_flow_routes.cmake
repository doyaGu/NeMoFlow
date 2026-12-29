include("${CMAKE_CURRENT_LIST_DIR}/file_graph_cases.cmake")

# For the detached lift, neither the original graph nor a sidecar is supplied.
function(lift name)
    run(decompile --lift short.nms -o lift.nmf)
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
set(five "link Go -> a.in[0]; link a.out[0] -> Other; link a.out[0] -> t.in[0];
    link a.out[0] -> b.in[0]; link b.out[0] -> Done;")
equivalent(fork "flow Go -> a; flow a -> [b,t,Other]; flow b -> Done;" "${five}")
lift(fork)
equivalent(spellings [=[flow Go -> a; flow a.out["Out 0"] -> b; flow a.out[0] -> [t,Other]; flow b -> Done;]=] "${five}")
equivalent(mixed "flow Go -> a; flow a -> b; link a.out[0] -> t.in[0]; flow a -> Other; flow b -> Done;" "${five}")
equivalent(grouped "flow [Go, Alt] -> a -> b -> [Done, Other];"
    "link Go -> a.in[0]; link Alt -> a.in[0]; link a.out[0] -> b.in[0];
     link b.out[0] -> Other; link b.out[0] -> Done;")
equivalent(product "flow [Go, Alt] -> [a, b];"
    "link Go -> b.in[0]; link Go -> a.in[0]; link Alt -> b.in[0]; link Alt -> a.in[0];")
equivalent(generated "generate lane for i in 0..2 {node n: Nop; flow Go -> n;}"
    "generate lane for i in 0..2 {node n: Nop;} link Go -> lane[1].n.in[0]; link Go -> lane[0].n.in[0];")
equivalent(graph "graph g { in A; out B; flow A -> B; } flow Go -> g -> Done;"
    "graph g { in A; out B; link A -> B; } link Go -> g.in[0]; link g.out[0] -> Done;")
equivalent(singlePortLinks
    "link later = Go -> a {current_delay: 1, initial_delay: 2};
     enqueue a -> b; dispatch a.out[0] -> Other; link b -> Done;"
    "link later = Go -> a.in[0] {current_delay: 1, initial_delay: 2};
     link a.out[0] -> b.in[0]; link a.out[0] -> Other; link b.out[0] -> Done;")
lift(singlePortLinks)
equivalent(onlyLinks "link Go -> a; link a -> Done;" "link Go -> a.in[0]; link a.out[0] -> Done;")
reject(linkMulti "link t -> Done;" "one pulse output")
reject(queueMulti "enqueue t -> Done; dispatch t -> Other;" "one pulse output")
reject(linkNoInput "graph g { out Ok; } link Go -> g;" "one pulse input")
set(door [=[graph door { in open; in "close door"; out closed; out opened; }]=])
equivalent(actions [=[graph door { in open; in "close door"; out closed; out opened; }
    flow Go -> door.open; flow Alt -> door."close door";
    enqueue door.opened -> a; dispatch door.opened -> b;
    link next = door.closed -> Done {current_delay: 1, initial_delay: 2};]=]
    "${door} link Go -> door.in[0]; link Alt -> door.in[1];
     link door.out[1] -> a.in[0]; link door.out[1] -> b.in[0];
     link next = door.out[0] -> Done {current_delay: 1, initial_delay: 2};")
equivalent(events "${door} local ready: bool; flow on door.closed as reopen { if ready { emit door.open; } }"
    "${door} local ready: bool; node reopen: \"Binary Switch\"(ready); flow door.out[0] -> reopen; flow reopen.out[\"True\"] -> door.in[0];")
reject(wrongInput "${door} flow Go -> door.closed;" "pulse input")
reject(wrongOutput "${door} flow door.open -> Done;" "pulse output")
reject(sameLabel "${door} flow [door.closed,door.out[0]] -> Done;" "Repeated pulse")
equivalent(pulseAliases [=[node latch: "Binary Memory" with {
        in "In 0" as enable; in "In 1" as disable; out "Out 0" as enabled; out "Out 1" as disabled;
    }
    flow Go -> latch.enable; link Alt -> latch.in["disable"];
    enqueue latch.enabled -> a; dispatch latch.enabled -> b;
    link later = latch.disabled -> Done {current_delay: 1, initial_delay: 1};]=]
    [=[node latch: "Binary Memory"; flow Go -> latch.in[0]; flow Alt -> latch.in[1];
    link latch.out[0] -> a; link latch.out[0] -> b;
    link later = latch.out[1] -> Done {current_delay: 1, initial_delay: 1};]=])
equivalent(extraLane [=[node n: Nop with { add in again as repeatInput; }
    flow Go -> n.repeatInput;]=]
    "node n: Nop with { add in again; } flow Go -> n.in[1];")
reject(samePulse [=[node n: Nop with { in "In 0" as activate; }
    flow Go -> [n.activate,n.in[0]];]=] "Repeated pulse")
reject(aliasTwice [=[node m: "Binary Memory" with { in "In 0" as setIt; in "In 1" as setIt; }]=]
    "Duplicate pulse name")
reject(shadowLabel [=[node m: "Binary Memory" with { in "In 0" as "In 1"; }]=] "Duplicate pulse name")
reject(fakeInput [=[node m: "Binary Memory" with { in missing as enable; }]=] "has no input pulse")
reject(notLoop "flow Go -> a loops;" "nothing 'a' starts leads back")
reject(unmarked "flow Go -> a; flow a -> b; flow b -> a;" "E_FLOW_ZERO_DELAY")
equivalent(feedback "flow Go -> a; flow a -> b; flow b -> a loops;")
reject(multi "flow t -> Done;" "one pulse output")
reject(duplicate [=[flow [a.out[0], a.out["Out 0"]] -> b;]=] "Repeated pulse")
reject(duplicateIn "flow Go -> [a,a.in[0]];" "Repeated pulse")
reject(badIndex "flow Go -> a.in[1];" "out-of-range")
reject(direction "flow Done -> Go;" "graph pulse")
reject(relay "pulse p; flow Go -> p;" "internal pulse")
reject(otherStart "flow Go -> a -> b; link Alt -> a.in[0];" "exclusive start")
reject(otherReader "flow Go -> a -> b; flow a -> Done;" "exclusive start")
reject(listener "flow Go -> a -> Done; on a.out[0] as seen {emit Other;}" "exclusive start")
reject(thenStart "flow Go -> a; on Alt as run {emit a.in[0] then out[0] {emit Done;}}" "exactly one start")
reject(thenReader "flow a -> Done; on Alt as run {emit a.in[0] then out[0] {emit Other;}}" "no other reader")
reject(thenCapture "on Go as run {let x = true; emit a.in[0] then out[0] {if x {emit Done;}}}" "cannot read")

set(pre "in Go; in Alt; local x: int = 7; local y: int;
         node copy: Identity(2) as saved writes x; node peek: Identity(x) writes y;")
equivalent(causal "flow Go -> copy -> peek;" "link Go -> copy.in[0]; link copy.out[0] -> peek.in[0];")
reject(parallel "flow Go -> [copy, peek];" "Pulse conflict.*access 'x'")
reject(overlap "flow [Go, Alt] -> copy; flow Alt -> peek;" "Pulse conflict on 'Alt'")
reject(explicit "flow Go -> copy; link Go -> peek.in[0];" "Pulse conflict")
# Explicit queues drain as one native dispatch. They retain their physical
# slots when interleaved, and never absorb independent immediate consumers.
equivalent(interleaved "node a: Nop; node b: Nop;
    enqueue Go -> a.in[0]; enqueue Alt -> b.in[0];
    dispatch Go -> b.in[0]; dispatch Alt -> a.in[0];"
    "node a: Nop; node b: Nop;
    link Go -> a.in[0]; link Alt -> b.in[0]; link Go -> b.in[0]; link Alt -> a.in[0];")
set(queue "enqueue Go -> copy.in[0]; dispatch Go -> peek.in[0];")
equivalent(serial "${queue}")
reject(unclosed "enqueue Go -> copy.in[0];" "Unfinished enqueue")
reject(wrongSource "enqueue Go -> copy.in[0]; dispatch Alt -> peek.in[0];" "preceding enqueue")
reject(duplicateClose "${queue} dispatch Go -> Alt;" "resolved pulse ports")
reject(afterClose "node n: Nop; ${queue} dispatch Go -> n.in[0];" "already closed")
reject(mixed "node n: Nop; ${queue} flow Go -> n;" "cannot mix")
reject(earlyMixed "node n: Nop; link Go -> n.in[0]; ${queue}" "cannot mix")
reject(aliased [=[node n: Nop; node a: Nop;
    enqueue n.out[0] -> copy.in[0]; dispatch n.out["Out 0"] -> peek.in[0];
    link n.out["Out 0"] -> a.in[0];]=] "cannot mix")
reject(data "enqueue x -> peek.pin[0];" "resolved pulse ports")
reject(handlerQueue "${queue} on Alt as run {let read = x;}" "closed structural script")
reject(queuedDelay "enqueue wait = Go -> copy.in[0] {current_delay: 1, initial_delay: 1};"
       "anonymous immediate")
reject(outerFork "node a: Nop; node read: Identity(x) writes y;
    flow Go -> [a, read]; enqueue a.out[0] -> copy.in[0]; dispatch a.out[0] -> peek.in[0];" "Pulse conflict")
reject(relayed "pulse p; link Go -> p; link p -> copy.in[0]; flow Go -> peek;" "Pulse conflict")
reject(descendant "node a: Nop; flow Go -> [copy, a]; flow a -> peek;" "Pulse conflict")
reject(alias "node read: Identity(saved) writes y; flow Go -> [copy,read];" "access 'pOut 0'")
reject(lazy "wire w: int = x + 1; node read: Identity(w) writes y; flow Go -> [copy,read];" "access 'x'")
equivalent(deadArm "wire w: int = false ? x : 1; node r: Identity(w) writes y; flow Go -> [copy,r];")
equivalent(deadRHS [=[wire w: bool = true || (x > 1);
    node r: "Binary Switch" with {pin Condition: bool = w;} flow Go -> [copy,r];]=])
reject(qualifiedWrite "graph g(inout dest: int = y) {in Start; export inout local dst: int; node a: Identity(dst) writes dest; flow Start -> a;}
    node b: Identity(1) writes g.dst; flow Go -> [g,b];" "access 'dst'")
reject(qualifiedRead "graph g {in Start; export local dst: int; node a: Identity(3) writes dst; flow Start -> a;}
    node b: Identity(g.dst) writes y; flow Go -> [g,b];" "access 'dst'")
reject(transitive "graph g {in Start; pout res: int; node a: Identity(3) writes res; flow Start -> a;}
    link g.pout[0] -> x; flow Go -> [g,peek];" "access 'x'")
reject(exposed "graph g {in Start; node a: Identity(3) with {pin[0]: int;}
    expose a.pout[0] as pout res; flow Start -> a;} link g.pout[0] -> x; flow Go -> [g,peek];" "access 'x'")
reject(writers "node reset: Identity(0) writes x; flow Go -> [copy,reset];" "access 'x'")
set(wait "link wait = Go -> copy.in[0] {current_delay: 1, initial_delay: 1};")
equivalent(delayed "${wait} flow Go -> peek;" "${wait} link Go -> peek.in[0];")
reject(immediate "link wait = Go -> copy.in[0] {current_delay: 1, initial_delay: 0}; flow Go -> peek;" "Pulse conflict")
equivalent(disjoint "node t: Test; flow Go -> t; flow t.out[0] -> copy; flow t.out[1] -> peek;"
    "node t: Test; link Go -> t.in[0]; link t.out[0] -> copy.in[0]; link t.out[1] -> peek.in[0];")

reject(postEmit "on Go as run {emit copy.in[0]; let q = x;}" "Pulse conflict.*access 'x'")
reject(backEdge "on Go as run {for i in 0..2 {let q = x; emit copy.in[0];}}" "Pulse conflict")
equivalent(oneTrip "on Go as run {for i in 0..1 {let q = x; emit copy.in[0];}}")
equivalent(emptyLoop "on Go as run {for i in 0..0 {emit copy.in[0];} let q = x;}")
equivalent(unselected "on Go as run {case (0) {1: {emit copy.in[0];} default: {}} let q = x;}")
reject(coemit "on Go as run {emit copy.in[0]; emit peek.in[0];}" "Pulse conflict")
reject(indirect "pulse p; link p -> copy.in[0]; on Go as run {emit p; let q = x;}" "Pulse conflict")
reject(join "on Go as run {if x == 2 {emit copy.in[0];} let q = x;}" "Pulse conflict")
reject(handler "flow Go -> copy; on any(Go, Alt) as run {let q = x;}" "Pulse conflict on 'Go'")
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
    run(compile lift.nmf short.nms -o readable.nms)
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
    flow Go -> work;
    flow work {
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
    flow [Go, Alt] -> work;
    flow work {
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
exercise(pending "${pick} flow Go -> [work.in[0], work.in[1]];")
exercise(again "@[priority: 9] ${pick} node n: Nop; flow Go -> [n, work.in[0]]; flow n -> work.in[1];")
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
    flow Go -> work -> Done;
]=])

# In a base-backed lift the reconstructed node body is part of the proof.
file(READ "${SCRATCH}/lift.nmf" failure)
string(REPLACE "int = 9 writes" "int = 8 writes" changed "${failure}")
file(WRITE "${SCRATCH}/lift.nmf" "${changed}")
execute_process(COMMAND ${tool} compile lift.nmf short.nms -o modified.nms
    WORKING_DIRECTORY "${SCRATCH}" RESULT_VARIABLE status ERROR_VARIABLE error)
if(status EQUAL 0 OR NOT error MATCHES "E_FLOW_PRECONDITION.*node work")
    message(FATAL_ERROR "Modified Identity output escaped the slot proof: ${error}")
endif()
