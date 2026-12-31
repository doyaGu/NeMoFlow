# Values a script states itself, and outputs a graph inside reads: what a
# lifted script says once its document no longer binds it.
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
document { format: 9; engine: 318906370; mode: 0; max_id: 2; product: 0; build: 0;
           compression: [0,0,0,0];
           managers: [{guid: guid"3d242466-00000000",
                       categories: [{name: "Test", flags: 0}],
                       attributes: [{name: "Floor", parameter_type: guid"7b447672-5798572a",
                                     category: 0, compatible_class: 33, flags: 0x00000020}]}];
           plugins: []; files: []; }
object host: Group { id: 1; name: "Host"; members: []; }
object other: Group { id: 2; name: "Other"; members: []; }
script S for &host {
    in Start;
    in Stop;
    out Done;
    lifecycle(start: Start, stop: Stop);
    local held: Collection = {objects: [&host]};
    local several: Collection = {objects: [&host, object(file_id: 2), &host]};
    graph g {
        in input;
        out output;
        local floor: Floor = Floor(1, true, 2, false, true);
        local deleted: "Delete Dependencies" = dependencies("none");
        local copied: "Copy Dependencies" = {
            classes: [{class: 1, flags: 0x00000003}, {class: 19, flags: 0x00000007}]
        };
        local collection: Collection;
        local loaded: Collection = {objects: []};
        local odd: bool = bytes"02000000";
        local turn: angle = 90deg;
        local back: angle = -22.5deg;
        local wait: time = 1.5s;
        local facing: "Euler Angles" = "Euler Angles"(90deg, 0deg, -45deg);
        local side: Alignment = "Right";
        local curve: "2D Curve" = {
            keys: [
                {flags: 0x10000001, point: [0, 0], tcb: [0, 0, 0], ease: [0, 0],
                 tangents: [0.25, 0.5, 0.25, 0.5]},
                {flags: 0x10000003, point: [1, 1], tcb: [0, 0, 0], ease: [0, 0],
                 tangents: [0.25, 0.5, 0.25, 0.5]}
            ],
            interpolation: 0
        };
        node speed: "TT SpeedOMeter" with {
            setting "Loop-Framedelay?": int = 3;
        }
        node make: "Object Create" with {
            pin Class: classid = 23;
            pin Name: string = "Made";
            pout Object: CKObject as made;
        }
        node each: "Collection Iterator" with {
            pin Collection: Collection from collection;
            pout Element: CKBeObject as element;
        }
        graph inner(
            read element: CKBeObject = element,
            read floor: Floor = floor,
            read copied: "Copy Dependencies" = copied,
            read curve: "2D Curve" = curve,
            read made: CKObject = made,
            read deleted: "Delete Dependencies" = deleted,
        ) {
            in input;
            out output;
            node setAttribute: "Set Attribute" with {
                target Target: CKBeObject from element;
                pin Attribute: Attribute = attribute("Floor");
                add pin "Attribute Value": Floor from floor;
            }
            node copy: "Object Copy" with {
                pin "Dependency Options": "Copy Dependencies" from copied;
                pin Original: CKBeObject from element;
            }
            node progress: "Bezier Progression" with {
                pin "Progression Curve": "2D Curve" from curve;
            }
            node remove: "Object Delete" with {
                pin Object: CKObject from made;
                pin "Dependency Options": "Delete Dependencies" from deleted;
            }
            input -> setAttribute.in[0];
            setAttribute.out[0] -> copy.in[0];
            copy.out[0] -> progress.in[0];
            progress.out[0] -> remove.in[0];
            remove.out[0] -> output;
        }
        input -> speed.in[0];
        speed.out[0] -> make.in[0];
        make.out[0] -> each.in[0];
        each.out[1] -> inner.in[0];
        inner.out[0] -> each.in[1];
        each.out[0] -> output;
    }
    Start -> g.in[0];
    g.out[0] -> Done;
}
]=])
set(stem "${SCRATCH}/values")
file(WRITE "${stem}.nmf" "${source}")
run_cli(0 "" compile --new "${stem}.nmf" -o "${stem}.nmo")
run_cli(0 "" decompile --objects --lift "${stem}.nmo" -o "${stem}.lift.nmf")
file(READ "${stem}.lift.nmf" lifted)
# A structure, a dependency choice, a dependency record, a curve, an empty
# collection and one holding an object of the document, a bool
# saved as another word and a node's setting read back as written, and the graph inside reads the outputs of the nodes around it.
foreach(fragment IN ITEMS
        "local floor: Floor = Floor(\"Bounding Box\", true, 2, false, true);"
        "local deleted: \"Delete Dependencies\" = dependencies(\"none\");"
        "classes: [{class: 1, flags: 0x00000003}, {class: 19, flags: 0x00000007}]"
        "pout Element: CKBeObject as elementOutput;"
        "pin Original: CKBeObject from &elementOutput;"
        "pin Object: CKObject from &objectOutput;"
        "setting \"Loop-Framedelay?\": int = 3;"
        "local odd: bool = bytes\"02000000\";"
        "local turn: angle = 90deg;"
        "local back: angle = -22.5deg;"
        "local wait: Time = 1500ms;"
        "local facing: euler_angles = euler_angles(90deg, 0deg, -45deg);"
        "local side: Alignment = \"Right\";"
        "point: [1, 1]"
        "pin \"Progression Curve\": \"2D Curve\" from &curve;"
        "local loaded: Collection = {objects: []};"
        "local held: Collection = {objects: [&host]};"
        "local several: Collection = {objects: [&host, &other, &host]};")
    string(FIND "${lifted}" "${fragment}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing '${fragment}' in ${stem}.lift.nmf")
    endif()
