include("${CMAKE_CURRENT_LIST_DIR}/lift_helpers.cmake")
# All explicit library roots must exist from the first decompilation.
file(MAKE_DIRECTORY "${SCRATCH}/plugin-lib")

function(same a b)
    file(SHA256 "${a}" first)
    file(SHA256 "${b}" second)
    if(NOT first STREQUAL second)
        message(FATAL_ERROR "Byte mismatch between ${a} and ${b}")
    endif()
endfunction()

function(require_text file needle)
    file(READ "${file}" body)
    string(FIND "${body}" "${needle}" index)
    if(index LESS 0)
        message(FATAL_ERROR "Missing ${needle} in ${file}")
    endif()
endfunction()

# Check the default presentation independently. Keep indexed spelling for the
# older edit tests below that use a literal object or port ordinal as a needle.
function(readable input output)
    # Route replacement tests below operate on explicit edit groups. Exercise
    # the default independent first build before requesting the editing view.
    set(edit_options ${ARGN})
    list(FIND edit_options "--lift" lifting)
    if(NOT lifting EQUAL -1)
        run(0 "" --library "${SCRATCH}/plugin-lib" decompile --objects ${ARGN} "${input}" -o "${output}.default.nmf")
        run(0 "" compile --new "${output}.default.nmf" -o "${output}.default.rebuilt")
        same("${input}" "${output}.default.rebuilt")
        list(APPEND edit_options --bindings)
    endif()
    run(0 "" --library "${SCRATCH}/plugin-lib" decompile --objects ${edit_options} "${input}" -o "${output}.nmf")
    run(0 "" compile --new "${output}.nmf" -o "${output}.rebuilt")
    same("${input}" "${output}.rebuilt")
endfunction()

function(roundtrip name)
    set(p "${SCRATCH}/${name}")
    run(0 "" compile --new "${p}.nmf" -o "${p}.cmo")
    foreach(mode IN ITEMS exact lift)
        set(opt)
        if(mode STREQUAL "lift")
            set(opt --lift)
        endif()
        run(0 "" decompile ${opt} "${p}.cmo" -o "${p}.${mode}.nmf")
        run(0 "" compile "${p}.${mode}.nmf" "${p}.cmo" -o "${p}.${mode}.cmo")
        same("${p}.cmo" "${p}.${mode}.cmo")
        readable("${p}.cmo" "${p}.${mode}.readable" ${opt})
        run(0 "" decompile --objects --compact ${opt} "${p}.cmo" -o "${p}.source.nmf")
        file(READ "${p}.source.nmf" source)
        if(source MATCHES "base_sha256|file_id:|raw sidecar|raw object")
            message(FATAL_ERROR "Detached source depends on original document")
        endif()
        string(REPLACE "item_" "renamed_" renamed "${source}")
        file(WRITE "${p}.renamed.nmf" "${renamed}")
        run(0 "" compile --new "${p}.renamed.nmf" -o "${p}.rebuilt.cmo")
        same("${p}.cmo" "${p}.rebuilt.cmo")
    endforeach()
endfunction()

configure_file("${CMAKE_CURRENT_LIST_DIR}/../examples/document.nmf" "${SCRATCH}/scenes.nmf" COPYONLY)
roundtrip(scenes)
require_text("${SCRATCH}/scenes.source.nmf" "script PlatformMotion for &item_1")
require_text("${SCRATCH}/scenes.source.nmf" "object: &item_1, initial_position: vec3(2, 0, 0), startup: activate, reset: true")
require_text("${SCRATCH}/scenes.source.nmf" "object: &item_1, initial_position: vec3(4, 0, 0), startup: deactivate, active: true")
file(SHA256 "${SCRATCH}/scenes.cmo" base)
file(WRITE "${SCRATCH}/startup.nmf" "@[base_sha256: \"${base}\"] overlay Edit for object(file_id: 2) { set member(file_id: 1).startup = deactivate; }")
run(0 "" compile "${SCRATCH}/startup.nmf" "${SCRATCH}/scenes.cmo" -o "${SCRATCH}/changed.cmo")
file(READ "${SCRATCH}/scenes.nmf" scene_source)
string(REPLACE "startup: activate" "startup: deactivate" expected "${scene_source}")
file(WRITE "${SCRATCH}/expected.nmf" "${expected}")
run(0 "" compile --new "${SCRATCH}/expected.nmf" -o "${SCRATCH}/expected.cmo")
same("${SCRATCH}/changed.cmo" "${SCRATCH}/expected.cmo")

# Native and detached writers must agree, including no-op assignments.
foreach(assignments IN ITEMS
        "set name = \"Play\"; set member(\"Moving Platform\").startup = \"default\";"
        "set member(\"Moving Platform\").startup = \"default\"; set name = \"Play\";")
    file(WRITE "${SCRATCH}/order.nmf" "overlay A for object(\"gameplay\") { ${assignments} }")
    run(2 "startup policy" check "${SCRATCH}/order.nmf" "${SCRATCH}/scenes.cmo")
    run(2 "startup policy" compile "${SCRATCH}/order.nmf" "${SCRATCH}/scenes.cmo" -o "${SCRATCH}/bad.cmo")
endforeach()
foreach(index IN ITEMS 3 7 11 15)
    set(value 0)
    if(index EQUAL 15)
        set(value 1)
    endif()
    set(assignment "set world_matrix[${index}] = ${value};")
    file(WRITE "${SCRATCH}/twice.nmf"
         "overlay A for object(\"Moving Platform\") { ${assignment} ${assignment} }")
    run(2 "overlapping" check "${SCRATCH}/twice.nmf" "${SCRATCH}/scenes.cmo")
endforeach()

# A script keeps its saved name even when it is quoted or collides with
# an automatically generated object symbol.
foreach(symbol IN ITEMS "\"My Motion\"" "\"in\"" "item_1")
    string(REPLACE "PlatformMotion" "${symbol}" named "${scene_source}")
    file(WRITE "${SCRATCH}/named.nmf" "${named}")
    run(0 "" compile --new "${SCRATCH}/named.nmf" -o "${SCRATCH}/named.cmo")
    readable("${SCRATCH}/named.cmo" "${SCRATCH}/named.readable")
    readable("${SCRATCH}/named.cmo" "${SCRATCH}/named.compact" --compact)
endforeach()

foreach(version IN ITEMS 8 9)
    file(WRITE "${SCRATCH}/parent.nmf" "
object cam: Camera { id: 1; name: \"Gate\"; camera: {projection:1, fov:0.5, zoom:1,
    aspect_height:4, aspect_width:3, near_plane:1, far_plane:4000}; }
object child: Entity3D { id:2; name:\"Child\"; transform:{flags:0,moveable_flags:11,
    matrix:[1,0,0,0,1,0,0,0,1,0,0,0],parent:&cam}; }
document { format:${version}; engine:318906370; mode:0; max_id:32; product:0; build:0;
    compression:[0,0,0,0]; managers:[]; plugins:[]; files:[]; }")
    run(0 "" compile --new "${SCRATCH}/parent.nmf" -o "${SCRATCH}/parent.cmo")
endforeach()

file(WRITE "${SCRATCH}/assets.nmf" [=[
object matA: Material { name: "Coating"; texture: &shared; diffuse: [1, 0.5, 0, 1]; }
object matB: Material { name: "Coating"; texture: &shared; }
object shared: Texture { file: "pattern.png"; }
object mesh: Mesh { primitive: cube; material: &matA; }
object platform: Entity3D { mesh: &mesh; local_position: vec3(1,2,3); parent: &root; }
object root: Entity3D { local_position: vec3(10,0,0); }
object lens: Camera { fov: 75; near_plane: 0.2; far_plane: 200; }
object view: Scene { members: [{object:&platform, startup:activate},{object:&lens}]; camera: &lens; }
object world: Level { scenes:[&view]; scene:&view; }
object tables: DataArray { columns:[{name:"index",type:int},{name:"amount",type:float},{name:"title",type:str},{name:"link",type:Object}]; rows:[[1, 1.5, "Name", &platform]]; }
object setGroup: Group { members:[&platform, &lens]; }
]=])
roundtrip(assets)
run(2 "use compile --new|Use compile --new" check "${SCRATCH}/assets.nmf" "${SCRATCH}/assets.cmo")
file(READ "${SCRATCH}/assets.source.nmf" exported)
string(REGEX MATCHALL "texture: &item_3" shared "${exported}")
list(LENGTH shared uses)
if(NOT uses EQUAL 2)
    message(FATAL_ERROR "Materials no longer share a texture")
endif()
foreach(item IN ITEMS "parent: &item_6" "mesh: &item_4" "material: &item_1" "scene: &item_8"
                      "camera: &item_7" "members: [&item_5, &item_7]" "[1, 1.5, \"Name\", &item_5]")
    require_text("${SCRATCH}/assets.source.nmf" "${item}")
endforeach()

file(WRITE "${SCRATCH}/schema.nmf" [=[
@[class: 33] export extern class Model: BeObject { local_position: vec3; }
]=])
file(WRITE "${SCRATCH}/package.nmf" [=[
import "./schema.nmf" as Native;
object sourceModel: Native.Model { mesh: &tri; }
object tri: Mesh { obj: "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"; }
object picture: Texture { width: 1; height: 1; rgba: bytes"112233ff"; }
object paint: Material { textures: [&picture, none, &picture]; }
document {
    objects: [&picture, &sourceModel, &paint, &tri];
    files: [{ name: "test.bin", data: bytes"0001feff" }];
}
]=])
roundtrip(package)
require_text("${SCRATCH}/package.source.nmf" "object item_1: Texture")
require_text("${SCRATCH}/package.source.nmf" "bytes\"112233ff\"")
require_text("${SCRATCH}/package.source.nmf" "bytes\"0001feff\"")
require_text("${SCRATCH}/package.source.nmf" "textures: [&item_1, none, &item_1]")

file(WRITE "${SCRATCH}/events.nmf" [=[
object platform: Entity3D {}
script A for &platform { in Tick; out Done; on Tick as handler { emit Done; } }
script B for &platform { in Go; out End; on Go as handler { emit End; } }
]=])
roundtrip(events)
require_text("${SCRATCH}/events.source.nmf" "script B for &item_1")
require_text("${SCRATCH}/events.source.nmf" "emit End")

file(WRITE "${SCRATCH}/camera.nmf" [=[
overlay CameraSettings for object("lens") { set fov = 65deg; }
]=])
run(0 "" compile "${SCRATCH}/camera.nmf" "${SCRATCH}/assets.cmo" -o "${SCRATCH}/camera.cmo")
file(READ "${SCRATCH}/assets.nmf" assets)
string(REPLACE "fov: 75" "fov: 65deg" expected "${assets}")
file(WRITE "${SCRATCH}/expected.nmf" "${expected}")
run(0 "" compile --new "${SCRATCH}/expected.nmf" -o "${SCRATCH}/expected.cmo")
same("${SCRATCH}/camera.cmo" "${SCRATCH}/expected.cmo")

file(SHA256 "${SCRATCH}/assets.cmo" digest)
foreach(field IN ITEMS near_plane far_plane)
    if(field STREQUAL "near_plane")
        set(value 0.3)
    else()
        set(value 400)
    endif()
    file(WRITE "${SCRATCH}/clip.nmf" "@[base_sha256: \"${digest}\"] overlay Clip for object(file_id: 7) { set ${field} = ${value}; }")
    run(0 "" compile "${SCRATCH}/clip.nmf" "${SCRATCH}/assets.cmo" -o "${SCRATCH}/clip.cmo")
    run(0 "" decompile --objects "${SCRATCH}/clip.cmo" -o "${SCRATCH}/clipped.nmf")
    require_text("${SCRATCH}/clipped.nmf" "${field}: ${value}")
endforeach()

function(reject source diagnostic)
    file(WRITE "${SCRATCH}/negative.nmf" "${source}")
    file(WRITE "${SCRATCH}/unchanged.cmo" "keep")
    run(2 "${diagnostic}" compile --new "${SCRATCH}/negative.nmf" -o "${SCRATCH}/unchanged.cmo")
    file(READ "${SCRATCH}/unchanged.cmo" after)
    if(NOT after STREQUAL "keep")
        message(FATAL_ERROR "Failed build published an artifact")
    endif()
endfunction()

reject("object a: Material { texture: &b; } object b: Mesh {}" "Invalid object field")
reject("object a: Material { texture: &missing; }" "no declaration")
reject("object a: Mesh {} object a: Mesh {}" "duplicate declaration")
reject("object a: Unknown {}" "non-constructible")
reject("object a: Mesh { name: 3; }" "Invalid object field")
reject("object a: Mesh { name: 3; name: 4; }" "Duplicate object field")
reject("extern class Entity3D: Material {} object a: Entity3D {}" "Invalid native class")
reject("extern class Entity3D { local_position: int; } object a: Entity3D {}" "Invalid object field")
reject("object a: Entity3D {parent:&b;} object b: Entity3D {parent:&a;}" "Cycle")
reject("object a: Group {members:[&b];} object b: Group {members:[&a];}" "cycle")
reject("object a: Scene {} object b: Level {scene:&a;} object c: Level {scene:&a;}" "membership")
reject("object a: Scene {members:[{object:&a}];}" "membership")
reject("object a: Camera {near_plane: 2; far_plane: 1;}" "Invalid fields")
reject("object a: Texture {width:2; height:1; rgba:bytes\"00112233\";}" "Invalid fields")
reject("object a: DataArray {columns:[{name:\"val\",type:int}];rows:[[1.5]];}" "Invalid fields")
reject("object a: Texture {width:1; height:1; rgba:bytes\"0011223344\";}" "Invalid fields")
reject("object a: Material {diffuse:[2,0,0,1];}" "Invalid object field")
reject("object a: Entity3D {world_matrix:[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,0];}" "Invalid object field")
reject("object a: Mesh {} document {objects:[];}" "Invalid fields")
reject("object a: Mesh {} document {objects:[&a,&a];}" "Invalid object field")
reject("script A for &missing {in Tick;}" "no declaration")
file(WRITE "${SCRATCH}/ambiguous.nmf" "overlay Settings for object(\"Coating\") { set fov = 70deg; }")
run(2 "ambiguous" check "${SCRATCH}/ambiguous.nmf" "${SCRATCH}/assets.cmo")

# Native payloads and registered parameter types.
file(WRITE "${SCRATCH}/plugin.nmf" [=[
@[class: 145] extern class Widget: Object { chunk: bytes; }
object nodeA: Widget {chunk: bytes"0a91070803000000080000000000000001000000";}
]=])
file(WRITE "${SCRATCH}/parameters.nmf" [=[
object stats: DataArray { columns:[{name:"score",type:Parameter,guid:guid"5a5716fd-44e276d7"}]; rows:[[&score],[&score],[none]]; }
object score: Parameter {guid:guid"5a5716fd-44e276d7";value:"42";}
]=])
file(WRITE "${SCRATCH}/metadata.nmf" [=[
object a: Entity3D {}
document {managers:[{guid:guid"12345678-12345678",chunk:bytes"0a00070803000000080000000000000001000000"}]; plugins:[{category:3,guids:[guid"99770000-12345678"]}];}
]=])
file(WRITE "${SCRATCH}/initial.nmf" [=[
object a: Entity3D {}
object s: Scene { members: [{object: &a,
    initial_condition: bytes"0a21070803000000080000000000000001000000",
    reserved: bytes"0a21070803000000080000000000000003000000"}]; }
]=])
foreach(kind IN ITEMS plugin parameters metadata initial)
    roundtrip(${kind})
endforeach()
require_text("${SCRATCH}/parameters.source.nmf" "type: Parameter")
require_text("${SCRATCH}/parameters.source.nmf" "[&item_2],\n        [&item_2],\n        [none]")
require_text("${SCRATCH}/parameters.source.nmf" "data: bytes\"2a000000\"")
require_text("${SCRATCH}/plugin.source.nmf" "@[class: 145]")
require_text("${SCRATCH}/initial.source.nmf" "initial_condition: bytes\"0a21070803000000080000000000000001000000\"")
require_text("${SCRATCH}/initial.source.nmf" "reserved: bytes\"0a21070803000000080000000000000003000000\"")
require_text("${SCRATCH}/metadata.source.nmf" "99770000-12345678")

foreach(kind IN ITEMS plugin parameters metadata initial events assets package scenes)
    set(p "${SCRATCH}/${kind}")
    run(0 "" decompile --records "${p}.cmo" -o "${p}.records.nmf")
    file(READ "${p}.records.nmf" native)
    if(native MATCHES "base_sha256|sidecar" OR NOT native MATCHES "index: 0")
        message(FATAL_ERROR "Missing detached record structure")
    endif()
    run(0 "" compile --new "${p}.records.nmf" -o "${p}.records.cmo")
    same("${p}.cmo" "${p}.records.cmo")
    run(0 "" compare "${p}.cmo" "${p}.records.cmo")
endforeach()
string(REPLACE "index: 0" "index: 22" wrong "${native}")
reject("${wrong}" "Invalid detached document")
string(REPLACE "index: 1, id: 2" "index: 1, id: 1" wrong "${native}")
reject("${wrong}" "Invalid detached document")
reject([=[object t: DataArray {columns:[{name:"score",type:Parameter}];}]=] "Invalid fields")
reject([=[object t: DataArray {columns:[{name:"score",type:Parameter,guid:guid"00000001-00000002"}]; rows:[[&p]];}
object p: Parameter {guid:guid"5a5716fd-44e276d7";}]=] "Invalid fields")
reject([=[object t: Entity3D {} object s: Scene {members:[{object:&t,initial_condition:bytes"00"}];}]=] "Invalid object field")
reject([=[object t: Entity3D {} document {managers:[{guid:guid"12345678-12345678",chunk:bytes"01"}];}]=] "E_FLOW_RECORDS")
file(SHA256 "${SCRATCH}/metadata.cmo" digest)
set(edit [=[overlay Config for manager(guid"12345678-12345678") {set chunk=bytes"0a00070803000000080000000000000002000000";}]=])
file(WRITE "${SCRATCH}/manager.nmf" "@[base_sha256: \"${digest}\"]\n${edit}")
run(0 "" compile "${SCRATCH}/manager.nmf" "${SCRATCH}/metadata.cmo" -o "${SCRATCH}/modified.cmo")
file(READ "${SCRATCH}/metadata.nmf" metadata)
string(REPLACE "0000000001000000" "0000000002000000" modified "${metadata}")
file(WRITE "${SCRATCH}/expected.nmf" "${modified}")
run(0 "" compile --new "${SCRATCH}/expected.nmf" -o "${SCRATCH}/expected.cmo")
same("${SCRATCH}/modified.cmo" "${SCRATCH}/expected.cmo")
run(2 "E_FLOW_PRECONDITION" check "${SCRATCH}/manager.nmf" "${SCRATCH}/modified.cmo")

file(WRITE "${SCRATCH}/remove.nmf" [=[
object a: Entity3D {}
object unused: Entity3D {}
object child: Entity3D { parent: &a; }
]=])
run(0 "" compile --new "${SCRATCH}/remove.nmf" -o "${SCRATCH}/remove.cmo")
file(SHA256 "${SCRATCH}/remove.cmo" digest)
file(WRITE "${SCRATCH}/delete.nmf" "@[base_sha256: \"${digest}\"] overlay Remove for object(file_id: 2) { delete; }")
run(0 "" check "${SCRATCH}/delete.nmf" "${SCRATCH}/remove.cmo")
run(0 "" compile "${SCRATCH}/delete.nmf" "${SCRATCH}/remove.cmo" -o "${SCRATCH}/deleted.cmo")
run(0 "" decompile --records "${SCRATCH}/deleted.cmo" -o "${SCRATCH}/deleted.nmf")
require_text("${SCRATCH}/deleted.nmf" "index: 1, id: 3")
run(0 "" decompile "${SCRATCH}/deleted.cmo" -o "${SCRATCH}/kept.nmf")
require_text("${SCRATCH}/kept.nmf" "parent")
foreach(pair IN ITEMS "remove,1" "assets,3" "parameters,2" "events,1" "remove,42")
    string(REPLACE "," ";" parts "${pair}")
    list(GET parts 0 kind)
    list(GET parts 1 id)
    file(SHA256 "${SCRATCH}/${kind}.cmo" digest)
    file(WRITE "${SCRATCH}/delete.nmf" "@[base_sha256: \"${digest}\"] overlay Remove for object(file_id: ${id}) { delete; }")
    file(WRITE "${SCRATCH}/unchanged.cmo" "keep")
    run(2 "E_FLOW_DELETE" compile "${SCRATCH}/delete.nmf" "${SCRATCH}/${kind}.cmo" -o "${SCRATCH}/unchanged.cmo")
    file(READ "${SCRATCH}/unchanged.cmo" unchanged)
    if(NOT unchanged STREQUAL "keep")
        message(FATAL_ERROR "Rejected deletion published a document")
    endif()
endforeach()

# Fail closed on reserved native classes, the wrong payload class and ambiguous metadata.
reject([=[@[class: 93] extern class Private: Object {} object x: Private {}]=] "Invalid native class ID")
reject([=[@[class: 145] extern class Widget: Object { chunk: bytes; }
object x: Widget {chunk: bytes"0a92070803000000080000000000000001000000";}]=] "E_FLOW_OBJECT")
reject([=[object t: Entity3D {} object s: Scene {members:[{object:&t,
    initial_position:vec3(1,2,3), initial_condition:bytes"0a21070803000000080000000000000001000000"}];}]=] "Invalid object field")
reject([=[object t: Entity3D {} document {managers:[
    {guid:guid"12345678-12345678",chunk:bytes""},
    {guid:guid"12345678-12345678",chunk:bytes""}];}]=] "Invalid object field")
file(SHA256 "${SCRATCH}/metadata.cmo" digest)
string(REPLACE "12345678-12345678" "00000000-12345678" missing "${edit}")
file(WRITE "${SCRATCH}/absent.nmf" "@[base_sha256: \"${digest}\"]\n${missing}")
run(2 "E_FLOW_RECORDS" check "${SCRATCH}/absent.nmf" "${SCRATCH}/metadata.cmo")
file(WRITE "${SCRATCH}/refuse.nmf" "@[base_sha256: \"${digest}\"] overlay Remove for object(file_id: 1) { delete; }")
run(2 "E_FLOW_DELETE" check "${SCRATCH}/refuse.nmf" "${SCRATCH}/metadata.cmo")
run(2 "E_FLOW_PRECONDITION" check "${SCRATCH}/refuse.nmf" "${SCRATCH}/remove.cmo")

# A graph, an independent output, two cells sharing it and an indexed mesh.
set(example "${CMAKE_CURRENT_LIST_DIR}/../examples/native-document.nmf")
set(v8 "${SCRATCH}/native")
run(0 "" compile --new "${example}" -o "${v8}.nmo")
run(0 "" decompile --objects --compact "${v8}.nmo" -o "${v8}.nmf")
file(READ "${v8}.nmf" typed)
if(typed MATCHES "base_sha256|file_id:|records:|chunk:|sidecar|bytes\"")
    message(FATAL_ERROR "Ordinary v8 declarations depend on native records")
