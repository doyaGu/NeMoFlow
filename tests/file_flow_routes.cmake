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