endforeach()
run_cli(0 "" compile --new "${stem}.lift.nmf" -o "${stem}.again.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.again.nmo"
    RESULT_VARIABLE differs)
if(differs)
    message(FATAL_ERROR "The lifted values did not rebuild the same file")
endif()
# A script the document binds names a Collection's objects by number as well.
string(REPLACE "[&host, &other, &host]" "[object(file_id: 1), &other, object(file_id: 1)]" numbered "${lifted}")
file(WRITE "${stem}.numbered.nmf" "${numbered}")
run_cli(0 "" compile --new "${stem}.numbered.nmf" -o "${stem}.numbered.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.numbered.nmo"
    RESULT_VARIABLE differs)
if(differs)
    message(FATAL_ERROR "Numbered Collection objects did not rebuild the same file")
endif()

# A record a block states is saved as the record a graph of the script
# states, whether the block stands in the script's file or in a module the
# file imports.
set(placed_document [=[
document { format: 9; engine: 318906370; mode: 0; max_id: 1; product: 0; build: 0;
           compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
object host: Group { id: 1; name: "Host"; members: []; }
]=])
set(placed_items [=[
    in begin;
    out done;
    local curve: "2D Curve" = {
        keys: [
            {flags: 0x10000001, point: [0, 0], tcb: [0, 0, 0], ease: [0, 0],
             tangents: [0.25, 0.5, 0.25, 0.5]},
            {flags: 0x10000003, point: [1, 1], tcb: [0, 0, 0], ease: [0, 0],
             tangents: [0.25, 0.5, 0.25, 0.5]}
        ],
        interpolation: 0
    };
    local held: Collection = {objects: []};
    node progress: "Bezier Progression" with {
        pin "Progression Curve": "2D Curve" from curve;
    }
    node each: "Collection Iterator" with {
        pin Collection: Collection from held;
    }
    begin -> progress.in[0];
    progress.out[0] -> each.in[0];
    each.out[0] -> done;
]=])
set(placed_script [=[
script S for &host {
    in Start;
    in Stop;
    out Done;
    lifecycle(start: Start, stop: Stop);
    @RAMP@
    Start -> ramp.in[0];
    ramp.out[0] -> Done;
}
]=])
string(REPLACE "@RAMP@" "graph ramp {${placed_items}}" in_graph "${placed_script}")
string(REPLACE "@RAMP@" "node ramp: Ramp;" in_file "${placed_script}")
string(REPLACE "@RAMP@" "node ramp: Shapes.Ramp;" in_module "${placed_script}")
file(WRITE "${SCRATCH}/placed-graph.nmf" "${placed_document}${in_graph}")
file(WRITE "${SCRATCH}/placed-file.nmf" "${placed_document}block Ramp {${placed_items}}\n${in_file}")
file(WRITE "${SCRATCH}/placed-shapes.nmf" "export block Ramp {${placed_items}}\n")
file(WRITE "${SCRATCH}/placed-module.nmf"
    "import \"./placed-shapes.nmf\" as Shapes;\n${placed_document}${in_module}")
run_cli(0 "" compile --new "${SCRATCH}/placed-graph.nmf" -o "${SCRATCH}/placed-graph.nmo")
foreach(place IN ITEMS file module)
    run_cli(0 "" compile --new "${SCRATCH}/placed-${place}.nmf" -o "${SCRATCH}/placed-${place}.nmo")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
        "${SCRATCH}/placed-graph.nmo" "${SCRATCH}/placed-${place}.nmo" RESULT_VARIABLE differs)
    if(differs)
        message(FATAL_ERROR "A block's records in the ${place} did not build the graph's file")
    endif()