endif()
foreach(expected IN ITEMS "type: Parameter" "parameter: {type: guid" "current_delay: 2, initial_delay: 7"
        "members: [&Mesh_7, &DataArray_6]" "rows: [[&ParameterOut_5], [&ParameterOut_5]]"
        "messages: [{name: \"Ready\"}]" "build: 33619982" "positions: [0, 0, 0")
    require_text("${v8}.nmf" "${expected}")
endforeach()
string(REPLACE "ParameterOut_5" "userScore" renamed "${typed}")
string(REPLACE "BehaviorIO_2" "userInput" renamed "${renamed}")
file(WRITE "${v8}.renamed.nmf" "${renamed}")
run(0 "" compile --new "${v8}.renamed.nmf" -o "${v8}.again.nmo")
same("${v8}.nmo" "${v8}.again.nmo")
run(0 "" compare "${v8}.nmo" "${v8}.again.nmo")

# Mesh geometry kept in files beside the source reads back to the same
# document; the files are checked like the fields they stand for.
set(geo "${SCRATCH}/geometry")
file(REMOVE_RECURSE "${geo}")
run(0 "" decompile --objects --geometry meshes "${v8}.nmo" -o "${geo}/native.nmf")
require_text("${geo}/native.nmf" "geometry: bytes_file(\"meshes/")
file(GLOB bins "${geo}/meshes/*.bin")
list(LENGTH bins bin_count)
if(NOT bin_count EQUAL 1)
    message(FATAL_ERROR "Expected one geometry file, got: ${bins}")
endif()
run(0 "" compile --new "${geo}/native.nmf" -o "${geo}/native.nmo")
same("${v8}.nmo" "${geo}/native.nmo")
file(READ "${geo}/native.nmf" split)
file(READ "${bins}" geometry HEX)
string(REGEX REPLACE "bytes_file\\(\"meshes/[^\"]*\"\\)" "bytes\"${geometry}\"" inline "${split}")
file(WRITE "${geo}/inline.nmf" "${inline}")
run(0 "" compile --new "${geo}/inline.nmf" -o "${geo}/inline.nmo")
same("${v8}.nmo" "${geo}/inline.nmo")
# The first face's first vertex (bytes 24-25 of the file) past the vertices.
string(SUBSTRING "${geometry}" 0 48 head)
string(SUBSTRING "${geometry}" 52 -1 tail)
string(REGEX REPLACE "bytes_file\\(\"meshes/[^\"]*\"\\)" "bytes\"${head}ffff${tail}\"" bad "${split}")
file(WRITE "${geo}/bad.nmf" "${bad}")
run(2 "vertex index" compile --new "${geo}/bad.nmf" -o "${geo}/bad.nmo")
string(SUBSTRING "${geometry}" 0 40 short)
string(REGEX REPLACE "bytes_file\\(\"meshes/[^\"]*\"\\)" "bytes\"${short}\"" bad "${split}")
file(WRITE "${geo}/bad.nmf" "${bad}")
run(2 "geometry" compile --new "${geo}/bad.nmf" -o "${geo}/bad.nmo")
string(REGEX REPLACE "bytes_file\\(\"meshes/" "bytes_file(\"missing/" bad "${split}")
file(WRITE "${geo}/bad.nmf" "${bad}")
run(2 "cannot read" compile --new "${geo}/bad.nmf" -o "${geo}/bad.nmo")
string(REGEX REPLACE "bytes_file\\(\"meshes/" "bytes_file(\"/meshes/" bad "${split}")
file(WRITE "${geo}/bad.nmf" "${bad}")
run(2 "relative" compile --new "${geo}/bad.nmf" -o "${geo}/bad.nmo")

# An edit must actually update its semantic field. Check two independent
# spellings, then project the edited document again.
file(READ "${example}" example_text)
foreach(form IN ITEMS example_text typed)
    string(REPLACE "initial_delay: 7" "initial_delay: 13" edited "${${form}}")
    string(REPLACE "value: 42" "value: 99" edited "${edited}")
    string(REPLACE "build: 33619982" "build: 73" edited "${edited}")
    file(WRITE "${v8}.${form}.nmf" "${edited}")
    run(0 "" compile --new "${v8}.${form}.nmf" -o "${v8}.${form}.nmo")
endforeach()
same("${v8}.example_text.nmo" "${v8}.typed.nmo")
run(0 "" decompile --objects --compact "${v8}.typed.nmo" -o "${v8}.edited.nmf")
foreach(expected IN ITEMS "current_delay: 2, initial_delay: 13" "value: 99" "build: 73")
    require_text("${v8}.edited.nmf" "${expected}")
endforeach()
function(reject_v8 before after)
    string(REPLACE "${before}" "${after}" bad "${example_text}")
    if(bad STREQUAL example_text)
        message(FATAL_ERROR "Missing mutation site ${before}")
    endif()
    if(ARGC GREATER 2)
        reject("${bad}" "${ARGV2}")
    else()
        reject("${bad}" "Invalid v8 object")
    endif()
endfunction()
reject_v8("from: &startPort" "from: &score")
reject_v8("to: &finishPort" "to: &missingPort" "no declaration")
reject_v8("id: 39" "id: 45" "duplicate persistent ID")
reject_v8("&triangle, &scores" "&triangle, &triangle")
reject_v8("scripts: [&relay]" "scripts: [&relay, &relay]")
reject_v8("links: [&route]" "nodes: [&relay], links: [&route]")
reject_v8("members: [&triangle, &scores];" "members: [&triangle, &nested]; } object nested: Group { id:61; name:\"Nested\"; members:[&world];")
reject_v8("0, 1, 2, 0" "0, 1, 3, 0")
reject_v8("initial_delay: 7" "initial_delay: 65536")
reject_v8("type: Parameter, guid: guid\"5a5716fd" "type: Parameter, guid: guid\"5a5716fe")
reject_v8("positions: [0, 0, 0," "positions: [")

# Lift two immediate pulses interleaved with a queued one from the same input.
# Only script syntax describes the endpoints. Verify an edit against a second
# build made directly from the ordinary object declarations.
string(REPLACE "links: [&route]" "links: [&last, &route, &first]" flow "${example_text}")
string(REPLACE "outputs: [&finishPort]" "outputs: [&finishPort, &otherPort]" flow "${flow}")
string(REPLACE "object route:" [=[object otherPort: BehaviorIO { id: 27; name: "Other"; flags: 2; }
object first: BehaviorLink {
    id: 31; name: "";
    connection: {current_delay: 0, initial_delay: 0, from: &startPort, to: &finishPort};
}
object route:]=] flow "${flow}")
string(REPLACE "object score:" [=[object last: BehaviorLink {
    id: 40; name: "";
    connection: {current_delay: 0, initial_delay: 0, from: &startPort, to: &otherPort};
}
object score:]=] flow "${flow}")
file(WRITE "${v8}.flow.nmf" "${flow}")
run(0 "" compile --new "${v8}.flow.nmf" -o "${v8}.flow.nmo")
run(0 "" decompile --objects --compact --lift "${v8}.flow.nmo" -o "${v8}.lifted.nmf")
foreach(fragment IN ITEMS "script Pass_1 for &Group_" "In_Start_1 -> Out_Other_2;"
        "In_Start_1 -> Out_Finish_1 as immediate_3" "In_Start_1 -> Out_Finish_1 delay visits(7) as delayed_2"
        "\"current_delay\": 2" "\"initial_delay\": 7" "script_bindings:")
    require_text("${v8}.lifted.nmf" "${fragment}")
endforeach()
file(READ "${v8}.lifted.nmf" lifted)
if(lifted MATCHES "object [^ ]+: Behavior|base_sha256|file_id:|connection:|raw sidecar")
    message(FATAL_ERROR "Lifted source retained a second graph or original-file dependency")
endif()
string(REPLACE "In_Start_1" "Go" renamed "${lifted}")
string(REPLACE "Pass_1" "Process" renamed "${renamed}")
file(WRITE "${v8}.script.nmf" "${renamed}")
run(0 "" compile --new "${v8}.script.nmf" -o "${v8}.script.nmo")
same("${v8}.flow.nmo" "${v8}.script.nmo")
# Moving an edge onto another endpoint now creates a parallel route.
# Keep the old binding immutable, edit the explicit records and re-export.
string(REPLACE "In_Start_1 -> Out_Other_2;" "In_Start_1 -> Out_Finish_1;" rewire "${lifted}")
reject("${rewire}" "no route binding")
string(REPLACE "\"initial_delay\": 7" "\"initial_delay\": 12" delayed "${lifted}")
reject("${delayed}" "requires an explicit pending policy")
string(REPLACE "to: &otherPort" "to: &finishPort" direct "${flow}")
string(REPLACE "initial_delay: 7" "initial_delay: 12" direct "${direct}")
file(WRITE "${v8}.direct.nmf" "${direct}")
run(0 "" compile --new "${v8}.direct.nmf" -o "${v8}.direct.nmo")
run(0 "" decompile --objects --compact --lift "${v8}.direct.nmo" -o "${v8}.rewire.nmf")
run(0 "" compile --new "${v8}.rewire.nmf" -o "${v8}.rewire.nmo")
same("${v8}.rewire.nmo" "${v8}.direct.nmo")
function(reject_script before after)
    string(REPLACE "${before}" "${after}" bad "${lifted}")
    if(bad STREQUAL lifted)
        message(FATAL_ERROR "Missing script mutation site ${before}")
    endif()
    reject("${bad}" "Invalid v8 script|Missing active route")
endfunction()
reject_script("In_Start_1 -> Out_Other_2;" "In_Start_1 -> In_Start_1;")
reject_script("In_Start_1 ->" "Out_Finish_1 ->")
reject_script("In_Start_1 -> Out_Other_2;" "")
reject_script("In_Start_1 -> Out_Other_2;" "In_Start_1 -> Out_Other_2; In_Start_1 -> Out_Other_2;")
string(REPLACE "In_Start_1 -> Out_Other_2;" "In_Start_1 -> Out_Other_2; on In_Start_1 as dispatch { if missing { emit Out_Other_2; } }" bad_name "${lifted}")
reject("${bad_name}" "missing")
reject_script("out Out_Other_2;" "out Out_Finish_1;")
string(REPLACE "script Pass_1" "script Unknown" missing_script "${lifted}")
reject("${missing_script}" "no declaration.*Pass_1")
reject_script("\"index\": 1," "\"index\": 0,")
reject_script("\"order\": 2," "\"order\": 0,")
reject_script("\"flags\": 1," "\"flags\": 2,")

# Exercise node selectors and local lane resolution without the external corpus.
string(REPLACE "flags: 2, links:" "flags: 2, nodes: [&inner], links:" nested "${example_text}")
string(REPLACE "to: &finishPort" "to: &enterPort" nested "${nested}")
string(REPLACE "object score:" [=[object inner: Behavior {
    id: 30; name: "Inner";
    behavior: {flags: 0, nodes: [&leaf], links: [&invoke], inputs: [&enterPort]};
}
object enterPort: BehaviorIO { id: 31; name: "Enter"; flags: 1; }
object leaf: Behavior {
    id: 32; name: "Notify";
    behavior: {flags: 32776, prototype: guid"6bb8699a-29fb6a4b", version: 65541, inputs: [&trigger]};
}
object trigger: BehaviorIO { id: 33; name: "Trigger"; flags: 1; }
object invoke: BehaviorLink {
    id: 34; name: "";
    connection: {current_delay: 0, initial_delay: 0, from: &enterPort, to: &trigger};
}
object score:]=] nested "${nested}")
# Real menu graphs can have a child graph and input with the same display name.
string(REPLACE "name: \"Inner\"" "name: \"Start\"" shadow "${nested}")
file(WRITE "${v8}.shadow.nmf" "${shadow}")
run(0 "" compile --new "${v8}.shadow.nmf" -o "${v8}.shadow.nmo")
readable("${v8}.shadow.nmo" "${v8}.shadow.readable" --lift)
require_text("${v8}.shadow.readable.nmf" "in start2;")
require_text("${v8}.shadow.readable.nmf" "graph start {")
require_text("${v8}.shadow.readable.nmf" [=[start2 -> start.in["Enter"]]=])

# Children are named within their graph, so two graphs alike read alike:
# each graph's Notify node reads as notify. Bindings name them by path.
string(REPLACE "flags: 2, nodes: [&inner]," "flags: 2, nodes: [&inner, &twin]," twins "${nested}")
string(REPLACE "object enterPort: BehaviorIO" [=[object twin: Behavior {
    id: 43; name: "Twin";
    behavior: {flags: 0, nodes: [&twinLeaf], inputs: [&twinEnter]};
}
object twinEnter: BehaviorIO { id: 44; name: "Enter"; flags: 1; }
object twinLeaf: Behavior {
    id: 46; name: "Notify";
    behavior: {flags: 32776, prototype: guid"6bb8699a-29fb6a4b", version: 65541, inputs: [&twinTrigger]};
}
object twinTrigger: BehaviorIO { id: 47; name: "Trigger"; flags: 1; }
object enterPort: BehaviorIO]=] twins "${twins}")
file(WRITE "${v8}.twins.nmf" "${twins}")
run(0 "" compile --new "${v8}.twins.nmf" -o "${v8}.twins.nmo")
readable("${v8}.twins.nmo" "${v8}.twins.readable" --lift)
file(READ "${v8}.twins.readable.nmf" twins_text)
string(REGEX MATCHALL "node notify:" notify_nodes "${twins_text}")
list(LENGTH notify_nodes notify_count)
if(NOT notify_count EQUAL 2 OR twins_text MATCHES "notify2")
    message(FATAL_ERROR "Each graph's Notify should read as notify:\n${twins_text}")
endif()
require_text("${v8}.twins.readable.nmf" "instance: &pass.twin.notify")

# A parameter scripts name inside one graph is named within it: both
# graphs read their own local as speed, declared under the graph's path.
set(speeds "${twins}")
string(REPLACE "behavior: {flags: 0, nodes: [&leaf]" "behavior: {flags: 0, locals: [&innerSpeed], nodes: [&leaf]" speeds "${speeds}")
string(REPLACE "behavior: {flags: 0, nodes: [&twinLeaf]" "behavior: {flags: 0, locals: [&twinSpeed], nodes: [&twinLeaf]" speeds "${speeds}")
string(REPLACE "version: 65541, inputs: [&trigger]}" "version: 65541, pins: [&innerA, &innerB], inputs: [&trigger]}" speeds "${speeds}")
string(REPLACE "version: 65541, inputs: [&twinTrigger]}" "version: 65541, pins: [&twinA, &twinB], inputs: [&twinTrigger]}" speeds "${speeds}")
string(REPLACE "object twinTrigger: BehaviorIO" [=[object innerA: ParameterIn { id: 35; name: "A"; direct: {type: guid"5a5716fd-44e276d7", source: &innerSpeed}; }
object innerB: ParameterIn { id: 36; name: "B"; direct: {type: guid"5a5716fd-44e276d7", source: &innerSpeed}; }
object innerSpeed: ParameterLocal { id: 37; name: "Speed"; parameter: {type: guid"5a5716fd-44e276d7", value: 1}; }
object twinA: ParameterIn { id: 38; name: "A"; direct: {type: guid"5a5716fd-44e276d7", source: &twinSpeed}; }
object twinB: ParameterIn { id: 41; name: "B"; direct: {type: guid"5a5716fd-44e276d7", source: &twinSpeed}; }
object twinSpeed: ParameterLocal { id: 40; name: "Speed"; parameter: {type: guid"5a5716fd-44e276d7", value: 2}; }
object twinTrigger: BehaviorIO]=] speeds "${speeds}")
file(WRITE "${v8}.speeds.nmf" "${speeds}")
run(0 "" compile --new "${v8}.speeds.nmf" -o "${v8}.speeds.nmo")
readable("${v8}.speeds.nmo" "${v8}.speeds.readable" --lift)
file(READ "${v8}.speeds.readable.nmf" speeds_text)
# The records save the pins as A and B; the block calls them Duration and A.
# Slot names are scoped, while their physical objects are document-wide.
foreach(suffix IN ITEMS "" "2")
    require_text("${v8}.speeds.readable.nmf" "@[raw_name: \"A\"] pin Duration: int from speed${suffix};")
endforeach()
require_text("${v8}.speeds.readable.nmf" "{local: &pass.inner.speed, parameter: &speed}")
require_text("${v8}.speeds.readable.nmf" "{local: &pass.twin.speed2, parameter: &speed2}")

# A native node's slots that match its prototype's leave their names and
# types out, and so does the local holding a pin's constant; compiling
# takes them from the prototype, and the readable names stay the same.
set(slots "${twins}")
string(REPLACE "version: 65541, inputs: [&trigger]}" "version: 65541, pins: [&slotDuration, &slotA], inputs: [&trigger]}" slots "${slots}")
string(REPLACE "object twinTrigger: BehaviorIO" [=[object slotDuration: ParameterIn { id: 35; name: "Duration"; direct: {type: guid"54b4422b-730f0f4f", source: none}; }
object slotA: ParameterIn { id: 36; name: "A"; direct: {type: guid"47884c3f-432c2c20", source: &slotValue}; }
object slotValue: ParameterLocal { id: 37; name: "A"; parameter: {type: guid"47884c3f-432c2c20", value: 0.5}; }
object twinTrigger: BehaviorIO]=] slots "${slots}")
file(WRITE "${v8}.slots.nmf" "${slots}")
run(0 "" compile --new "${v8}.slots.nmf" -o "${v8}.slots.nmo")
readable("${v8}.slots.nmo" "${v8}.slots.readable" --lift)
file(READ "${v8}.slots.readable.nmf" slots_text)
if(slots_text MATCHES "name: \"(Duration|A)\"|guid\"54b4422b")
    message(FATAL_ERROR "Slots the prototype gives should leave their names and types out:\n${slots_text}")
endif()
require_text("${v8}.slots.readable.nmf" "object durationInput: ParameterIn { id: 35; }")
require_text("${v8}.slots.readable.nmf" "pin A: float = 0.5;")
require_text("${v8}.slots.readable.nmf" "object a: ParameterLocal { id: 37; }")

# A color, vector, rectangle or matrix reads as its type's constructor, and
# a source may change its numbers.
string(REPLACE [=[type: guid"47884c3f-432c2c20", source: &slotValue]=] [=[type: guid"57d42fee-7cbb3b91", source: &slotValue]=] colors "${slots}")
string(REPLACE [=[type: guid"47884c3f-432c2c20", value: 0.5]=] [=[type: guid"57d42fee-7cbb3b91", value: [1, 0.5, 0, 1]]=] colors "${colors}")
file(WRITE "${v8}.colors.nmf" "${colors}")
run(0 "" compile --new "${v8}.colors.nmf" -o "${v8}.colors.nmo")
readable("${v8}.colors.nmo" "${v8}.colors.readable" --lift)
require_text("${v8}.colors.readable.nmf" "pin A: color = color(1, 0.5, 0, 1);")
run(0 "" compile --new "${v8}.colors.readable.nmf" -o "${v8}.colors.again.nmo")
same("${v8}.colors.nmo" "${v8}.colors.again.nmo")
file(READ "${v8}.colors.readable.nmf" recolored)
string(REPLACE "color(1, 0.5, 0, 1)" "color(1, 0.5, 0, -0.25)" recolored "${recolored}")
file(WRITE "${v8}.recolored.nmf" "${recolored}")
run(0 "" compile --new "${v8}.recolored.nmf" -o "${v8}.recolored.nmo")
readable("${v8}.recolored.nmo" "${v8}.recolored.readable" --lift)
require_text("${v8}.recolored.readable.nmf" "pin A: color = color(1, 0.5, 0, -0.25);")

# An output or a local holding its prototype's default leaves the value out,
# and compiling gives it back; an output holding another value gives it on
# its line.
set(defaults "${twins}")
string(REPLACE "version: 65541, inputs: [&trigger]}" "version: 65541, pouts: [&slotElapsed, &slotValue], locals: [&slotTimed], inputs: [&trigger]}" defaults "${defaults}")
string(REPLACE "object twinTrigger: BehaviorIO" [=[object slotElapsed: ParameterOut { id: 35; name: "Elapsed Time"; parameter: {type: guid"54b4422b-730f0f4f", value: 0}; }
object slotValue: ParameterOut { id: 36; name: "Value"; parameter: {type: guid"47884c3f-432c2c20", value: 2.5}; }
object slotTimed: ParameterLocal { id: 37; name: "Time Based"; parameter: {type: guid"1ad52a8e-5e741920", value: true}; }
object twinTrigger: BehaviorIO]=] defaults "${defaults}")
file(WRITE "${v8}.defaults.nmf" "${defaults}")
run(0 "" compile --new "${v8}.defaults.nmf" -o "${v8}.defaults.nmo")
readable("${v8}.defaults.nmo" "${v8}.defaults.readable" --lift)
file(READ "${v8}.defaults.readable.nmf" defaults_text)
if(defaults_text MATCHES "id: (35|37); parameter")
    message(FATAL_ERROR "Values the prototype gives should be left out:\n${defaults_text}")
endif()
require_text("${v8}.defaults.readable.nmf" "ParameterOut { id: 35; }")
require_text("${v8}.defaults.readable.nmf" "pout Value: float = 2.5;")
require_text("${v8}.defaults.readable.nmf" "ParameterOut { id: 36; }")
require_text("${v8}.defaults.readable.nmf" "ParameterLocal { id: 37; }")
run(0 "" compile --new "${v8}.defaults.readable.nmf" -o "${v8}.defaults.again.nmo")
same("${v8}.defaults.nmo" "${v8}.defaults.again.nmo")

