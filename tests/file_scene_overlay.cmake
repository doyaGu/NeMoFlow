file(MAKE_DIRECTORY "${SCRATCH}")
unset(ENV{NMO_DATA_DIR})

function(run_cli expected diagnostic)
    execute_process(COMMAND "${CLI}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL expected OR NOT "${output}${error}" MATCHES "${diagnostic}")
        message(FATAL_ERROR "nemoflow ${ARGN}: ${result}, expected ${expected} ${diagnostic}\n${output}${error}")
    endif()
endfunction()

function(seed path startup)
    execute_process(COMMAND "${FIXTURE}" "${DATA_DIR}" "${path}" "${startup}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not create the ${startup} Scene fixture: ${result}")
    endif()
endfunction()

set(base "${SCRATCH}/base.cmo")
set(expected "${SCRATCH}/expected.cmo")
set(edited "${SCRATCH}/edited.cmo")
set(restored "${SCRATCH}/restored.cmo")
set(source "${SCRATCH}/startup.nmf")
set(inverse "${SCRATCH}/inverse.nmf")
seed("${base}" activate)
seed("${expected}" deactivate)
file(SHA256 "${base}" base_sha)

set(body [=[overlay Startup for object(file_id: 2) {
    set member(file_id: 1).startup = deactivate;
}
]=])
set(assertion "@[base_sha256: \"${base_sha}\"]\n")
file(WRITE "${source}" "${assertion}${body}")
run_cli(0 "scene_lifecycle" check "${source}" "${base}")
run_cli(0 "Delta: 1 changed, 0 created, 0 deleted" compile "${source}" "${base}" -o "${edited}")
# Compare to a separately saved fixture with just one descriptor's policy set.
# The source and expected fixture both carry the opaque section in that Scene.
run_cli(0 "native structures matched" compare "${expected}" "${edited}")
file(SHA256 "${edited}" edited_sha)

string(REPLACE "= deactivate" "= activate" reverse "${body}")
file(WRITE "${inverse}" "@[base_sha256: \"${edited_sha}\"]\n${reverse}")
run_cli(0 "expected delta verified" compile "${inverse}" "${edited}" -o "${restored}")
run_cli(0 "native structures matched" compare "${base}" "${restored}")
file(SHA256 "${restored}" restored_sha)
if(NOT restored_sha STREQUAL base_sha)
    message(FATAL_ERROR "Reversing the Scene edit changed the saved fixture bytes")
endif()

set(noop "${SCRATCH}/noop.nmf")
file(WRITE "${noop}" "@[base_sha256: \"${edited_sha}\"]\n${body}")
run_cli(0 "roundtrip matched" compile "${noop}" "${edited}" -o "${restored}" --require-schedule-preserved)
file(SHA256 "${restored}" noop_sha)
if(NOT noop_sha STREQUAL edited_sha)
    message(FATAL_ERROR "Reapplying the same Scene policy changed the saved bytes")
endif()

function(refuse source_text diagnostic)
    set(rejected "${SCRATCH}/rejected.nmf")
    file(WRITE "${rejected}" "${source_text}")
    run_cli(2 "${diagnostic}" check "${rejected}" "${base}")
    run_cli(2 "${diagnostic}" compile "${rejected}" "${base}" -o "${edited}")
endfunction()

refuse("${body}" "E_FLOW_PRECONDITION")
refuse("@[base_sha256: \"${edited_sha}\"]\n${body}" "E_FLOW_PRECONDITION")
string(REPLACE "object(file_id: 2)" "object(file_id: 1)" wrong_class "${body}")
refuse("${assertion}${wrong_class}" "E_FLOW_BINDING")
string(REPLACE "member(file_id: 1)" "member(file_id: 3)" wrong_member "${body}")
refuse("${assertion}${wrong_member}" "E_FLOW_BINDING")
string(REPLACE ".startup = deactivate" ".flags = 80" wrong_field "${body}")
refuse("${assertion}${wrong_field}" "E_FLOW_CAPABILITY")
run_cli(2 "E_SCHEDULE_INTERFERENCE.*scene_lifecycle"
    compile "${source}" "${base}" -o "${edited}" --require-schedule-preserved)
file(SHA256 "${edited}" after)
file(SHA256 "${base}" base_after)
if(NOT after STREQUAL edited_sha OR NOT base_after STREQUAL base_sha)
    message(FATAL_ERROR "Checking or rejecting a Scene edit overwrote a saved file")
endif()

# Both descriptors refer to the same stored entity. The edited Scene itself
# carries an unknown trailing section. A detached projection cannot encode it.
run_cli(2 "E_FLOW_OBJECT" decompile --objects "${base}" -o "${SCRATCH}/opaque.nmf")
set(batch "${SCRATCH}/batch.nmf")
set(result "${SCRATCH}/batch.cmo")
set(reference "${SCRATCH}/direct.cmo")
seed("${reference}" batch)
file(WRITE "${batch}" "${assertion}" [=[
overlay Play for object("Gameplay") {
    set member(file_id: 1).active = true;
    set member("Moving Platform").reset = false;
    set member("Moving Platform").initial_position = vec3(9, 0, 0);
}
overlay Start for object("Gameplay") { set member("Moving Platform").startup = deactivate; }
overlay Other for object("Preview") { set member("Moving Platform").initial_position = vec3(-10, 0, 0); }
]=])
run_cli(0 "Delta: 2 changed" check "${batch}" "${base}")
run_cli(0 "Delta: 2 changed" compile "${batch}" "${base}" -o "${result}")
run_cli(0 "native structures matched" compare "${reference}" "${result}")
file(SHA256 "${reference}" reference_sha)
file(SHA256 "${result}" result_sha)
if(NOT result_sha STREQUAL reference_sha)
    message(FATAL_ERROR "Batch changed bytes outside the two scene descriptors")
endif()
run_cli(2 "E_SCHEDULE_INTERFERENCE.*scene_lifecycle" compile "${batch}" "${base}" -o "${edited}" --require-schedule-preserved)
file(READ "${batch}" operations)
string(REPLACE "${base_sha}" "${result_sha}" again "${operations}")
file(WRITE "${batch}" "${again}")
run_cli(0 "roundtrip matched" compile "${batch}" "${result}" -o "${restored}" --require-schedule-preserved)
file(SHA256 "${restored}" replay_sha)
if(NOT replay_sha STREQUAL result_sha)
    message(FATAL_ERROR "Idempotent scene batch rewrote saved bytes")
endif()
file(WRITE "${inverse}" [=[
overlay Restore for object("Gameplay") {
    set member("Moving Platform").startup = activate;
    set member("Moving Platform").reset = true;
    set member("Moving Platform").active = false;
    set member("Moving Platform").initial_position = vec3(2,0,0);
}
overlay Other for object("Preview") {set member("Moving Platform").initial_position = vec3(4,0,0);}
]=])
run_cli(0 "Delta: 2 changed" compile "${inverse}" "${result}" -o "${restored}")
file(SHA256 "${restored}" restored_sha)
if(NOT restored_sha STREQUAL base_sha)
    message(FATAL_ERROR "Undo lost the opaque scene section or modified its sibling scene")
endif()
refuse("${operations}${assertion}${body}" "overlapping")
refuse("${operations}overlay Bad for object(\"Preview\") { set member(\"Moving Platform\").active = 1; }" "E_FLOW_OBJECT")
refuse([=[overlay Init for object("Gameplay") {set member(file_id: 1).reset = false;}]=] "E_FLOW_PRECONDITION")
refuse([=[overlay Bad for object("Gameplay") {set member("Moving Platform").initial_position = [1,2];}]=] "E_FLOW_OBJECT")

# Table-only changes are also independent of the unknown scene section.
file(WRITE "${batch}" "${assertion}" [=[
overlay Files for document() {
    set files = [{name:"note.bin", data:bytes"abc123"}];
    set plugins = [{category:3,guids:[guid"99770000-12345678"]}];
}
overlay Rename for object("Gameplay") {set name = "New Scene";}
]=])
run_cli(0 "Delta: 1 changed" compile "${batch}" "${base}" -o "${result}")
run_cli(0 "" decompile --records "${result}" -o "${SCRATCH}/table.nmf")
file(READ "${SCRATCH}/table.nmf" table)
foreach(token IN ITEMS "4e6577205363656e65" "6e6f74652e62696e" "abc123" "99770000-12345678" "78563412dcfe2301")
    if(NOT table MATCHES "${token}")
        message(FATAL_ERROR "Missing table or opaque payload: ${token}")
    endif()
endforeach()
file(SHA256 "${result}" result_sha)
file(WRITE "${inverse}" "@[base_sha256: \"${result_sha}\"]" [=[
overlay Files for document() {set files = []; set plugins = [];}
overlay Original for object("New Scene") {set name = "Gameplay";}
]=])
run_cli(0 "Delta: 1 changed" compile "${inverse}" "${result}" -o "${restored}")
file(SHA256 "${restored}" restored_sha)
file(SHA256 "${edited}" after)
if(NOT restored_sha STREQUAL base_sha OR NOT after STREQUAL edited_sha)
    message(FATAL_ERROR "Table edits failed to restore the original, or a refused edit published output")
endif()

# Deliberately leave a gap above the highest stored ID. A native save alone
# normalizes this header field, so compare the entire container after editing.
run_cli(0 "" decompile --records "${base}" -o "${SCRATCH}/source.records.nmf")
file(READ "${SCRATCH}/source.records.nmf" raw)
string(REPLACE "max_id: 7;" "max_id: 93;" raw "${raw}")
file(WRITE "${SCRATCH}/gap.records.nmf" "${raw}")
run_cli(0 "" compile --new "${SCRATCH}/gap.records.nmf" -o "${SCRATCH}/gap.cmo")
file(SHA256 "${SCRATCH}/gap.cmo" gap_sha)
string(REPLACE "${base_sha}" "${gap_sha}" gap_ops "${operations}")
file(WRITE "${batch}" "${gap_ops}")
run_cli(0 "Delta: 2 changed" compile "${batch}" "${SCRATCH}/gap.cmo" -o "${result}")
run_cli(0 "" decompile --records "${reference}" -o "${SCRATCH}/expected.records.nmf")
file(READ "${SCRATCH}/expected.records.nmf" raw)
string(REPLACE "max_id: 7;" "max_id: 93;" raw "${raw}")
file(WRITE "${SCRATCH}/expected.records.nmf" "${raw}")
run_cli(0 "" compile --new "${SCRATCH}/expected.records.nmf" -o "${reference}")
file(SHA256 "${reference}" reference_sha)
file(SHA256 "${result}" result_sha)
if(NOT reference_sha STREQUAL result_sha OR gap_sha STREQUAL base_sha)
    message(FATAL_ERROR "Batch did not preserve the saved maximum ID")
endif()