endforeach()

# An output may take a type derived from its block's, not an unrelated one;
# a path names a slot the graph or node has.
function(refused name from to message)
    string(REPLACE "${from}" "${to}" bad "${source}")
    file(WRITE "${SCRATCH}/${name}.nmf" "${bad}")
    run_cli(2 "${message}" compile --new "${SCRATCH}/${name}.nmf" -o "${SCRATCH}/${name}.nmo")
endfunction()
refused(unrelated "pout Element: CKBeObject as element;" "pout Element: int as element;"
        "override type differs from slot 'Element'")
refused(missing "read element: CKBeObject = element" "read element: CKBeObject = missing" "No declared position")
# A Collection holds objects the document saves, by name or by the number
# it saves one under.
refused(stranger "{objects: [&host]}" "{objects: [nobody]}"
        "a Collection holds objects the document saves")
refused(unsaved "{objects: [&host]}" "{objects: [object(file_id: 9)]}"
        "objects\\(\\) names an object the document does not save")
# An attribute goes by its type's index in the document, which must declare it.
refused(undeclared "attribute(\"Floor\")" "attribute(\"Wall\")" "declares no attribute type 'Wall'")
# Extra fields on a non-empty Collection record must be rejected.
refused(extra_collection "{objects: [&host]}" "{objects: [&host], extra: 1}" "unexpected Collection field")
# A time and an angle carry their unit, and only their own; a name is a
# member of the value's type.
set(bare_time "A time is written with its unit, such as 350ms or 1.5s")
set(bare_angle "An angle is written with its unit, such as 90deg")
refused(bare_time "time = 1.5s" "time = 1500" "${bare_time}")
refused(bare_zero_time "time = 1.5s" "time = 0" "${bare_time}")
refused(bare_angle "angle = 90deg" "angle = 90" "${bare_angle}")
refused(quoted_angle "angle = 90deg" "angle = \"90\"" "${bare_angle}")
refused(angle_as_time "time = 1.5s" "time = 90deg" "${bare_time}")
refused(time_as_angle "angle = 90deg" "angle = 90ms" "${bare_angle}")
refused(bare_component "(90deg, 0deg, -45deg)" "(90, 0deg, -45deg)" "Euler Angles takes angles, such as 90deg")
refused(no_member "Alignment = \"Right\"" "Alignment = \"Rigth\"" "the name is no member of the value's type")

# The same forms edit a value of a script the document binds, and the lift
# reads the edit back.
set(edited "${lifted}")
foreach(edit IN ITEMS "angle = 90deg|angle = 120deg" "Time = 1500ms|Time = 2s"
        "Alignment = \"Right\"|Alignment = \"Left\"" "-45deg)|30deg)")
    string(REPLACE "|" ";" edit "${edit}")
    list(GET edit 0 from)
    list(GET edit 1 to)
    string(REPLACE "${from}" "${to}" edited "${edited}")
endforeach()
file(WRITE "${stem}.edited.nmf" "${edited}")
run_cli(0 "" compile --new "${stem}.edited.nmf" -o "${stem}.edited.nmo")
run_cli(0 "" decompile --objects --lift "${stem}.edited.nmo" -o "${stem}.edited.lift.nmf")
file(READ "${stem}.edited.lift.nmf" relifted)
foreach(fragment IN ITEMS "local turn: angle = 120deg;" "local wait: Time = 2000ms;"
        "local side: Alignment = \"Left\";" "euler_angles(90deg, 0deg, 30deg);")
    string(FIND "${relifted}" "${fragment}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Missing the edit '${fragment}' in ${stem}.edited.lift.nmf")
    endif()