# A native node whose records are saved together, with consecutive file
# IDs, packs them: its binding saves no positions, object_order names it
# once, and slots its node and prototype say all of are left out. A gap in
# the IDs keeps the record before it, with its ID.
set(packed "${twins}")
string(REPLACE [=[object twinLeaf: Behavior {
    id: 46; name: "Notify";
    behavior: {flags: 32776, prototype: guid"6bb8699a-29fb6a4b", version: 65541, inputs: [&twinTrigger]};
}
object twinTrigger: BehaviorIO { id: 47; name: "Trigger"; flags: 1; }]=] [=[object twinTrigger: BehaviorIO { id: 46; name: "Trigger"; flags: 1; }
object twinDuration: ParameterIn { id: 47; name: "Duration"; direct: {type: guid"54b4422b-730f0f4f", source: none}; }
object twinValue: ParameterLocal { id: 49; name: "A"; parameter: {type: guid"47884c3f-432c2c20", value: 0.5}; }
object twinA: ParameterIn { id: 50; name: "A"; direct: {type: guid"47884c3f-432c2c20", source: &twinValue}; }
object twinLeaf: Behavior {
    id: 51; name: "Notify";
    behavior: {flags: 32776, prototype: guid"6bb8699a-29fb6a4b", version: 65541, pins: [&twinDuration, &twinA], inputs: [&twinTrigger]};
}]=] packed "${packed}")
file(WRITE "${v8}.packed.nmf" "${packed}")
run(0 "" compile --new "${v8}.packed.nmf" -o "${v8}.packed.nmo")
readable("${v8}.packed.nmo" "${v8}.packed.readable" --lift)
# A complete private interface comes from the resolved prototype. No
# generated pin names or pulse labels need to appear in the source.
string(REPLACE [=[object twinLeaf: Behavior {
    id: 46; name: "Notify";
    behavior: {flags: 32776, prototype: guid"6bb8699a-29fb6a4b", version: 65541, inputs: [&twinTrigger]};
}
object twinTrigger: BehaviorIO { id: 47; name: "Trigger"; flags: 1; }]=] [=[object testIn: BehaviorIO { id: 71; name: "In"; flags: 1; }
object yes: BehaviorIO { id: 72; name: "True"; flags: 2; }
object no: BehaviorIO { id: 73; name: "False"; flags: 2; }
object condition: ParameterLocal { id: 74; name: "Condition"; parameter: {type: guid"1ad52a8e-5e741920", value: false}; }
object testPin: ParameterIn { id: 75; name: "Condition"; direct: {type: guid"1ad52a8e-5e741920", source: &condition}; }
object twinLeaf: Behavior {
    id: 76; name: "Binary Switch";
    behavior: {flags: 32776, prototype: guid"eb506901-984afccc", version: 65536, pins: [&testPin], inputs: [&testIn], outputs: [&yes, &no]};
}]=] private "${twins}")
file(WRITE "${v8}.private.nmf" "${private}")
run(0 "" compile --new "${v8}.private.nmf" -o "${v8}.private.nmo")
readable("${v8}.private.nmo" "${v8}.private.readable" --lift)
require_text("${v8}.private.readable.default.nmf" "{packed: &conditionInput, constant: &condition}")
require_text("${v8}.packed.readable.default.nmf" [=[inputs: ["Trigger"]]=])
# Standard siblings allocate their own interface from the previous end.
# Renaming that implicit instance must work in both compilation and name reuse.
string(REPLACE "nodes: [&twinLeaf]" "nodes: [&twinLeaf, &next]" consecutive "${private}")
string(REPLACE "object score:" [=[object nextIn: BehaviorIO { id: 77; name: "In 0"; flags: 1; }
object nextOut: BehaviorIO { id: 78; name: "Out 0"; flags: 2; }
object next: Behavior {
    id: 79; name: "Nop";
    behavior: {flags: 32776, prototype: guid"302561c4-0d282980", version: 65536, inputs: [&nextIn], outputs: [&nextOut]};
}
object score:]=] consecutive "${consecutive}")
file(WRITE "${v8}.siblings.nmf" "${consecutive}")
run(0 "" compile --new "${v8}.siblings.nmf" -o "${v8}.siblings.nmo")
readable("${v8}.siblings.nmo" "${v8}.siblings.readable" --lift)
file(READ "${v8}.siblings.readable.default.nmf" siblings)
if(NOT siblings MATCHES "node nop: Nop;" OR siblings MATCHES "id: 79")
    message(FATAL_ERROR "A consecutive private instance needs no saved fields")
endif()
string(REPLACE "node nop:" "node forwardPulse:" siblings "${siblings}")
file(WRITE "${v8}.siblings.renamed.nmf" "${siblings}")
run(0 "" compile --new "${v8}.siblings.renamed.nmf" -o "${v8}.siblings.renamed.nmo")
same("${v8}.siblings.nmo" "${v8}.siblings.renamed.nmo")
run(0 "" decompile --objects --lift --names-from "${v8}.siblings.renamed.nmf"
    "${v8}.siblings.nmo" -o "${v8}.siblings.kept.nmf")
require_text("${v8}.siblings.kept.nmf" "node forwardPulse: Nop;")
file(READ "${v8}.packed.readable.nmf" packed_text)
if(packed_text MATCHES "id: (46|49|50);|object (aInput|a|\"[^\"]*#value\"):")
    message(FATAL_ERROR "A packed node's records should be left out:\n${packed_text}")
endif()
require_text("${v8}.packed.readable.nmf" "object durationInput: ParameterIn { id: 47; }")
require_text("${v8}.packed.readable.nmf" "pin A: float = 0.5;")
require_text("${v8}.packed.readable.nmf" "settings: {pins: [&durationInput, {packed: &aInput, constant: &a}]}")
require_text("${v8}.packed.readable.nmf" "inputs: [{symbol: &BehaviorIO_8, name: \"Trigger\"}]")
require_text("${v8}.packed.readable.nmf" "object_order: [&Behavior_12, &scoreOutput,")
# A native node's pulses go by the names it saved; with adds none to a node
# of a bound script.
file(READ "${v8}.packed.readable.nmf" renamed)
string(REPLACE "            @[raw_name: \"Trigger\"] in In;"
       "            @[raw_name: \"Trigger\"] in In;\n            add in go;" renamed "${renamed}")
reject("${renamed}" "with adds none")
foreach(extra IN ITEMS "in fake" "out fake")
    string(REPLACE "pin A: float = 0.5;" "pin A: float = 0.5;\n            @[raw_name: \"ghost\"] add ${extra};"
           invalid "${packed_text}")
    reject("${invalid}" "with adds none")
endforeach()
foreach(extra IN ITEMS "pin fake" "pout fake")
    string(REPLACE "pin A: float = 0.5;" "pin A: float = 0.5;\n            add ${extra}: int;"
           invalid "${packed_text}")
    reject("${invalid}" "no pin")
endforeach()

# A graph is a behavior too: its body declares its own locals with their
# types and values, which their records then leave out.
require_text("${v8}.speeds.readable.nmf" "    graph inner {\n        in Enter;\n\n        local speed: int = 1;\n")
require_text("${v8}.speeds.readable.nmf" "object speed: ParameterLocal { id: 37; name: \"Speed\"; }")

# Adding the same handler in either view must reuse the packed child IO
# and leave the existing graph local in place exactly once.
foreach(sample IN ITEMS speeds packed)
    if(sample MATCHES "^speeds$")
        set(owner inner)
        set(port Notify_17)
    else()
        set(owner twin)
        set(port Notify_12)
    endif()
    set(sample_file "${v8}.${sample}")
    run(0 "" decompile --objects --compact --lift "${sample_file}.nmo" -o "${sample_file}.ports.nmf")
    file(READ "${sample_file}.ports.nmf" ports)
    file(READ "${sample_file}.readable.nmf" human)
    string(REPLACE "node ${port}:" "on In_Enter_1 as audit { emit ${port}.in[0]; } node ${port}:" ports "${ports}")
    string(REPLACE "graph ${owner} {" "graph ${owner} { on Enter as audit { emit notify.in[0]; }" human "${human}")
    foreach(form IN ITEMS ports human)
        if(NOT "${${form}}" MATCHES "as audit")
            message(FATAL_ERROR "No handler added to ${sample} in ${form}")
        endif()
        file(WRITE "${sample_file}.added.${form}.nmf" "${${form}}")
        run(0 "" compile --new "${sample_file}.added.${form}.nmf" -o "${sample_file}.added.${form}.nmo")
    endforeach()
    same("${sample_file}.added.ports.nmo" "${sample_file}.added.human.nmo")
endforeach()

# Decompiling again with --names-from keeps the names a source gave, by
# file ID: a renamed node, its graph's local, a renamed graph and pulse.
file(READ "${v8}.speeds.readable.nmf" named)
string(REPLACE "node notify:" "node alert:" named "${named}")
string(REPLACE "notify.in[" "alert.in[" named "${named}")
string(REPLACE ".notify," ".alert," named "${named}")
string(REGEX REPLACE "([ .\"])speed([];:\",])" "\\1velocity\\2" named "${named}")
string(REPLACE "speed2" "velocity2" named "${named}")
string(REPLACE "&speed" "&velocity" named "${named}")
string(REPLACE "graph twin" "graph copy" named "${named}")
string(REPLACE "graph inner {\n        in Enter;" "graph inner {\n        in begin;" named "${named}")
string(REPLACE [=[inner.in["Enter"]]=] [=[inner.in["begin"]]=] named "${named}")
string(REPLACE "Enter ->" "begin ->" named "${named}")
string(REPLACE "\"pass.twin" "\"pass.copy" named "${named}")
string(REPLACE "&pass.twin" "&pass.copy" named "${named}")
file(WRITE "${v8}.named.nmf" "${named}")
run(0 "" compile --new "${v8}.named.nmf" -o "${v8}.named.nmo")
same("${v8}.speeds.nmo" "${v8}.named.nmo")
readable("${v8}.speeds.nmo" "${v8}.kept" --lift --names-from "${v8}.named.nmf")
file(READ "${v8}.kept.nmf" kept_text)
string(REGEX MATCHALL "node alert:" kept_marks "${kept_text}")
list(LENGTH kept_marks kept_count)
if(NOT kept_count EQUAL 2 OR kept_text MATCHES "notify|speed|twin")
    message(FATAL_ERROR "The kept names should replace the decompile's:\n${kept_text}")
endif()
require_text("${v8}.kept.nmf" "graph copy {")
require_text("${v8}.kept.nmf" "@[raw_name: \"A\"] pin Duration: int from velocity;")
require_text("${v8}.kept.nmf" "{local: &pass.copy.velocity2, parameter: &velocity2}")
require_text("${v8}.kept.nmf" [=[-> alert.in["Trigger"];]=])
require_text("${v8}.kept.nmf" "in begin;")
require_text("${v8}.kept.nmf" [=[-> inner.in["begin"]]=])
require_text("${v8}.kept.nmf" "in Enter;")

# Rename the same member in sibling scopes and update the saved paths.
# Its declaration order is independent of physical registration order.
file(READ "${v8}.twins.readable.default.nmf" direct)
string(REPLACE "node notify:" "node alert:" direct "${direct}")
string(REPLACE "notify.in[" "alert.in[" direct "${direct}")
if(direct MATCHES "script_bindings:|object_order:|instance:" OR NOT direct MATCHES "id_ranges:")
    message(FATAL_ERROR "Expected declaration-local file identities")
endif()
string(REGEX MATCH "object world: Group[^\n]*\n" owner "${direct}")
string(REPLACE "${owner}" "" direct "${direct}")
file(WRITE "${v8}.direct_names.nmf" "${owner}\n${direct}")
run(0 "" compile --new "${v8}.direct_names.nmf" -o "${v8}.direct_names.nmo")
same("${v8}.twins.nmo" "${v8}.direct_names.nmo")
run(0 "" decompile --objects --lift --names-from "${v8}.direct_names.nmf"
    "${v8}.twins.nmo" -o "${v8}.direct_kept.nmf")
require_text("${v8}.direct_kept.nmf" "node alert:")

# The lifted document lists its objects in saved order, so a source may
# declare them in any order and still build the same file.
file(READ "${v8}.twins.readable.nmf" ordered)
string(REGEX MATCH "object world: Group[^\n]*\n" world_line "${ordered}")
if(NOT world_line OR NOT ordered MATCHES "object_order: \\[")
    message(FATAL_ERROR "Expected a one-line world and an object order:\n${ordered}")
endif()
string(REPLACE "${world_line}" "" shuffled "${ordered}")
set(shuffled "${world_line}\n${shuffled}")
file(WRITE "${v8}.shuffled.nmf" "${shuffled}")
run(0 "" compile --new "${v8}.shuffled.nmf" -o "${v8}.shuffled.nmo")
same("${v8}.twins.nmo" "${v8}.shuffled.nmo")
string(REGEX REPLACE "object_order: \\[&([A-Za-z0-9_]+)," "object_order: [&\\1, &\\1," repeated "${ordered}")
file(WRITE "${v8}.bad.nmf" "${repeated}")
run(2 "object_order names a missing or repeated object" compile --new "${v8}.bad.nmf" -o "${v8}.bad.nmo")
string(REGEX REPLACE "object_order: \\[&([A-Za-z0-9_]+)," "object_order: [&nowhere, &\\1," missing "${ordered}")
file(WRITE "${v8}.bad.nmf" "${missing}")
run(2 "no declaration.*nowhere" compile --new "${v8}.bad.nmf" -o "${v8}.bad.nmo")

# A native node's pin fed by a constant local that nothing else reads shows
# the constant in the node's body; editing it changes the local's value.
string(REPLACE "behavior: {flags: 0, nodes: [&leaf]" "behavior: {flags: 0, locals: [&count, &flag, &turn, &group, &nothing], nodes: [&leaf]" constant "${nested}")
string(REPLACE "version: 65541, inputs: [&trigger]}" "version: 65541, pins: [&countPin, &groupPin, &nothingPin], inputs: [&trigger]}" constant "${constant}")
string(REPLACE "object trigger: BehaviorIO" [=[object countPin: ParameterIn {
    id: 35; name: "Count"; direct: {type: guid"5a5716fd-44e276d7", source: &count};
}
object count: ParameterLocal { id: 36; name: "Count"; parameter: {type: guid"5a5716fd-44e276d7", value: 3}; }
object flag: ParameterLocal { id: 37; name: "Flag"; parameter: {type: guid"1ad52a8e-5e741920", value: true}; }
object turn: ParameterLocal { id: 38; name: "Turn"; parameter: {type: guid"11262cf5-30b0233a", value: 0.5}; }
object groupPin: ParameterIn { id: 49; name: "Which"; direct: {type: guid"5c0f151b-6f0547fd", source: &group}; }
object group: ParameterLocal { id: 50; name: "Which"; parameter: {type: guid"5c0f151b-6f0547fd", reference: &world}; }
object nothingPin: ParameterIn { id: 51; name: "Other"; direct: {type: guid"5c0f151b-6f0547fd", source: &nothing}; }
object nothing: ParameterLocal { id: 52; name: "Other"; parameter: {type: guid"5c0f151b-6f0547fd", reference: none}; }
object trigger: BehaviorIO]=] constant "${constant}")
file(WRITE "${v8}.constant.nmf" "${constant}")
run(0 "" compile --new "${v8}.constant.nmf" -o "${v8}.constant.nmo")
readable("${v8}.constant.nmo" "${v8}.constant.readable" --lift)
require_text("${v8}.constant.readable.nmf" "@[raw_name: \"Count\"] pin Duration: int = 3;")
# An object reads as its name; no object as none.
require_text("${v8}.constant.readable.nmf" "@[raw_name: \"Which\"] pin A: CKGroup = &world;")
require_text("${v8}.constant.readable.nmf" "@[raw_name: \"Other\"] pin B: CKGroup = none;")
file(READ "${v8}.constant.readable.nmf" folded)
if(folded MATCHES "value: 3")
    message(FATAL_ERROR "A folded constant is also in its local's declaration")
endif()
string(REPLACE "@[raw_name: \"Count\"] pin Duration: int = 3;" "@[raw_name: \"Count\"] pin Duration: int = 7;" seven "${folded}")
file(WRITE "${v8}.seven.nmf" "${seven}")
run(0 "" compile --new "${v8}.seven.nmf" -o "${v8}.seven.nmo")
run(0 "" decompile --objects --compact "${v8}.seven.nmo" -o "${v8}.seven.objects.nmf")
require_text("${v8}.seven.objects.nmf" "value: 7")
# Booleans read as true and false, angles as radians.
require_text("${v8}.seven.objects.nmf" "value: true")
require_text("${v8}.seven.objects.nmf" "value: 0.5")
function(reject_constant after message)
    string(REPLACE "@[raw_name: \"Count\"] pin Duration: int = 3;" "${after}" bad "${folded}")
    file(WRITE "${v8}.bad.nmf" "${bad}")
    run(2 "${message}" compile --new "${v8}.bad.nmf" -o "${v8}.bad.nmo")
endfunction()
reject_constant("@[raw_name: \"Count\"] pin Duration: float = 3;" "not its local's")
reject_constant("@[raw_name: \"Missing\"] pin Duration: int = 3;" "has this name")
reject_constant("@[raw_name: \"Count\"] pin Duration: int = missing;" "expected a constant or an object's name")

# A pin fed by a local that other pins read too names the local in the
# node; moving the link changes the built file.
string(REPLACE "pins: [&countPin, &groupPin, &nothingPin]" "pins: [&countPin, &groupPin, &nothingPin, &fedPin, &alsoPin]" linked "${constant}")
string(REPLACE "object trigger: BehaviorIO" [=[object fedPin: ParameterIn { id: 53; name: "Fed"; direct: {type: guid"5a5716fd-44e276d7", source: &total}; }
object alsoPin: ParameterIn { id: 56; name: "Also"; direct: {type: guid"5a5716fd-44e276d7", source: &total}; }
object total: ParameterLocal { id: 54; name: "Total"; parameter: {type: guid"5a5716fd-44e276d7", value: 1}; }
object other: ParameterLocal { id: 55; name: "Other Total"; parameter: {type: guid"5a5716fd-44e276d7", value: 2}; }
object trigger: BehaviorIO]=] linked "${linked}")
string(REPLACE "locals: [&count, &flag, &turn, &group, &nothing]" "locals: [&count, &flag, &turn, &group, &nothing, &total, &other]" linked "${linked}")
string(REPLACE "max_id: 65;" "max_id: 65; " linked "${linked}")
file(WRITE "${v8}.linked.nmf" "${linked}")
run(0 "" compile --new "${v8}.linked.nmf" -o "${v8}.linked.nmo")
readable("${v8}.linked.nmo" "${v8}.linked.readable" --lift)
file(READ "${v8}.linked.readable.nmf" linked_text)
# The records save the fourth pin as Fed; the block calls it Progression Curve.
string(REGEX MATCH "@\\[raw_name: \"Fed\"\\] pin \"Progression Curve\": int from [A-Za-z0-9_]+;" fed "${linked_text}")
if(NOT fed)
    message(FATAL_ERROR "A linked pin should name its source:\n${linked_text}")
endif()
string(REGEX REPLACE "@\\[raw_name: \"Fed\"\\] pin \"Progression Curve\": int from [A-Za-z0-9_]+;" "@[raw_name: \"Fed\"] pin \"Progression Curve\": int from otherTotal;" moved "${linked_text}")
file(WRITE "${v8}.moved.nmf" "${moved}")
run(0 "" compile --new "${v8}.moved.nmf" -o "${v8}.moved.nmo")
# A saved script's pin names a live source with from as well; '=' is refused.
string(REPLACE "int from otherTotal;" "int = otherTotal;" valued "${moved}")
file(WRITE "${v8}.valued.nmf" "${valued}")
run(2 "E_FLOW_STATIC [0-9]+:[0-9]+: A live source is written 'from'" compile --new "${v8}.valued.nmf" -o "${v8}.valued.nmo")
readable("${v8}.moved.nmo" "${v8}.moved.readable" --lift)
# Now each local feeds one pin, so each reads as its constant.
require_text("${v8}.moved.readable.nmf" "@[raw_name: \"Fed\"] pin \"Progression Curve\": int = 2;")
require_text("${v8}.moved.readable.nmf" "add pin Also: int = 1;")
function(reject_link after message)
    string(REGEX REPLACE "@\\[raw_name: \"Fed\"\\] pin \"Progression Curve\": int from [A-Za-z0-9_]+;" "${after}" bad "${linked_text}")
    file(WRITE "${v8}.bad.nmf" "${bad}")
    run(2 "${message}" compile --new "${v8}.bad.nmf" -o "${v8}.bad.nmo")
endfunction()
reject_link("@[raw_name: \"Fed\"] pin \"Progression Curve\": float from otherTotal;" "the pin's type is not its own")
reject_link("@[raw_name: \"Fed\"] pin \"Progression Curve\": int = world;" "expected a parameter or none")
file(WRITE "${v8}.nested.nmf" "${nested}")
run(0 "" compile --new "${v8}.nested.nmf" -o "${v8}.nested.nmo")
run(0 "" decompile --objects --compact --lift "${v8}.nested.nmo" -o "${v8}.nested.script.nmf")
foreach(fragment IN ITEMS "graph Inner_5" "node Notify_7: \"Bezier Progression\""
        "In_Enter_1 -> Notify_7.in[0];" "In_Start_1 -> Inner_5.in[0]")
    require_text("${v8}.nested.script.nmf" "${fragment}")
endforeach()
file(READ "${v8}.nested.script.nmf" lifted)
reject_script("Notify_7.in[0]" "Notify_7.in[1]")
string(REPLACE "Notify_7.in[0]" "Notify_7.out[0]" bad_direction "${lifted}")
reject("${bad_direction}" "Expected a pulse in endpoint")
reject_script("Inner_5.in[0]" "Notify_7.in[0]")
string(REPLACE "Notify_7" "ForwardEvent" alias "${lifted}")
string(REPLACE "Inner_5" "Subgraph" alias "${alias}")
file(WRITE "${v8}.alias.nmf" "${alias}")
run(0 "" compile --new "${v8}.alias.nmf" -o "${v8}.alias.nmo")
same("${v8}.nested.nmo" "${v8}.alias.nmo")

# An authored handler can target the very same native input as the saved link.
string(REPLACE "In_Enter_1 -> Notify_7.in[0];"
       "on In_Enter_1 as forward { let n = 3; if n > 0 { emit Notify_7.in[0]; } }" authored "${lifted}")
reject("${authored}" "Missing active route")
string(REPLACE "\"instance\": &Pass_1.Inner_5," "\"instance\": &Pass_1.Inner_5, replacements:[{group:&BehaviorLink_9, members:[&BehaviorLink_9], handler:\"forward\"}]," edited "${authored}")
file(WRITE "${v8}.authored.nmf" "${edited}")
run(0 "" compile --new "${v8}.authored.nmf" -o "${v8}.authored.nmo")
run(0 "" decompile --objects --compact --lift "${v8}.authored.nmo" -o "${v8}.authored.again.nmf")
run(0 "" compile --new "${v8}.authored.again.nmf" -o "${v8}.authored.again.nmo")
same("${v8}.authored.nmo" "${v8}.authored.again.nmo")

