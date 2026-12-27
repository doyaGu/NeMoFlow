file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT error MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

function(saved_cycle source base length uses_delayer)
    execute_process(COMMAND "${CLI}" check "${source}" "${base}" --format json
        RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not check saved control paths in ${base}\n${report}${error}")
    endif()
    string(JSON count LENGTH "${report}" control_cycles)
    if(length EQUAL 0 AND count EQUAL 0)
        return()
    endif()
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "Expected one saved control cycle in ${base}\n${report}${error}")
    endif()
    string(JSON actual GET "${report}" control_cycles 0 uses_delayer)
    string(JSON path LENGTH "${report}" control_cycles 0 port_file_ids)
    math(EXPR last "${path} - 1")
    string(JSON first_id GET "${report}" control_cycles 0 port_file_ids 0)
    string(JSON last_id GET "${report}" control_cycles 0 port_file_ids ${last})
    if(NOT path EQUAL length OR NOT actual STREQUAL uses_delayer OR
       NOT first_id EQUAL last_id OR first_id EQUAL 0)
        message(FATAL_ERROR "Wrong same-frame control path in ${base}\n${report}${error}")
    endif()
endfunction()

set(source "${SCRATCH}/edges.nmf")
set(seed "${SCRATCH}/edges.seed.nms")
set(base "${SCRATCH}/edges.nms")
set(exported "${SCRATCH}/edges.back.nmf")
set(rebuilt "${SCRATCH}/edges.again.nms")
file(WRITE "${source}" [=[
script Edges on none {
    in Start;
    in Tick;
    out Done;
    out Spent;
    out Spare;
    link Start -> Done;
    link Start -> Spent;
    link Tick -> Done;
    link Tick -> Spent;
    link Start -> Spare;
}
]=])
run_cli(0 "" compile --new "${source}" -o "${seed}")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${seed}" "${base}"
    RESULT_VARIABLE result OUTPUT_VARIABLE edge_ids OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not prepare parallel and delayed edges: ${result}")
endif()
list(GET edge_ids 0 parallel_first)
list(GET edge_ids 1 parallel_second)
list(GET edge_ids 2 initial)
list(GET edge_ids 3 current)
# A link that waits is named after its frames, one beside another now.
function(link_line out id name from to current_delay initial_delay)
    set(${out} "    @[file_id: ${id}] link ${name} = ${from} -> ${to} { current_delay: ${current_delay}, initial_delay: ${initial_delay} };" PARENT_SCOPE)
endfunction()
link_line(first "${parallel_first}" now Start Done 0 0)
link_line(second "${parallel_second}" now_2 Start Done 0 0)
link_line(initial_only "${initial}" wait7 Tick Done 0 7)
link_line(current_only "${current}" now_3 Tick Spent 2 0)

run_cli(0 "" decompile "${base}" -o "${exported}")
file(READ "${exported}" actual)
file(SHA256 "${base}" base_sha)
set(expected "@[file_id: 1, base_sha256: \"${base_sha}\"]\n")
string(APPEND expected "script Edges on none {\n"
    "    in Start;\n    in Tick;\n    out Done;\n    out Spent;\n    out Spare;\n"
    "${first}\n${second}\n${initial_only}\n${current_only}\n    link Start -> Spare;\n}\n\n")
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Expected named links in saved order with both delays. Got\n${actual}")
endif()

run_cli(0 "" check "${exported}" "${base}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The saved graph changed on a roundtrip")
endif()
run_cli(0 "" decompile "${rebuilt}" -o "${SCRATCH}/edges.again.nmf")
file(READ "${SCRATCH}/edges.again.nmf" reexported)
if(NOT reexported STREQUAL actual)
    message(FATAL_ERROR "Named links changed when exported again after reload")
endif()

function(refuse_change name diagnostic old new)
    string(REPLACE "${old}" "${new}" changed "${actual}")
    if(changed STREQUAL actual)
        message(FATAL_ERROR "The ${name} assertion was not changed")
    endif()
    set(source "${SCRATCH}/edges-${name}.nmf")
    file(WRITE "${source}" "${changed}")
    run_cli(2 "${diagnostic}" check "${source}" "${base}")
    run_cli(2 "${diagnostic}" compile "${source}" "${base}" -o "${rebuilt}")
    file(SHA256 "${rebuilt}" after)
    if(NOT after STREQUAL base_sha)
        message(FATAL_ERROR "A rejected assertion overwrote the output")
    endif()
endfunction()
refuse_change(file-id E_FLOW_PRECONDITION "@[file_id: ${parallel_first}] link" "@[file_id: ${parallel_second}] link")
refuse_change(order E_FLOW_PRECONDITION "${first}\n${second}" "${second}\n${first}")
refuse_change(current E_FLOW_PRECONDITION "current_delay: 2" "current_delay: 1")
refuse_change(initial E_FLOW_PRECONDITION "initial_delay: 7" "initial_delay: 6")
refuse_change(ambiguous E_FLOW_PRECONDITION "${first}" "    link Start -> Done;")
refuse_change(missing-delay E_FLOW_SYNTAX ", initial_delay: 7" "")
refuse_change(invalid-delay E_FLOW_SYNTAX "current_delay: 2" "current_delay: 32768")
refuse_change(invalid-id E_FLOW_SYNTAX "@[file_id: ${parallel_first}] link" "@[file_id: 0] link")

set(source "${SCRATCH}/new-edges.nmf")
set(base "${SCRATCH}/new-edges.nms")
set(exported "${SCRATCH}/new-edges.back.nmf")
set(rebuilt "${SCRATCH}/new-edges.again.nms")
set(authoring [=[
script NewEdges on none {
    in Start;
    out Done;
    local Value: int = 1;
    pin Receiver: int;
    link first = Start -> Done { current_delay: 2, initial_delay: 7 };
    link second = Start -> Done { current_delay: 0, initial_delay: 0 };
    generate bank for i in 0..2 {
        link timer = Start -> Done { current_delay: -1, initial_delay: 11 };
    }
}
]=])
file(WRITE "${source}" "${authoring}")
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile "${base}" -o "${exported}")
file(READ "${exported}" actual)
string(REGEX MATCHALL "link (now|wait[0-9]+)(_[0-9]+)? = Start -> Done [{] current_delay: [^}]+ [}]" links "${actual}")
list(LENGTH links link_count)
if(NOT link_count EQUAL 4)
    message(FATAL_ERROR "Expected four saved pulse links, got\n${actual}")
endif()
list(GET links 0 first)
list(GET links 1 second)
list(GET links 2 third)
list(GET links 3 fourth)
if(NOT first MATCHES "current_delay: 2, initial_delay: 7"
   OR NOT second MATCHES "current_delay: 0, initial_delay: 0"
   OR NOT third MATCHES "current_delay: -1, initial_delay: 11"
   OR NOT fourth MATCHES "current_delay: -1, initial_delay: 11")
    message(FATAL_ERROR "Saved pulse link order or delays changed. Got\n${actual}")
endif()
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")

file(SHA256 "${base}" base_sha)
foreach(change IN ITEMS duplicate data)
    if(change STREQUAL duplicate)
        string(REPLACE "link second =" "link first =" bad "${authoring}")
        set(diagnostic "duplicate role path")
    else()
        string(REPLACE "link second = Start -> Done" "link second = Value -> Receiver" bad "${authoring}")
        set(diagnostic "control endpoint")
    endif()
    file(WRITE "${source}" "${bad}")
    run_cli(2 "${diagnostic}" compile --new "${source}" -o "${base}")
    file(SHA256 "${base}" after)
    if(NOT after STREQUAL base_sha)
        message(FATAL_ERROR "A rejected ${change} link overwrote the output")
    endif()
endforeach()

file(WRITE "${source}" [=[
overlay EditEdges on script("NewEdges") {
    link queued = Start -> Done { current_delay: 1, initial_delay: 7 };
}
]=])
run_cli(2 "named pulse link inside a new graph" check "${source}" "${base}" --managed)

set(source "${SCRATCH}/relays.nmf")
set(base "${SCRATCH}/relays.nms")
set(exported "${SCRATCH}/relays.back.nmf")
set(rebuilt "${SCRATCH}/relays.again.nms")
set(manual "${SCRATCH}/relays.manual.nms")
set(relays [=[
script Relays on none {
    in Start;
    out Done;
    out Side;
    graph Child {
        in Begin;
        out Finish;
        link Begin -> Relay;
        pulse Relay;
        pulse Unused;
        link Relay -> Finish;
    }
    generate bank for i in 0..2 {
        pulse Relay;
        link Start -> Relay;
        link wait = Relay -> Child.in[0] { current_delay: 1, initial_delay: 3 };
        link Relay -> Side;
    }
    link Child.out[0] -> Done;
}
]=])
file(WRITE "${source}" "${relays}")
run_cli(0 "" compile --new "${source}" -o "${base}")