endforeach()
foreach(edit IN ITEMS "angle = 90deg|angle = 90" "Time = 1500ms|Time = 1500"
        "euler_angles(90deg,|euler_angles(90,")
    string(REPLACE "|" ";" edit "${edit}")
    list(GET edit 0 from)
    list(GET edit 1 to)
    string(REPLACE "${from}" "${to}" bad "${lifted}")
    file(WRITE "${stem}.bare.nmf" "${bad}")
    run_cli(2 "is written with its unit|takes angles, such as 90deg" compile --new "${stem}.bare.nmf" -o "${stem}.bare.nmo")
endforeach()

# A mark of a loop is the source's alone: on the emit that closes one it
# leaves the file as it was, and where nothing leads back it is refused.
set(closing "-> each.in[\"Loop In\"]")
string(REPLACE "${closing}" "${closing} loops" marked "${lifted}")
if(marked STREQUAL lifted)
    message(FATAL_ERROR "The lifted iterator has no emit that closes its loop")
endif()
file(WRITE "${stem}.marked.nmf" "${marked}")
run_cli(0 "" compile --new "${stem}.marked.nmf" -o "${stem}.marked.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.marked.nmo"
    RESULT_VARIABLE differs)
if(differs)
    message(FATAL_ERROR "A loop's mark changed the file")
endif()
# Expand the chain before moving the mark to each intermediate edge.
string(REPLACE "input -> speed -> make -> each.in[0];"
    "input -> speed.in[0]; speed.out[0] -> make.in[0]; make.out[0] -> each.in[0];"
    expanded "${lifted}")
if(expanded STREQUAL lifted)
    message(FATAL_ERROR "Expected a chain of exclusive, immediate steps")
endif()
file(WRITE "${stem}.expanded.nmf" "${expanded}")
run_cli(0 "" compile --new "${stem}.expanded.nmf" -o "${stem}.expanded.nmo")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${stem}.nmo" "${stem}.expanded.nmo"
    COMMAND_ERROR_IS_FATAL ANY)
foreach(open IN ITEMS "-> speed.in[0]" "-> make.in[0]" "each.out[0] -> output")
    string(REPLACE "${open}" "${open} loops" bad "${expanded}")
    file(WRITE "${stem}.open.nmf" "${bad}")
    run_cli(2 "loops marks a loop, but nothing '[a-z]+' starts leads back here"
            compile --new "${stem}.open.nmf" -o "${stem}.open.nmo")
endforeach()

# Bound manager values must select an actual entry, including folded pins.
foreach(storage IN ITEMS local folded)
    set(graph "${SCRATCH}/manager-${storage}.nms")
    set(authored "script S { in Go; out Done; ")
    if(storage STREQUAL local)
        string(APPEND authored "local Message: Message = message(\"Ping\"); node wait: \"Wait Message\"(pin[0]: Message); Go->wait.in[0]; wait.out[0]->Done; }")
    else()
        string(APPEND authored "node wait: \"Wait Message\" with {pin Message=message(\"Ping\");} Go->wait.in[0]; wait.out[0]->Done; }")
    endif()
    file(WRITE "${SCRATCH}/manager-${storage}.nmf" "${authored}")
    run_cli(0 "" --data-dir "${DATA_DIR}" compile --new "${SCRATCH}/manager-${storage}.nmf" -o "${graph}")
    run_cli(0 "" --data-dir "${DATA_DIR}" decompile "${graph}" --inline-raw -o "${SCRATCH}/manager-${storage}.back.nmf")
    file(READ "${SCRATCH}/manager-${storage}.back.nmf" bound)
    foreach(number IN ITEMS 0 123456789)
        string(REPLACE "message(\"Ping\")" "message(${number})" edit "${bound}")
        if(edit STREQUAL bound)
            message(FATAL_ERROR "No saved Message in ${storage}")
        endif()
        file(WRITE "${SCRATCH}/manager-${storage}.edit.nmf" "${edit}")
        if(number EQUAL 0)
            run_cli(0 "" --data-dir "${DATA_DIR}" compile "${SCRATCH}/manager-${storage}.edit.nmf" "${graph}" -o "${SCRATCH}/manager-valid.nms")
        else()
            run_cli(2 "E_FLOW_VALUE" --data-dir "${DATA_DIR}" compile "${SCRATCH}/manager-${storage}.edit.nmf" "${graph}" -o "${SCRATCH}/manager-invalid.nms")
        endif()
    endforeach()