# Native scalar copy, switch and operation with real parameter ownership.
set(program [=[
object main: Behavior {
    id: 1; name: "Logic";
    behavior: {flags: 2, nodes: [&copy, &gate], links: [&a,&b,&c,&d], operations: [&plus],
               inputs: [&go], outputs: [&yes,&no]};
}
object host: Group { id:2; name:"Host"; scripts:[&main]; members:[]; }
object go: BehaviorIO { id:3; name:"Go"; flags:1; }
object yes: BehaviorIO { id:4; name:"Yes"; flags:2; }
object no: BehaviorIO { id:5; name:"No"; flags:2; }
object copy: Behavior {
    id:6; name:"Copy";
    behavior:{flags:32776, prototype:guid"15151652-aeefffd5", version:65536,
              pins:[&src], pouts:[&dst], inputs:[&beginCopy], outputs:[&endCopy]};
}
object beginCopy: BehaviorIO { id:7; name:"In"; flags:1; }
object endCopy: BehaviorIO { id:8; name:"Out"; flags:2; }
object src: ParameterIn { id:9; name:"Value"; direct:{type:guid"5a5716fd-44e276d7",source:&sum}; }
object dst: ParameterOut { id:10; name:"Result"; parameter:{type:guid"5a5716fd-44e276d7",value:0}; destinations:[&saved]; }
object saved: ParameterLocal { id:11; name:"Saved"; parameter:{type:guid"5a5716fd-44e276d7",value:0}; }
object gate: Behavior {
    id:12; name:"Check";
    behavior:{flags:32776,prototype:guid"eb506901-984afccc",version:65536,
              pins:[&condition],inputs:[&enterGate],outputs:[&positive,&negative]};
}
object enterGate: BehaviorIO { id:13; name:"In"; flags:1; }
object positive: BehaviorIO { id:14; name:"True"; flags:2; }
object negative: BehaviorIO { id:15; name:"False"; flags:2; }
object condition: ParameterIn { id:16; name:"Condition"; direct:{type:guid"1ad52a8e-5e741920",source:&choice}; }
object choice: ParameterLocal { id:17; name:"Choice"; parameter:{type:guid"1ad52a8e-5e741920",value:1}; }
object a: BehaviorLink { id:18; name:""; connection:{current_delay:0,initial_delay:0,from:&go,to:&beginCopy}; }
object b: BehaviorLink { id:19; name:""; connection:{current_delay:0,initial_delay:0,from:&endCopy,to:&enterGate}; }
object c: BehaviorLink { id:20; name:""; connection:{current_delay:0,initial_delay:0,from:&positive,to:&yes}; }
object d: BehaviorLink { id:21; name:""; connection:{current_delay:0,initial_delay:0,from:&negative,to:&no}; }
object plus: ParameterOperation { id:22; name:"Addition"; operation:{guid:guid"33cc6b49-3589282b",arity:3,left:&lhs,right:&rhs,result:&sum}; }
object lhs: ParameterIn { id:23; name:"L"; direct:{type:guid"5a5716fd-44e276d7",source:&left}; }
object rhs: ParameterIn { id:24; name:"R"; direct:{type:guid"5a5716fd-44e276d7",source:&right}; }
object sum: ParameterOut { id:25; name:"Sum"; parameter:{type:guid"5a5716fd-44e276d7",value:0}; }
object left: ParameterLocal { id:26; name:"Left"; parameter:{type:guid"5a5716fd-44e276d7",value:1}; }
object right: ParameterLocal { id:27; name:"Right"; parameter:{type:guid"5a5716fd-44e276d7",value:3}; }
object another: ParameterLocal { id:28; name:"Other"; parameter:{type:guid"5a5716fd-44e276d7",value:0}; }
document { format:8; engine:318906370; mode:8; max_id:30; product:3; build:33619982;
           compression:[5,2,6,2]; managers:[]; plugins:[]; files:[]; }
]=])
file(WRITE "${v8}.logic.nmf" "${program}")
run(0 "" compile --new "${v8}.logic.nmf" -o "${v8}.logic.nmo")
run(0 "" decompile --objects --compact --lift "${v8}.logic.nmo" -o "${v8}.logic.src.nmf")
foreach(fragment IN ITEMS "Check_12.out[0] -> Out_Yes_1;" "destinations: [&ParameterLocal_11];"
        "wire ParameterOut_25: int = O.Addition(&ParameterLocal_26, &ParameterLocal_27);")
    require_text("${v8}.logic.src.nmf" "${fragment}")
endforeach()
file(READ "${v8}.logic.src.nmf" lifted)
reject_script("Check_12.out[0]" "Check_12.out[2]")
string(REPLACE "destinations: [&ParameterLocal_11]" "destinations: [&Group_2]" invalid "${lifted}")
reject("${invalid}" "parameter|type|destination")
reject_script("ParameterOut_25: int" "ParameterOut_25: bool")
reject_script("(&ParameterLocal_26," "(Check_12,")
string(REPLACE "destinations: [&ParameterLocal_11]" "destinations: [&ParameterLocal_28]" edited "${lifted}")
string(REPLACE "(&ParameterLocal_26," "(&ParameterLocal_27," edited "${edited}")
string(REPLACE "destinations:[&saved]" "destinations:[&another]" expected "${program}")
string(REPLACE "source:&left}" "source:&right}" expected "${expected}")
foreach(form IN ITEMS expected edited)
    file(WRITE "${v8}.logic.${form}.nmf" "${${form}}")
    run(0 "" compile --new "${v8}.logic.${form}.nmf" -o "${v8}.logic.${form}.nmo")
endforeach()
same("${v8}.logic.edited.nmo" "${v8}.logic.expected.nmo")

# Every event here is represented by its original native I/O. Exercise a
# shared activation and a nested switch with out-of-order and signed labels.
set(actions [=[
object alt: BehaviorIO { id:29; name:"Alt"; flags:1; }
object pick: Behavior {
    id:30; name:"Pick";
    behavior:{flags:32776,prototype:guid"4c42aace-1da45635",version:65536,
              pins:[&testPin,&firstPin,&secondPin],inputs:[&startPick],outputs:[&missing,&one,&two]};
}
object startPick: BehaviorIO { id:31; name:"In"; flags:1; }
object missing: BehaviorIO { id:32; name:"None"; flags:2; }
object one: BehaviorIO { id:33; name:"First"; flags:2; }
object two: BehaviorIO { id:34; name:"Second"; flags:2; }
object testPin: ParameterIn {id:35; name:"Test"; direct:{type:guid"5a5716fd-44e276d7",source:&selector};}
object firstPin: ParameterIn {id:36; name:"First"; direct:{type:guid"5a5716fd-44e276d7",source:&minus};}
object secondPin: ParameterIn {id:37; name:"Second"; direct:{type:guid"5a5716fd-44e276d7",source:&right};}
object selector: ParameterLocal {id:38; name:"Selector"; parameter:{type:guid"5a5716fd-44e276d7",value:-1};}
object minus: ParameterLocal {id:39; name:"Minus"; parameter:{type:guid"5a5716fd-44e276d7",value:-1};}
object op: Behavior {
    id:40; name:"Add";
    behavior:{flags:32776,prototype:guid"2d5d6d01-6a353eb0",version:131072,
              pins:[&x,&y],pouts:[&computed],locals:[&config,&hi,&lo],inputs:[&startAdd],outputs:[&endAdd]};
}
object startAdd: BehaviorIO {id:41; name:"In"; flags:1;}
object endAdd: BehaviorIO {id:42; name:"Out"; flags:2;}
object x: ParameterIn {id:43; name:"Left"; direct:{type:guid"5a5716fd-44e276d7",source:&left};}
object y: ParameterIn {id:44; name:"Right"; direct:{type:guid"5a5716fd-44e276d7",source:&right};}
object computed: ParameterOut {id:45; name:"Computed"; parameter:{type:guid"5a5716fd-44e276d7",value:0};}
object config: ParameterLocal {id:46; name:""; parameter:{type:guid"4d082c90-0c8339a2",data:bytes"0000000000000000"};}
object hi: ParameterLocal {id:47; name:""; parameter:{type:guid"5a5716fd-44e276d7",value:869034825};}
object lo: ParameterLocal {id:48; name:""; parameter:{type:guid"5a5716fd-44e276d7",value:898181163};}
object e: BehaviorLink {id:49; name:""; connection:{current_delay:0,initial_delay:0,from:&alt,to:&beginCopy};}
object f: BehaviorLink {id:50; name:""; connection:{current_delay:0,initial_delay:0,from:&missing,to:&no};}
object g: BehaviorLink {id:51; name:""; connection:{current_delay:0,initial_delay:0,from:&two,to:&yes};}
object h: BehaviorLink {id:52; name:""; connection:{current_delay:0,initial_delay:0,from:&one,to:&startAdd};}
object i: BehaviorLink {id:53; name:""; connection:{current_delay:0,initial_delay:0,from:&endAdd,to:&yes};}
]=])
string(REPLACE "document {" "${actions}\ndocument {" tree "${program}")
string(REPLACE "max_id:30" "max_id:54" tree "${tree}")
string(REPLACE "nodes: [&copy, &gate]" "nodes: [&copy,&gate,&pick,&op]" tree "${tree}")
string(REPLACE "inputs: [&go]" "inputs: [&go,&alt]" tree "${tree}")
string(REPLACE "&a,&b,&c,&d" "&a,&b,&c,&d,&e,&f,&g,&h,&i" tree "${tree}")
string(REPLACE "from:&positive,to:&yes" "from:&positive,to:&startPick" tree "${tree}")

function(native_tree name)
    set(file "${v8}.${name}")
    file(WRITE "${file}.nmf" "${${name}}")
    run(0 "" compile --new "${file}.nmf" -o "${file}.nmo")
    readable("${file}.nmo" "${file}.readable" --lift)
    run(0 "" decompile --objects --compact --lift "${file}.nmo" -o "${file}.src.nmf")
    run(0 "" compile --new "${file}.src.nmf" -o "${file}.again.nmo")
    same("${file}.nmo" "${file}.again.nmo")
    file(READ "${file}.src.nmf" lifted)
    set(lifted "${lifted}" PARENT_SCOPE)
endfunction()
native_tree(tree)
# A host reference feeds a typed pin but has no parameter payload on disk.
string(REPLACE "source:&sum" "source:&owner" host_local "${program}")
string(REPLACE "inputs: [&go]" "locals: [&owner], inputs: [&go]" host_local "${host_local}")
string(REPLACE "document {" [=[
object owner: ParameterLocal { id:29; name:"This"; self:true; }
document {]=] host_local "${host_local}")
file(WRITE "${v8}.host_local.nmf" "${host_local}")
run(0 "" compile --new "${v8}.host_local.nmf" -o "${v8}.host_local.nmo")
run(0 "" decompile --objects --compact --lift "${v8}.host_local.nmo" -o "${v8}.host_local.ports.nmf")
require_text("${v8}.host_local.ports.nmf" "self: true;")
run(0 "" compile --new "${v8}.host_local.ports.nmf" -o "${v8}.host_local.again.nmo")
same("${v8}.host_local.nmo" "${v8}.host_local.again.nmo")
# The two activations are not adjacent. The switch's labels share a
# parameter and its default is stored first, so keep all nine links in order.
foreach(fragment IN ITEMS "In_Go_1 -> Copy_6.in[0];" "In_Alt_2 -> Copy_6.in[0];"
        "Check_12.out[0] -> Pick_30.in[0];"
        "Pick_30.out[0] -> Out_No_2;\n    Pick_30.out[2] -> Out_Yes_1;\n    Pick_30.out[1] -> Add_40.in[0];")
    require_text("${v8}.tree.src.nmf" "${fragment}")
endforeach()
reject_script("In_Alt_2" "In_Go_1")
reject_script("In_Alt_2 ->" "Out_No_2 ->")
reject_script("Pick_30.out[1]" "Pick_30.out[2]")
reject_script("Pick_30.out[0]" "Check_12.out[0]")
reject_script("Add_40.in[0]" "Add_40.in[1]")

# Change just the second label's destination in the route and its record.
string(REPLACE "Pick_30.out[2] -> Out_Yes_1;" "Pick_30.out[2] -> Out_No_2;" changed "${lifted}")
reject("${changed}" "route")
string(REPLACE "\"from\": &BehaviorIO_34,\n                    \"to\": &BehaviorIO_4"
               "\"from\": &BehaviorIO_34,\n                    \"to\": &BehaviorIO_5" changed "${changed}")
file(WRITE "${v8}.changed.nmf" "${changed}")
run(0 "" compile --new "${v8}.changed.nmf" -o "${v8}.changed.nmo")
string(REPLACE "from:&two,to:&yes" "from:&two,to:&no" expected "${tree}")
native_tree(expected)
same("${v8}.expected.nmo" "${v8}.changed.nmo")
string(REPLACE "inputs: [&go,&alt]" "inputs: [&alt,&go]" alternate "${tree}")
native_tree(alternate)
if(DISPATCH_TEST)
    # Check the named form after reload, including the alternate first input.
    foreach(source IN ITEMS tree alternate expected)
        set(mode original)
        if(source STREQUAL "expected")
            set(mode edited)
        endif()
        execute_process(COMMAND "${DISPATCH_TEST}" "${DATA_DIR}" "${v8}.${source}.readable.rebuilt" "${mode}"
                        RESULT_VARIABLE status)
        if(NOT status EQUAL 0)
            message(FATAL_ERROR "Named input dispatch mismatch for ${source}")
        endif()
    endforeach()
    set(reference "${CMAKE_CURRENT_LIST_DIR}/document_counter.nmf")
    file(READ "${reference}" counter)
    string(REPLACE "script AuditCounter {" "script AuditCounter for &host {" counter "${counter}")
    file(READ "${v8}.tree.readable.nmf" original)
    file(WRITE "${v8}.counter.nmf" "${original}\n${counter}")
    run(0 "" compile --new "${v8}.counter.nmf" -o "${v8}.counter.nmo")
    readable("${v8}.counter.nmo" "${v8}.counter.lift" --lift)
    require_text("${v8}.counter.lift.nmf" "save_target: true")
    execute_process(COMMAND "${DISPATCH_TEST}" "${DATA_DIR}" "${v8}.counter.lift.rebuilt" counter "${reference}"
                    RESULT_VARIABLE status)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "Edited document disagrees with the interpreter")
    endif()
    foreach(name IN ITEMS tree tree.again alternate.again changed)
        set(mode original)
        if(name STREQUAL "changed")
            set(mode edited)
        endif()
        execute_process(COMMAND "${DISPATCH_TEST}" "${DATA_DIR}" "${v8}.${name}.nmo" "${mode}"
                        RESULT_VARIABLE status)
        if(NOT status EQUAL 0)
            message(FATAL_ERROR "Dispatch mismatch for ${name}")
        endif()
    endforeach()
endif()

# Feedback must retain an explicit entry, and mutable labels remain native.
string(REPLACE "from:&endCopy,to:&enterGate" "from:&missing,to:&enterGate" feedback "${tree}")
string(REPLACE "from:&missing,to:&no" "from:&endCopy,to:&no" feedback "${feedback}")
native_tree(feedback)
string(REPLACE "source:&minus" "source:&saved" mutable "${tree}")
native_tree(mutable)
if(lifted MATCHES "Pick_30 -> [{]")
    message(FATAL_ERROR "A writable label was treated as a constant")
endif()

# Put the common activation directly on the decision. The incoming links
# are not adjacent in the native link table.
string(REPLACE "to:&beginCopy" "to:&enterGate" shared "${tree}")
string(REPLACE "from:&endCopy,to:&enterGate" "from:&endCopy,to:&yes" shared "${shared}")
native_tree(shared)
require_text("${v8}.shared.src.nmf" "In_Go_1 -> Check_12.in[0];")
require_text("${v8}.shared.src.nmf" "In_Alt_2 -> Check_12.in[0];")
reject_script("Pick_30.out[1]" "Check_12.out[1]")
reject_script("Add_40.in[0]" "Pick_30.in[1]")
string(REPLACE "source:&minus" "source:&right" repeated "${tree}")
native_tree(repeated)
if(lifted MATCHES "Pick_30 -> [{]")
    message(FATAL_ERROR "Duplicate labels must retain native first-match behavior")
endif()
string(REPLACE "current_delay:0,initial_delay:0,from:&one" "current_delay:0,initial_delay:2,from:&one" delayed "${tree}")
native_tree(delayed)
if(lifted MATCHES "Pick_30 -> [{]" OR NOT lifted MATCHES "delay visits[(]2[)]" OR NOT lifted MATCHES [=["initial_delay": 2]=])
    message(FATAL_ERROR "Delayed case arm must retain its native route")
endif()

# Replacing a bound any action with ordinary source must retire both
# original routes. The lifecycle declaration precedes the target node.
string(REPLACE "inputs: [&go,&alt]" "inputs: [&go,&alt,&start,&stop]" active "${tree}")
string(REPLACE "max_id:54" "max_id:56" active "${active}")
string(APPEND active [=[
object start: BehaviorIO { id:54; name:"Start"; flags:1; }
object stop: BehaviorIO { id:55; name:"Stop"; flags:1; }
]=])
native_tree(active)
string(REPLACE "In_Go_1 -> Copy_6.in[0];"
       "on any(In_Go_1, In_Alt_2) as forward { let n = 4; if n > 1 { emit Copy_6.in[0]; } }"
       ordinary_any "${lifted}")
string(REPLACE "In_Alt_2 -> Copy_6.in[0];" "" ordinary_any "${ordinary_any}")
string(REPLACE "\"routes\":" "replacements:[{group:&BehaviorLink_18,members:[&BehaviorLink_18,&BehaviorLink_49],handler:\"forward\"}], \"routes\":" ordinary_any "${ordinary_any}")
reject("${ordinary_any}" "lifecycle")
string(REPLACE "in In_Stop_4;" "in In_Stop_4; lifecycle(start: In_Start_3, stop: In_Stop_4);" ordinary_any "${ordinary_any}")
native_tree(ordinary_any)
require_text("${v8}.ordinary_any.src.nmf" "node flow_gate_")
require_text("${v8}.ordinary_any.src.nmf" "-> Copy_6.in[0];")

# Native subclasses, inherited fields, shared targets and independent material channels.
file(WRITE "${SCRATCH}/lighting.nmf" [=[
extern class TargetCamera: Camera { target: Entity3D; fov: float; }
extern class TargetLight: Light { kind: LightKind; range: float; }
object focus: Object3D {}
object eye: TargetCamera { target: &focus; fov: 72; }
object sun: TargetLight { target: &focus; kind: spot; range: 200; diffuse: [1, 0.5, 0, 1]; }
object bulb: Light {}
object paint: Material {
    ambient: [0,1,0,1]; specular: [1,1,1,1]; emissive: [1,0,0,1];
    specular_power: 42; two_sided: true; z_write: false; alpha_ref: 33;
    source_blend: 5; destination_blend: 6; min_filter: 3; mag_filter: 2;
    texture_blend: 3; wrap: 2; alpha_func: 5;
}
object room: Scene { members: [{object: &eye}, {object: &sun}]; camera: &eye; }
]=])
roundtrip(lighting)
foreach(token IN ITEMS "target: &item_1" "kind: spot" "range: 200" "ambient: [0, 1, 0, 1]"
        "specular_power: 42" "two_sided: true" "z_write: false" "alpha_ref: 33" "destination_blend: 6")
    require_text("${SCRATCH}/lighting.source.nmf" "${token}")
endforeach()
reject("object a: TargetCamera {target:&a;}" "Invalid fields")
reject("object a: TargetLight {target:&b;} object b: Material {}" "Invalid object field")
reject("object a: TargetCamera {near_plane:2; far_plane:1;}" "Invalid fields")
reject("object a: Light {kind:sun;}" "Invalid object field")
reject("object a: Light {range:0;}" "Invalid fields")
reject("object a: Light {diffuse:[1,1,1,0];}" "Invalid fields")
reject("object a: Material {alpha_ref:256;}" "Invalid object field")
reject("object a: Material {wrap:16;}" "Invalid object field")
reject("object a: Material {specular_power:-1;}" "Invalid fields")

# Every edit is compared to a separate, directly authored document. Bind all
# targets, including names used on right-hand sides, before changing any name.
function(check_batch name patch expected)
    set(p "${SCRATCH}/${name}")
    file(SHA256 "${p}.cmo" sha)
    string(REPLACE "BASE_HASH" "${sha}" patch "${patch}")
    file(WRITE "${p}.patch.nmf" "${patch}")
    file(WRITE "${p}.direct.nmf" "${expected}")
    run(0 "" compile --new "${p}.direct.nmf" -o "${p}.direct.cmo")
    run(0 "" check "${p}.patch.nmf" "${p}.cmo")
    run(0 "" compile "${p}.patch.nmf" "${p}.cmo" -o "${p}.batch.cmo")
    same("${p}.direct.cmo" "${p}.batch.cmo")
    file(SHA256 "${p}.cmo" after)
    if(NOT sha STREQUAL after)
        message(FATAL_ERROR "Object overlay modified its input")
    endif()
endfunction()

file(READ "${SCRATCH}/lighting.nmf" expected)
string(REPLACE "Object3D {}" "Object3D { name:\"NewFocus\"; local_position:vec3(-3,2,4); }" expected "${expected}")
string(REPLACE "fov: 72" "fov: 60; far_plane: 0.08; near_plane: 0.01" expected "${expected}")
string(REPLACE "kind: spot; range: 200" "kind: directional; range: 300" expected "${expected}")
string(REPLACE "alpha_ref: 33" "alpha_ref: 128" expected "${expected}")
check_batch(lighting [=[
overlay Rename for object("focus") { set name = "NewFocus"; set local_position = vec3(-3,2,4); }
overlay View for object("eye") {
    set target = object("focus"); set fov = 60deg; set far_plane = 0.08; set near_plane = 0.01;
}
overlay Lamp for object("sun") { set kind = directional; set range = 300; }
overlay Coating for object("paint") { set alpha_ref = 128; }
]=] "${expected}")

file(READ "${SCRATCH}/assets.nmf" expected)
string(REPLACE "1, 1.5, \"Name\", &platform" "-8, 1.5, \"Name\", &lens" expected "${expected}")
string(REPLACE "[&platform, &lens]" "[&lens, &platform]" expected "${expected}")
string(REPLACE "startup:activate" "startup:leave" expected "${expected}")
string(REPLACE "pattern.png" "shared.png" expected "${expected}")
check_batch(assets [=[
overlay Table for object("tables") { set rows[0][0] = -8; set rows[0][3] = object("lens"); }
@[base_sha256: "BASE_HASH"]
overlay GroupEdit for object("setGroup") { set members = [object(file_id: 7), object("platform")]; }
overlay SceneEdit for object("view") {
    set members = [{object: object("platform"), startup: leave}, {object: object("lens")}];
}
overlay TextureEdit for object("shared") { set file = "shared.png"; }
]=] "${expected}")