string(REPLACE "pulse Relay;" "node Relay: Nop;" expanded "${relays}")
string(REPLACE "        pulse Unused;\n" "" expanded "${expanded}")
string(REPLACE "-> Relay;" "-> Relay.in[0];" expanded "${expanded}")
string(REPLACE "Relay ->" "Relay.out[0] ->" expanded "${expanded}")
file(WRITE "${source}" "${expanded}")
run_cli(0 "" compile --new "${source}" -o "${manual}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${manual}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "Internal pulses changed the saved graph compared with explicit Nop relays")
endif()

run_cli(0 "" decompile "${base}" -o "${exported}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
run_cli(0 "" compare "${base}" "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "Rebuilding the exported relays changed the saved file")
endif()

string(REPLACE "pulse Unused;" "pulse Unused; pulse Unused;" bad "${relays}")
file(WRITE "${source}" "${bad}")
run_cli(2 "declared twice" compile --new "${source}" -o "${rebuilt}")

string(REPLACE "link Relay -> Finish;"
    "link wrong = Relay.out[0] -> Finish { current_delay: 0, initial_delay: 0 };" bad "${relays}")
file(WRITE "${source}" "${bad}")
run_cli(2 "control endpoint" compile --new "${source}" -o "${rebuilt}")

file(WRITE "${source}" [=[
overlay EditRelays on script("Relays") {
    pulse Relay;
}
]=])
run_cli(2 "Declare an internal pulse inside a new graph in an overlay" check "${source}" "${base}" --managed)

set(source "${SCRATCH}/handler-relay.nmf")
set(base "${SCRATCH}/handler-relay.nms")
set(exported "${SCRATCH}/handler-relay.back.nmf")
set(rebuilt "${SCRATCH}/handler-relay.again.nms")
set(manual "${SCRATCH}/handler-relay.manual.nms")
set(handlers [=[
script Signals on none {
    in Start;
    in Stop;
    in Go;
    out Done;
    lifecycle(start: Start, stop: Stop);
    pulse "Next Step";
    on forward(Go) { emit "Next Step"; }
    on arrived("Next Step") { emit Done; }
}
]=])
file(WRITE "${source}" "${handlers}")
run_cli(0 "" compile --new "${source}" -o "${base}")

string(REPLACE "pulse \"Next Step\";" "node \"Next Step\": Nop;" expanded "${handlers}")
string(REPLACE "emit \"Next Step\";" "emit \"Next Step\".in[0];" expanded "${expanded}")
string(REPLACE "arrived(\"Next Step\")" "arrived(\"Next Step\".out[0])" expanded "${expanded}")
file(WRITE "${source}" "${expanded}")
run_cli(0 "" compile --new "${source}" -o "${manual}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${manual}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "Handler pulses differ from the explicit Nop relay")
endif()

run_cli(0 "" decompile "${base}" -o "${exported}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "Rebuilding a handler relay changed the saved file")
endif()

set(stem "${SCRATCH}/handler-cycle")
set(handler_feedback [=[
script HandlerFeedback on none {
    in Start;
    pulse First;
    pulse Second;
    link Start -> First;
    on forward(First) { emit Second; }
    on backward(Second) { @return@ }
}
]=])
string(REPLACE "@return@" "if false { emit First; }" finite "${handler_feedback}")
file(WRITE "${stem}.nmf" "${finite}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
string(REPLACE "@return@" "let doomed: int = 1 / 0; emit First;" faults "${handler_feedback}")
file(WRITE "${stem}.nmf" "${faults}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" handler_digest)
string(REPLACE "@return@" "emit First;" cyclic "${handler_feedback}")
file(WRITE "${stem}.nmf" "${cyclic}")
run_cli(2 "E_FLOW_ZERO_DELAY.*First.*Second.*handler-cycle[.]nmf:[0-9]+:[0-9]+"
    compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" after)
if(NOT after STREQUAL handler_digest)
    message(FATAL_ERROR "Rejecting a handler cycle overwrote the output")
endif()

set(source "${SCRATCH}/feedback.nmf")
set(base "${SCRATCH}/feedback.nms")
set(rebuilt "${SCRATCH}/feedback.again.nms")
set(legacy "${SCRATCH}/feedback.legacy.nms")
set(exported "${SCRATCH}/feedback.back.nmf")
set(feedback [=[
script Feedback on none {
    in Start;
    node Relay: Nop;
    link Start -> Relay.in[0];
    link Repeat = Relay.out[0] -> Relay.in[0] { current_delay: 0, initial_delay: 1 };
}
]=])
file(WRITE "${source}" "${feedback}")
run_cli(0 "" compile --new "${source}" -o "${base}")
file(SHA256 "${base}" digest)

string(REPLACE "link Repeat = Relay.out[0] -> Relay.in[0] { current_delay: 0, initial_delay: 1 };"
    "link Relay.out[0] -> Relay.in[0];" immediate "${feedback}")
file(WRITE "${source}" "${immediate}")
run_cli(2 "E_FLOW_ZERO_DELAY.*Relay.*feedback[.]nmf:5:5"
    compile --new "${source}" -o "${base}")

string(REPLACE "current_delay: 0, initial_delay: 1" "current_delay: 2, initial_delay: 0"
    initial_zero "${feedback}")
file(WRITE "${source}" "${initial_zero}")
run_cli(2 "E_FLOW_ZERO_DELAY" compile --new "${source}" -o "${base}")

set(nested [=[
script NestedFeedback on none {
    in Start;
    graph Child {
        in Begin;
        out Return;
        node Relay: Nop;
        link Begin -> Relay.in[0];
        link deferred = Relay.out[0] -> Return { current_delay: 0, initial_delay: @delay@ };
    }
    link Start -> Child.in[0];
    link Child.out[0] -> Child.in[0];
}
]=])
foreach(delay IN ITEMS 0 1 -1)
    string(REPLACE "@delay@" "${delay}" candidate "${nested}")
    file(WRITE "${source}" "${candidate}")
    run_cli(2 "E_FLOW_ZERO_DELAY.*Child.*Relay.*Child" compile --new "${source}" -o "${base}")
endforeach()
file(SHA256 "${base}" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "A rejected same-frame cycle overwrote the output")
endif()

execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" "${legacy}" --undelay-feedback
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not prepare a saved legacy control cycle")
endif()
run_cli(0 "" decompile "${legacy}" -o "${exported}")
set(nop_warning "W_FLOW_ZERO_DELAY: baseline possible same-frame control cycle [(]port file IDs [0-9]+ -> [0-9]+ -> [0-9]+[)]")
run_cli(0 "${nop_warning}" check "${exported}" "${legacy}")
saved_cycle("${exported}" "${legacy}" 3 OFF)
run_cli(0 "${nop_warning}" compile "${exported}" "${legacy}" -o "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${legacy}" "${rebuilt}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The saved legacy control cycle changed on a roundtrip")
endif()

set(source "${SCRATCH}/nested-feedback.nmf")
set(base "${SCRATCH}/nested-feedback.nms")
set(legacy "${SCRATCH}/nested-feedback.legacy.nms")
set(exported "${SCRATCH}/nested-feedback.back.nmf")
set(rebuilt "${SCRATCH}/nested-feedback.again.nms")
file(WRITE "${source}" [=[
script NestedFeedback on none {
    in Start;
    node Relay: Nop;
    graph Child {
        in Begin;
        out Return;
        link complete = Begin -> Return { current_delay: 0, initial_delay: 1 };
    }
    link Start -> Relay.in[0];
    link feedback = Relay.out[0] -> Child.in[0] { current_delay: 0, initial_delay: 1 };
    link Child.out[0] -> Relay.in[0];
}
]=])
run_cli(0 "" compile --new "${source}" -o "${base}")
run_cli(0 "" decompile "${base}" -o "${exported}")
saved_cycle("${exported}" "${base}" 0 OFF)
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" "${legacy}" --undelay-feedback
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not prepare feedback through a delayed graph return")
endif()
run_cli(0 "" decompile "${legacy}" -o "${exported}")
saved_cycle("${exported}" "${legacy}" 5 OFF)
run_cli(0 "W_FLOW_ZERO_DELAY" compile "${exported}" "${legacy}" -o "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${legacy}" "${rebuilt}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The saved cycle through a graph return changed on a roundtrip")
endif()

set(edit "${SCRATCH}/nested-feedback.overlay.nmf")
file(WRITE "${edit}" [=[
overlay Bridge on script("NestedFeedback") {
    ref src: node<Nop> = path("Relay"); ref dst: graph = path("Child");
    ref old: link = edge(src.out[0], dst.in[0], delay: 0, current_delay: 0); delete old;
    graph bridge {
        in Activate; out Done;
        node relay: Nop { in In; out Out; }
        link Activate -> relay.in[0]; link relay.out[0] -> Done;
    }
    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];
}
]=])
run_cli(2 "E_FLOW_BUDGET.*NestedFeedback.*8002 dequeues.*W_FLOW_ZERO_DELAY"
    check "${edit}" "${legacy}")
run_cli(2 "E_FLOW_BUDGET.*NestedFeedback.*8002 dequeues.*W_FLOW_ZERO_DELAY"
    compile "${edit}" "${legacy}" -o "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${legacy}" "${rebuilt}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "Rejecting the new cycle overwrote the output")
endif()

# A managed region can break the old path. Restoring it changes the current
# graph, even though the region's bindings still refer to the original file.
file(READ "${edit}" bridge)
set(managed_edit "${SCRATCH}/nested-feedback.managed.nmf")
set(managed_base "${SCRATCH}/nested-feedback.managed.nms")
set(restored "${SCRATCH}/nested-feedback.restored.nmf")
set(rejected "${SCRATCH}/nested-feedback.rejected.nms")
string(REPLACE "node relay: Nop { in In; out Out; }" "node relay: Logics.Nop;"
    bridge "${bridge}")
set(bridge "import Logics as Logics;\n${bridge}")
file(WRITE "${restored}" "${bridge}")
string(REPLACE " link relay.out[0] -> Done;\n" "\n" cut "${bridge}")
if(cut STREQUAL bridge)
    message(FATAL_ERROR "The managed fixture did not remove the graph return link")
endif()
file(WRITE "${managed_edit}" "${cut}")
run_cli(0 "W_FLOW_ZERO_DELAY" compile "${managed_edit}" "${legacy}" --managed -o "${managed_base}")
saved_cycle("${managed_edit}" "${managed_base}" 0 OFF)
run_cli(2 "E_FLOW_BUDGET.*NestedFeedback.*8002 dequeues.*port file IDs"
    check "${restored}" "${managed_base}" --managed)
run_cli(2 "E_FLOW_BUDGET.*NestedFeedback.*8002 dequeues.*port file IDs"
    compile "${restored}" "${managed_base}" --managed -o "${rejected}")
if(EXISTS "${rejected}" OR EXISTS "${rejected}.flow-map.json")
    message(FATAL_ERROR "Restoring a same-frame cycle published a managed graph")
endif()

set(reentered [=[
script RecalledDelay on none {
    in Start;
    graph Child {
        in Begin; in Tick; out Wake; out Done;
        link Begin -> Wake;
@body@
    }
    link Start -> Child.in[0];
    link Child.out[0] -> Child.in[1];
    link Child.out[1] -> Child.in[0];
}
]=])
foreach(kind IN ITEMS return input)
    if(kind STREQUAL "return")
        set(delay 3)
        set(maximum 3)
        set(body "        link Timed = Begin -> Done { current_delay: 0, initial_delay: ${delay} };")
    else()
        set(delay 2)
        set(maximum 5)
        set(body [=[
        node Relay: Nop;
        link Timed = Begin -> Relay.in[0] { current_delay: 0, initial_delay: 2 };
        link Relay.out[0] -> Done;
]=])
    endif()
    set(stem "${SCRATCH}/recalled-${kind}")
    string(CONFIGURE "${reentered}" reaches_next_frame @ONLY)
    file(WRITE "${stem}.nmf" "${reaches_next_frame}")
    execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.nmf" -o "${stem}.nms"
        RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not compile the bounded ${kind} delay\n${report}${error}")
    endif()
    string(JSON proven GET "${report}" schedule root_budget proven)
    string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
    string(JSON reason GET "${report}" schedule reason)
    if(NOT proven OR NOT cost EQUAL maximum OR NOT reason STREQUAL "finite_delay")
        message(FATAL_ERROR "Expected ${maximum} parent dequeues with the ${kind} delay\n${report}")
    endif()
    run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
    saved_cycle("${stem}.back.nmf" "${stem}.nms" 0 OFF)
    run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nms" "${stem}.again.nms"
        RESULT_VARIABLE difference)
    if(NOT difference EQUAL 0)
        message(FATAL_ERROR "The bounded ${kind} delay changed on a Level 0 roundtrip")
    endif()

    file(SHA256 "${stem}.nms" digest)
    math(EXPR short_delay "${delay} - 1")
    string(REPLACE "initial_delay: ${delay}" "initial_delay: ${short_delay}"
        runs_in_frame "${reaches_next_frame}")
    file(WRITE "${stem}.nmf" "${runs_in_frame}")
    run_cli(2 "E_FLOW_BUDGET.*RecalledDelay.*8002 dequeues.*budget 8000 permits 8001"
        compile --new "${stem}.nmf" -o "${stem}.nms")
    file(SHA256 "${stem}.nms" after)
    if(NOT after STREQUAL digest)
        message(FATAL_ERROR "Rejecting reentry through the ${kind} delay overwrote the output")
    endif()
endforeach()

set(stem "${SCRATCH}/recalled-legacy")
file(WRITE "${stem}.nmf" [=[
script RecalledDelay on none {
    in Start;
    node Driver: Nop;
    graph Child {
        in Begin; in Tick; out Wake; out Done;
        link Begin -> Wake;
        link Timed = Begin -> Done { current_delay: 0, initial_delay: 2 };
    }
    link Start -> Child.in[0];
    link WakeLater = Driver.out[0] -> Child.in[1] { current_delay: 0, initial_delay: 1 };
    link Child.out[0] -> Driver.in[0];
    link Child.out[1] -> Child.in[0];
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.seed.nms")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${stem}.seed.nms" "${stem}.nms" --undelay-feedback
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not prepare the saved graph with the immediate wake link")
endif()
run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
run_cli(0 "W_FLOW_ZERO_DELAY.*port file IDs" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nms" "${stem}.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The saved recall loop changed on a Level 0 roundtrip")
endif()
file(WRITE "${stem}.overlay.nmf" [=[
overlay Bridge on script("RecalledDelay") {
    ref src: node<Nop> = path("Driver"); ref dst: graph = path("Child");
    ref old: link = edge(src.out[0], dst.in[1], delay: 0, current_delay: 0); delete old;
    graph bridge {
        in In; out Out; node Hop: Nop;
        link In -> Hop.in[0]; link Hop.out[0] -> Out;
    }
    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[1];
}
]=])
run_cli(2 "E_FLOW_BUDGET.*RecalledDelay.*8002 dequeues.*port file IDs.*W_FLOW_ZERO_DELAY"
    compile "${stem}.overlay.nmf" "${stem}.nms" --managed -o "${stem}.rejected.nms")
if(EXISTS "${stem}.rejected.nms" OR EXISTS "${stem}.rejected.nms.flow-map.json")
    message(FATAL_ERROR "An edited recall loop published a managed artifact")
endif()

set(source "${SCRATCH}/delayer.nmf")
set(base "${SCRATCH}/delayer.nms")
set(legacy "${SCRATCH}/delayer.legacy.nms")
set(exported "${SCRATCH}/delayer.back.nmf")
set(rebuilt "${SCRATCH}/delayer.again.nms")
set(delayer [=[
script DelayFeedback on none {
    in Start;
    node DelayStep: Delayer with { pin "Time to Wait" = @wait@; }
    link Start -> DelayStep.in[0];
    @link@
}
]=])
set(deferred "link Repeat = DelayStep.out[0] -> DelayStep.in[0] { current_delay: 0, initial_delay: 1 };")
set(immediate "link DelayStep.out[0] -> DelayStep.in[0];")
function(write_delayer wait link)
    string(REPLACE "@wait@" "${wait}" text "${delayer}")
    string(REPLACE "@link@" "${link}" text "${text}")
    file(WRITE "${source}" "${text}")
endfunction()
write_delayer(0ms "${deferred}")
run_cli(0 "" compile --new "${source}" -o "${base}")
file(SHA256 "${base}" digest)
foreach(wait IN ITEMS 0ms 2ms 3000ms)
    write_delayer(${wait} "${immediate}")
    run_cli(2 "E_FLOW_ZERO_DELAY.*Delayer and no proven frame delta bound.*DelayStep.*delayer[.]nmf:5:5"
        compile --new "${source}" -o "${base}")
endforeach()
write_delayer(-1ms "${deferred}")
run_cli(2 "E_FLOW_DELAY.*DelayStep.*finite, nonnegative" compile --new "${source}" -o "${base}")

set(shared [=[
script SharedWait on none {
    in Start;
    out Done;
    pin Wait: time = @wait@;
    pin Shared: time;
    node DelayStep: Delayer;
    link Wait -> Shared;
    link Shared -> DelayStep.pin[0];
    link Start -> DelayStep.in[0];
    link DelayStep.out[0] -> Done;
}
]=])
foreach(wait IN ITEMS -2ms "bytes\"0000807f\"" "bytes\"0100c07f\"")
    string(REPLACE "@wait@" "${wait}" candidate "${shared}")
    file(WRITE "${source}" "${candidate}")
    run_cli(2 "E_FLOW_DELAY.*DelayStep.*finite, nonnegative" compile --new "${source}" -o "${base}")
endforeach()
string(REPLACE " = @wait@" "" dynamic "${shared}")
file(WRITE "${source}" "${dynamic}")
run_cli(0 "" compile --new "${source}" -o "${rebuilt}")
string(REPLACE "link DelayStep.out[0] -> Done;" "${immediate}" dynamic_cycle "${dynamic}")
file(WRITE "${source}" "${dynamic_cycle}")
run_cli(2 "E_FLOW_ZERO_DELAY.*DelayStep" compile --new "${source}" -o "${base}")
file(SHA256 "${base}" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "Rejecting a Delayer timing fault overwrote the output")
endif()

execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${base}" "${legacy}" --legacy-delayer
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not create a legacy Delayer with a negative wait and a cycle")
endif()
run_cli(0 "" decompile "${legacy}" -o "${exported}")
set(delayer_warning "W_FLOW_ZERO_DELAY: baseline possible same-frame control cycle with Delayer and no proven frame delta bound")
run_cli(0 "${delayer_warning}" check "${exported}" "${legacy}")
saved_cycle("${exported}" "${legacy}" 3 ON)
run_cli(0 "${delayer_warning}" compile "${exported}" "${legacy}" -o "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${legacy}" "${rebuilt}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The legacy Delayer changed on a Level 0 roundtrip")
endif()

set(stem "${SCRATCH}/timed-budget")
set(timed_source [=[
script TimedBudget on none {
    in Start; out Done;
    node Wait: Delayer with { pin "Time to Wait" = 2ms; }
    node Relay: Nop; node Tally: Counter with { pin Count = @count@; }
    link Start -> Wait.in[0]; link Wait.out[0] -> Relay.in[0];
    link Relay.out[0] -> Tally.in[0]; link Tally.out[1] -> Tally.in[1];
    link Tally.out[0] -> Done;
}
]=])
set(count 7998)
string(CONFIGURE "${timed_source}" timed_exact @ONLY)
file(WRITE "${stem}.nmf" "${timed_exact}")
execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.nmf" -o "${stem}.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile Delayer at the saved iteration limit\n${report}${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON reason GET "${report}" schedule reason)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
if(NOT proven OR NOT reason STREQUAL "timed_bound" OR NOT cost EQUAL 8001)
    message(FATAL_ERROR "Expected Delayer completion to need 8001 dequeues\n${report}")
endif()
run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
saved_cycle("${stem}.back.nmf" "${stem}.nms" 0 OFF)
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nms" "${stem}.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The timed graph changed on a Level 0 roundtrip")
endif()
file(SHA256 "${stem}.nms" digest)
set(count 7999)
string(CONFIGURE "${timed_source}" timed_over @ONLY)
file(WRITE "${stem}.nmf" "${timed_over}")
run_cli(2 "E_FLOW_BUDGET.*TimedBudget.*8002 dequeues.*budget 8000 permits 8001" compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "An over-budget Delayer completion overwrote the output")
endif()

set(stem "${SCRATCH}/shared-frame-feedback")
set(shared_frame [=[
script SharedFrameFeedback on none {
    in Start; out Done;
    node Wait: Delayer with { pin "Time to Wait" = 2ms; }
    node Gate: Timer with { pin Duration = 2ms; }
    link Start -> Wait.in[0]; link Wait.out[0] -> Gate.in[0];
    link Gate.out[0] -> Done; link Gate.out[1] -> Wait.in[0];
}
]=])
file(WRITE "${stem}.nmf" "${shared_frame}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
saved_cycle("${stem}.back.nmf" "${stem}.nms" 0 OFF)
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nms" "${stem}.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The graph with shared frame-step conditions changed on a Level 0 roundtrip")
endif()
file(SHA256 "${stem}.nms" digest)
string(REPLACE "Duration = 2ms" "Duration = 2.000000238418579ms" feasible "${shared_frame}")
file(WRITE "${stem}.nmf" "${feasible}")
run_cli(2 "E_FLOW_ZERO_DELAY.*Wait.*Gate|E_FLOW_ZERO_DELAY.*Gate.*Wait"
    compile --new "${stem}.nmf" -o "${stem}.nms")
string(REPLACE "node Gate: Timer with { pin Duration = 2ms; }"
    "pin Duration: time; node Gate: Timer; link Duration -> Gate.pin[0];" dynamic "${shared_frame}")
file(WRITE "${stem}.nmf" "${dynamic}")
run_cli(2 "E_FLOW_ZERO_DELAY" compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "Rejecting a newly feasible timed cycle overwrote the output")
endif()

string(REPLACE "node Wait: Delayer with { pin \"Time to Wait\" = 2ms; }"
    "node Wait: Timer with { pin Duration = 2ms; }" timer_pair "${shared_frame}")
file(WRITE "${stem}.timers.nmf" "${timer_pair}")
execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.timers.nmf" -o "${stem}.timers.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile the mutually exclusive Timer feedback\n${report}${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
if(NOT proven OR NOT cost EQUAL 2)
    message(FATAL_ERROR "Expected the two reset Timer inputs to use at most two dequeues\n${report}")
endif()

set(stem "${SCRATCH}/shared-frame-boundary")
file(WRITE "${stem}.nmf" [=[
script SharedFrameBoundary on none {
    in Start;
    node Wait: Delayer with { pin "Time to Wait" = 2ms; }
    node Relay: Nop;
    graph Target { in In; out Out; link In -> Out; }
    link Start -> Wait.in[0];
    link Deferred = Relay.out[0] -> Target.in[0] { current_delay: 0, initial_delay: 1 };
    link Wait.out[0] -> Relay.in[0]; link Target.out[0] -> Wait.in[0];
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.seed.nms")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${stem}.seed.nms" "${stem}.nms"
    --undelay-feedback RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not save the original same-frame cycle")
endif()
set(shared_overlay [=[
overlay Edit on script("SharedFrameBoundary") {
    ref src: node<Nop> = path("Relay"); ref dst: graph = path("Target");
    ref old: link = edge(src.out[0], dst.in[0], delay: 0, current_delay: 0); delete old;
    graph bridge {
        in Activate; out Done;
        node Gate: Timer with { pin Duration = 2ms; }
        link Activate -> Gate.in[0]; link Gate.out[1] -> Done;
    }
    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];
}
]=])
file(WRITE "${stem}.overlay.nmf" "${shared_overlay}")
run_cli(0 "W_FLOW_ZERO_DELAY" compile "${stem}.overlay.nmf" "${stem}.nms" --managed -o "${stem}.closed.nms")
saved_cycle("${stem}.overlay.nmf" "${stem}.closed.nms" 0 OFF)
string(REPLACE "Duration = 2ms" "Duration = 3ms" reopened "${shared_overlay}")
file(WRITE "${stem}.reopened.nmf" "${reopened}")
run_cli(2 "E_FLOW_ZERO_DELAY.*port file IDs" compile "${stem}.reopened.nmf" "${stem}.closed.nms"
    --managed -o "${stem}.rejected.nms")
if(EXISTS "${stem}.rejected.nms" OR EXISTS "${stem}.rejected.nms.flow-map.json")
    message(FATAL_ERROR "Reopening a saved cycle by changing only a Timer duration published an artifact")
endif()

set(switch [=[
script SwitchFeedback on none {
    in Start;
    node Gate: "Binary Switch" @body@
    link Start -> Gate.in[0];
    link feedback = Gate.out["@output@"] -> Gate.in[0] { current_delay: 0, initial_delay: @delay@ };
}
]=])
function(write_switch source body output delay)
    string(REPLACE "@body@" "${body}" text "${switch}")
    string(REPLACE "@output@" "${output}" text "${text}")
    string(REPLACE "@delay@" "${delay}" text "${text}")
    file(WRITE "${source}" "${text}")
endfunction()
foreach(output IN ITEMS True False)
    set(stem "${SCRATCH}/switch-${output}")
    if(output STREQUAL "True")
        set(body "with { pin Condition = true; }")
    else()
        set(body "with { pin Condition = false; }")
    endif()
    write_switch("${stem}.nmf" "${body}" "${output}" 1)
    run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
    file(SHA256 "${stem}.nms" digest)
    write_switch("${stem}.nmf" "${body}" "${output}" 0)
    run_cli(2 "E_FLOW_ZERO_DELAY.*Gate.*switch-${output}[.]nmf:5:5"
        compile --new "${stem}.nmf" -o "${stem}.nms")
    file(SHA256 "${stem}.nms" after)
    if(NOT after STREQUAL digest)
        message(FATAL_ERROR "Rejecting the ${output} feedback overwrote the output")
    endif()
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${stem}.nms" "${stem}.legacy.nms" --undelay-feedback
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not prepare legacy Binary Switch ${output} feedback")
    endif()
    run_cli(0 "" decompile "${stem}.legacy.nms" -o "${stem}.back.nmf")
    saved_cycle("${stem}.back.nmf" "${stem}.legacy.nms" 3 OFF)
    run_cli(0 "${nop_warning}" compile "${stem}.back.nmf" "${stem}.legacy.nms" -o "${stem}.again.nms")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.legacy.nms" "${stem}.again.nms"
        RESULT_VARIABLE difference)
    if(NOT difference EQUAL 0)
        message(FATAL_ERROR "Legacy Binary Switch ${output} feedback changed on a Level 0 roundtrip")
    endif()
endforeach()

set(stem "${SCRATCH}/switch-disconnected")
set(body "{ in In; out True; out False; pin Condition: bool; }")
write_switch("${stem}.nmf" "${body}" False 0)
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
saved_cycle("${stem}.back.nmf" "${stem}.nms" 0 OFF)
write_switch("${stem}.nmf" "${body}" True 0)
run_cli(2 "E_FLOW_ZERO_DELAY.*Gate" compile --new "${stem}.nmf" -o "${stem}.nms")

# A fixed false condition prunes the dormant True feedback in both the
# declaration and saved graph. The data-aware budget counts only the gate.
set(stem "${SCRATCH}/switch-unselected")
write_switch("${stem}.nmf" "with { pin Condition = false; }" True 0)
execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.nmf" -o "${stem}.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile the unselected Switch feedback\n${report}${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON reason GET "${report}" schedule reason)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
if(NOT proven OR NOT reason STREQUAL "finite_pulse" OR NOT cost EQUAL 1)
    message(FATAL_ERROR "Expected one dequeue on the selected Switch branch\n${report}")
endif()
run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
saved_cycle("${stem}.back.nmf" "${stem}.nms" 0 OFF)
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nms" "${stem}.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The unselected Switch feedback changed on a Level 0 roundtrip")
endif()

file(WRITE "${SCRATCH}/switch-mutable.nmf" [=[
script MutableSwitch on none {
    in Start; local Condition: bool = false;
    graph Writer { pout Value: bool = true; }
    node Gate: "Binary Switch" { in In; out True; out False; pin Condition: bool; }
    link Writer.pout[0] -> Condition; link Condition -> Gate.pin[0];
    link Start -> Gate.in[0]; link Gate.out[0] -> Gate.in[0];
}
]=])
run_cli(2 "E_FLOW_ZERO_DELAY.*Gate" compile --new "${SCRATCH}/switch-mutable.nmf" -o "${stem}.nms")

set(stem "${SCRATCH}/identity-feedback")
set(identity [=[
script IdentityFeedback on none {
    in Start;
    node Copy: Identity with { pin "pIn 0" = 7.25; }
    link Start -> Copy.in[0];
    link Repeat = Copy.out[0] -> Copy.in[0] { current_delay: 0, initial_delay: 1 };
}
]=])
file(WRITE "${stem}.nmf" "${identity}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" identity_digest)
string(REPLACE "initial_delay: 1" "initial_delay: 0" immediate "${identity}")
file(WRITE "${stem}.nmf" "${immediate}")
run_cli(2 "E_FLOW_ZERO_DELAY.*Copy.*identity-feedback[.]nmf:5:5"
    compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" after)
if(NOT after STREQUAL identity_digest)
    message(FATAL_ERROR "Rejecting Identity feedback overwrote the output")
endif()

foreach(variant IN ITEMS undelay-feedback identity-extra-pair identity-unpaired)
    set(legacy "${stem}.${variant}.nms")
    set(exported "${stem}.${variant}.back.nmf")
    set(rebuilt "${stem}.${variant}.again.nms")
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${stem}.nms" "${legacy}" "--${variant}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not prepare saved Identity feedback for ${variant}")
    endif()
    run_cli(0 "" decompile "${legacy}" -o "${exported}")
    if(variant STREQUAL "identity-unpaired")
        saved_cycle("${exported}" "${legacy}" 0 OFF)
    else()
        saved_cycle("${exported}" "${legacy}" 3 OFF)
    endif()
    run_cli(0 "" compile "${exported}" "${legacy}" -o "${rebuilt}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${legacy}" "${rebuilt}"
        RESULT_VARIABLE difference)
    if(NOT difference EQUAL 0)
        message(FATAL_ERROR "Saved Identity feedback ${variant} changed on a Level 0 roundtrip")
    endif()
endforeach()

set(stem "${SCRATCH}/identity-handler-feedback")
file(WRITE "${stem}.nmf" [=[
script IdentityHandlerFeedback on none {
    in Start;
    graph Gate {
        in Begin; out Done;
        on forward(Begin) { emit Done; }
    }
    node Copy: Identity with { pin "pIn 0" = 7.25; }
    link Start -> Gate.in[0];
    link Gate.out[0] -> Copy.in[0];
    link Copy.out[0] -> Gate.in[0];
}
]=])
run_cli(2 "E_FLOW_ZERO_DELAY.*Gate.*Copy.*identity-handler-feedback[.]nmf:[0-9]+:[0-9]+"
    compile --new "${stem}.nmf" -o "${stem}.nms")

set(keep_active [=[
script KeepActiveFeedback on none {
    in Start;
    node Hold: "Keep Active";
    link Start -> Hold.in[@input@];
    link Repeat = Hold.out[@output@] -> Hold.in[@input@] { current_delay: 0, initial_delay: @delay@ };
}
]=])
function(write_keep_active source input output delay)
    string(REPLACE "@input@" "${input}" text "${keep_active}")
    string(REPLACE "@output@" "${output}" text "${text}")
    string(REPLACE "@delay@" "${delay}" text "${text}")
    file(WRITE "${source}" "${text}")
endfunction()

foreach(lane IN ITEMS 0 1)
    set(stem "${SCRATCH}/keep-active-${lane}")
    write_keep_active("${stem}.nmf" "${lane}" "${lane}" 1)
    run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
    file(SHA256 "${stem}.nms" digest)
    write_keep_active("${stem}.nmf" "${lane}" "${lane}" 0)
    run_cli(2 "E_FLOW_ZERO_DELAY.*Hold.*keep-active-${lane}[.]nmf:5:5"
        compile --new "${stem}.nmf" -o "${stem}.nms")
    file(SHA256 "${stem}.nms" after)
    if(NOT after STREQUAL digest)
        message(FATAL_ERROR "Rejecting Keep Active feedback on lane ${lane} overwrote the output")
    endif()
endforeach()

# Reset clears the normal input before emitting. Normal input never takes the
# Reset output while a normal input is active.
set(stem "${SCRATCH}/keep-active-distinct")
write_keep_active("${stem}.nmf" 0 1 0)
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
write_keep_active("${stem}.nmf" 1 0 0)
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")

# Together the two cross-lane links close a path through both transitions.
file(READ "${stem}.nmf" cross_lane)
string(REPLACE "\n}" "\n    link Hold.out[1] -> Hold.in[0];\n}" cross_lane "${cross_lane}")
file(WRITE "${stem}.nmf" "${cross_lane}")
run_cli(2 "E_FLOW_ZERO_DELAY.*Hold" compile --new "${stem}.nmf" -o "${stem}.nms")

function(feedback_roundtrip stem seed mode length)
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${seed}" "${stem}.legacy.nms" "${mode}"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not prepare saved feedback for ${stem}")
    endif()
    run_cli(0 "" decompile "${stem}.legacy.nms" -o "${stem}.back.nmf")
    saved_cycle("${stem}.back.nmf" "${stem}.legacy.nms" "${length}" OFF)
    run_cli(0 "W_FLOW_ZERO_DELAY" compile "${stem}.back.nmf" "${stem}.legacy.nms" -o "${stem}.again.nms")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.legacy.nms" "${stem}.again.nms"
        RESULT_VARIABLE difference)
    if(NOT difference EQUAL 0)
        message(FATAL_ERROR "Saved feedback in ${stem} changed on a Level 0 roundtrip")
    endif()
endfunction()
foreach(lane IN ITEMS 0 1)
    set(stem "${SCRATCH}/keep-active-${lane}")
    feedback_roundtrip("${stem}" "${stem}.nms" --undelay-feedback 3)
endforeach()
# Incoming In 2 can re-emit an Out 1 left active by the root's first pulse.
feedback_roundtrip("${SCRATCH}/keep-active-extra" "${SCRATCH}/keep-active-1.nms"
    --keep-active-extra-lane 4)

set(stem "${SCRATCH}/held-budget")
set(held_source [=[
script HeldBudget on none {
    in Start; out Done;
    node Hold: "Keep Active";
    node Relay: Nop; node Tally: Counter with { pin Count = @count@; }
    link Start -> Hold.in[1];
    link Deferred = Hold.out[1] -> Relay.in[0] { current_delay: 0, initial_delay: 1 };
    link Relay.out[0] -> Tally.in[0]; link Tally.out[1] -> Tally.in[1];
    link Tally.out[0] -> Done;
}
]=])
set(count 7998)
string(CONFIGURE "${held_source}" exact @ONLY)
file(WRITE "${stem}.nmf" "${exact}")
execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.nmf" -o "${stem}.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile Keep Active at the saved iteration limit\n${report}${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
if(NOT proven OR NOT cost EQUAL 8001)
    message(FATAL_ERROR "Expected the held input and pending relay to need 8001 dequeues\n${report}")
endif()
run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
saved_cycle("${stem}.back.nmf" "${stem}.nms" 0 OFF)
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nms" "${stem}.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "Keep Active with deferred work changed on a Level 0 roundtrip")
endif()
file(SHA256 "${stem}.nms" digest)
set(count 7999)
string(CONFIGURE "${held_source}" over_budget @ONLY)
file(WRITE "${stem}.nmf" "${over_budget}")
run_cli(2 "E_FLOW_BUDGET.*HeldBudget.*8002 dequeues.*budget 8000 permits 8001" compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "An over-budget Keep Active path overwrote the output")
endif()

set(timer [=[
script TimerFeedback on none {
    in Start;
    node Clock: Timer with { pin Duration = 2ms; }
    link Start -> Clock.in[0];
    link Repeat = Clock.out["@exit@"] -> Clock.in["@entry@"] { current_delay: 0, initial_delay: 1 };
}
]=])
foreach(entry IN ITEMS In "Loop In")
    foreach(exit IN ITEMS Out "Loop Out")
        string(REPLACE " " "-" filename "timer-${entry}-${exit}")
        set(stem "${SCRATCH}/${filename}")
        string(CONFIGURE "${timer}" delayed @ONLY)
        file(WRITE "${stem}.nmf" "${delayed}")
        run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
        run_cli(0 "" decompile "${stem}.nms" -o "${stem}.delayed.back.nmf")
        saved_cycle("${stem}.delayed.back.nmf" "${stem}.nms" 0 OFF)
        file(SHA256 "${stem}.nms" digest)
        string(REPLACE "initial_delay: 1" "initial_delay: 0" immediate "${delayed}")
        file(WRITE "${stem}.nmf" "${immediate}")
        run_cli(2 "E_FLOW_ZERO_DELAY.*Clock.*timer-.*[.]nmf:[35]:5"
            compile --new "${stem}.nmf" -o "${stem}.nms")
        file(SHA256 "${stem}.nms" after)
        if(NOT after STREQUAL digest)
            message(FATAL_ERROR "Rejecting Timer feedback from ${exit} to ${entry} overwrote the output")
        endif()
        feedback_roundtrip("${stem}" "${stem}.nms" --undelay-feedback 3)
    endforeach()
endforeach()
foreach(layout IN ITEMS integer time)
    foreach(path IN ITEMS In-Out Loop-In-Loop-Out)
        set(stem "${SCRATCH}/timer-${path}")
        feedback_roundtrip("${stem}-${layout}" "${stem}.nms" "--legacy-timer-${layout}" 3)
    endforeach()
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/control_budget_source.cmake")
set(stem "${SCRATCH}/message-relay-budget")
set(message_relay [=[
script MessageRelayBudget on none {
    in Start; out Done;
    node Listener: "Wait Message" {
        in In; in Stop; out Out;
        pin Message: Message = message("Relay budget pulse");
    }
    link Start -> Listener.in[0];
@body@}
]=])
relay_budget_body(body 10 "Listener.out[0]" Done)
string(CONFIGURE "${message_relay}" within @ONLY)
file(WRITE "${stem}.nmf" "${within}")
execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.nmf" -o "${stem}.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile the message-driven relay graph\n${report}${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
if(NOT proven OR NOT cost EQUAL 4094)
    message(FATAL_ERROR "Expected 4094 dequeues when Start coincides with a message delivery\n${report}")
endif()
file(SHA256 "${stem}.nms" digest)
run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" listener)
if(listener MATCHES "control_lift: .*events[.]|lifecycle[(]")
    message(FATAL_ERROR "A one-shot Wait Message must keep its native representation")
endif()
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.again.nms" replayed)
if(NOT replayed STREQUAL digest)
    message(FATAL_ERROR "One-shot Wait Message changed on a lifted roundtrip")
endif()
relay_budget_body(body 11 "Listener.out[0]" Done)
string(CONFIGURE "${message_relay}" over @ONLY)
file(WRITE "${stem}.nmf" "${over}")
run_cli(2 "E_FLOW_BUDGET.*MessageRelayBudget.*8002 dequeues.*budget 8000 permits 8001"
    compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "Rejecting a message delivery that exceeds the budget overwrote the output")
endif()

set(stem "${SCRATCH}/shared-message-delivery")
file(WRITE "${stem}.nmf" [=[
script SharedMessageDelivery on none {
    in Start; out Done;
    node Resume: "Wait Message" { in In; in Stop; out Out; pin Message: Message = message("Shared delivery"); }
    node Restart: "Wait Message" { in In; in Stop; out Out; pin Message: Message = message("Shared delivery"); }
    node Clock: Timer with { pin Duration = 2ms; pout[0]: time = 2ms; }
    node Gate: Timer with { pin Duration = 1ms; }
    node First: Nop; node Second: Nop; node Third: Nop;
    link Start -> Resume.in[0]; link Start -> Restart.in[0];
    link Resume.out[0] -> Clock.in[1]; link Restart.out[0] -> Clock.in[0];
    link Clock.out[0] -> Gate.in[0]; link Gate.out[1] -> First.in[0];
    link First.out[0] -> Second.in[0]; link Second.out[0] -> Third.in[0]; link Third.out[0] -> Done;
}
]=])
execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.nmf" -o "${stem}.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile two waits for one message\n${report}${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
if(NOT proven OR NOT cost EQUAL 4)
    message(FATAL_ERROR "Expected both waits to deliver together and the restart input to win\n${report}")
endif()

set(stem "${SCRATCH}/timer-budget")
set(timer_budget [=[
script TimedRelayBudget on none {
    in Start; out Done;
    node First: Timer with { pin Duration = 1ms; }
    node Second: Timer with { pin Duration = 2ms; }
    link Start -> First.in[0]; link First.out[0] -> Second.in[0];
@body@}
]=])
relay_budget_body(body 10 "Second.out[1]" Done)
string(CONFIGURE "${timer_budget}" within @ONLY)
file(WRITE "${stem}.nmf" "${within}")
execute_process(COMMAND "${CLI}" --format json compile --new "${stem}.nmf" -o "${stem}.nms"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile the timed relay graph\n${report}${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
if(NOT proven OR NOT cost EQUAL 4095)
    message(FATAL_ERROR "Expected the timed relay graph to need at most 4095 dequeues\n${report}")
endif()
file(SHA256 "${stem}.nms" digest)
relay_budget_body(body 11 "Second.out[1]" Done)
string(CONFIGURE "${timer_budget}" over @ONLY)
file(WRITE "${stem}.nmf" "${over}")
run_cli(2 "E_FLOW_BUDGET.*TimedRelayBudget.*8002 dequeues.*budget 8000 permits 8001"
    compile --new "${stem}.nmf" -o "${stem}.nms")
file(SHA256 "${stem}.nms" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "The over-budget timed relay graph overwrote the output")
endif()

set(source "${SCRATCH}/relay-budget.nmf")
set(base "${SCRATCH}/relay-budget.nms")
relay_budget_body(body 10 Enter Return)
file(WRITE "${source}" "script WithinBudget on none {\n"
    "    in Start; in Spare; out Done;\n    graph Worker {\n    in Enter; out Return;\n${body}    }\n"
    "    link Start -> Worker.in[0]; link Worker.out[0] -> Done; link Spare -> Done;\n}\n")
execute_process(COMMAND "${CLI}" --format json compile --new "${source}" -o "${base}"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile the graph within budget\n${error}")
endif()
string(JSON allowance GET "${report}" schedule budget allowed_dequeues)
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON root GET "${report}" schedule cost_max new_root)
string(JSON nested GET "${report}" schedule cost_max new_nested)
if(NOT proven OR NOT allowance EQUAL 8001 OR NOT root EQUAL 1 OR NOT nested EQUAL 4093)
    message(FATAL_ERROR "Expected separate, exact root and child costs\n${report}")
endif()
set(exported "${SCRATCH}/relay-budget.back.nmf")
set(rebuilt "${SCRATCH}/relay-budget.again.nms")
run_cli(0 "" decompile "${base}" -o "${exported}")
run_cli(0 "" compile "${exported}" "${base}" -o "${rebuilt}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${rebuilt}"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The graph within the iteration budget changed on a roundtrip")
endif()
file(SHA256 "${base}" digest)
relay_budget_body(body 11 Start Done)
file(WRITE "${source}" "script OverBudget on none {\n    in Start; out Done;\n${body}}\n")
run_cli(2 "E_FLOW_BUDGET.*OverBudget.*8002 dequeues.*budget 8000 permits 8001.*relay-budget[.]nmf:1:1"
    compile --new "${source}" -o "${base}")
file(SHA256 "${base}" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "An over-budget graph overwrote the output")
endif()

set(stem "${SCRATCH}/bounded-for")
run_cli(0 "" compile --new "${CMAKE_CURRENT_LIST_DIR}/scenarios/for-loops.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" -o "${stem}.back.nmf")
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
run_cli(0 "" compare "${stem}.nms" "${stem}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nms" "${stem}.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The generated for graph changed during a Level 0 roundtrip")
endif()

set(source "${SCRATCH}/counter-budget.nmf")
set(base "${SCRATCH}/counter-budget.nms")
set(counter [=[
script CounterCost on none {
    in Start; out Done;
    node Tally: Counter with { pin Count = @count@; pin Step = 0; }
    link Start -> Tally.in[0];
    link Tally.out["Loop Out"] -> Tally.in[@input@];
    link Tally.out[0] -> Done;
}
]=])
set(count 8000)
set(input 1)
string(CONFIGURE "${counter}" exact @ONLY)
file(WRITE "${source}" "${exact}")
execute_process(COMMAND "${CLI}" --format json compile --new "${source}" -o "${base}"
    RESULT_VARIABLE result OUTPUT_VARIABLE report ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not compile Counter at the budget limit\n${error}")
endif()
string(JSON proven GET "${report}" schedule root_budget proven)
string(JSON cost GET "${report}" schedule root_budget max_dequeues_per_graph)
string(JSON reason GET "${report}" schedule reason)
if(NOT proven OR NOT cost EQUAL 8001 OR NOT reason STREQUAL "finite_counter")
    message(FATAL_ERROR "Expected Counter to consume 8001 dequeues\n${report}")
endif()
run_cli(0 "" decompile "${base}" -o "${SCRATCH}/counter-budget.back.nmf")
run_cli(0 "" compile "${SCRATCH}/counter-budget.back.nmf" "${base}" -o "${SCRATCH}/counter-budget.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${base}" "${SCRATCH}/counter-budget.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "Counter feedback changed on a Level 0 roundtrip")
endif()
file(SHA256 "${base}" digest)
set(count 8001)
string(CONFIGURE "${counter}" over_budget @ONLY)
file(WRITE "${source}" "${over_budget}")
run_cli(2 "E_FLOW_BUDGET.*CounterCost.*8002 dequeues.*budget 8000 permits 8001"
    compile --new "${source}" -o "${base}")
set(count 1)
set(input 0)
string(CONFIGURE "${counter}" restarting @ONLY)
file(WRITE "${source}" "${restarting}")
run_cli(2 "E_FLOW_BUDGET.*CounterCost.*8002 dequeues.*budget 8000 permits 8001"
    compile --new "${source}" -o "${base}")
file(SHA256 "${base}" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "A Counter budget refusal overwrote the output")
endif()

# With Count = 0 the restarting path is never selected.
set(count 0)
string(CONFIGURE "${counter}" exits @ONLY)
file(WRITE "${source}" "${exits}")
run_cli(0 "" compile --new "${source}" -o "${SCRATCH}/counter-direct-exit.nms")

file(WRITE "${source}" [=[
script DynamicCount on none {
    in Start; pin Limit: int = 2;
    node Tally: Counter;
    link Limit -> Tally.pin[0];
    link Start -> Tally.in[0];
    link Repeat = Tally.out[1] -> Tally.in[1] { current_delay: 0, initial_delay: 0 };
}
]=])
run_cli(2 "E_FLOW_BUDGET.*Counter feedback has no proven same-frame bound.*Tally"
    compile --new "${source}" -o "${base}")
file(READ "${source}" dynamic)
string(REPLACE "initial_delay: 0" "initial_delay: 1" delayed "${dynamic}")
file(WRITE "${source}" "${delayed}")
run_cli(0 "" compile --new "${source}" -o "${SCRATCH}/counter-dynamic-delayed.nms")

set(count 2)
set(input 1)
string(CONFIGURE "${counter}" finite @ONLY)
string(REPLACE "pin Step = 0;" "pin Step = 1; pin \"Start Index\" = 2147483647;" overflowing "${finite}")
file(WRITE "${source}" "${overflowing}")
run_cli(2 "E_FLOW_BUDGET.*Counter feedback has no proven same-frame bound.*Tally"
    compile --new "${source}" -o "${base}")

set(stem "${SCRATCH}/counter-boundary")
set(boundary_counter [=[
script CounterBoundary on none {
    in Start;
    node Tally: Counter with { pin Count = 1; }
    node Relay: Nop;
    graph Target { in In; out Out; link In -> Out; }
    link Start -> Tally.in[0];
    link Repeat = Relay.out[0] -> Target.in[0] { current_delay: 0, initial_delay: @delay@ };
    link Tally.out[1] -> Relay.in[0]; link Target.out[0] -> Tally.in[@entry@];
}
]=])
file(WRITE "${stem}.overlay.nmf" [=[
overlay Edit on script("CounterBoundary") {
    ref src: node<Nop> = path("Relay"); ref dst: graph = path("Target");
    ref old: link = edge(src.out[0], dst.in[0], delay: 0, current_delay: 0); delete old;
    graph bridge {
        in Activate; out Done; node Hop: Nop;
        link Activate -> Hop.in[0]; link Hop.out[0] -> Done;
    }
    link src.out[0] -> bridge.in[0]; link bridge.out[0] -> dst.in[0];
}
]=])
set(delay 0)
set(entry 1)
string(CONFIGURE "${boundary_counter}" finite @ONLY)
file(WRITE "${stem}.nmf" "${finite}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
foreach(budget IN ITEMS 3 4)
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${stem}.nms" --with-budget "${budget}"
        "${stem}-${budget}.nms" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not set the parent graph's budget to ${budget}")
    endif()
    run_cli(0 "" decompile "${stem}-${budget}.nms" -o "${stem}-${budget}.back.nmf")
    saved_cycle("${stem}-${budget}.back.nmf" "${stem}-${budget}.nms" 0 OFF)
endforeach()
run_cli(0 "" compile "${stem}.overlay.nmf" "${stem}-4.nms" --managed -o "${stem}.fit.nms")
saved_cycle("${stem}.overlay.nmf" "${stem}.fit.nms" 0 OFF)
run_cli(2 "E_FLOW_BUDGET.*CounterBoundary.*file_id=[0-9]+.*needs at least 5 dequeues.*budget 3 permits 4.*port file IDs"
    compile "${stem}.overlay.nmf" "${stem}-3.nms" --managed -o "${stem}.rejected.nms")
if(EXISTS "${stem}.rejected.nms" OR EXISTS "${stem}.rejected.nms.flow-map.json")
    message(FATAL_ERROR "An edit exceeded the parent graph's Counter budget and published an artifact")
endif()

# The original Timer is outside the new managed bridge, but still costs a
# dequeue in the containing graph on either of its same-frame outputs.
set(legacy_timer "${SCRATCH}/legacy-timer-boundary")
set(delay 1)
set(entry 1)
string(CONFIGURE "${boundary_counter}" timer_source @ONLY)
string(REPLACE "node Relay: Nop;" "node Relay: Nop; node Clock: Timer with { pin Duration = 2ms; }"
    timer_source "${timer_source}")
string(REPLACE "link Target.out[0] -> Tally.in[1];"
    "link Target.out[0] -> Clock.in[0];\n    link Clock.out[0] -> Tally.in[1]; link Clock.out[1] -> Tally.in[1];"
    timer_source "${timer_source}")
file(WRITE "${legacy_timer}.nmf" "${timer_source}")
run_cli(0 "" compile --new "${legacy_timer}.nmf" -o "${legacy_timer}.seed.nms")
execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${legacy_timer}.seed.nms" "${legacy_timer}.nms"
    --legacy-timer-integer RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not create a saved integer Timer across the managed boundary")
endif()
foreach(budget IN ITEMS 4 5)
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${legacy_timer}.nms" --with-budget "${budget}"
        "${legacy_timer}-${budget}.nms" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not save the integer Timer graph with budget ${budget}")
    endif()
endforeach()
run_cli(0 "" compile "${stem}.overlay.nmf" "${legacy_timer}-5.nms" --managed -o "${legacy_timer}.fit.nms")
run_cli(2 "E_FLOW_BUDGET.*CounterBoundary.*file_id=[0-9]+.*needs at least 6 dequeues.*budget 4 permits 5"
    compile "${stem}.overlay.nmf" "${legacy_timer}-4.nms" --managed -o "${legacy_timer}.rejected.nms")
if(EXISTS "${legacy_timer}.rejected.nms" OR EXISTS "${legacy_timer}.rejected.nms.flow-map.json")
    message(FATAL_ERROR "An edit exceeded the budget of a saved integer Timer graph and published an artifact")
endif()

# The same path can reset the Counter on each visit. A Level 0 save of the
# loop is a baseline witness, but inserting a bridge adds paths to it.
set(delay 1)
set(entry 0)
string(CONFIGURE "${boundary_counter}" restart @ONLY)
string(REPLACE "\n}" "\n    node Spare: Nop; graph Elsewhere { in In; out Out; link In -> Out; }\n    link Start -> Spare.in[0]; link Spare.out[0] -> Elsewhere.in[0];\n}" restart "${restart}")
file(WRITE "${stem}.restart.nmf" "${restart}")
run_cli(0 "" compile --new "${stem}.restart.nmf" -o "${stem}.restart.nms")
feedback_roundtrip("${stem}.restart" "${stem}.restart.nms" --undelay-feedback 7)
run_cli(2 "E_FLOW_BUDGET.*8002 dequeues.*budget 8000 permits 8001.*port file IDs.*W_FLOW_ZERO_DELAY"
    check "${stem}.overlay.nmf" "${stem}.restart.legacy.nms" --managed)

file(READ "${stem}.overlay.nmf" unrelated)
string(REPLACE "path(\"Relay\")" "path(\"Spare\")" unrelated "${unrelated}")
string(REPLACE "path(\"Target\")" "path(\"Elsewhere\")" unrelated "${unrelated}")
file(WRITE "${stem}.unrelated.nmf" "${unrelated}")
run_cli(0 "W_FLOW_ZERO_DELAY" compile "${stem}.unrelated.nmf" "${stem}.restart.legacy.nms"
    --managed -o "${stem}.unrelated.nms")
saved_cycle("${stem}.unrelated.nmf" "${stem}.unrelated.nms" 7 OFF)

file(READ "${stem}.overlay.nmf" gate)
string(REPLACE "node Hop: Nop;" "node Hop: Counter with { pin Count = 0; }" gate "${gate}")
string(REPLACE "Hop.out[0]" "Hop.out[1]" gate "${gate}")
file(WRITE "${stem}.closed.nmf" "${gate}")
run_cli(0 "W_FLOW_ZERO_DELAY" compile "${stem}.closed.nmf" "${stem}.restart.legacy.nms"
    --managed -o "${stem}.closed.nms")
saved_cycle("${stem}.closed.nmf" "${stem}.closed.nms" 0 OFF)
string(REPLACE "pin Count = 0" "pin Count = 1" reopened "${gate}")
file(WRITE "${stem}.reopened.nmf" "${reopened}")
run_cli(2 "E_FLOW_BUDGET.*CounterBoundary.*8002 dequeues.*budget 8000 permits 8001"
    compile "${stem}.reopened.nmf" "${stem}.closed.nms" --managed -o "${stem}.reopened.nms")
if(EXISTS "${stem}.reopened.nms" OR EXISTS "${stem}.reopened.nms.flow-map.json")
    message(FATAL_ERROR "Changing Count reopened same-frame feedback and published an artifact")
endif()

# The branch change alone activates an existing control path across the
# managed boundary. The saved-graph DRC must see that newly reachable arc.
file(READ "${stem}.overlay.nmf" switch_gate)
string(REPLACE "node Hop: Nop;" "node Hop: \"Binary Switch\" with { pin Condition = false; }"
    switch_gate "${switch_gate}")
file(WRITE "${stem}.switch-closed.nmf" "${switch_gate}")
run_cli(0 "W_FLOW_ZERO_DELAY" compile "${stem}.switch-closed.nmf" "${stem}.restart.legacy.nms"
    --managed -o "${stem}.switch-closed.nms")
saved_cycle("${stem}.switch-closed.nmf" "${stem}.switch-closed.nms" 0 OFF)
string(REPLACE "pin Condition = false" "pin Condition = true" switch_reopened "${switch_gate}")
file(WRITE "${stem}.switch-reopened.nmf" "${switch_reopened}")
run_cli(2 "E_FLOW_BUDGET.*CounterBoundary.*8002 dequeues.*budget 8000 permits 8001"
    compile "${stem}.switch-reopened.nmf" "${stem}.switch-closed.nms" --managed -o "${stem}.switch-reopened.nms")
if(EXISTS "${stem}.switch-reopened.nms" OR EXISTS "${stem}.switch-reopened.nms.flow-map.json")
    message(FATAL_ERROR "Changing the Switch condition reopened same-frame feedback and published an artifact")
endif()

function(save_counter_v1 seed output)
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${seed}" "${output}" --legacy-counter
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not save the original Counter version in ${output}")
    endif()
endfunction()

set(legacy_counter "${SCRATCH}/counter-v1")
string(REPLACE "pin Count = 1;" "pin Count = 5; pin Step = 2; pin \"Start Index\" = 7;"
    stepped "${finite}")
file(WRITE "${legacy_counter}.nmf" "${stepped}")
run_cli(0 "" compile --new "${legacy_counter}.nmf" -o "${legacy_counter}.seed.nms")
save_counter_v1("${legacy_counter}.seed.nms" "${legacy_counter}.nms")
run_cli(0 "" decompile "${legacy_counter}.nms" -o "${legacy_counter}.back.nmf")
saved_cycle("${legacy_counter}.back.nmf" "${legacy_counter}.nms" 0 OFF)
run_cli(0 "" compile "${legacy_counter}.back.nmf" "${legacy_counter}.nms" -o "${legacy_counter}.again.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${legacy_counter}.nms" "${legacy_counter}.again.nms"
    RESULT_VARIABLE difference)
if(NOT difference EQUAL 0)
    message(FATAL_ERROR "The original Counter version changed during a Level 0 roundtrip")
endif()

# Original Counter stops when current > Count + Start - 1. With an added
# bridge it uses 4 Counter visits and 3 visits to each of the other children.
foreach(budget IN ITEMS 11 12)
    execute_process(COMMAND "${FIXTURE_IDS}" "${DATA_DIR}" "${legacy_counter}.nms" --with-budget "${budget}"
        "${legacy_counter}-${budget}.nms" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not save the original Counter with budget ${budget}")
    endif()
endforeach()
run_cli(0 "" compile "${stem}.overlay.nmf" "${legacy_counter}-12.nms" --managed -o "${legacy_counter}.fit.nms")
saved_cycle("${stem}.overlay.nmf" "${legacy_counter}.fit.nms" 0 OFF)
run_cli(2 "E_FLOW_BUDGET.*CounterBoundary.*13 dequeues.*budget 11 permits 12.*port file IDs"
    compile "${stem}.overlay.nmf" "${legacy_counter}-11.nms" --managed -o "${legacy_counter}.rejected.nms")
if(EXISTS "${legacy_counter}.rejected.nms" OR EXISTS "${legacy_counter}.rejected.nms.flow-map.json")
    message(FATAL_ERROR "Over-budget feedback through the original Counter published an artifact")
endif()

# Zero step exits on the reset visit. The shortest negative step requires
# negating INT32_MIN in the original comparison, so its budget is unproven.
foreach(test IN ITEMS zero overflow)
    if(test STREQUAL "zero")
        set(step 0)
        set(start 1)
        set(witness 0)
    else()
        set(step -2147483648)
        set(start -1)
        set(witness 7)
    endif()
    string(REPLACE "pin Count = 1;" "pin Count = 1; pin Step = ${step}; pin \"Start Index\" = ${start};"
        adjusted "${restart}")
    set(case "${legacy_counter}-${test}")
    file(WRITE "${case}.nmf" "${adjusted}")
    run_cli(0 "" compile --new "${case}.nmf" -o "${case}.seed.nms")
    save_counter_v1("${case}.seed.nms" "${case}.delayed.nms")
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${case}.delayed.nms" "${case}.nms"
        --undelay-feedback RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not prepare the original Counter ${test} loop")
    endif()
    run_cli(0 "" decompile "${case}.nms" -o "${case}.back.nmf")
    saved_cycle("${case}.back.nmf" "${case}.nms" "${witness}" OFF)
endforeach()
run_cli(0 "" compile "${stem}.overlay.nmf" "${legacy_counter}-zero.nms" --managed -o "${legacy_counter}.zero.nms")
run_cli(2 "E_FLOW_ZERO_DELAY.*Iteration budget proof is unavailable.*state_or_data_effect"
    check "${stem}.overlay.nmf" "${legacy_counter}-overflow.nms" --managed)

set(stem "${SCRATCH}/ordered-event-lift")
file(WRITE "${stem}.nmf" [=[
script OrderedSignals on none {
    in Begin; in End; out Tick; out Heard;
    lifecycle(start: Begin, stop: End);
    on messageHandler(message("Ordered delivery")) { emit Heard; }
    on frameHandler(frame) { emit Tick; }
    order frameHandler < messageHandler;
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" ordered)
if(NOT ordered MATCHES "control_lift: \"events[.]v15\"" OR NOT ordered MATCHES "order tick < received;")
    message(FATAL_ERROR "Expected the saved frame-before-message dispatch constraint")
endif()
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.nms" original)
file(SHA256 "${stem}.again.nms" replayed)
if(NOT replayed STREQUAL original)
    message(FATAL_ERROR "The ordered event graph changed on replay")
endif()
string(REPLACE "order tick < received;" "order received < tick;" modified "${ordered}")
file(WRITE "${stem}.edited.nmf" "${modified}")
run_cli(2 "E_FLOW_PRECONDITION" compile "${stem}.edited.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.again.nms" after)
if(NOT after STREQUAL original)
    message(FATAL_ERROR "The rejected event order changed the output")
endif()

set(stem "${SCRATCH}/event-storage-lift")
file(WRITE "${stem}.nmf" [=[
script StoreSignal on none {
    in Start; in Stop; out Heard;
    pin Number: int; pout Sample: int;
    lifecycle(start: Start, stop: Stop);
    on listen(message("Store delivery")) { Sample = Number; emit Heard; }
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" stored)
if(NOT stored MATCHES "control_lift: \"events[.]v15\"" OR NOT stored MATCHES "pin Number: int;" OR
   NOT stored MATCHES "Sample = Number;")
    message(FATAL_ERROR "The lifted input needs to keep its unbound interface")
endif()
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.nms" original)
file(SHA256 "${stem}.again.nms" replayed)
if(NOT replayed STREQUAL original)
    message(FATAL_ERROR "The data interface changed on event replay")
endif()

set(stem "${SCRATCH}/event-branch-lift")
file(WRITE "${stem}.nmf" [=[
script CompareSignal on none {
    in Start; in Stop; out Match; out Miss;
    pin Candidate: int = 16777216;
    lifecycle(start: Start, stop: Stop);
    on listen(message("Compare delivery")) {
        if Candidate != 16777217 { emit Miss; } else { emit Match; }
    }
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" branch)
if(NOT branch MATCHES "control_lift: \"events[.]v15\"" OR NOT branch MATCHES "if Candidate != 16777217" OR
   branch MATCHES "wire o_[0-9]+:")
    message(FATAL_ERROR "The signed comparison should be part of the recovered event body")
endif()
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.nms" original)
file(SHA256 "${stem}.again.nms" replayed)
if(NOT replayed STREQUAL original)
    message(FATAL_ERROR "The signed comparison graph changed on event replay")
endif()

set(compound_event [=[
script CompoundSignal on none {
    in Start; in Stop; out Match; out Miss;
    pin Left: bool = true; pin Right: bool = false; pin Last: bool = false;
    lifecycle(start: Start, stop: Stop);
    on listen(message("Compound delivery")) {
        if @predicate@ { emit Match; } else { emit Miss; }
    }
}
]=])
foreach(case IN ITEMS equal unequal nested grouped compare-operands)
    if(case STREQUAL "equal")
        set(predicate "Left == Right")
    elseif(case STREQUAL "unequal")
        set(predicate "Left != Right")
    elseif(case STREQUAL "nested")
        set(predicate "Left && !(Right || Last)")
    elseif(case STREQUAL "grouped")
        set(predicate "(Left || Right) && Last")
    else()
        set(predicate "(Left && Right) != (Right || Last)")
    endif()
    set(stem "${SCRATCH}/event-compound-${case}")
    string(CONFIGURE "${compound_event}" input @ONLY)
    file(WRITE "${stem}.nmf" "${input}")
    run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
    run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.back.nmf")
    file(READ "${stem}.back.nmf" compound)
    string(FIND "${compound}" "if ${predicate} {" recovered)
    if(NOT compound MATCHES "control_lift: \"events[.]v15\"" OR recovered LESS 0)
        message(FATAL_ERROR "Expected the recovered condition '${predicate}'")
    endif()
    run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
    file(SHA256 "${stem}.nms" original)
    file(SHA256 "${stem}.again.nms" replayed)
    if(NOT replayed STREQUAL original)
        message(FATAL_ERROR "The compound condition '${predicate}' changed on event replay")
    endif()
endforeach()

set(stem "${SCRATCH}/event-update-lift")
file(WRITE "${stem}.nmf" [=[
script AtomicDelivery on none {
    in Start; in Stop; out Done;
    pin Divisor: int = 2; pin Choose: bool = true; pin Skip: bool = false;
    pout Left: int = 7; pout Right: int = 5;
    lifecycle(start: Start, stop: Stop);
    on listen(message("Swap")) {
        update {
            Left = Right;
            Right = -(Left % Divisor) + Right;
            Left = Right + 1;
        }
        update {
            Left = 0;
            if Choose && !Skip { Right = Left; } else { Left = Right; }
        }
        emit Done;
    }
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.back.nmf")
file(READ "${stem}.back.nmf" update)
string(REGEX MATCHALL "update [{]" updates "${update}")
list(LENGTH updates update_count)
if(NOT update MATCHES "control_lift: \"events[.]v15\"" OR NOT update_count EQUAL 2 OR
   NOT update MATCHES "Right = -[(]Left % Divisor[)] \\+ Right;" OR
   NOT update MATCHES "if Choose && !Skip")
    message(FATAL_ERROR "Expected separate straight and conditional update blocks")
endif()
run_cli(0 "" check "${stem}.back.nmf" "${stem}.nms")
run_cli(0 "" compile "${stem}.back.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.nms" original)
file(SHA256 "${stem}.again.nms" replayed)
if(NOT replayed STREQUAL original)
    message(FATAL_ERROR "The event update graph changed on replay")
endif()
string(REPLACE "Left % Divisor" "Left / Divisor" modified "${update}")
file(WRITE "${stem}.edited.nmf" "${modified}")
run_cli(2 "E_FLOW_PRECONDITION" compile "${stem}.edited.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.again.nms" after)
if(NOT after STREQUAL original)
    message(FATAL_ERROR "The rejected lifted update changed the output")
endif()

set(folded_update [=[
script FoldedUpdate on none {
    in Start; in Stop; out Done;
    pin Divisor: int = 2; pin Gate: bool = true;
    pout Left: int = 7; pout Right: int = 5; pout Note: int = 0;
    pout Ready: bool = false;
    lifecycle(start: Start, stop: Stop);
    on triggered(@trigger@) {
        @body@
        emit Done;
    }
}
]=])
foreach(case IN ITEMS leading trailing conditional)
    if(case STREQUAL "leading")
        set(trigger "frame")
        set(body "update { Left = -2147483648; Right = Left % -1; }")
        set(literal "Left = -2147483648;")
    elseif(case STREQUAL "trailing")
        set(trigger "message(\"Folded delivery\")")
        set(body "update { Left = Right; Right = Left / Divisor; Ready = true; } Note = 8;")
        set(literal "Ready = true;")
    else()
        set(trigger "message(\"Folded delivery\")")
        set(body "update { if Gate { Ready = true; } else { Right = 9; } }")
        set(literal "Right = 9;")
    endif()
    set(stem "${SCRATCH}/event-folded-update-${case}")
    string(CONFIGURE "${folded_update}" input @ONLY)
    file(WRITE "${stem}.nmf" "${input}")
    run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
    run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.inline.nmf")
    file(READ "${stem}.inline.nmf" inline_view)
    string(FIND "${inline_view}" "${literal}" literal_at)
    if(NOT inline_view MATCHES "control_lift: \"events[.]v15\"" OR literal_at LESS 0)
        message(FATAL_ERROR "Expected a folded literal inside the recovered ${case} update")
    endif()
    run_cli(0 "" check "${stem}.inline.nmf" "${stem}.nms")
    run_cli(0 "" compile "${stem}.inline.nmf" "${stem}.nms" -o "${stem}.again.nms")
    run_cli(0 "" decompile "${stem}.nms" --lift -o "${stem}.back.nmf")
    file(READ "${stem}.back.nmf" view)
    if(case STREQUAL "trailing" AND NOT view MATCHES "            Ready = true;\n        }\n        Note = 8;")
        message(FATAL_ERROR "The ordinary write after the update belongs outside the block")
    endif()
    string(REGEX REPLACE "^// nmf raw sidecar[^\n]*\n" "" detached "${view}")
    file(WRITE "${stem}.detached.nmf" "${detached}")
    run_cli(0 "" compile --new "${stem}.detached.nmf" -o "${stem}.detached.nms")
    file(SHA256 "${stem}.nms" original)
    file(SHA256 "${stem}.again.nms" replayed)
    file(SHA256 "${stem}.detached.nms" lowered)
    if(NOT replayed STREQUAL original OR NOT lowered STREQUAL original)
        message(FATAL_ERROR "The folded ${case} update changed on replay or independent lowering")
    endif()
endforeach()

string(REPLACE "Right = 9;" "Right = 8;" edited "${inline_view}")
file(WRITE "${stem}.edited.nmf" "${edited}")
run_cli(2 "E_FLOW_PRECONDITION" compile "${stem}.edited.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.again.nms" after)
if(NOT after STREQUAL original)
    message(FATAL_ERROR "The rejected folded update changed the output")
endif()

set(stem "${SCRATCH}/arithmetic-event-lift")
file(WRITE "${stem}.nmf" [=[
script ArithmeticEvents on none {
    in Start; in Stop; out Done;
    pin Gate: bool = true; pin Divisor: int = 2;
    pout Left: int = 7; pout Right: int = 3; pout Ready: bool;
    lifecycle(start: Start, stop: Stop);
    on listen(frame) {
        if (Left + 1) / Divisor >= Right % 3 {
            Right = Right + 1;
        }
        update {
            Left = Right;
            Ready = Gate || Left % Divisor == 1;
        }
        emit Done;
    }
}
]=])
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nms")
run_cli(0 "" decompile "${stem}.nms" --lift --inline-raw -o "${stem}.inline.nmf")
file(READ "${stem}.inline.nmf" inline_view)
string(FIND "${inline_view}" "if (Left + 1) / Divisor >= Right % 3 {" branch)
string(FIND "${inline_view}" "Ready = Gate || Left % Divisor == 1;" assignment)
if(NOT inline_view MATCHES "control_lift: \"events[.]v15\"" OR branch LESS 0 OR assignment LESS 0)
    message(FATAL_ERROR "Expected the checked condition and short-circuit assignment in the lifted frame handler")
endif()
run_cli(0 "" check "${stem}.inline.nmf" "${stem}.nms")
run_cli(0 "" compile "${stem}.inline.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.nms" original)
file(SHA256 "${stem}.again.nms" replayed)
if(NOT replayed STREQUAL original)
    message(FATAL_ERROR "The arithmetic event graph changed on replay")
endif()
string(REPLACE ">= Right % 3" "> Right % 3" edited "${inline_view}")
file(WRITE "${stem}.edited.nmf" "${edited}")
run_cli(2 "E_FLOW_PRECONDITION" compile "${stem}.edited.nmf" "${stem}.nms" -o "${stem}.again.nms")
file(SHA256 "${stem}.again.nms" after)
if(NOT after STREQUAL original)
    message(FATAL_ERROR "The rejected arithmetic condition changed the output")
endif()

# A then after a statement that starts a node is a handler of the node's
# output; unnamed handlers that only pass pulses on are links. Written
# either way, the graph compiles to the same file. Of the nodes one output
# starts the last linked runs first, so its links are last statement first.
set(head [=[script S on none {
    in Go; in Alt; out Done; out Other;
    node a: Nop; node b: Nop; node t: Test;
]=])
set(chain [=[    flow (any(Go, Alt)) { emit a.in[0] then b.in[0] then Done; }]=])
set(chain_links [=[    link Go -> a.in[0]; link Alt -> a.in[0]; link a.out[0] -> b.in[0]; link b.out[0] -> Done;]=])
set(branch [=[    flow (Go) { emit t.in[0] then out["True"] { emit Done; } then out["False"] { emit Other; } }]=])
set(branch_links [=[    link Go -> t.in[0]; link t.out["True"] -> Done; link t.out["False"] -> Other;]=])
set(block [=[    flow (Go) { emit a.in[0] then { emit b.in[0]; emit Done; } }]=])
set(block_links [=[    link Go -> a.in[0]; link a.out[0] -> Done; link a.out[0] -> b.in[0];]=])
# The links of one output trade places alone, however flows name it.
set(fork [=[    flow (Go) { emit a.in[0]; }
    flow (a.out[0]) { emit b.in[0] then Done; emit t.in[0]; }
    flow (a.out["Out 0"]) { emit Other; }]=])
set(fork_links [=[    link Go -> a.in[0]; link a.out[0] -> Other; link a.out[0] -> t.in[0]; link a.out[0] -> b.in[0];
    link b.out[0] -> Done;]=])
foreach(name IN ITEMS chain branch block fork)
    file(WRITE "${SCRATCH}/then-${name}.nmf" "${head}${${name}}\n}\n")
    file(WRITE "${SCRATCH}/then-${name}.links.nmf" "${head}${${name}_links}\n}\n")
    run_cli(0 "" compile --new "${SCRATCH}/then-${name}.nmf" -o "${SCRATCH}/then-${name}.nms")
    run_cli(0 "" compile --new "${SCRATCH}/then-${name}.links.nmf" -o "${SCRATCH}/then-${name}.links.nms")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                            "${SCRATCH}/then-${name}.nms" "${SCRATCH}/then-${name}.links.nms" RESULT_VARIABLE same)
    if(NOT same EQUAL 0)
        message(FATAL_ERROR "then ${name} does not compile to its links")
    endif()
endforeach()

# Op<Name> runs the parameter operation Name, whose guid Op keeps in its two
# locals; it compiles to the Op whose locals are written out. Op creates its
# parameters, so with gives them the types of the function it runs.
set(op_head [=[script S on none {
    in Go; out Done;
    local a: int = 7; local b: int = 3; local rest: int = 0;
]=])
set(op_tail [=[
    link Go -> mod.in[0]; link mod.out[0] -> Done;
}
]=])
set(op_named [=[    node mod: Op<Modulo> with { pin p1: int = a; pin p2: int = b; pout res: int -> rest; }]=])
set(op_locals [=[    node mod: Op with { pin p1: int = a; pin p2: int = b; pout res: int -> rest; local[0]: int = 708790966; local[1]: int = 1966754336; }]=])
foreach(name IN ITEMS op_named op_locals)
    file(WRITE "${SCRATCH}/${name}.nmf" "${op_head}${${name}}${op_tail}")
    run_cli(0 "" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                        "${SCRATCH}/op_named.nms" "${SCRATCH}/op_locals.nms" RESULT_VARIABLE same)
if(NOT same EQUAL 0)
    message(FATAL_ERROR "Op<Modulo> does not compile to the Op that keeps Modulo's guid")
endif()
set(bad_not_op [=[    node mod: Nop<Modulo>;]=])
set(bad_unknown [=[    node mod: Op<NoSuchOperation>;]=])
set(bad_locals [=[    node mod: Op<Modulo> with { local[0]: int = 1; }]=])
set(bad_fixed [=[    node mod: TT_Debug with { pin DebugText: int = 2; }]=])
set(bad_not_op_says "Only an Op node names the operation it runs")
set(bad_unknown_says "'NoSuchOperation' is neither a declared operation nor one the host has")
set(bad_locals_says "An Op node's operation gives its locals their values")
set(bad_fixed_says "The override type differs from slot 'DebugText'")
foreach(name IN ITEMS bad_not_op bad_unknown bad_locals bad_fixed)
    file(WRITE "${SCRATCH}/${name}.nmf" "${op_head}${${name}}${op_tail}")
    run_cli(2 "${${name}_says}" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()

# A wire that calls an imported parameter operation compiles to that
# operation, its inputs linked from the graph's parameters; a pin that
# names the wire reads the operation's result.
set(wire_head [=[import operations as O;
import types as T;
script S on none {
    in Go;
    out Done;
    local o: CK3dEntity = none;
    local a: int = 7;
    local b: int = 3;
]=])
set(wire_tail [=[
    node d: TT_Debug with { pin DebugText: string = n; }
    link Go -> d.in[0];
    link d.out[0] -> Done;
}
]=])
set(wire_call [=[    wire n: string = O."Get Name"(o);]=])
set(wire_item [=[    operation n: O."Get Name"(T."3D Entity") -> str;
    link o -> n.pin[0];]=])
foreach(name IN ITEMS wire_call wire_item)
    file(WRITE "${SCRATCH}/${name}.nmf" "${wire_head}${${name}}${wire_tail}")
    run_cli(0 "" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                        "${SCRATCH}/wire_call.nms" "${SCRATCH}/wire_item.nms" RESULT_VARIABLE same)
if(NOT same EQUAL 0)
    message(FATAL_ERROR "A wire calling Get Name does not compile to the operation it calls")
endif()
set(bad_unimported [=[    wire n: string = "Get Name"(o);]=])
set(bad_no_function [=[    wire n: string = O.Modulo(a, b);]=])
set(bad_literal [=[    wire n: string = O.Modulo(a, 3);]=])
set(bad_unimported_says "'Get Name' is not declared in this graph")
set(bad_no_function_says "Operation 'Modulo' has no function from these arguments' types to 'string'")
set(bad_literal_says "An operation a wire calls takes parameters of the graph by name")
foreach(name IN ITEMS bad_unimported bad_no_function bad_literal)
    file(WRITE "${SCRATCH}/${name}.nmf" "${wire_head}${${name}}${wire_tail}")
    run_cli(2 "${${name}_says}" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()

# A statement may name with via the native node that makes it: an Identity,
# a Parameter Selector or an Op computes an assignment, a Test or a Binary
# Switch an if, a Switch On Parameter a case. It compiles to that node, its
# pins holding what the statement shows and the place it writes taking its
# output, started where the statement is, its outputs running the thens and
# branches; the same graph written with nodes and links compiles the same.
# A with may add slots after its block's own in a lane the block lets vary.
set(via_head [=[import operations as O;
script S on none {
    in Go; in Small; out Big; out One; out Two; out Other;
    local x: int = 0; local y: int = 3; local z: int = 0; local w: int = 0;
]=])
set(via_statements [=[    node id: Identity; node add: Op; node sel: "Parameter Selector";
    node t: Test; node sw: "Switch On Parameter";
    flow (Go) {
        x = 5 via id then {
            z = x + y via add then {
                if z > 4 via t { emit Big; } else { w = 7 via sel.in[2]; }
            }
        }
    }
    flow (Small) { w = 1 via sel.in[0]; }
    flow (sel.out[0]) {
        case w via sw { 1: { emit One; } 2: { emit Two; } default: { emit Other; } }
    }
}
]=])
set(via_nodes [=[    node id: Identity with { pin "pIn 0": int = 5; pout "pOut 0": int -> x; }
    node add: Op<Addition> with { pin p1: int = x; pin p2: int = y; pout res: int -> z; }
    node sel: "Parameter Selector" with {
        add in "In 2";
        pin "pIn 0": int = 1; pin "pIn 1": int = 0; add pin "pIn 2": int = 7;
        pout Selected: int -> w;
    }
    node t: Test with { pin Test = 5; pin A: int = z; pin B: int = 4; }
    node sw: "Switch On Parameter" with {
        add out "Out 2";
        pin Test: int = w; pin "Pin 1": int = 1; add pin "Pin 2": int = 2;
    }
    link Go -> id.in[0]; link Small -> sel.in[0]; link sel.out[0] -> sw.in[0];
    link id.out[0] -> add.in[0]; link add.out[0] -> t.in[0];
    link t.out[0] -> Big; link t.out[1] -> sel.in[2];
    link sw.out[1] -> One; link sw.out[2] -> Two; link sw.out[0] -> Other;
}
]=])
foreach(name IN ITEMS via_statements via_nodes)
    file(WRITE "${SCRATCH}/${name}.nmf" "${via_head}${${name}}")
    run_cli(0 "" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                        "${SCRATCH}/via_statements.nms" "${SCRATCH}/via_nodes.nms" RESULT_VARIABLE same)
if(NOT same EQUAL 0)
    message(FATAL_ERROR "Statements with via do not compile to the nodes they name")
endif()
# A pin takes a parameter of a type derived from its own, or one its type
# derives from, as CK connects them: a percentage from a float. Unrelated
# types still fail.
file(WRITE "${SCRATCH}/derived.nmf" [=[script S on none {
    local ratio: float = 0.5;
    node mix: Interpolator with { pin Value: percentage = ratio; }
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/derived.nmf" -o "${SCRATCH}/derived.nms")
file(WRITE "${SCRATCH}/unrelated.nmf" [=[script S on none {
    local ratio: str = "half";
    node mix: Interpolator with { pin Value: percentage = ratio; }
}
]=])
run_cli(2 "of a type derived from it" compile --new "${SCRATCH}/unrelated.nmf"
        -o "${SCRATCH}/unrelated.nms")
# Several outputs write one Local as their nodes run; a slot a with saves
# under another name keeps that name when a via statement or a route gives
# it, and its readers link from it.
file(WRITE "${SCRATCH}/writers.nmf" [=[script S on none {
    in Go; in Stop; local active: bool = false;
    node set: Identity with { @[raw_name: "Input"] pout "pOut 0"; }
    node off: Identity with { pin "pIn 0": bool = false; @[raw_name: "Input"] pout "pOut 0": bool -> active; }
    node copy: Identity with { pin "pIn 0": bool = true; @[raw_name: "Result"] pout "pOut 0": bool as copied; }
    node keep: Identity with { pin "pIn 0": bool = copied; }
    flow (Go) { active = true via set; }
    link Stop -> off.in[0];
}
]=])
run_cli(0 "" compile --new "${SCRATCH}/writers.nmf" -o "${SCRATCH}/writers.nms")
run_cli(0 "" decompile --records "${SCRATCH}/writers.nms" -o "${SCRATCH}/writers.records.nmf")
file(READ "${SCRATCH}/writers.records.nmf" writers)
# "Input" and "Result", as the records spell names.
string(REGEX MATCHALL "name: bytes\"(496e707574|526573756c74)\"" saved "${writers}")
list(LENGTH saved saved_count)
if(NOT saved_count EQUAL 3)
    message(FATAL_ERROR "Labelled outputs should keep their saved names:\n${writers}")
endif()
set(via_bad_head [=[script S on none {
    in Go; out A; out B; local x: int = 0; local y: int = 0;
    node id: Identity; node id2: Identity; node t: Test; node sel: "Parameter Selector";
]=])
set(via_read_after [=[    flow (Go) { x = 1 via id; y = x via id2; }]=])
set(via_read_named [=[    on go(Go) { x = 1 via id; y = x via id2; }]=])
set(via_read_priority [=[    node first: Nop; @[priority: 1] node late: Identity;
    link Go -> first.in[0]; flow (first.out[0]) { x = 1 via id; y = x via late; }]=])
set(via_twice [=[    flow (Go) { x = 1 via id; } flow (A) { x = 2 via id; }]=])
set(via_two_places [=[    flow (Go) { x = 1 via sel.in[0]; } flow (A) { y = 2 via sel.in[1]; }]=])
set(via_register [=[    reg r: int = 0; flow (Go) { r = 1 via id; }]=])
set(via_misspelt [=[    flow (Go) { xx = 1 via id; }]=])
set(via_let_written [=[    flow (Go) { let x = 1 via id; }]=])
set(via_let_twice [=[    flow (Go) { let n = 1 via id; let n = 2 via id2; }]=])
set(via_let_rewritten [=[    flow (Go) { let n = 1 via id then { n = 2 via id2; } }]=])
set(via_let_typed [=[    flow (Go) { let n: int = 1 via id; }]=])
set(via_unnamed_if [=[    flow (Go) { if x > 1 { emit A; } }]=])
set(via_wrong_node [=[    flow (Go) { if x > 1 via id { emit A; } }]=])
set(via_given [=[    node own: Identity with { pin "pIn 0": int = 2; } flow (Go) { x = 1 via own; }]=])
set(with_fixed [=[    node n: Timer with { add out Later; } link Go -> n.in[0];]=])
set(with_untyped [=[    node sw: "Switch On Parameter" with { add pin "Pin 2" = 2; } link Go -> sw.in[0];]=])
set(via_read_after_says "The statement that writes 'x' may run after this")
set(via_read_named_says "'x' is written when the node of its via statement runs, after this")
set(via_read_priority_says "The statement that writes 'x' may run after this")
set(via_twice_says "'id' is started by another via statement")
set(via_two_places_says "A Parameter Selector's statements write one place")
set(via_register_says "Only the handlers write register 'r'; a local is written by nodes and handlers")
set(via_misspelt_says "'xx' is not declared; to name the node's output so, write 'let xx = ...'")
set(via_let_written_says "'x' is declared in this graph already; to write it, leave out let")
set(via_let_twice_says "'n' is declared in this graph already")
set(via_let_rewritten_says "'n' names an output of 'id', which only a let of that node gives")
set(via_let_typed_says "A let a node makes has the type of the node's output")
set(via_unnamed_if_says "A flow is links")
set(via_wrong_node_says "An if's via names a Binary Switch or a Test")
set(via_given_says "'pIn 0' of 'own' is given by the via statement that starts it")
set(with_fixed_says "The block has a fixed number of these pulses; with adds no 'Later'")
set(with_untyped_says "A slot with adds names its type")
foreach(name IN ITEMS via_read_after via_read_named via_read_priority via_twice via_two_places via_register via_misspelt
                      via_let_written via_let_twice via_let_rewritten via_let_typed via_unnamed_if
                      via_wrong_node via_given with_fixed with_untyped)
    file(WRITE "${SCRATCH}/${name}.nmf" "${via_bad_head}${${name}}\n}\n")
    run_cli(2 "${${name}_says}" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()
# Each statement of one Selector names its output with let; a graph inside
# may use a name of the graph around it for an output of its own.
set(via_let_selector [=[    node b: Identity with { pin "pIn 0": int = picked; }
    flow (Go) { let picked = 1 via sel.in[0] then b.in[0]; }
    graph inner {
        in Go; local seen: int = 0;
        node own: Identity; node copy: Identity;
        flow (Go) { let x = 4 via own then seen = x via copy; }
    }
    link Go -> inner.in["Go"];
]=])
string(REPLACE "1 via sel.in[0] then b.in[0]; }" "1 via sel.in[0]; let picked = 2 via sel.in[1]; }"
       via_let_selector_twice "${via_let_selector}")
foreach(name IN ITEMS via_let_selector via_let_selector_twice)
    file(WRITE "${SCRATCH}/${name}.nmf" "${via_bad_head}${${name}}\n}\n")
    run_cli(0 "" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()
# Statements after an if with via start with it; its branches run when the
# node answers, as a then's would.
set(via_then_sibling [=[    flow (Go) { if x > 1 via t { emit A; } emit B; }]=])
file(WRITE "${SCRATCH}/via_then_sibling.nmf" "${via_bad_head}${via_then_sibling}\n}\n")
run_cli(0 "" compile --new "${SCRATCH}/via_then_sibling.nmf" -o "${SCRATCH}/via_then_sibling.nms")
# An Op's statement may call the operation it runs, through an import of
# operations; it compiles to Op<Name> with the operands in its pins.
set(via_call [=[import operations as O;
script S on none {
    in Go; out Done;
    local a: int = 7; local b: int = 3; local rest: int = 0;
    node mod: Op;
    flow (Go) { rest = O.Modulo(a, b) via mod then Done; }
}
]=])
set(via_unimported [=[script S on none {
    in Go; out Done;
    local a: int = 7; local b: int = 3; local rest: int = 0;
    node mod: Op;
    flow (Go) { rest = O.Modulo(a, b) via mod then Done; }
}
]=])
file(WRITE "${SCRATCH}/via_call.nmf" "${via_call}")
run_cli(0 "" compile --new "${SCRATCH}/via_call.nmf" -o "${SCRATCH}/via_call.nms")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                        "${SCRATCH}/via_call.nms" "${SCRATCH}/op_named.nms" RESULT_VARIABLE same)
if(NOT same EQUAL 0)
    message(FATAL_ERROR "An Op's statement calling Modulo does not compile to Op<Modulo>")
endif()
file(WRITE "${SCRATCH}/via_unimported.nmf" "${via_unimported}")
run_cli(2 "'Modulo' is not an operation of an import" compile --new "${SCRATCH}/via_unimported.nmf"
        -o "${SCRATCH}/via_unimported.nms")
# A node's output its with names is read by that name, through a link from
# the output; a let with via names its node's output so.
set(alias_named [=[script S on none {
    in Go;
    node a: Identity with { pin "pIn 0": int = 3; pout "pOut 0": int as three; }
    node b: Identity with { pin "pIn 0": int = three; }
    link Go -> a.in[0]; link a.out[0] -> b.in[0];
}
]=])
set(alias_via [=[script S on none {
    in Go;
    node a: Identity;
    node b: Identity with { pin "pIn 0": int = three; }
    flow (Go) { let three = 3 via a then b.in[0]; }
}
]=])
foreach(name IN ITEMS alias_named alias_via)
    file(WRITE "${SCRATCH}/${name}.nmf" "${${name}}")
    run_cli(0 "" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nms")
endforeach()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                        "${SCRATCH}/alias_named.nms" "${SCRATCH}/alias_via.nms" RESULT_VARIABLE same)
if(NOT same EQUAL 0)
    message(FATAL_ERROR "A let with via naming an output differs from the output's with naming it")
endif()
run_cli(0 "" decompile "${SCRATCH}/alias_named.nms" -o "${SCRATCH}/alias_named.back.nmf")
file(READ "${SCRATCH}/alias_named.back.nmf" back)
if(NOT back MATCHES "link a\\.pout\\[0\\] -> b\\.pin\\[0\\];")
    message(FATAL_ERROR "A pin reading an output by its name is not linked to it\n${back}")
endif()
string(REPLACE "pin \"pIn 0\": int = three;" "pin \"pIn 0\": int = three; pout \"pOut 0\": int as three;"
       alias_twice "${alias_named}")
file(WRITE "${SCRATCH}/alias_twice.nmf" "${alias_twice}")
run_cli(2 "'three' is declared twice in this graph" compile --new "${SCRATCH}/alias_twice.nmf"
        -o "${SCRATCH}/alias_twice.nms")
# A value of several numbers is written with the name its host gives the type.
set(composite [=[script S on none {
    in Go;
    local tint: color = color(1, 0.5, 0, 1);
    node a: Identity with { pin "pIn 0": color = tint; }
    link Go -> a.in[0];
}
]=])
file(WRITE "${SCRATCH}/composite.nmf" "${composite}")
run_cli(0 "" compile --new "${SCRATCH}/composite.nmf" -o "${SCRATCH}/composite.nms")
run_cli(0 "" decompile --view "${SCRATCH}/composite.nms" -o "${SCRATCH}/composite.view")
file(READ "${SCRATCH}/composite.view" view)
if(NOT view MATCHES "Color\\(1\\.0, 0\\.5, 0\\.0, 1\\.0\\)")
    message(FATAL_ERROR "color(1, 0.5, 0, 1) does not store its numbers\n${view}")
endif()
string(REPLACE "color(1, 0.5, 0, 1)" "color(1, \"half\", 0, 1)" composite_text "${composite}")
file(WRITE "${SCRATCH}/composite_text.nmf" "${composite_text}")
run_cli(2 "color takes numbers" compile --new "${SCRATCH}/composite_text.nmf" -o "${SCRATCH}/composite_text.nms")
string(REPLACE "color(1, 0.5, 0, 1)" "color(1e39, 0.5, 0, 1)" composite_inf "${composite}")
file(WRITE "${SCRATCH}/composite_inf.nmf" "${composite_inf}")
run_cli(2 "color takes numbers" compile --new "${SCRATCH}/composite_inf.nmf" -o "${SCRATCH}/composite_inf.nms")
# A then claims only the output it follows: another output of the node may
# have readers of its own.
set(then_other [=[script S on none {
    in Go; out Done; out Other;
    node test: Test with { pin A: int = 1; pin B: int = 2; }
    flow (Go) { emit test.in[0] then out[0] { emit Done; } }
    link test.out[1] -> Other;
}
]=])
file(WRITE "${SCRATCH}/then_other.nmf" "${then_other}")
run_cli(0 "" compile --new "${SCRATCH}/then_other.nmf" -o "${SCRATCH}/then_other.nms")
string(REPLACE "test.out[1] -> Other" "test.out[0] -> Other" then_same "${then_other}")
file(WRITE "${SCRATCH}/then_same.nmf" "${then_same}")
run_cli(2 "An output a then follows has no other reader" compile --new "${SCRATCH}/then_same.nmf"
        -o "${SCRATCH}/then_same.nms")
# An emit that closes a same-frame loop on purpose says so: the loop then
# compiles with a warning. Unmarked, it is refused; a mark on an emit of a
# behavior, in a named handler, is refused too.
set(loop [=[script S on none {
    in Start; out Done;
    graph a { in A; out B; link A -> B; }
    graph b { in A; out B; out C; link A -> B; }
    link Start -> a.in[0];
    flow (a.out[0]) { emit b.in[0]; }
    flow (b.out[0]) { emit a.in[0] loops; }
    link b.out[1] -> Done;
}
]=])
file(WRITE "${SCRATCH}/loop_marked.nmf" "${loop}")
run_cli(0 "W_FLOW_ZERO_DELAY: marked loop" compile --new "${SCRATCH}/loop_marked.nmf" -o "${SCRATCH}/loop_marked.nms")
string(REPLACE " loops;" ";" loop_plain "${loop}")
file(WRITE "${SCRATCH}/loop_plain.nmf" "${loop_plain}")
run_cli(2 "E_FLOW_ZERO_DELAY: same-frame control cycle" compile --new "${SCRATCH}/loop_plain.nmf"
        -o "${SCRATCH}/loop_plain.nms")
string(REPLACE "in Start; out Done;\n"
       "in Start; in Stop; out Done;\n    lifecycle(start: Start, stop: Stop);\n    reg n: int = 0;\n"
       loop_counting "${loop}")
string(REPLACE "flow (b.out[0]) { emit" "on count(b.out[0]) { n += 1; emit" loop_counting "${loop_counting}")
file(WRITE "${SCRATCH}/loop_counting.nmf" "${loop_counting}")
run_cli(2 "loops marks an emit a link carries" compile --new "${SCRATCH}/loop_counting.nmf"
        -o "${SCRATCH}/loop_counting.nms")
# A mark where nothing leads back is refused, on an emit or a link. A delay, a graph around the mark and a
# behavior on the way do not hide a loop.
set(no_loop "loops marks a loop, but nothing '[a-zA-Z]+' starts leads back here")
function(loop_check name expected message from to)
    string(REPLACE "${from}" "${to}" text "${loop}")
    if(text STREQUAL loop)
        message(FATAL_ERROR "The loop case ${name} changes nothing")
    endif()
    file(WRITE "${SCRATCH}/loop_${name}.nmf" "${text}")
    run_cli(${expected} "${message}" compile --new "${SCRATCH}/loop_${name}.nmf" -o "${SCRATCH}/loop_${name}.nms")
endfunction()
set(delayed "{ current_delay: 2, initial_delay: 2, loops: true }")
set(back "flow (b.out[0]) { emit a.in[0] loops; }")
set(inner "graph b { in A; out B; out C; link A -> B; }")
set(relay "in A; out B; graph c { in A; out B; link A -> B; } link A -> c.in[0]; link y = c.out[0] -> B ${delayed};")
loop_check(open_emit 2 "${no_loop}" "emit a.in[0] loops" "emit Done loops")
loop_check(open_link 2 "${no_loop}" "${back}" "link x = b.out[0] -> Done ${delayed};")
loop_check(delayed 0 "" "${back}" "link x = b.out[0] -> a.in[0] ${delayed};")
loop_check(around 0 "" "${inner}" "graph b { ${relay} out C; }")
loop_check(open_around 2 "${no_loop}" "${inner}" "${inner} graph d { ${relay} }")
# With via a native node computes the expression, by its own rules. Where it
# is sure to answer otherwise than the expression without via, a warning says
# so and the source still compiles: a saved node may compute just that.
function(via_warns name statement warning)
    file(WRITE "${SCRATCH}/via_warns.nmf" "import operations as O;
const BIG: int = 16777216;
const ZERO: int = 0;
script S on none {
    in Go; out Yes;
    local n: int = 3; local r: int = 0;
    local f: float = 1.5; local g: float = 0;
    node test: Test;
    node op: Op;
    flow (Go) { ${statement} }
}
")
    execute_process(COMMAND "${CLI}" compile --new "${SCRATCH}/via_warns.nmf" -o "${SCRATCH}/via_warns.nms"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name}: a via statement a node can run did not compile\n${error}")
    endif()
    if(warning STREQUAL "" AND NOT error STREQUAL "")
        message(FATAL_ERROR "${name}: unexpected warning\n${error}")
    elseif(NOT error MATCHES "${warning}")
        message(FATAL_ERROR "${name}: expected ${warning}\n${error}")
    endif()
endfunction()
set(blurred "W_FLOW_VIA 10:20: A Test compares ints as floats")
via_warns(equal_constant "if n == BIG via test { emit Yes; }" "${blurred}")
via_warns(above "if n > 16777216 via test { emit Yes; }" "${blurred}")
via_warns(constant_left "if 16777216 < n via test { emit Yes; }" "${blurred}")
via_warns(negative "if n != -16777217 via test { emit Yes; }" "${blurred}")
via_warns(two_constants "if 16777216 == 16777217 via test { emit Yes; }" "${blurred}")
via_warns(below "if n < 16777216 via test { emit Yes; }" "")
via_warns(told_apart "if n == 16777215 via test { emit Yes; }" "")
via_warns(real "if f == 16777216 via test { emit Yes; }" "")
via_warns(zero "r = n / 0 via op;" "W_FLOW_VIA 10:21: The divisor is zero")
via_warns(zero_constant "r = n / ZERO via op;" "W_FLOW_VIA 10:21: The divisor is zero")
via_warns(zero_real "g = f / 0.0 via op;" "W_FLOW_VIA 10:21: The divisor is zero")
via_warns(overflow "r = 2147483647 + 1 via op;" "W_FLOW_VIA 10:21: The result does not fit an int")
via_warns(product "r = n * 2 via op;" "")
via_warns(quotient "r = n / 2 via op;" "")
via_warns(called "r = O.Division(n, 2) via op;" "")
# What a template or a generated graph repeats is warned of once, where it
# is written, and the JSON report lists the same.
file(WRITE "${SCRATCH}/via_repeated.nmf" "script S on none {
    in Go;
    generate i for i in 0..3 {
        local n: int = 3;
        node first: Nop;
        node test: Test;
        flow (first.out[0]) { if n == 16777216 via test { } }
        link Go -> first.in[0];
    }
}
")
execute_process(COMMAND "${CLI}" --format json compile --new "${SCRATCH}/via_repeated.nmf" --dry-run
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "A repeated via statement did not compile\n${error}")
endif()
string(JSON count LENGTH "${output}" source_warnings)
string(JSON line GET "${output}" source_warnings 0 line)
string(JSON path GET "${output}" source_warnings 0 path)
if(NOT count EQUAL 1 OR NOT line EQUAL 7 OR NOT path MATCHES "via_repeated[.]nmf$")
    message(FATAL_ERROR "The JSON report does not list the warning once\n${output}")
endif()

# Nodes read a behavior's register by name wherever they read a local, and
# only the handlers write it.
function(beside_behavior name statement)
    file(WRITE "${SCRATCH}/beside_${name}.nmf" "script S on none {
    in Start; in Stop; in Go; in Up;
    reg count: int = 0;
    local shared: int = 0;
    lifecycle(start: Start, stop: Stop);
    on go(Go) { count += 1; shared += count; }
    ${statement}
}
")
    execute_process(COMMAND "${CLI}" compile --new "${SCRATCH}/beside_${name}.nmf" -o "${SCRATCH}/beside_${name}.nms"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    set(expected "${ARGN}")
    if(expected STREQUAL "" AND NOT result EQUAL 0)
        message(FATAL_ERROR "beside_${name} did not compile\n${error}")
    elseif(NOT expected STREQUAL "" AND (result EQUAL 0 OR NOT error MATCHES "${expected}"))
        message(FATAL_ERROR "beside_${name}: expected ${expected}\n${error}")
    endif()
endfunction()
beside_behavior(named "node a: Identity with { pin \"pIn 0\": int = count; } link Up -> a.in[0];")
beside_behavior(linked "node a: Identity with { pin \"pIn 0\": int; } link Up -> a.in[0]; link count -> a.pin[0];")
file(SHA256 "${SCRATCH}/beside_named.nms" named)
file(SHA256 "${SCRATCH}/beside_linked.nms" linked)
if(NOT named STREQUAL linked)
    message(FATAL_ERROR "A pin given a register by name is not the same as a link from it")
endif()
beside_behavior(via_read "node a: Identity; flow (Up) { shared = count via a; }")
beside_behavior(via_test "node t: Test; node a: Identity; flow (Up) { if count == 3 via t { shared = 0 via a; } }")
set(refused "Only the handlers write register 'count'; a local is written by nodes and handlers")
beside_behavior(via_written "node a: Identity; flow (Up) { count = 3 via a; }" "${refused}")
beside_behavior(output_written "node a: Identity with { pout \"pOut 0\": int -> count; } link Up -> a.in[0];" "${refused}")