endforeach()

# A numeric attribute is checked against the saved descriptor table too.
string(FIND "${source}" "script S for &host" script_at)
string(SUBSTRING "${source}" 0 ${script_at} document)
string(REPLACE "format: 9" "format: 8" document "${document}")
file(WRITE "${SCRATCH}/manager-attribute.nmf" "${document}\nscript S for &host {in Go;out Done;local a:Attribute=attribute(\"Floor\");node check: \"Has Attribute\"(pin[0]: a);Go->check.in[0];check.out[0]->Done;}")
run_cli(0 "" --data-dir "${DATA_DIR}" compile --new "${SCRATCH}/manager-attribute.nmf" -o "${SCRATCH}/manager-attribute.nms")
run_cli(0 "" --data-dir "${DATA_DIR}" decompile "${SCRATCH}/manager-attribute.nms" --inline-raw -o "${SCRATCH}/manager-attribute.back.nmf")
file(READ "${SCRATCH}/manager-attribute.back.nmf" bound)
foreach(number IN ITEMS 0 123456789)
    string(REPLACE "attribute(\"Floor\")" "attribute(${number})" edit "${bound}")
    if(edit STREQUAL bound)
        message(FATAL_ERROR "No saved Attribute in the managed descriptor fixture")
    endif()
    file(WRITE "${SCRATCH}/manager-attribute.edit.nmf" "${edit}")
    if(number EQUAL 0)
        run_cli(0 "" --data-dir "${DATA_DIR}" compile "${SCRATCH}/manager-attribute.edit.nmf" "${SCRATCH}/manager-attribute.nms" -o "${SCRATCH}/attribute-valid.nms")
    else()
        run_cli(2 "E_FLOW_VALUE" --data-dir "${DATA_DIR}" compile "${SCRATCH}/manager-attribute.edit.nmf" "${SCRATCH}/manager-attribute.nms" -o "${SCRATCH}/attribute-invalid.nms")
    endif()
endforeach()

# Opaque manager values remain assertions when their domain is unavailable.
file(WRITE "${SCRATCH}/opaque-manager.nmf" [=[script S {
    in Go; out Done; local Value:"Keyboard Key"=key("Space");
    node wait:"Key Event"(pin["Key Waited"]: Value);
    Go->wait.in[0];wait.out[0]->Done;
}]=])
run_cli(0 "" --data-dir "${DATA_DIR}" compile --new "${SCRATCH}/opaque-manager.nmf" -o "${SCRATCH}/opaque-seed.nms")
execute_process(COMMAND "${MANAGER_FIXTURE}" "${DATA_DIR}" "${SCRATCH}/opaque-seed.nms" "${SCRATCH}/opaque-manager.nms" --opaque-manager
    RESULT_VARIABLE status)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "Cannot prepare the opaque manager fixture")
endif()
run_cli(0 "" --data-dir "${DATA_DIR}" decompile "${SCRATCH}/opaque-manager.nms" --inline-raw -o "${SCRATCH}/opaque-manager.back.nmf")
run_cli(0 "" --data-dir "${DATA_DIR}" compile "${SCRATCH}/opaque-manager.back.nmf" "${SCRATCH}/opaque-manager.nms" -o "${SCRATCH}/opaque-manager.same.nms")
file(READ "${SCRATCH}/opaque-manager.back.nmf" opaque)
string(REPLACE "local Value: \"Keyboard Key\" = 42;" "local Value: \"Keyboard Key\" = 43;" changed "${opaque}")
if(changed STREQUAL opaque)
    message(FATAL_ERROR "No opaque manager-backed local in export")
endif()
file(WRITE "${SCRATCH}/opaque-manager.edit.nmf" "${changed}")
run_cli(2 "E_FLOW_CAPABILITY" --data-dir "${DATA_DIR}" compile "${SCRATCH}/opaque-manager.edit.nmf" "${SCRATCH}/opaque-manager.nms" -o "${SCRATCH}/opaque-manager.changed.nms")