# Reprinting a projected document must keep the reserved enum default
# distinct from the string "default" in a neighboring table.
file(READ "${SCRATCH}/assets.nmf" original)
string(REPLACE "startup:activate" "startup:default" expected "${original}")
string(REPLACE "\"Name\", &platform" "\"default\", &platform" expected "${expected}")
check_batch(assets [=[
overlay Table for object("tables") { set rows[0][2] = "default"; }
overlay SceneEdit for object("view") {
    set members = [{object: object("platform"), startup: default}, {object: object("lens")}];
}
]=] "${expected}")
foreach(malformed IN ITEMS
        [=[set parent = object(1);]=]
        [=[set local_position = vec3(0, 1ms, 0);]=]
        [=[set local_position = vec3(0, true, 0);]=]
        [=[set local_position[1 + 1] = 0;]=])
    file(WRITE "${SCRATCH}/malformed.nmf" "overlay Move for object(\"platform\") {\n    ${malformed}\n}")
    run(2 "E_FLOW_SYNTAX" check "${SCRATCH}/malformed.nmf" "${SCRATCH}/assets.cmo")
    run(2 "E_FLOW_SYNTAX" compile "${SCRATCH}/malformed.nmf" "${SCRATCH}/assets.cmo"
        -o "${SCRATCH}/assets.batch.cmo")
    same("${SCRATCH}/assets.batch.cmo" "${SCRATCH}/assets.direct.cmo")
endforeach()

file(READ "${SCRATCH}/scenes.nmf" original)
string(REPLACE "startup: activate, reset: true, initial_position: vec3(2, 0, 0)"
               "startup: leave, reset: false, active: true, initial_position: vec3(1, 2, 3)" expected "${original}")
check_batch(scenes [=[
overlay Init for object("gameplay") {
    set member("Moving Platform").startup = leave;
    set member("Moving Platform").reset = false;
    set member("Moving Platform").active = true;
    set member("Moving Platform").initial_position = vec3(1,2,3);
}
]=] "${expected}")
foreach(change IN ITEMS "startup: leave" "startup: default" "active: true" "reset: false")
    string(REPLACE ": " " = " assignment "${change}")
    if(change MATCHES "startup")
        string(REPLACE "startup: activate" "${change}" expected "${original}")
    elseif(change MATCHES "active")
        string(REPLACE "startup: activate" "startup: activate, active: true" expected "${original}")
    else()
        string(REPLACE "reset: true" "${change}" expected "${original}")
    endif()
    check_batch(scenes "@[base_sha256: \"BASE_HASH\"] overlay S for object(file_id:2) {set member(file_id:1).${assignment};}" "${expected}")
endforeach()

file(READ "${SCRATCH}/metadata.nmf" expected)
string(REPLACE "category:3" "category:4" expected "${expected}")
string(REPLACE "document {" "document { files:[{name:\"note.dat\",data:bytes\"1234\"}];" expected "${expected}")
check_batch(metadata [=[
@[base_sha256: "BASE_HASH"] overlay Meta for document() {
    set files = [{name:"note.dat", data:bytes"1234"}];
    set plugins[0].category = 4;
}
]=] "${expected}")

file(READ "${example}" original)
string(REPLACE "files: []" "files: [{name:\"info.bin\",data:bytes\"112233\"},{name:bytes\"ff\",data:bytes\"\"}]" expected "${original}")
file(WRITE "${SCRATCH}/attachments.nmf" "${expected}")
roundtrip(attachments)
require_text("${SCRATCH}/attachments.source.nmf" "info.bin")
require_text("${SCRATCH}/attachments.source.nmf" "bytes\"ff\"")
string(REPLACE "112233" "feed" expected "${expected}")
string(REPLACE "\"Ready\"" "\"Loaded\"" expected "${expected}")
check_batch(attachments [=[
@[base_sha256: "BASE_HASH"] overlay Data for document() {
    set managers[0].messages[0].name = "Loaded";
    set files[0].data = bytes"feed";
}
]=] "${expected}")

function(reject_batch patch diagnostic)
    set(p "${SCRATCH}/assets")
    file(WRITE "${p}.bad.nmf" "${patch}")
    run(2 "${diagnostic}" check "${p}.bad.nmf" "${p}.cmo")
    run(2 "${diagnostic}" compile "${p}.bad.nmf" "${p}.cmo" -o "${p}.batch.cmo")
    same("${p}.direct.cmo" "${p}.batch.cmo")
endfunction()
reject_batch([=[overlay A for object("tables") {set rows[1][0] = 0;}]=] "array index")
reject_batch([=[overlay A for object("tables") {set rows[0][1] = 2; set rows = [];}]=] "overlapping")
reject_batch([=[overlay A for object("tables") {set rows[0][0] = "bad";}]=] "E_FLOW_OBJECT")
reject_batch([=[overlay A for object("platform") {set name = "Changed"; set mesh = object("shared");}]=] "E_FLOW_OBJECT")
reject_batch([=[overlay A for object("platform") {set mesh = object(file_id: 4);}]=] "E_FLOW_PRECONDITION")
reject_batch([=[overlay A for object("platform") {set parent = object("platform");}]=] "E_FLOW_OBJECT")
reject_batch([=[overlay A for object("platform") {set name = "x";} overlay B for object("platform") {set name = "y";}]=] "overlapping")
reject_batch([=[overlay A for object("Coating") {set name = "x";}]=] "ambiguous")
reject_batch([=[overlay A for object("lens") {set id = 123;}]=] "immutable")
reject_batch([=[overlay A for document() {set files = [];}]=] "E_FLOW_PRECONDITION")

file(READ "${SCRATCH}/scenes.nmf" original)
string(REPLACE "for &platform = Relay" "for &gameplay = Relay" expected "${original}")
check_batch(scenes [=[overlay Host for object("PlatformMotion") { set owner = object("gameplay"); }]=] "${expected}")
run(0 "" decompile --objects --compact --lift "${SCRATCH}/scenes.batch.cmo" -o "${SCRATCH}/rehosted.nmf")
require_text("${SCRATCH}/rehosted.nmf" "script PlatformMotion for &item_2")

# A v8 parameter shared by both rows must remain a single stored object.
file(READ "${example}" original)
string(REPLACE "value: 42" "value: 71" expected "${original}")
string(REPLACE "initial_delay: 7" "initial_delay: 12" expected "${expected}")
file(WRITE "${SCRATCH}/shared8.nmf" "${original}")
run(0 "" compile --new "${SCRATCH}/shared8.nmf" -o "${SCRATCH}/shared8.cmo")
check_batch(shared8 [=[
overlay Param for object("Score") { set parameter.value = 71; }
@[base_sha256: "BASE_HASH"] overlay Delay for object(file_id: 39) { set connection.initial_delay = 12; }
]=] "${expected}")

# Exercise the retained-word writer only, including two fields packed into
# the same flags word, the two implicit blend enable requests and clipping
# planes which are valid only after both assignments have been applied.
file(READ "${SCRATCH}/lighting.nmf" expected)
string(REPLACE "Object3D {}" "Object3D { local_position:vec3(6,-12,0); }" expected "${expected}")
string(REPLACE "fov: 72" "fov: 65; near_plane: 0.01; far_plane: 0.08" expected "${expected}")
string(REPLACE "range: 200" "range: 400" expected "${expected}")
string(REPLACE "ambient: [0,1,0,1]" "ambient: [1,0,0,1]; diffuse:[0.5,0.25,0,1]" expected "${expected}")
string(REPLACE "42; two_sided: true; z_write: false; alpha_ref: 33" "80; two_sided: false; z_write: true; alpha_ref: 242" expected "${expected}")
string(REPLACE "source_blend: 5; destination_blend: 6" "source_blend: 4; destination_blend: 2" expected "${expected}")
string(REPLACE "wrap: 2" "wrap: 3" expected "${expected}")
check_batch(lighting [=[
overlay Lens for object("eye") { set fov=65deg; set far_plane = 0.08; }
overlay Shift for object("focus") { set world_matrix[12] = 6; set world_matrix[13] = -12; }
overlay Range for object("sun") { set range = 400; }
overlay Render for object("paint") {
    set two_sided = false; set z_write = true; set alpha_ref = 242; set wrap = 3;
    set ambient = [1,0,0,1]; set diffuse = [0.5,0.25,0,1];
    set source_blend = 4; set destination_blend = 2; set specular_power = 80;
}
@[base_sha256: "BASE_HASH"] overlay Near for object(file_id: 2) { set near_plane = 0.01; }
]=] "${expected}")
set(light "${SCRATCH}/lighting")
execute_process(COMMAND "${CLI}" --data-dir "${DATA_DIR}" check "${light}.patch.nmf" "${light}.cmo"
                RESULT_VARIABLE status OUTPUT_VARIABLE summary ERROR_VARIABLE diagnostics)
if(NOT status EQUAL 0 OR NOT "${summary}${diagnostics}" MATCHES "Delta: 4 changed")
    message(FATAL_ERROR "Incorrect number of changed objects: ${summary}${diagnostics}")
endif()
file(SHA256 "${light}.cmo" light_sha)
file(SHA256 "${light}.batch.cmo" result_sha)
file(READ "${light}.patch.nmf" batch)
string(REPLACE "${light_sha}" "${result_sha}" again "${batch}")
file(WRITE "${light}.again.nmf" "${again}")
run(0 "" compile "${light}.again.nmf" "${light}.batch.cmo" -o "${light}.again.cmo" --require-schedule-preserved)
same("${light}.again.cmo" "${light}.direct.cmo")
foreach(bad IN ITEMS
        [=[overlay Conflicting for object("eye") { set near_plane = 1; }]=]
        [=[overlay Duplicate for object("paint") { set two_sided = true; }]=]
        [=[overlay Matrix for object("focus") { set world_matrix[15] = 0; }]=]
        [=[overlay BadColor for object("paint") { set specular = [0,0,0,2]; }]=])
    file(WRITE "${light}.bad.nmf" "${batch}\n${bad}")
    run(2 "E_FLOW_OBJECT" compile "${light}.bad.nmf" "${light}.cmo" -o "${light}.batch.cmo")
    same("${light}.batch.cmo" "${light}.direct.cmo")
endforeach()
file(WRITE "${light}.bad.nmf" [=[overlay Planes for object("eye") {set far_plane=1; set near_plane=2;}]=])
run(2 "clipping planes" check "${light}.bad.nmf" "${light}.cmo")

# Empty children and an intervening reserved block shift the decoded cache.
# Equal coordinates in two siblings must not make the write ambiguous.
set(positions [=[
object actorA: Entity3D {}
object actorB: Entity3D {}
object actorC: Entity3D {}
object levelScene: Scene {
    members: [{object:&actorA},
              {object:&actorB,initial_position:vec3(2,0,0),reserved:bytes"0a21070803000000080000000000000003000000"},
              {object:&actorC,initial_position:vec3(2,0,0)}];
}
]=])
file(WRITE "${SCRATCH}/siblings.nmf" "${positions}")
run(0 "" compile --new "${SCRATCH}/siblings.nmf" -o "${SCRATCH}/siblings.cmo")
string(REPLACE "&actorC,initial_position:vec3(2,0,0)" "&actorC,initial_position:vec3(7,8,9)" expected "${positions}")
check_batch(siblings [=[
overlay Init for object("levelScene") {set member("actorC").initial_position = vec3(7,8,9);}
]=] "${expected}")
run(0 "" compile "${SCRATCH}/siblings.patch.nmf" "${SCRATCH}/siblings.batch.cmo"
    -o "${SCRATCH}/siblings.noop.cmo" --require-schedule-preserved)
same("${SCRATCH}/siblings.noop.cmo" "${SCRATCH}/siblings.direct.cmo")

# A flat plugin chunk has derived section links. Keep the raw input path
# available, and compare an edit against a separately authored object.
require_text("${SCRATCH}/plugin.source.nmf" "sections: [{tag: 8, words: [1]}]")
set(widget [=[@[class: 145] extern class Widget: Object { sections: Sections; }]=])
file(WRITE "${SCRATCH}/word.nmf" [=[overlay Change for object("nodeA") {set sections[0].words[0]=117;}]=])
file(WRITE "${SCRATCH}/raw.nmf" [=[overlay Change for object("nodeA") {set chunk=bytes"0a91070803000000080000000000000075000000";}]=])
file(WRITE "${SCRATCH}/structured.nmf" "${widget} object nodeA: Widget {sections:[{tag:8,words:[117]}];}")
run(0 "" compile --new "${SCRATCH}/structured.nmf" -o "${SCRATCH}/structured.cmo")
foreach(kind IN ITEMS word raw)
    run(0 "" compile "${SCRATCH}/${kind}.nmf" "${SCRATCH}/plugin.cmo" -o "${SCRATCH}/${kind}.cmo")
    same("${SCRATCH}/structured.cmo" "${SCRATCH}/${kind}.cmo")
endforeach()
reject("${widget} object x: Widget {sections:[{tag:1,words:[4294967296]}];}" "Integer does not fit")
foreach(bad IN ITEMS "tag:-1,words:[]" "tag:1,words:[],index:2" "tag:1")
    reject("${widget} object x: Widget {sections:[{${bad}}];}" "Invalid object field")
endforeach()
reject("${widget} object x: Widget {sections:[];chunk:bytes\"0a91070800000000\";}" "Invalid object field")
reject("@[class: 256] extern class Bad: Object { sections: Sections; } object x: Bad {}" "Invalid object field")
reject("object x: Entity3D {sections:[];}" "Invalid object field")

# Class declarations must not occupy object ordinals in the lifted graph.
file(READ "${example}" original)
set(extra [=[object widgetA: Widget {id:64;name:"Node";sections:[{tag:8,words:[1]},{tag:12,words:[4294967295,3]}];}]=])
foreach(version IN ITEMS 8 9)
    set(prefix "${SCRATCH}/indexed-${version}")
    string(REPLACE "format: 8" "format: ${version}" src "${original}")
    set(src "${widget}\n${src}\n${extra}\n")
    file(WRITE "${prefix}.nmf" "${src}")
    run(0 "" compile --new "${prefix}.nmf" -o "${prefix}.nmo")
    foreach(view IN ITEMS plain lifted)
        set(option "")
        if(view STREQUAL "lifted")
            set(option --lift)
        endif()
        run(0 "" decompile --objects --compact ${option} "${prefix}.nmo" -o "${prefix}-${view}.nmf")
        require_text("${prefix}-${view}.nmf" "format: ${version}")
        require_text("${prefix}-${view}.nmf" "tag: 12, words: [4294967295, 3]")
        require_text("${prefix}-${view}.nmf" "rows: [[&ParameterOut_5], [&ParameterOut_5]]")
        if(view STREQUAL "lifted")
            require_text("${prefix}-${view}.nmf" "script Pass_1 for &Group_8")
        endif()
        run(0 "" compile --new "${prefix}-${view}.nmf" -o "${prefix}-${view}.nmo")
        same("${prefix}.nmo" "${prefix}-${view}.nmo")
    endforeach()
    file(WRITE "${prefix}-patch.nmf" [=[
overlay ScoreEdit for object("Score") {set parameter.value = 777;}
overlay WordEdit for object("Node") {set sections[1].words[1]=117;}
]=])
    string(REPLACE "value: 42" "value: 777" expected "${src}")
    string(REPLACE "4294967295,3" "4294967295,117" expected "${expected}")
    file(WRITE "${prefix}-expected.nmf" "${expected}")
    run(0 "" compile --new "${prefix}-expected.nmf" -o "${prefix}-expected.nmo")
    run(0 "" compile "${prefix}-patch.nmf" "${prefix}.nmo" -o "${prefix}-changed.nmo")
    same("${prefix}-expected.nmo" "${prefix}-changed.nmo")
    string(REPLACE "words:[1]" "words:[-1]" bad "${src}")
    reject("${bad}" "Invalid v${version} object")
endforeach()
string(REPLACE "format: 8" "format: 10" bad "${original}")
reject("${bad}" "Expected indexed document format 8 or 9")

# Resolve references against the original table, then validate the entire
# deletion set against the updated graph. Preserve surviving file IDs.
file(SHA256 "${SCRATCH}/remove.cmo" digest)
set(drop "@[base_sha256: \"${digest}\"] overlay Drop for object(file_id: 1) {delete;}")
set(second "@[base_sha256: \"${digest}\"] overlay Second for object(file_id: 3) {delete;}")
set(redirect [=[overlay Redirect for object("child") {set parent=object("unused");}]=])
foreach(mode IN ITEMS forward reverse both)
    set(patch "${drop}\n${redirect}")
    if(mode STREQUAL "reverse")
        set(patch "${redirect}\n${drop}")
    elseif(mode STREQUAL "both")
        set(patch "${drop}\n${second}")
    endif()
    set(prefix "${SCRATCH}/delete-${mode}")
    file(WRITE "${prefix}.nmf" "${patch}")
    run(0 "" check "${prefix}.nmf" "${SCRATCH}/remove.cmo")
    run(0 "" compile "${prefix}.nmf" "${SCRATCH}/remove.cmo" -o "${prefix}.cmo")
    run(0 "" decompile --records "${prefix}.cmo" -o "${prefix}-records.nmf")
    require_text("${prefix}-records.nmf" "index: 0, id: 2")
    if(mode STREQUAL "both")
        file(READ "${prefix}-records.nmf" records)
        if(records MATCHES "index: 1,")
            message(FATAL_ERROR "Deletion set left a child behind")
        endif()
    else()
        require_text("${prefix}-records.nmf" "index: 1, id: 3")
        run(0 "" decompile "${prefix}.cmo" -o "${prefix}-tree.nmf")
        require_text("${prefix}-tree.nmf" "\"parent\": 2")
    endif()
endforeach()
same("${SCRATCH}/delete-forward.cmo" "${SCRATCH}/delete-reverse.cmo")

function(reject_transaction base patch diagnostic)
    file(WRITE "${SCRATCH}/rejected.nmf" "${patch}")
    file(WRITE "${SCRATCH}/preserved.cmo" "keep")
    run(2 "${diagnostic}" compile "${SCRATCH}/rejected.nmf" "${SCRATCH}/${base}.cmo" -o "${SCRATCH}/preserved.cmo")
    file(READ "${SCRATCH}/preserved.cmo" kept)
    if(NOT kept STREQUAL "keep")
        message(FATAL_ERROR "Rejected transaction changed the destination")
    endif()
endfunction()
string(REPLACE "Drop" "Same" same_drop "${drop}")
reject_transaction(remove "${drop}\n${same_drop}" "duplicate deletion")
reject_transaction(remove "${drop}\noverlay Rename for object(\"a\") {set name=\"different\";}" "cannot edit and delete")
reject_transaction(remove "${drop}\noverlay Rename for object(\"unused\") {set name=\"different\";}" "E_FLOW_DELETE")
file(SHA256 "${SCRATCH}/remove.cmo" after)
if(NOT after STREQUAL digest)
    message(FATAL_ERROR "Input was modified")
endif()

file(READ "${SCRATCH}/manager.nmf" replacement)
file(READ "${SCRATCH}/metadata.nmf" metadata)
string(REPLACE "0000000001000000" "0000000002000000" expected "${metadata}")
string(REPLACE "Entity3D {}" "Entity3D {name:\"newName\";}" expected "${expected}")
file(WRITE "${SCRATCH}/combined-expected.nmf" "${expected}")
file(WRITE "${SCRATCH}/combined.nmf" "overlay Rename for object(\"a\") {set name=\"newName\";}\n${replacement}")
run(0 "" compile --new "${SCRATCH}/combined-expected.nmf" -o "${SCRATCH}/combined-expected.cmo")
run(0 "" compile "${SCRATCH}/combined.nmf" "${SCRATCH}/metadata.cmo" -o "${SCRATCH}/combined.cmo")
same("${SCRATCH}/combined-expected.cmo" "${SCRATCH}/combined.cmo")
string(REPLACE "Config" "Other" another "${replacement}")
reject_transaction(metadata "${replacement}\n${another}" "duplicate manager")
file(SHA256 "${SCRATCH}/metadata.cmo" digest)
reject_transaction(metadata "${replacement}\n@[base_sha256: \"${digest}\"] overlay Other for document() {set managers=[];}" "overlapping manager")

# A next offset at the end of the data does not identify a section.
# Never reinterpret the payload or silently drop its final word.
file(WRITE "${SCRATCH}/opaque-widget.nmf" [=[
@[class: 145] extern class Widget: Object {chunk: bytes;}
object nodeA: Widget {chunk: bytes"0a91070803000000080000000300000001000000";}
]=])
run(0 "" compile --new "${SCRATCH}/opaque-widget.nmf" -o "${SCRATCH}/opaque-widget.cmo")
run(0 "" decompile --objects "${SCRATCH}/opaque-widget.cmo" -o "${SCRATCH}/opaque-widget-out.nmf")
require_text("${SCRATCH}/opaque-widget-out.nmf" [=[chunk: bytes"0a91070803000000080000000300000001000000"]=])
run(0 "" compile --new "${SCRATCH}/opaque-widget-out.nmf" -o "${SCRATCH}/opaque-widget-out.cmo")
same("${SCRATCH}/opaque-widget.cmo" "${SCRATCH}/opaque-widget-out.cmo")
reject_transaction(plugin [=[
overlay Outer for object("nodeA") {set chunk=bytes"0a91070803000000080000000000000001000000";}
overlay Inner for object("nodeA") {set sections=[{tag:8,words:[2]}];}
]=] "overlapping field assignments")

# Replacing two managers must preserve their order and all untouched fields.
string(REPLACE "managers:[" [=[managers:[{guid:guid"99999999-12345678",chunk:bytes"0a00070803000000080000000000000001000000"},]=] pair "${metadata}")
file(WRITE "${SCRATCH}/pair.nmf" "${pair}")
run(0 "" compile --new "${SCRATCH}/pair.nmf" -o "${SCRATCH}/pair.cmo")
file(SHA256 "${SCRATCH}/pair.cmo" pair_digest)
string(REPLACE "${digest}" "${pair_digest}" first_edit "${replacement}")
string(REPLACE "${digest}" "${pair_digest}" second_edit "${another}")
string(REPLACE "12345678-12345678" "99999999-12345678" second_edit "${second_edit}")
file(WRITE "${SCRATCH}/two-managers.nmf" "${first_edit}\n${second_edit}")
run(0 "" compile "${SCRATCH}/two-managers.nmf" "${SCRATCH}/pair.cmo" -o "${SCRATCH}/two-managers.cmo")
string(REPLACE "0000000001000000" "0000000002000000" expected "${pair}")
file(WRITE "${SCRATCH}/pair-expected.nmf" "${expected}")
run(0 "" compile --new "${SCRATCH}/pair-expected.nmf" -o "${SCRATCH}/pair-expected.cmo")
same("${SCRATCH}/pair-expected.cmo" "${SCRATCH}/two-managers.cmo")
string(REPLACE "99999999-12345678" "88888888-12345678" absent "${second_edit}")
reject_transaction(pair "${first_edit}\n${absent}" "E_FLOW_RECORDS")

# Saved-ID plugin references. The authored order differs from the save
# order. Scalar 3 is deliberately identical to the saved ID of "other".
set(references [=[
@[class: 145] extern class Widget: Object {sections:Sections;}
object widget: Widget {sections:[
    {tag:8, words:[3,&other,[&other,none,&third],none]},
    {tag:12, words:[[], &other, &widget]}
];}
object other: Entity3D {}
object third: Entity3D {}
document {objects:[&third,&widget,&other];}
]=])
file(WRITE "${SCRATCH}/refs.nmf" "${references}")
run(0 "" compile --new "${SCRATCH}/refs.nmf" -o "${SCRATCH}/refs.cmo")
run(0 "" decompile --records "${SCRATCH}/refs.cmo" -o "${SCRATCH}/refs.records.nmf")
# Verify header, section boundaries, saved IDs and scalar/list relocations
# independently of the reverse codec.
require_text("${SCRATCH}/refs.records.nmf" "0a9107010e0000000800000009000000030000000300000003000000030000000000000001000000000000000c000000000000000000000003000000020000000800000003000000ffffffff0400000008000000ffffffff0b0000000c0000000d000000")
run(0 "" decompile --objects --compact "${SCRATCH}/refs.cmo" -o "${SCRATCH}/refs.out.nmf")
require_text("${SCRATCH}/refs.out.nmf" "words: [3, &item_3, [&item_3, none, &item_1], none]")
require_text("${SCRATCH}/refs.out.nmf" "words: [[], &item_3, &item_2]")
file(READ "${SCRATCH}/refs.out.nmf" projected)
string(REPLACE "item_3" "sharedValue" projected "${projected}")
string(REPLACE "item_2" "customInstance" projected "${projected}")
file(WRITE "${SCRATCH}/refs.renamed.nmf" "${projected}")
run(0 "" compile --new "${SCRATCH}/refs.renamed.nmf" -o "${SCRATCH}/refs.renamed.cmo")
same("${SCRATCH}/refs.cmo" "${SCRATCH}/refs.renamed.cmo")
foreach(bad IN ITEMS "&missing" "[3]" "[[&other]]" "false")
    string(REPLACE "[&other,none,&third]" "${bad}" invalid "${references}")
    if(bad STREQUAL "&missing")
        reject("${invalid}" "no declaration")
    else()
        reject("${invalid}" "Invalid object field")
    endif()
endforeach()
set(redirect [=[overlay Patch for object("widget") {set sections[0].words[2][2]=object("other");}]=])
file(WRITE "${SCRATCH}/refs.redirect.nmf" "${redirect}")
function(check_delta expected)
    execute_process(COMMAND "${CLI}" --data-dir "${DATA_DIR}" --library "${CMAKE_CURRENT_LIST_DIR}/../library"
                            compile ${ARGN} RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT status EQUAL 0 OR NOT output MATCHES "${expected}")
        message(FATAL_ERROR "Unexpected delta for ${ARGN}\n${output}${error}")
    endif()
endfunction()
check_delta("1 changed" "${SCRATCH}/refs.redirect.nmf" "${SCRATCH}/refs.cmo" -o "${SCRATCH}/refs.redirect.cmo")
string(REPLACE "[&other,none,&third]" "[&other,none,&other]" expected "${references}")
file(WRITE "${SCRATCH}/refs.expected.nmf" "${expected}")
run(0 "" compile --new "${SCRATCH}/refs.expected.nmf" -o "${SCRATCH}/refs.expected.cmo")
same("${SCRATCH}/refs.redirect.cmo" "${SCRATCH}/refs.expected.cmo")
file(SHA256 "${SCRATCH}/refs.cmo" digest)
set(drop "@[base_sha256: \"${digest}\"] overlay Drop for object(file_id: 1) {delete;}")
reject_transaction(refs "${drop}" "E_FLOW_DELETE")
file(WRITE "${SCRATCH}/refs.drop.nmf" "${drop}\n${redirect}")
check_delta("1 changed, 0 created, 1 deleted" "${SCRATCH}/refs.drop.nmf" "${SCRATCH}/refs.cmo" -o "${SCRATCH}/refs.drop.cmo")
run(0 "" decompile --objects --compact "${SCRATCH}/refs.drop.cmo" -o "${SCRATCH}/refs.drop.out.nmf")
require_text("${SCRATCH}/refs.drop.out.nmf" "words: [3, &Entity3D_2, [&Entity3D_2, none, &Entity3D_2], none]")
require_text("${SCRATCH}/refs.drop.out.nmf" "id: 3;")
run(0 "" compile --new "${SCRATCH}/refs.drop.out.nmf" -o "${SCRATCH}/refs.drop.roundtrip.cmo")
same("${SCRATCH}/refs.drop.cmo" "${SCRATCH}/refs.drop.roundtrip.cmo")

# With an indexed manager, remove a mesh before the script host. File
# indices move, saved plugin IDs stay stable. Compare to direct authoring.
file(READ "${example}" original)
string(REPLACE "words:[1]" "words:[3,&score,[&score,none,&world],&relay]" with_refs "${extra}")
foreach(version IN ITEMS 8 9)
    set(prefix "${SCRATCH}/refs-indexed-${version}")
    string(REPLACE "format: 8" "format: ${version}" src "${original}")
    set(src "${widget}\n${src}\n${with_refs}")
    file(WRITE "${prefix}.nmf" "${src}")
    run(0 "" compile --new "${prefix}.nmf" -o "${prefix}.cmo")
    file(SHA256 "${prefix}.cmo" digest)
    set(drop "@[base_sha256: \"${digest}\"] overlay Drop for object(file_id: 58) {delete;}")
    reject_transaction("refs-indexed-${version}" "${drop}" "E_FLOW_DELETE")
    set(change [=[overlay Change for object("World") {set members=[object("Scores")];}]=])
    file(WRITE "${prefix}-remove.nmf" "${drop}\n${change}")
    run(0 "" compile "${prefix}-remove.nmf" "${prefix}.cmo" -o "${prefix}-removed.cmo")
    string(FIND "${src}" "object triangle:" begin)
    string(FIND "${src}" "object world:" end)
    string(SUBSTRING "${src}" 0 ${begin} before)
    string(SUBSTRING "${src}" ${end} -1 after)
    string(REPLACE "&triangle, &scores" "&scores" expected "${before}${after}")
    file(WRITE "${prefix}-expected.nmf" "${expected}")
    run(0 "" compile --new "${prefix}-expected.nmf" -o "${prefix}-expected.cmo")
    same("${prefix}-removed.cmo" "${prefix}-expected.cmo")
    run(0 "" decompile --objects --compact --lift "${prefix}-removed.cmo" -o "${prefix}-lift.nmf")
    require_text("${prefix}-lift.nmf" "script Pass_1 for &Group_7")
    require_text("${prefix}-lift.nmf" "\"words\": [3, &ParameterOut_5, [&ParameterOut_5, none, &Group_7], &Pass_1]")
    require_text("${prefix}-lift.nmf" "\"name\": \"Ready\"")
    run(0 "" compile --new "${prefix}-lift.nmf" -o "${prefix}-lift.cmo")
    same("${prefix}-removed.cmo" "${prefix}-lift.cmo")
endforeach()

# Both of these tables are readable as records. Neither is a legal sequence
# of fields. A relocation cannot overlap a list or point into the section link.
run(0 "" decompile --records "${SCRATCH}/refs-indexed-8.cmo" -o "${SCRATCH}/relocations.nmf")
file(READ "${SCRATCH}/relocations.nmf" raw_refs)
foreach(offsets IN ITEMS "03000000ffffffff0400000005000000" "01000000ffffffff0400000008000000")
    string(REPLACE "03000000ffffffff0400000008000000" "${offsets}" malformed "${raw_refs}")
    file(WRITE "${SCRATCH}/invalid-offsets.nmf" "${malformed}")
    run(0 "" compile --new "${SCRATCH}/invalid-offsets.nmf" -o "${SCRATCH}/invalid-offsets.cmo")
    run(2 "unsupported plugin layout" decompile --objects "${SCRATCH}/invalid-offsets.cmo"
        -o "${SCRATCH}/invalid-offsets.out.nmf")
    if(EXISTS "${SCRATCH}/invalid-offsets.out.nmf")
        message(FATAL_ERROR "Invalid relocation table published a partial projection")
    endif()
endforeach()
file(SHA256 "${SCRATCH}/indexed-9.nmo" digest)
set(no_table "@[base_sha256: \"${digest}\"] overlay Drop for object(file_id: 58) {delete;}\n${change}")
configure_file("${SCRATCH}/indexed-9.nmo" "${SCRATCH}/untracked.cmo" COPYONLY)
reject_transaction(untracked "${no_table}" "no saved-ID relocation table")

# A section contract expresses named fields in native order. The standalone
# export must include the declaration and survive removal of the library.
set(contract [=[
@[class: 145, section: 8, format: 9] extern class Widget: Object {
    active: bool; delta: int; flags: uint; gain: float; pos: vec3; target: Entity3D; peers: Objects;
}
]=])
set(instance [=[
object w: Widget {
   active: true; delta: -7; flags: 4294967295; gain: 1.25; pos: vec3(1, -2.5, 3);
   target: &a; peers: [&a,none,&b];
}
object a: Entity3D {}
object b: Entity3D {}
]=])
file(WRITE "${SCRATCH}/plugin-lib/widgets.nmf" "${contract}")
file(WRITE "${SCRATCH}/widget.nmf" "${contract}${instance}")
run(0 "" compile --new "${SCRATCH}/widget.nmf" -o "${SCRATCH}/widget.cmo")
run(0 "" --library "${SCRATCH}/plugin-lib" decompile --objects --compact --import widgets "${SCRATCH}/widget.cmo" -o "${SCRATCH}/named.nmf")
foreach(part IN ITEMS "extern class Widget" "delta: -7" "flags: 4294967295" "gain: 1.25" "pos: vec3(" "target: &item_2" "peers: [&item_2, none, &item_3]")
    require_text("${SCRATCH}/named.nmf" "${part}")
endforeach()
run(0 "" compile --new "${SCRATCH}/named.nmf" -o "${SCRATCH}/named.cmo")
same("${SCRATCH}/widget.cmo" "${SCRATCH}/named.cmo")
file(WRITE "${SCRATCH}/named-edit.nmf" "${contract}\noverlay Change for object(\"w\") {set gain=2.5; set target=object(\"b\");}")
run(0 "" compile "${SCRATCH}/named-edit.nmf" "${SCRATCH}/widget.cmo" -o "${SCRATCH}/named-edit.cmo")
string(REPLACE "gain: 1.25" "gain: 2.5" expected "${instance}")
string(REPLACE "target: &a" "target: &b" expected "${expected}")
file(WRITE "${SCRATCH}/named-expected.nmf" "${contract}${expected}")
run(0 "" compile --new "${SCRATCH}/named-expected.nmf" -o "${SCRATCH}/named-expected.cmo")
same("${SCRATCH}/named-expected.cmo" "${SCRATCH}/named-edit.cmo")
foreach(replacement IN ITEMS "active: 1" "active: none" "bogus: true")
    string(REPLACE "active: true" "${replacement}" bad "${instance}")
    reject("${contract}${bad}" "Invalid or missing plugin field")
endforeach()
string(REPLACE "target: &a" "target: &w" bad "${instance}")
reject("${contract}${bad}" "Invalid or missing plugin field")
string(REPLACE "format: 9" "format: 8" old "${contract}")
reject("${old}${instance}" "does not support format 9")
string(REPLACE "gain: float" "gain: Unregistered" bad "${contract}")
reject("${bad}${instance}" "Invalid plugin field contract")
string(REPLACE "section: 8" "section: 14" bad "${contract}")
file(WRITE "${SCRATCH}/plugin-lib/wrong.nmf" "${bad}")
run(2 "incompatible plugin contract" --library "${SCRATCH}/plugin-lib" decompile --objects --import wrong "${SCRATCH}/widget.cmo" -o "${SCRATCH}/wrong.nmf")
reject_transaction(widget "${bad}\noverlay Change for object(\"w\") {set gain=2.5;}" "incompatible plugin contract")
set(special [=[
@[class: 145] extern class Nested: Object {sections:Sections;}
object parentA: Nested {
    sections: [
        {tag: 8, words: [42, &targetA, {manager: guid"12345678-12345678", value: 17},
             {class: 146, sections: [{tag: 31, words: [[&targetA, none, &targetB], {manager: guid"1aaabbbb-11223344", value: 6}]}]}]},
        {tag: 17, words: [&targetB]}
    ];
}
object targetB: Entity3D {}
object targetA: Entity3D {}
]=])
file(WRITE "${SCRATCH}/special.nmf" "${special}")
run(0 "" compile --new "${SCRATCH}/special.nmf" -o "${SCRATCH}/special.cmo")
run(0 "" decompile --objects --compact "${SCRATCH}/special.cmo" -o "${SCRATCH}/special-out.nmf")
require_text("${SCRATCH}/special-out.nmf" "class: 146, sections:")
require_text("${SCRATCH}/special-out.nmf" "[&item_3, none, &item_2]")
require_text("${SCRATCH}/special-out.nmf" [=[manager: guid"1aaabbbb-11223344", value: 6]=])
run(0 "" compile --new "${SCRATCH}/special-out.nmf" -o "${SCRATCH}/special-out.cmo")
same("${SCRATCH}/special.cmo" "${SCRATCH}/special-out.cmo")
file(WRITE "${SCRATCH}/special-edit.nmf" [=[
overlay NestedChanges for object("parentA") {
    set sections[0].words[3].sections[0].words[0][0] = object("targetB");
    set sections[0].words[3].sections[0].words[1].value = 100;
}
]=])
run(0 "" compile "${SCRATCH}/special-edit.nmf" "${SCRATCH}/special.cmo" -o "${SCRATCH}/special-edit.cmo")
string(REPLACE "[&targetA, none" "[&targetB, none" expected "${special}")
string(REPLACE "value: 6" "value: 100" expected "${expected}")
file(WRITE "${SCRATCH}/special-expected.nmf" "${expected}")
run(0 "" compile --new "${SCRATCH}/special-expected.nmf" -o "${SCRATCH}/special-expected.cmo")
same("${SCRATCH}/special-expected.cmo" "${SCRATCH}/special-edit.cmo")
string(REPLACE "value: 6" "value: -1" bad "${special}")
reject("${bad}" "Invalid object field")
string(REPLACE "class: 146" "class: 10" bad "${special}")
reject("${bad}" "Invalid object field")

# Embedded scenes store member indices. A zero index is a real object.
# Move both the level and its first member, without changing any saved ID.
set(index_scene [=[
object groupA: Group { id: 17; name: "Alpha"; scripts: []; members: []; }
object world: Level {
    id: 77; name: "World";
    scripts: [];
    activation: [268435456, 32000];
    settings: {places: [], scenes: [], objects: []};
    scenes: {current: none, level_scene: none, initial: {
        level: &world, members: [&groupA, &groupB], conditions: [[none, none], [none, none]],
        member_flags: [80, 80], flags: 3, background: 0, ambient: 0, fog_mode: 0, fog_color: 0,
        fog_start: 1, fog_end: 100, fog_density: 1, texture: none, camera: none
    }};
}
object groupB: Group { id: 95; name: "Beta"; scripts: []; members: []; }
document { format: 8; engine: 318906370; mode: 0; max_id: 99; product: 0; build: 0;
           compression: [0,0,0,0]; managers: []; plugins: []; files: []; }
]=])
string(FIND "${index_scene}" "object world:" world_start)
string(SUBSTRING "${index_scene}" 0 ${world_start} alpha)
string(SUBSTRING "${index_scene}" ${world_start} -1 reordered_scene)
string(REPLACE "object groupB:" "${alpha}object groupB:" reordered_scene "${reordered_scene}")
foreach(version IN ITEMS 8 9)
    foreach(form IN ITEMS index_scene reordered_scene)
        set(file "${v8}.${form}-${version}")
        string(REPLACE "format: 8" "format: ${version}" body "${${form}}")
        file(WRITE "${file}.nmf" "${body}")
        run(0 "" compile --new "${file}.nmf" -o "${file}.nmo")
        readable("${file}.nmo" "${file}.detached" --lift)
        require_text("${file}.detached.nmf" "level: &world,")
        require_text("${file}.detached.nmf" "members: [&alpha, &beta]")
        # Alpha is referenced only from the embedded scene, even at index 0.
        file(SHA256 "${file}.nmo" scene_sha)
        file(WRITE "${file}.drop.nmf" "@[base_sha256: \"${scene_sha}\"] overlay Drop for object(file_id: 17) {delete;}")
        run(2 "E_FLOW_DELETE" compile "${file}.drop.nmf" "${file}.nmo" -o "${file}.invalid.nmo")
        # Removing an unrelated leading entry shifts every live index.
        file(WRITE "${file}.extra.nmf" "object unusedGroup: Group { id: 45; name: \"Spare\"; scripts: []; members: []; }\n${body}")
        run(0 "" compile --new "${file}.extra.nmf" -o "${file}.extra.nmo")
        file(SHA256 "${file}.extra.nmo" extra_sha)
        file(WRITE "${file}.remove.nmf" "@[base_sha256: \"${extra_sha}\"] overlay Drop for object(file_id: 45) {delete;}")
        run(0 "" compile "${file}.remove.nmf" "${file}.extra.nmo" -o "${file}.removed.nmo")
        same("${file}.nmo" "${file}.removed.nmo")
        if(form STREQUAL "index_scene")
            string(REPLACE "level: &world" "level: 1" wrong "${body}")
            file(WRITE "${file}.bad-level.nmf" "${wrong}")
            run(2 "expected object reference" compile --new "${file}.bad-level.nmf" -o "${file}.bad-level.nmo")
        endif()
    endforeach()
endforeach()

set(scene_template [=[
object baseItem: Object { id: 5; name: "Sample"; }
object stageA: Scene {
    id: 12; name: "Stage";
    membership: {level: none, members: [&camA], conditions: [[{class: 146, sections: [
        {tag: 31, words: [&camA, {manager: guid"12345678-12345678", value: 17}]}
    ]}, none]], member_flags: [9]};
    flags: 0;
    environment: {background: 0, ambient: 0, fog_mode: 0, fog_color: 0, fog_start: 0, fog_end: 0,
                  fog_density: 0, texture: none, camera: &camA};
}
object camA: Camera { id: 27; name: "Gate";
    camera: {projection: 1, fov: 0.5, zoom: 1, aspect_height: 4, aspect_width: 3, near_plane: 1, far_plane: 4000};
}
document { format: 9; engine: 318906370; mode: 0; max_id: 32; product: 0; build: 0;
           compression:[0,0,0,0]; managers:[]; plugins:[]; files:[]; }
]=])
foreach(version IN ITEMS 8 9)
    set(prefix "${SCRATCH}/project-${version}")
    string(REPLACE "format: 9" "format: ${version}" scene "${scene_template}")
    string(REPLACE "format: 9" "format: ${version}" spec "${contract}")
    string(REPLACE "object w: Widget {" "object w: Widget { id: 29; name: \"Widget\";" object "${instance}")
    string(FIND "${object}" "object a:" stop)
    string(SUBSTRING "${object}" 0 ${stop} object)
    string(REPLACE "&a" "&camA" object "${object}")
    string(REPLACE "&b" "&camA" object "${object}")
    file(WRITE "${SCRATCH}/plugin-lib/typed.nmf" "${spec}")
    file(WRITE "${prefix}.nmf" "${spec}${scene}${object}")
    run(0 "" compile --new "${prefix}.nmf" -o "${prefix}.cmo")
    run(0 "" --library "${SCRATCH}/plugin-lib" decompile --objects --compact --lift --import typed "${prefix}.cmo" -o "${prefix}-out.nmf")
    require_text("${prefix}-out.nmf" "extern class Widget")
    require_text("${prefix}-out.nmf" "target: &Camera_3")
    require_text("${prefix}-out.nmf" "membership:")
    require_text("${prefix}-out.nmf" "class")
    run(0 "" compile --new "${prefix}-out.nmf" -o "${prefix}-out.cmo")
    same("${prefix}.cmo" "${prefix}-out.cmo")
    string(REPLACE "camera: &camA" "camera: &baseItem" bad "${scene}")
    reject("${bad}" "invalid scene camera")
    string(REPLACE "member_flags: [9]" "member_flags: []" bad "${scene}")
    reject("${bad}" "Invalid v${version} object")
    string(REPLACE "class: 146" "class: 256" bad "${scene}")
    reject("${bad}" "invalid plugin initial state")
endforeach()

# A named plugin contract and an indexed native script must project together.
# Follow the fixed-width fields by a reference to catch shifted offsets.
foreach(version IN ITEMS 8 9)
    set(file "${v8}.panel-${version}")
    set(panel_schema "@[class: 147, section: 12, format: ${version}] extern class Panel: Object {
        tint: color; transform: matrix; rootGroup: Group; opacity: float;
    }")
    set(panel_data [=[
object hud: Panel {
    id: 55; name: "HUD";
    tint: [0.125, 0.25, 0.75, 1];
    transform: [1,0,0,0, 0,1,0,0, 0,0,1,0, 2,3,4,1];
    rootGroup: &host;
    opacity: 0.5;
}
]=])
    string(REPLACE "max_id:54" "max_id:60" panel_graph "${tree}")
    string(REPLACE "format:8" "format:${version}" panel_graph "${panel_graph}")
    set(source "${panel_schema}\n${panel_graph}\n${panel_data}")
    file(WRITE "${SCRATCH}/plugin-lib/panel.nmf" "${panel_schema}")
    file(WRITE "${file}.nmf" "${source}")
    run(0 "" compile --new "${file}.nmf" -o "${file}.nmo")
    readable("${file}.nmo" "${file}.detached" --lift --import panel)
    require_text("${file}.detached.nmf" "object hud: Panel")
    require_text("${file}.detached.nmf" "rootGroup: &host;")
    require_text("${file}.detached.nmf" "tint: [0.125, 0.25, 0.75, 1.0];")
    require_text("${file}.detached.nmf" "transform: [1.0, 0.0, 0.0, 0.0,")
    # An Identity whose pin one assignment reads shows the pin's source
    # there, and its node says nothing more.
    require_text("${file}.detached.nmf" "@[raw_name: \"Result\"] pout \"pOut 0\": int writes &saved;")
    require_text("${file}.detached.nmf" "pin \"pIn 0\": int from sumOutput;")
    file(WRITE "${file}.edit.nmf" "${panel_schema}\noverlay Update for object(\"HUD\") {
        set tint[1] = 0.375;
        set transform[12] = -9;
    }")
    run(0 "" compile "${file}.edit.nmf" "${file}.nmo" -o "${file}.edited.nmo")
    string(REPLACE "0.25," "0.375," expected_panel "${source}")
    string(REPLACE "2,3,4,1" "-9,3,4,1" expected_panel "${expected_panel}")
    file(WRITE "${file}.changed.nmf" "${expected_panel}")
    run(0 "" compile --new "${file}.changed.nmf" -o "${file}.changed.nmo")
    same("${file}.edited.nmo" "${file}.changed.nmo")
    string(REPLACE "0.125," "1.125," invalid "${source}")
    reject("${invalid}" "Invalid or missing plugin field 'tint'")
    string(REPLACE "2,3,4,1" "2,3,4,0" invalid "${source}")
    reject("${invalid}" "Invalid or missing plugin field 'transform'")
    string(REPLACE "2,3,4,1" "2,3,4" invalid "${source}")
    reject("${invalid}" "Invalid or missing plugin field 'transform'")
endforeach()

# Named fields can also be native manager words or nested state chunks.
set(states [=[
@[class: 145, section: 8] extern class States: Object { mode: ManagerInt; saved: StateChunk; }
object panel: States {
    mode: {manager:guid"12345678-12345678",value:17};
    saved: {class:146, sections:[{tag:31,words:[&targetA, [none,&targetA]]}]};
}
object targetA: Entity3D {}
]=])
file(WRITE "${SCRATCH}/states.nmf" "${states}")
file(WRITE "${SCRATCH}/plugin-lib/stateslib.nmf" [=[@[class: 145, section: 8] extern class States: Object { mode: ManagerInt; saved: StateChunk; }]=])
run(0 "" compile --new "${SCRATCH}/states.nmf" -o "${SCRATCH}/states.cmo")
run(0 "" --library "${SCRATCH}/plugin-lib" decompile --objects --compact --import stateslib "${SCRATCH}/states.cmo" -o "${SCRATCH}/states-out.nmf")
require_text("${SCRATCH}/states-out.nmf" "mode: ManagerInt;")
require_text("${SCRATCH}/states-out.nmf" "saved: StateChunk;")
require_text("${SCRATCH}/states-out.nmf" "[&item_2, [none, &item_2]]")
run(0 "" compile --new "${SCRATCH}/states-out.nmf" -o "${SCRATCH}/states-out.cmo")
same("${SCRATCH}/states.cmo" "${SCRATCH}/states-out.cmo")

# The indexed mesh payload version and the document version are independent.
file(READ "${example}" original)
string(REPLACE "format: 8" "format: 9" versioned "${original}")
string(REPLACE "object triangle: Mesh {" "object triangle: Mesh { data_version: 9; storage_class: 0;" versioned "${versioned}")
string(APPEND versioned [=[
object sampleTexture: Texture {
    id: 61; name: "Texture";
    files: [{path: "tex.png"}]; sampling: [66048, 6];
}
]=])
file(WRITE "${SCRATCH}/versioned.nmf" "${versioned}")
run(0 "" compile --new "${SCRATCH}/versioned.nmf" -o "${SCRATCH}/versioned.cmo")
run(0 "" decompile --objects "${SCRATCH}/versioned.cmo" -o "${SCRATCH}/versioned-out.nmf")
require_text("${SCRATCH}/versioned-out.nmf" "data_version: 9;")
require_text("${SCRATCH}/versioned-out.nmf" "storage_class: 0;")
require_text("${SCRATCH}/versioned-out.nmf" "sampling: [66048, 6]")
run(0 "" compile --new "${SCRATCH}/versioned-out.nmf" -o "${SCRATCH}/versioned-out.cmo")
same("${SCRATCH}/versioned.cmo" "${SCRATCH}/versioned-out.cmo")
string(REPLACE "data_version: 9" "data_version: 77" bad "${versioned}")
reject("${bad}" "unsupported mesh storage")
string(REPLACE "storage_class: 0" "storage_class: 6" bad "${versioned}")
reject("${bad}" "unsupported mesh storage")

# Manager-free v9 deletion must not expand another texture's sampling
# record or renumber the saved maximum file ID.
set(texture_doc [=[
document {
    format: 9; engine: 318906370; mode: 8; max_id: 65; product: 3; build: 33619982;
    compression: [5,2,6,2]; managers: []; plugins: []; files: [];
}
object kept: Texture { id:62; name:"Cloud"; files:[{path:"cloud.png"}]; sampling:[66048,6]; }
]=])
set(tex "${SCRATCH}/short-texture")
file(WRITE "${tex}.nmf" "object unused: Texture { id:61; name:\"Old\"; files:[{path:\"old.png\"}]; sampling:[66048,6]; }\n${texture_doc}")
file(WRITE "${tex}.expected.nmf" "${texture_doc}")
run(0 "" compile --new "${tex}.nmf" -o "${tex}.nmo")
run(0 "" compile --new "${tex}.expected.nmf" -o "${tex}.expected.nmo")
file(SHA256 "${tex}.nmo" digest)
file(WRITE "${tex}.delete.nmf" "@[base_sha256:\"${digest}\"] overlay Drop for object(file_id:61) { delete; }")
run(0 "" compile "${tex}.delete.nmf" "${tex}.nmo" -o "${tex}.edited.nmo")
same("${tex}.expected.nmo" "${tex}.edited.nmo")

# Rendered identifiers and native strings live in different namespaces.
require_text("${SCRATCH}/assets.exact.readable.nmf" "object coatingMaterial2: Material")
require_text("${SCRATCH}/assets.exact.readable.nmf" "texture: &sharedTexture")
require_text("${SCRATCH}/scenes.lift.readable.nmf" "script PlatformMotion for &movingPlatform")
require_text("${SCRATCH}/scenes.lift.readable.nmf" "world_matrix: [\n        1, 0, 0, 0,")
file(WRITE "${SCRATCH}/spelling.nmf" [=[
object first: Entity3D { name: "case"; }
object second: Entity3D { name: "Case"; parent: &first; }
object third: Entity3D { name: "09 item_1"; parent: &second; }
object fourth: Entity3D { name: "item_1 &item_2"; parent: &third; }
]=])
run(0 "" compile --new "${SCRATCH}/spelling.nmf" -o "${SCRATCH}/spelling.cmo")
readable("${SCRATCH}/spelling.cmo" "${SCRATCH}/spelling.readable")
foreach(fragment IN ITEMS "object Case: Entity3D" "object Case2: Entity3D"
        "parent: &Case2" "object _09Item1: Entity3D" "name: \"item_1 &item_2\"")
    require_text("${SCRATCH}/spelling.readable.nmf" "${fragment}")
endforeach()

foreach(doc IN ITEMS flow nested logic authored)
    readable("${v8}.${doc}.nmo" "${v8}.${doc}.readable" --lift)
endforeach()
require_text("${v8}.flow.readable.nmf" "script pass for &world")
require_text("${v8}.flow.readable.nmf" "start -> other;")
require_text("${v8}.flow.readable.nmf" "start -> finish delay visits(7) as delayFinish;")
require_text("${v8}.flow.readable.nmf" "mesh_flags: 0x0003C00A;")
require_text("${v8}.flow.readable.nmf" "colors: [0xFFFFFFFF]")
# A short object reads on one line.
require_text("${v8}.flow.readable.nmf" "object world: Group { id: 60; name: \"World\"; scripts: []; members: [&triangleMesh, &scores]; }")
file(STRINGS "${v8}.flow.readable.nmf" long_lines LENGTH_MINIMUM 101)
if(long_lines)
    message(FATAL_ERROR "Expected wrapped fields in the sample document: ${long_lines}")
endif()
# Name Show and Hide after a fixed target or a constant Get Object By Name.
set(visibility [=[
object main: Behavior {id:1;name:"Scene";behavior:{flags:2,nodes:[&find,&hide,&show],links:[&edge]};}
object host: Group {id:2;name:"Host";scripts:[&main];members:[];}
object find: Behavior {id:3;name:"Op";behavior:{flags:0x0C008028,prototype:guid"2d5d6d01-6a353eb0",version:131072,
    pins:[&p1,&p2],pouts:[&outValue],locals:[&op,&hi,&lo],inputs:[&start],outputs:[&done]};}
object start: BehaviorIO {id:4;name:"In";flags:1;}
object done: BehaviorIO {id:5;name:"Out";flags:2;}
object key: ParameterLocal {id:6;name:"p1";parameter:{type:guid"6bd010e2-115617ea",value:"SkyLayer"};}
object p1: ParameterIn {id:7;name:"p1";direct:{type:guid"6bd010e2-115617ea",source:&key};}
object p2: ParameterIn {id:8;name:"p2";direct:{type:guid"1cb10760-419f50c5",source:none};}
object op: ParameterLocal {id:9;name:"";parameter:{type:guid"4d082c90-0c8339a2",data:bytes"d003b52400000000"};}
object hi: ParameterLocal {id:10;name:"";parameter:{type:guid"5a5716fd-44e276d7",value:1502741494};}
object lo: ParameterLocal {id:11;name:"";parameter:{type:guid"5a5716fd-44e276d7",value:598761622};}
object outValue: ParameterOut {id:12;name:"res";parameter:{type:guid"362e4df8-17443539",reference:none};}
object hide: Behavior {id:13;name:"Hide";behavior:{flags:0x48008,prototype:guid"31d97d82-78d54d98",version:65536,
    target:&hideTarget,inputs:[&enterHide],outputs:[&exitHide]};}
object hideTarget: ParameterIn {id:14;name:"Target";direct:{type:guid"71d80779-402f42f3",source:&outValue};}
object enterHide: BehaviorIO {id:15;name:"In";flags:1;}
object exitHide: BehaviorIO {id:16;name:"Out";flags:2;}
object edge: BehaviorLink {id:17;name:"";connection:{current_delay:0,initial_delay:0,from:&done,to:&enterHide};}
object show: Behavior {id:18;name:"Show";behavior:{flags:0x48008,prototype:guid"a85a213a-ef78d52a",version:65536,
    target:&showTarget,inputs:[&enterShow],outputs:[&exitShow]};}
object showTarget: ParameterIn {id:19;name:"Target";direct:{type:guid"71d80779-402f42f3",source:&entity};}
object enterShow: BehaviorIO {id:20;name:"In";flags:1;}
object exitShow: BehaviorIO {id:21;name:"Out";flags:2;}
object entity: ParameterLocal {id:22;name:"Target";parameter:{type:guid"71d80779-402f42f3",reference:&host};}
document {format:8;engine:318906370;mode:8;max_id:25;product:3;build:33619982;compression:[5,2,6,2];managers:[];plugins:[];files:[];}
]=])
native_tree(visibility)
require_text("${v8}.visibility.readable.nmf" "node showHost: Show")
require_text("${v8}.visibility.readable.nmf" "getSkyLayer.out[0] -> hideSkyLayer.in[0];")
require_text("${v8}.visibility.src.nmf" "node Hide_13:")
# A key and a message of the document read by name, and back to the same
# value; changing one changes it, and a message the document lacks is refused.
set(talk [=[
object main: Behavior {id:1;name:"Talk";behavior:{flags:2,nodes:[&watch,&tell],links:[&edge]};}
object host: Group {id:2;name:"Host";scripts:[&main];members:[];}
object watch: Behavior {id:3;name:"Key Event";behavior:{flags:0x8008,prototype:guid"1af2274b-6b8c1524",version:65536,
    pins:[&waited],pouts:[&keyState],inputs:[&watchOn,&watchOff],outputs:[&pressed,&released]};}
object watchOn: BehaviorIO {id:4;name:"On";flags:1;}
object watchOff: BehaviorIO {id:5;name:"Off";flags:1;}
object pressed: BehaviorIO {id:6;name:"Pressed";flags:2;}
object released: BehaviorIO {id:7;name:"Released";flags:2;}
object space: ParameterLocal {id:8;name:"Key Waited";parameter:{type:guid"fa6e1bdd-62d2abd7",value:57};}
object waited: ParameterIn {id:9;name:"Key Waited";direct:{type:guid"fa6e1bdd-62d2abd7",source:&space};}
object keyState: ParameterOut {id:10;name:"Key State";parameter:{type:guid"1ad52a8e-5e741920",value:false};}
object tell: Behavior {id:11;name:"Send Message";behavior:{flags:0x48008,prototype:guid"a20e8d5b-df002150",version:65536,
    target:none,pins:[&message,&dest],inputs:[&sendIn],outputs:[&sent]};}
object sendIn: BehaviorIO {id:12;name:"In";flags:1;}
object sent: BehaviorIO {id:13;name:"Out";flags:2;}
object go: ParameterLocal {id:14;name:"Message";parameter:{type:guid"03881e12-5ba34e2b",manager:guid"466a0fac-00000000",index:1};}
object message: ParameterIn {id:15;name:"Message";direct:{type:guid"03881e12-5ba34e2b",source:&go};}
object dest: ParameterIn {id:16;name:"Dest";direct:{type:guid"71d80779-402f42f3",source:none};}
object edge: BehaviorLink {id:17;name:"";connection:{current_delay:0,initial_delay:0,from:&pressed,to:&sendIn};}
document {format:8;engine:318906370;mode:8;max_id:18;product:3;build:33619982;compression:[5,2,6,2];
    managers:[{guid:guid"466a0fac-00000000",messages:[{name:"Ready"},{name:"Go"},{name:none}]}];plugins:[];files:[];}
]=])
native_tree(talk)
set(view "${v8}.talk.readable.nmf")
require_text("${view}" [=[pin "Key Waited": "Keyboard Key" = key("Space");]=])
require_text("${view}" [=[pin Message: Message = message("Go");]=])
# A node the file calls by its block's name is named after what it is given.
require_text("${view}" [=[node onKeySpace: "Key Event"]=])
require_text("${view}" [=[node sendGo: "Send Message"]=])
file(READ "${view}" talk_text)
# Decompiling again keeps a name an author gave, but not one that is only the
# file's name for the node with a number after it, which the lift made.
string(REPLACE "onKeySpace" "keyEvent2" earlier "${talk_text}")
string(REPLACE "sendGo" "announce" earlier "${earlier}")
file(WRITE "${v8}.talk_earlier.nmf" "${earlier}")
readable("${v8}.talk.nmo" "${v8}.talk_again" --lift --names-from "${v8}.talk_earlier.nmf")
require_text("${v8}.talk_again.nmf" [=[node onKeySpace: "Key Event"]=])
require_text("${v8}.talk_again.nmf" [=[node announce: "Send Message"]=])
string(REPLACE [=[key("Space")]=] [=[key("Enter")]=] edited "${talk_text}")
string(REPLACE [=[message("Go")]=] [=[message("Ready")]=] edited "${edited}")
file(WRITE "${v8}.talk_edit.nmf" "${edited}")
run(0 "" compile --new "${v8}.talk_edit.nmf" -o "${v8}.talk_edit.nmo")
readable("${v8}.talk_edit.nmo" "${v8}.talk_edit.readable" --lift)
require_text("${v8}.talk_edit.readable.nmf" [=[= key("Enter");]=])
require_text("${v8}.talk_edit.readable.nmf" [=[= message("Ready");]=])
string(REPLACE [=[message("Go")]=] [=[message("Nowhere")]=] invalid "${talk_text}")
reject("${invalid}" "expected a constant or an object's name")
# An Op names its operation; the two locals keeping its guid leave their
# values out, and compiling finds the guid by that name.
require_text("${v8}.visibility.readable.nmf" "import operations as O;")
require_text("${v8}.visibility.readable.nmf" [=[Op(O."Get Object By Name"("SkyLayer")) as targetOutput with {
        pout res: CK3dObject;]=])
file(READ "${v8}.visibility.readable.nmf" op_text)
if(op_text MATCHES "value: (1502741494|598761622)")
    message(FATAL_ERROR "An Op naming its operation should leave its guid out:\n${op_text}")
endif()
# A node's editor layout leaves its binding for the document's layout field,
# which compiling puts back on the binding of the node it names.
string(REPLACE [=[name:"Hide";behavior:]=]
               [=[name:"Hide";layout:[{node:&hide,style:512,index:1,position:[580,40],size:[60,20],
    expanded:[0,0],routes:[],operations:[],comments:[]}];behavior:]=] laid_out "${visibility}")
native_tree(laid_out)
require_text("${v8}.laid_out.readable.default.nmf" "editor: [{id: 13, position: [580, 40], size: [60, 20]}]")
file(READ "${v8}.laid_out.readable.default.nmf" direct_view)
string(REPLACE "position: [580, 40]" "position: [600, 40]" moved_direct "${direct_view}")
file(WRITE "${v8}.direct_moved.nmf" "${moved_direct}")
run(0 "" compile --new "${v8}.direct_moved.nmf" -o "${v8}.direct_moved.nmo")
set(view "${v8}.laid_out.readable.nmf")
file(READ "${view}" laid_text)
string(FIND "${laid_text}" "\n    layout: [" layout_at)
string(FIND "${laid_text}" "position: [580, 40]" position_at)
if(layout_at LESS 0 OR position_at LESS layout_at)
    message(FATAL_ERROR "Expected the node's position in the document's layout:\n${laid_text}")
endif()
require_text("${view}" "instance: &scene.hideSkyLayer,")
string(REPLACE "position: [580, 40]" "position: [600, 40]" moved "${laid_text}")
file(WRITE "${v8}.laid_out.moved.nmf" "${moved}")
run(0 "" compile --new "${v8}.laid_out.moved.nmf" -o "${v8}.laid_out.moved.nmo")
same("${v8}.direct_moved.nmo" "${v8}.laid_out.moved.nmo")
run(0 "" decompile --objects --lift "${v8}.laid_out.moved.nmo" -o "${v8}.laid_out.moved.again.nmf")
require_text("${v8}.laid_out.moved.again.nmf" "position: [600, 40]")
# A top-level layout is no longer a declaration.
string(SUBSTRING "${laid_text}" 0 ${layout_at} head)
file(WRITE "${v8}.laid_out.root.nmf" "${head}\n}\nlayout {\n    nodes: [];\n}\n")
run(2 "Expected a declaration but found 'layout'" compile --new "${v8}.laid_out.root.nmf" -o "${v8}.laid_out.root.nmo")
foreach(case IN ITEMS "unknown node" "not a list")
    if(case STREQUAL "unknown node")
        string(SUBSTRING "${laid_text}" 0 ${layout_at} head)
        string(SUBSTRING "${laid_text}" ${layout_at} -1 tail)
        string(REPLACE "instance: &scene.hideSkyLayer" "instance: &scene.missing" tail "${tail}")
        set(bad "${head}${tail}")
    else()
        string(REPLACE "\n    layout: [" "\n    layout: 7;\n    unused: [" bad "${laid_text}")
        set(case "expected a layout of nodes")
    endif()
    file(WRITE "${v8}.laid_out.bad.nmf" "${bad}")
    run(2 "${case}" compile --new "${v8}.laid_out.bad.nmf" -o "${v8}.laid_out.bad.nmo")
endforeach()
string(REPLACE "document {" [=[
object writer: ParameterOut {id:23;name:"Key";parameter:{type:guid"6bd010e2-115617ea",value:"Other"};destinations:[&key];}
document {]=] dynamic_lookup "${visibility}")
string(REPLACE [=[name:"Show"]=] [=[name:"Reveal choice"]=] dynamic_lookup "${dynamic_lookup}")
native_tree(dynamic_lookup)
require_text("${v8}.dynamic_lookup.readable.nmf" "node getObjectByName:")
require_text("${v8}.dynamic_lookup.readable.nmf" "node hide: Hide")
require_text("${v8}.dynamic_lookup.readable.nmf" "node revealChoice: Show")
string(REPLACE [=[name:"res"]=] [=[name:"Button"]=] role_lookup "${dynamic_lookup}")
native_tree(role_lookup)
require_text("${v8}.role_lookup.readable.nmf" "node hideButton: Hide")
string(REPLACE [=[name:"Target";direct:{type:guid"71d80779-402f42f3",source:&entity}]=]
               [=[name:"Target";shared:{type:guid"71d80779-402f42f3",source:&exposed}]=] exposed_target "${visibility}")
string(REPLACE "document {" [=[
object exposed: ParameterIn {id:23;name:"Trafo_Ring";direct:{type:guid"71d80779-402f42f3",source:&entity};}
document {]=] exposed_target "${exposed_target}")
string(REPLACE "nodes:[&find" "pins:[&exposed],nodes:[&find" exposed_target "${exposed_target}")
native_tree(exposed_target)
require_text("${v8}.exposed_target.readable.nmf" "node showTrafoRing: Show")
# The script declares its own pin with its source; a source it cannot name,
# or a type the catalog does not know, is refused.
require_text("${v8}.exposed_target.readable.nmf" "    pin trafoRingInput: CKBeObject from &Target;\n")
file(READ "${v8}.exposed_target.readable.nmf" declared)
foreach(case IN ITEMS "pin's source" "unknown type")
    if(case STREQUAL "pin's source")
        string(REPLACE "CKBeObject from &Target;" "CKBeObject = 5;" bad "${declared}")
    else()
        string(REPLACE "CKBeObject from &Target;" "NoSuchType from &Target;" bad "${declared}")
    endif()
    file(WRITE "${v8}.declared.bad.nmf" "${bad}")
    run(2 "${case}" compile --new "${v8}.declared.bad.nmf" -o "${v8}.declared.bad.nmo")
endforeach()

# Preserve saved route order, even when the final edge appears first.
string(REPLACE "&a,&b,&c,&d,&e,&f,&g,&h,&i" "&i,&b,&c,&d,&a,&e,&f,&g,&h" reordered "${tree}")
string(REPLACE [=[name:"Add"]=] [=[name:"Op"]=] reordered "${reordered}")
string(REPLACE [=[name:"L"]=] [=[name:"Pin 0"]=] reordered "${reordered}")
string(REPLACE [=[name:"R"]=] [=[name:"Pin 1"]=] reordered "${reordered}")
native_tree(reordered)
set(view "${v8}.reordered.readable.nmf")
require_text("${view}" "@[raw_name: \"Result\"] pout \"pOut 0\": int writes &saved;")
require_text("${view}" "pin \"pIn 0\": int from sumOutput;")
require_text("${view}" "pout res: int as computedOutput;")
require_text("${view}" "alt -> copy.in[0];")
require_text("${view}" "wire sumOutput: int = O.Addition(&left, &right);")
require_text("${view}" [=[name: "Pin 0";]=])
file(READ "${view}" shown)
# The binding leaves out the name the Op prototype gives, and its flags.
if(shown MATCHES "name: \"Op\"" OR NOT shown MATCHES "instance: &[a-z]+\\.add,")
    message(FATAL_ERROR "The Op binding should leave its prototype's name out:\n${shown}")
endif()
string(FIND "${shown}" "go ->" entry)
string(FIND "${shown}" "copy.out[" branch)
string(FIND "${shown}" "add.out[0] -> yes;" done)
if(done LESS 0 OR NOT done LESS branch OR NOT branch LESS entry)
    message(FATAL_ERROR "Native routes must retain saved order")
endif()
# Aliases come from later declarations. Account for their final width when
# wrapping wire expressions, and keep the original parameter names on disk.
string(REPLACE [=[name:"Left"]=] [=[name:"Current Platform Rotation Before Movement"]=] wide "${reordered}")
string(REPLACE [=[name:"Right"]=] [=[name:"Current Platform Rotation After Movement"]=] wide "${wide}")
native_tree(wide)
require_text("${v8}.wide.readable.nmf" "wire sumOutput: int =\n        O.Addition(&currentPlatformRotationBeforeMovement, &currentPlatformRotationAfterMovement);")
require_text("${v8}.flow.readable.nmf" "start -> finish delay visits(7) as delayFinish;")
require_text("${v8}.flow.readable.nmf" "start -> finish as delayFinish2;")
require_text("${v8}.logic.readable.nmf" "wire sumOutput: int = O.Addition(&left, &right);")
require_text("${v8}.logic.readable.nmf" "go -> copy -> check.in[0];")
require_text("${v8}.nested.readable.nmf" [=[Enter -> notify.in["Trigger"];]=])
file(READ "${v8}.nested.readable.nmf" nested)
string(REPLACE [=[notify.in["Trigger"]]=] "notify.in[Trigger]" invalid "${nested}")
reject("${invalid}" "name a pulse in quotes")
# A native node leaves out its pulses, which go by the names it saved.
string(REPLACE [=[notify.in["Trigger"]]=] [=[notify.in["unknown"]]=] invalid "${nested}")
reject("${invalid}" "unknown pulse")
readable("${SCRATCH}/widget.cmo" "${SCRATCH}/widget.readable" --import widgets)
readable("${SCRATCH}/states.cmo" "${SCRATCH}/states.readable" --import stateslib)
readable("${SCRATCH}/special.cmo" "${SCRATCH}/special.readable")


# Names in the script are aliases for saved lane positions. Quoting and
# renaming them must not change the stored BehaviorIO names or route order.
function(build_pulse_variant name source)
    file(WRITE "${v8}.${name}.nmf" "${source}")
    run(0 "" compile --new "${v8}.${name}.nmf" -o "${v8}.${name}.nmo")
endfunction()

string(REPLACE [=[notify.in["Trigger"]]=] [=["notify".in["Trigger"]]=] quoted "${nested}")
build_pulse_variant(quoted "${quoted}")
same("${v8}.nested.nmo" "${v8}.quoted.nmo")
string(REPLACE [=[["Enter"]]=] [=[["in"]]=] spaced "${nested}")
string(REGEX REPLACE "([[ (])Enter([];) ])" [=[\1"in"\2]=] spaced "${spaced}")
string(REPLACE "in start;" [=[in "begin now";]=] spaced "${spaced}")
string(REPLACE "start ->" [=["begin now" ->]=] spaced "${spaced}")
build_pulse_variant(spaced "${spaced}")
same("${v8}.nested.nmo" "${v8}.spaced.nmo")
string(REPLACE "format: 8;" "format: 9;" nested9 "${nested}")
string(REPLACE "format: 8;" "format: 9;" spaced9 "${spaced}")
build_pulse_variant(nested9 "${nested9}")
build_pulse_variant(spaced9 "${spaced9}")
same("${v8}.nested9.nmo" "${v8}.spaced9.nmo")
readable("${v8}.spaced9.nmo" "${v8}.spaced9.readable" --lift)

# Numeric text never falls back to an ordinal. A quoted path stays one name.
foreach(selector IN ITEMS "0" "unknown")
    string(REPLACE [=[notify.in["Trigger"]]=] "notify.in[\"${selector}\"]" invalid "${nested}")
    reject("${invalid}" "unknown pulse")
endforeach()
string(REPLACE [=[notify.in["Trigger"]]=] [==["notify.in[\"Trigger\"]"]==] invalid "${nested}")
reject("${invalid}" "unknown pulse")
string(REPLACE [=[inner.in["Enter"]]=] [=[inner.in["missing"]]=] invalid "${nested}")
reject("${invalid}" "unknown pulse")

file(READ "${v8}.flow.readable.nmf" flow)
string(REPLACE "in start;" [=[in "in";]=] flow "${flow}")
string(REPLACE "start -> finish" [=["in" -> "finish"]=] flow "${flow}")
string(REPLACE "start -> other;" [=["in" -> "other";]=] flow "${flow}")
build_pulse_variant(local_names "${flow}")
same("${v8}.flow.nmo" "${v8}.local_names.nmo")
string(REPLACE [=[-> "other";]=] [=[-> "in";]=] invalid "${flow}")
reject("${invalid}" "unknown pulse")

file(READ "${v8}.tree.readable.nmf" pulse_tree)
# Expand positional inputs without replacing the binding's slots or Op GUID locals.
string(REPLACE [=[node copy: Identity with {
        @[raw_name: "Value"] pin "pIn 0": int from sumOutput;
        @[raw_name: "Result"] pout "pOut 0": int writes &saved;
    }]=] [=[node copy: Identity(sumOutput) writes &saved with {
        @[raw_name: "Value"] pin "pIn 0": int;
        @[raw_name: "Result"] pout "pOut 0": int;
    }]=] positional "${pulse_tree}")
string(REPLACE [=[node add: Op<Addition> with {
        @[raw_name: "Left"] pin p1: int from &left;
        @[raw_name: "Right"] pin p2: int from &right;
        @[raw_name: "Computed"] pout res: int as computedOutput;
    }]=] [=[node add: Op(&left + &right) as computedOutput with {
        @[raw_name: "Left"] pin p1: int;
        @[raw_name: "Right"] pin p2: int;
        @[raw_name: "Computed"] pout res: int;
    }]=] positional "${positional}")
build_pulse_variant(positional "${positional}")
same("${v8}.tree.nmo" "${v8}.positional.nmo")
string(REPLACE "Identity(sumOutput)" "Identity(sumOutput, &right)" invalid "${positional}")
reject("${invalid}" "Wrong number of compact native inputs")
string(REPLACE "Op(&left + &right)" "Op(&left + &right + 1)" invalid "${positional}")
reject("${invalid}" "A compact operand must be a single slot source")
# The alias declares a lexical position independently of the saved object name.
string(REPLACE "as computedOutput" "as renamed" renamed "${positional}")
build_pulse_variant(renamed "${renamed}")
same("${v8}.tree.nmo" "${v8}.renamed.nmo")
string(REPLACE "as computedOutput" "as sumOutput" invalid "${positional}")
reject("${invalid}" "duplicate storage position")
# A bound add must restate an extra saved slot, never a prototype slot.
string(REPLACE "pin Test: int = -1;" "add pin Test: int = -1;" invalid "${pulse_tree}")
reject("${invalid}" "add cannot name a prototype slot")
string(REPLACE [=[out "Out 1";]=] [=[add out "Out 1";]=] invalid "${pulse_tree}")
reject("${invalid}" "add cannot name a prototype slot")
string(REPLACE "add pin Second: int from &right;" "add pin Second: bool;" invalid "${pulse_tree}")
reject("${invalid}" "the added pin's type is not")
# Shared switch labels and noncanonical fan-out stay in explicit slot form.
foreach(expr IN ITEMS "node check: \"Binary Switch\"(true);" "add pin Second: int from &right;"
        "pick.out[\"None\"] -> no;" "pick.out[\"First\"] -> add -> yes;"
        "pout res: int as computedOutput;" "go -> copy.in[0];")
    require_text("${v8}.tree.readable.nmf" "${expr}")
endforeach()
string(REPLACE "int from sumOutput;" "int from &right;" edited "${pulse_tree}")
string(REPLACE "\"Binary Switch\"(true)" "\"Binary Switch\"(false)" edited "${edited}")
string(REPLACE "pin p1: int from &left;" "pin p1: int from &right;" edited "${edited}")
string(REPLACE "pin p2: int from &right;" "pin p2: int from &left;" edited "${edited}")
build_pulse_variant(slot_edit "${edited}")
readable("${v8}.slot_edit.nmo" "${v8}.slot_edit.readable" --lift)
foreach(expr IN ITEMS "pin \"pIn 0\": int from &right;" "node check: \"Binary Switch\"(false);"
        "pin p1: int from &right;" "pin p2: int from &left;")
    require_text("${v8}.slot_edit.readable.nmf" "${expr}")
endforeach()
string(REPLACE " -> add -> yes;" " -> add.in[0]; add.out[0] -> yes;" split "${pulse_tree}")
build_pulse_variant(exact_links "${split}")
same("${v8}.tree.nmo" "${v8}.exact_links.nmo")
string(REPLACE "add.out[0]" "add.out[3]" invalid "${split}")
reject("${invalid}" "unknown pulse")
string(REPLACE "copy.in[0]" "nobody.in[0]" invalid "${pulse_tree}")
reject("${invalid}" "unknown pulse")
string(REPLACE "node copy: Identity with {" "node copy: Identity with { pin \"pIn 0\": int from &right;" invalid "${pulse_tree}")
reject("${invalid}" "no pin, or more than one")
string(REPLACE [=[pick.out["First"]]=] "pick.out[1]" mixed "${pulse_tree}")
string(REPLACE [=[check.out["True"]]=] "check.out[0]" mixed "${mixed}")
build_pulse_variant(mixed_ports "${mixed}")
same("${v8}.tree.nmo" "${v8}.mixed_ports.nmo")

# Names are scoped to one node. Preserve ambiguous or empty native names
# with indices and do not confuse a numeric-looking string with an index.
string(REPLACE [=[name:"Right"]=] [=[name:"Left"]=] repeated_pin "${tree}")
string(REPLACE [=[name:"Condition"]=] [=[name:""]=] repeated_pin "${repeated_pin}")
string(REPLACE [=[name:"Value"]=] [=[name:"1"]=] repeated_pin "${repeated_pin}")
string(REPLACE [=[name:"Test"]=] [=[name:"pick \"one\""]=] repeated_pin "${repeated_pin}")
native_tree(repeated_pin)
set(view "${v8}.repeated_pin.readable.nmf")
require_text("${view}" "pin p1: int from &left;")
require_text("${view}" "pin p2: int from &left2;")
require_text("${view}" [=[@[raw_name: "1"] pin "pIn 0": int from sumOutput;]=])
require_text("${view}" [=[@[raw_name: "pick \"one\""] pin Test: int = -1;]=])
string(REPLACE "go ->" [=["go" ->]=] events "${pulse_tree}")
string(REPLACE "copy.out[0]" [=[copy.out["Out"]]=] events "${events}")
string(REPLACE "-> yes;" [=[-> "yes";]=] events "${events}")
build_pulse_variant(quoted_events "${events}")
same("${v8}.tree.nmo" "${v8}.quoted_events.nmo")
# A bare word in brackets is a constant, here as anywhere; a pulse is named
# in quotes.
string(REPLACE "copy.out[0]" [=[copy.out[output]]=] invalid "${pulse_tree}")
reject("${invalid}" "name a pulse in quotes")
string(REPLACE "copy.out[0]" [=[copy.out["input"]]=] invalid "${pulse_tree}")
reject("${invalid}" "unknown pulse")

# Quoted native endpoints and ordinals have identical replacement identity.
string(REPLACE [=[Enter -> notify.in["Trigger"];]=]
       [=[on Enter as forward { let n = 3; if n > 0 { emit notify.in["Trigger"]; } }]=] authored "${nested}")
string(REPLACE "instance: &pass.inner," "instance: &pass.inner, replacements:[{group:&BehaviorLink_9, members:[&BehaviorLink_9], handler:\"forward\"}]," authored "${authored}")
build_pulse_variant(authored_quoted "${authored}")
same("${v8}.authored.nmo" "${v8}.authored_quoted.nmo")
string(REPLACE "in go;" "lifecycle(start: go, stop: alt); in go; on any(copy.out[0], copy.out[\"Out\"]) as pair { emit yes; }" duplicate "${pulse_tree}")
reject("${duplicate}" "any takes distinct input pulses")
string(REPLACE "any(" "all(" duplicate_all "${duplicate}")
reject("${duplicate_all}" "all takes distinct input pulses")
string(REPLACE [=[copy.out["Out"]]=] [=[add.out["Out"]]=] distinct "${duplicate}")
build_pulse_variant(distinct "${distinct}")
readable("${v8}.distinct.nmo" "${v8}.distinct.readable" --lift)

# An entry of Parameter Selector chooses exactly the pin at that position.
# Get Cell dispatches on its actual Found/Not Found pulse, including misses.
set(table_parts [=[
object alt: BehaviorIO {id:30; name:"Alt"; flags:1;}
object altCopy: BehaviorIO {id:31; name:"Other"; flags:1;}
object altValue: ParameterIn {id:32; name:"Alternate"; direct:{type:guid"5a5716fd-44e276d7",source:&right};}
object altLink: BehaviorLink {id:33; name:""; connection:{current_delay:0,initial_delay:0,from:&alt,to:&altCopy};}
object data: DataArray {id:34; name:"Data"; columns:[{name:"Count",type:int}]; rows:[[42]];}
object owner: ParameterLocal {id:35; name:"Array"; parameter:{type:guid"024d52f1-678223b2",reference:&data};}
object arrayTarget: ParameterIn {id:36; name:"Target"; direct:{type:guid"024d52f1-678223b2",source:&owner};}
object row: ParameterIn {id:37; name:"Row"; direct:{type:guid"5a5716fd-44e276d7",source:&another};}
object col: ParameterIn {id:38; name:"Column"; direct:{type:guid"5a5716fd-44e276d7",source:&another};}
object cell: ParameterOut {id:39; name:"Cell"; parameter:{type:guid"5a5716fd-44e276d7",value:0};}
]=])
string(REPLACE "document {" "${table_parts}\ndocument {" table "${program}")
string(REPLACE "max_id:30" "max_id:40" table "${table}")
string(REPLACE "inputs: [&go]" "inputs: [&go,&alt]" table "${table}")
string(REPLACE "&a,&b,&c,&d" "&a,&b,&c,&d,&altLink" table "${table}")
string(REPLACE "15151652-aeefffd5" "63eb2b0c-27e2767e" table "${table}")
string(REPLACE "pins:[&src]" "pins:[&src,&altValue]" table "${table}")
string(REPLACE "inputs:[&beginCopy]" "inputs:[&beginCopy,&altCopy]" table "${table}")
string(REPLACE "flags:32776,prototype:guid\"eb506901-984afccc\"" "flags:0x48418,prototype:guid\"33b99f51-07d95c45\"" table "${table}")
string(REPLACE "pins:[&condition]" "compatible_class:52,target:&arrayTarget,pins:[&row,&col],pouts:[&cell]" table "${table}")
native_tree(table)
require_text("${v8}.table.readable.nmf" [=[alt -> copy.in["Other"];]=])
require_text("${v8}.table.readable.nmf" "@[raw_name: \"Result\"] pout Selected: int writes &saved;")
# A node's outcomes are its outputs, as for any node; no method stands for one.
require_text("${v8}.table.readable.nmf" [=[check.out["True"] -> yes;]=])
file(READ "${v8}.table.readable.nmf" table_view)
string(REPLACE "copy.out[0] -> check.in[0];"
       "copy.out[0] -> check.in[0]; on go as checked { if check.found() { emit yes; } }" invalid "${table_view}")
reject("${invalid}" "Unknown operation 'found'")
reject_script("Copy_6.in[1]" "Copy_6.in[2]")
reject_script("Copy_6.out[0]" "Copy_6.out[1]")
string(REPLACE "Copy_6.in[0]" "Copy_6.in[1]" redirected "${lifted}")
reject("${redirected}" "no route binding for pulse")
string(REPLACE [=["to": &BehaviorIO_7,]=] [=["to": &BehaviorIO_30,]=] redirected "${redirected}")
file(WRITE "${v8}.table.redirected.nmf" "${redirected}")
run(0 "" compile --new "${v8}.table.redirected.nmf" -o "${v8}.table.redirected.nmo")
string(REPLACE "from:&go,to:&beginCopy" "from:&go,to:&altCopy" redirected_graph "${table}")
native_tree(redirected_graph)
same("${v8}.table.redirected.nmo" "${v8}.redirected_graph.nmo")
string(REPLACE "source:&another" "source:&right" missing_cell "${table}")
native_tree(missing_cell)
string(REPLACE "flags:0x48418,prototype:guid\"33b99f51-07d95c45\"" "flags:32776,prototype:guid\"5d303e9d-552c0af2\"" database "${table}")
string(REPLACE "compatible_class:52,target:&arrayTarget,pins:[&row,&col],pouts:[&cell]," "" database "${database}")
native_tree(database)
require_text("${v8}.database.readable.nmf" [=[check.out["True"] -> yes;]=])
if(DISPATCH_TEST)
    foreach(which IN ITEMS table redirected_graph missing_cell)
        execute_process(COMMAND "${DISPATCH_TEST}" "${DATA_DIR}" "${v8}.${which}.nmo" original
                        "${v8}.${which}.readable.rebuilt" RESULT_VARIABLE result OUTPUT_VARIABLE trace)
        if(which STREQUAL "missing_cell")
            set(expected_edge 21)
        else()
            set(expected_edge 20)
        endif()
        if(NOT result EQUAL 0 OR NOT trace MATCHES "edge ${expected_edge}\n" OR NOT trace MATCHES "clean=1")
            message(FATAL_ERROR "Original dispatch failed: ${which} ${trace}")
        endif()
    endforeach()
    execute_process(COMMAND "${DISPATCH_TEST}" "${DATA_DIR}" "${v8}.table.nmo" original
                    "${v8}.table.redirected.nmo" RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
    if(NOT result EQUAL 1 OR NOT diagnostic MATCHES "original script")
        message(FATAL_ERROR "Missed selector activation change: ${diagnostic}")
    endif()

    # Keep the entry graph identical. A changed cell in the dependency
    # must be detected even when both engines follow the same links.
    set(host [=[
object level: DataArray {
    name:"CurrentLevel";
    columns:[{name:"Level",type:int},{name:"ActiveBall",type:Object},{name:"Ball_Pos_Frame",type:Object}];
    rows:[[1,none,none]];
}
object ball: Entity3D { name:"Ball_Wood"; }
object position: Entity3D { name:"Ball_Pos_Frame"; }
object groups: DataArray { name:"DepthTestGroups"; columns:[{name:"Groupname",type:str}]; rows:[]; }
]=])
    string(REPLACE "[1,none,none]" "[2,none,none]" changed_host "${host}")
    string(REPLACE "name:\"Ball_Wood\";" "name:\"Ball_Wood\"; local_position:vec3(3,0,0);"
           moved_host "${host}")
    foreach(which IN ITEMS host changed_host moved_host)
        file(WRITE "${v8}.${which}.nmf" "${${which}}")
        run(0 "" compile --new "${v8}.${which}.nmf" -o "${v8}.${which}.nmo")
        execute_process(COMMAND "${DISPATCH_TEST}" "${DATA_DIR}" project hosted
                        table.nmo "${v8}.table.nmo" "${v8}.table.readable.rebuilt"
                        dependency.nmo "${v8}.host.nmo" "${v8}.${which}.nmo"
                        RESULT_VARIABLE result OUTPUT_VARIABLE trace ERROR_VARIABLE diagnostic)
        if(which STREQUAL "host")
            if(NOT result EQUAL 0 OR NOT trace MATCHES "module 1\n" OR NOT trace MATCHES "pulse 0 20 3\n"
                    OR NOT trace MATCHES "frames=16 .*errors=0 missing=0 unresolved=0")
                message(FATAL_ERROR "Hosted dispatch failed: ${trace} ${diagnostic}")
            endif()
        elseif(NOT result EQUAL 1 OR NOT diagnostic MATCHES "state mismatch 1/")
            message(FATAL_ERROR "Missed ${which} dependency change: ${trace} ${diagnostic}")
        endif()
    endforeach()
endif()

# A multi-section contract starts each section at a named field. Rebuilding
# must recalculate references after variable-length strings, including NULL.
foreach(version IN ITEMS 8 9)
    set(file "${v8}.control-${version}")
    set(control_schema "@[class:149, format:${version}, section:{caption:7,axis:9,rootGroup:12}]
extern class Control: Object {
    caption: str; fallback: str; hint: str; plugin: guid;
    axis: vec2; bounds: vec4;
    rootGroup: Group; peers: Objects;
}")
    set(control_data [=[
object hud: Control {
    id:55; name:"HUD"; caption:"选项AB"; fallback:none; hint:""; plugin:guid"00112233-aabbccdd";
    axis:[1,2]; bounds:[-1,0,1,2]; rootGroup:&host; peers:[none,&host];
}
]=])
    string(REPLACE "max_id:54" "max_id:60" control_graph "${tree}")
    string(REPLACE "format:8" "format:${version}" control_graph "${control_graph}")
    set(source "${control_schema}\n${control_graph}\n${control_data}")
    file(WRITE "${file}.nmf" "${source}")
    file(WRITE "${SCRATCH}/plugin-lib/control.nmf" "${control_schema}")
    run(0 "" compile --new "${file}.nmf" -o "${file}.nmo")
    readable("${file}.nmo" "${file}.detached" --lift --import control)
    foreach(fragment IN ITEMS "caption: \"选项AB\";" "fallback: none;" "hint: \"\";" "plugin: guid\"00112233-aabbccdd\";"
            "axis: [1.0, 2.0];" "bounds: [-1.0, 0.0, 1.0, 2.0];" "rootGroup: &host;" "peers: [none, &host];")
        require_text("${file}.detached.nmf" "${fragment}")
    endforeach()
    file(WRITE "${file}.patch.nmf" "${control_schema}\noverlay Update for object(\"HUD\") {
        set caption = \"longer caption\"; set axis[1] = -8; set peers[0] = object(\"Host\");
    }")
    run(0 "" compile "${file}.patch.nmf" "${file}.nmo" -o "${file}.edited.nmo")
    string(REPLACE "选项AB" "longer caption" changed "${source}")
    string(REPLACE "axis:[1,2]" "axis:[1,-8]" changed "${changed}")
    string(REPLACE "peers:[none" "peers:[&host" changed "${changed}")
    file(WRITE "${file}.direct.nmf" "${changed}")
    run(0 "" compile --new "${file}.direct.nmf" -o "${file}.direct.nmo")
    same("${file}.edited.nmo" "${file}.direct.nmo")
    foreach(tags IN ITEMS "axis:9" "caption:7,axis:7" "caption:7,absent:3" "caption:7,axis:-1" "caption:7,axis:9,hint:8")
        string(REPLACE "caption:7,axis:9,rootGroup:12" "${tags}" invalid "${source}")
        reject("${invalid}" "Invalid plugin field contract")
    endforeach()
    string(REPLACE "axis:[1,2]" "axis:[1]" invalid "${source}")
    reject("${invalid}" "Invalid or missing plugin field 'axis'")
    string(REPLACE "axis:9" "hint:9" wrong "${control_schema}")
    file(WRITE "${SCRATCH}/plugin-lib/wrong.nmf" "${wrong}")
    run(2 "incompatible plugin contract" --library "${SCRATCH}/plugin-lib" decompile --objects --import wrong
        "${file}.nmo" -o "${file}.wrong.nmf")
endforeach()
