# NeMoFlow

**Object Graph & Behavior Language**

NeMoFlow is a statically typed, compositional language for describing,
synthesizing, analyzing, and transforming object graphs and their behavior.
Virtools is its first target.

The current toolchain focuses on Virtools behavior graphs. A `.nmf` file can
combine native connections, reusable blocks, pure source operations, pulse
handlers, and timed state machines. The file adapter can build a standalone
`.nms` file with one or more scripts, export an existing graph for exact structural checking, or edit
a managed region in an existing `.cmo` or `.nmo` file.

The libnmo file adapter can also build a document from native object
declarations, shared resources, scene memberships and hosted scripts.
See [the two-scene example](examples/document.nmf) and
[the object model tests](tests/file_document_model.cmake).
See the [behavior and resource syntax](docs/syntax-proposal/handwritten/README.md).
Use `block` for reusable graphs, `script Name { … }` for a standalone root and
`script Name for &host { … }` to attach it to an object. Apply edits with
`overlay Name for …`. Keep each source set with the compiler, declarations,
original files, maps and patches that produced it.

## Build NeMoFlow

The CLI and library API implement revision 0.5 of the
[NeMoFlow language](docs/syntax-proposal/handwritten/README.md). A source tree
such as BallanceSource builds only with tools of the revision it names.
Run `nemoflow --revision` and `nemoflow-unit --revision` to check both tools.
Use bare arrows for pulses, named arguments for data and `on` for handlers.
See the [module rules](docs/syntax-proposal/modules/README.md) for imports and ownership.
Build with the [declarations](library/) from the same checkout.
Use `nmf::units` or `nemoflow-unit` to inspect a project, verify its
dependencies or compile an entry with an explicit project root.

`import "./objects.nmf" as World;` makes exported names available in the
current module. A document entry uses `mount "./objects.nmf" as World;`
to include those instances in the scene. Attach a script with
`script Start for &World.level { … }`. Pass storage to child graphs with
`read` or `inout`. The import itself grants no write permission.

### Verify the built game

Run `build` and `game` in BallanceSource with the same toolchain, then run the
following from NeMoFlow. It compares each lossless output byte for byte and
replays the actual maintenance build against the original game. It also checks
the traced and untraced VM against ordinary execution in both projects.

```sh
python3 -B tests/project_replay.py "$build" ../BallanceSource "$BALLANCE_DIR" "$NMO_DATA_DIR"
```

## Try NeMoFlow

Start with [`examples/merge.nmf`](examples/merge.nmf). After the script receives
`Start`, a pulse on either `Left` or `Right` can trigger `Done`. If both arrive
in the same dispatch batch, the `any` handler runs once. `Stop` ends the active
scope.

Build and check the example with CMake 3.15 or later and a C17 compiler. The
default build includes the core and workflow libraries and uses bundled yyjson.
Run these commands from the repository root in a POSIX shell.

```sh
scratch=$(mktemp -d)
cmake -S . -B "$scratch/core"
cmake --build "$scratch/core"
(cd "$scratch/core" && ctest --output-on-failure)

cmake -S examples/check-source -B "$scratch/example" \
  -DNMF_SOURCE_DIR="$PWD"
cmake --build "$scratch/example"
"$scratch/example/check-source" examples/merge.nmf "$PWD/library"
```

The last command reports one checked behavior, runs it for reference from its
source and from its step form, and synthesizes its native graph. Its second
argument is where the libraries of declarations are (see below). The
[example consumer](examples/check-source) links the matching `nmf::core`
from the source tree.

### Checking source syntax

Use `nmf_ast_parse` to read source without a host catalog or a base document.
`nmf_ast_print` writes canonical source from that tree. For example, it keeps
the parentheses in `("key").field` because `"key".field` names a graph item.
`nmf_ast_format` combines both steps. Parse and format failures report the
first diagnostic with its line and column. Document identity and host binding
are checked later.

Quote reserved names wherever you use them as declarations, types or pulse
endpoints. For example, `out "out";` pairs with `emit "out";`. A runtime
expression can read a register or data slot by its quoted name. An assignment
such as `"count total" = "input value" + 1;` keeps those names intact.
Quote each part of an order endpoint separately. Named arguments
and record keys accept either words or strings and compare by decoded name.
Use `bank[1].P` to address a generated pulse in a link, event or `emit`.
Quotes around the entire path refer to a single declaration with that exact name.

Run the [grammar tests](tests/grammar_cases.h) and the corpus from a configured
build with `ctest --test-dir "$scratch/core" -R '^nmf_(grammar_|core_corpus_)' --output-on-failure`.
These tests compare parsed trees before and after formatting, including
ordered path steps, slot overrides, link delays and saved item attributes.

### Checking source semantics

Use `nmf_program_analyze` for checks that need declarations, types and graph
connections. A pin selected by name, index or `expose` keeps one identity
within its instance. An incoming link replaces a declaration default.
An explicit instance value or a `with` override conflicts with that link.
The analyzer follows lazy reads through pins, wires and operations separately
from output publication. Writing a local ends a publication chain.

Constant expressions check names and types on both sides of `&&`, `||`
and `?:`. A skipped branch can contain `1 / 0`, but an unknown name or a
type mismatch still fails analysis.

Every managed overlay goes through expansion and static checking before
binding to a document. This includes a simple relay with only pulse ports.
The analyzer checks boundary directions, saved value types and edge selectors.

For anchored input the analyzer checks declaration IDs, visible connections
and lifted handlers. The file workflow compares saved assertions with the
original document and reports the field that differs. The decompiler derives
each graph body from that document, including disconnected nodes and bare
pulse interfaces. A `raw self` record in the input cannot override a
structural projection of a readable child graph. Native prototypes
without a source signature still need the host catalog.

The [lift tests](tests/lift_helpers.cmake) also analyze inline exports without
a base or sidecar, including handlers that call operations declared later
in the file. Run the [semantic tests](tests/semantics_test.c) with
`ctest --test-dir "$scratch/core" -R '^nmf_semantics_' --output-on-failure`.

## Libraries and file support

| Component | Provides |
| --- | --- |
| `nmf::core` | Source formatting, parsing, local imports, static `block` and `generate` expansion, and checks for types, effects, and bounds; the step form of behaviors, their reference interpreter, and native synthesis; libraries of declarations found by name (`nmf/library.h`) and generated from the original's export (`nmf/export.h`). |
| `nmf::build` | The host interface (`nmf/host.h`) and `nmf_build_script` (`nmf/build.h`), which makes a script in a host through it. |
| `nmf::workflow` | Document staging and structural comparison through an adapter interface. |
| `nmf::libnmo` and `nemoflow` | Optional Virtools file adapter and command-line tool for export, compilation, managed edits, patch replay, and recovery. |

The file adapter requires zlib and a libnmo 0.3 installation that exports
the CMake component `edit`. libnmo supplies document I/O,
edit transactions, and the building-block catalogs. Build and install it
separately, then pass its installation prefix to NeMoFlow. The core and workflow
libraries can also be consumed from a full NeMoFlow installation on their own.
[libnmo repository](https://github.com/doyaGu/libnmo)

```cmake
find_package(NeMoFlow CONFIG REQUIRED COMPONENTS core workflow)
target_link_libraries(app PRIVATE nmf::workflow)
```

To use the adapter in a C application, request `COMPONENTS libnmo` from NeMoFlow
and link `nmf::libnmo`. Pass both installation prefixes to that application.

To run registered behaviors in the libnmo engine, request `COMPONENTS libnmo_engine`
and link `nmf::libnmo_engine`. This component is available when NeMoFlow was built
with [nmo-engine](https://github.com/doyaGu/nmo-engine) installed in the same prefix
as libnmo. The tests that run graphs also need the building blocks of
[nmo-bb](https://github.com/doyaGu/nmo-bb) there.

### Embedding

Each part of the core has a public header in `include/nmf/`: `syntax.h`,
`behavior.h`, `semantics.h`, `steps.h`, `interpreter.h`, `effects.h` and `native.h`, gathered by `core.h`.
They are C17 and can be included from C++. `block_ids.h` gives the GUIDs,
names and versions of the blocks NeMoFlow knows by number: the original's
prototypes it gives a meaning to and the helper blocks it writes into a graph.
A host that runs or reads a graph NeMoFlow made needs them. A host implements
the callbacks of `host.h`; [`examples/host-cpp`](examples/host-cpp) is one
written in C++. Set each host table's `size` to `sizeof` its current type and
leave optional callbacks null when the host does not implement them. The
compiler checks required callbacks as it lowers each behavior.

To compare executions, attach an observer with `nmf_interpreter_observe`,
`nmf_runtime_observe` or `nmf_libnmo_runtime_observe`. Copy each event before
the callback returns. Leave `accept` null for passive recording. For one
checked behavior, pass its `nmf_behavior_effect_bounds` and both ordered
event arrays to `nmf_effects_verify`. Handler and temporary indices are
local to that program. A host comparing different sources must map their
interfaces before comparing events.

`nmf_script_t.features` and `nmf_report_t.native_features` combine the
`NMF_NATIVE_*` flags from every compiled behavior. A zero mask means there
was no native behavior to lower. For native behaviors the CLI JSON report
lists these features in `rtl.features`, so a script using both entities and
wall timers reports both.

NeMoFlow can also be built as part of another CMake project, without
installing it first. It then builds its libraries only; `NMF_BUILD_TESTS`,
`NMF_BUILD_CLI` and `NMF_INSTALL` turn the rest back on.

```cmake
add_subdirectory(path/to/NeMoFlow nemoflow EXCLUDE_FROM_ALL)
target_link_libraries(app PRIVATE nmf::build)
```

Both examples take `-DNMF_SOURCE_DIR=path/to/NeMoFlow` to be built this way.

### Build and try the file CLI

Run the following from the NeMoFlow repository root with checkouts of libnmo,
nmo-engine and nmo-bb beside each other. The CLI needs libnmo alone; the other
two add the engine adapter and the tests that run graphs. If you already have a
compatible installation, use its prefix in the NeMoFlow configure step.

```sh
scratch=$(mktemp -d)
for project in libnmo nmo-engine nmo-bb; do
  cmake -S "/path/to/$project" -B "$scratch/$project" -DNMO_BUILD_TESTS=OFF \
    -DNMO_USE_INSTALLED=ON -DCMAKE_PREFIX_PATH="$scratch/libnmo-install"
  cmake --build "$scratch/$project"
  cmake --install "$scratch/$project" --prefix "$scratch/libnmo-install"
done

cmake -S . -B "$scratch/files" -DNMF_WITH_LIBNMO=ON \
  -DCMAKE_PREFIX_PATH="$scratch/libnmo-install"
cmake --build "$scratch/files"
(cd "$scratch/files" && ctest --output-on-failure)

export NMO_DATA_DIR="$scratch/libnmo-install/share/libnmo/data"
export NMF_LIBRARY_DIR="$PWD/library"
export NEMOFLOW_UNIT="$scratch/files/nemoflow-unit"
export NEMOFLOW="$scratch/files/cli/nemoflow"
"$NEMOFLOW_UNIT" compile --root "$PWD" --library "$NMF_LIBRARY_DIR" \
  -o "$scratch/document.cmo" examples/document.nmf

cli="$NEMOFLOW"
"$cli" compile --new examples/merge.nmf -o "$scratch/merge.nms"
"$cli" decompile "$scratch/merge.nms" -o "$scratch/merge.level0.nmf"
"$cli" check "$scratch/merge.level0.nmf" "$scratch/merge.nms"
"$cli" compile --new examples/document.nmf -o "$scratch/world.cmo"
"$cli" decompile --objects "$scratch/world.cmo" -o "$scratch/world.nmf"
"$cli" compile --new "$scratch/world.nmf" -o "$scratch/rebuilt.cmo"
cmp "$scratch/document.cmo" "$scratch/world.cmo"
cmp "$scratch/world.cmo" "$scratch/rebuilt.cmo"
```

A single `compile --new` can build several standalone `script` roots in
source order. They share the document's saved ID map. A failure in any
root leaves the output untouched. The C entry point `nmf_build_script`
returns one graph and accepts one root. Its host can supply existing objects
for named message targets and resource bindings.

`decompile --objects` writes standalone source only after an independent
compile reproduces the entire input file byte for byte. Use ordinary
`decompile` or `decompile --lift` for anchored editing of an existing
document with unknown records, manager state or unsupported resources.

Ordinary `decompile` imports the libraries NeMoFlow comes with for the
building blocks the file uses, so its nodes read as the libraries' blocks,
such as `node Hide: Visuals.Hide;`. Name the libraries with `--import LIBRARY`
instead, which a library found only through `--library DIR` needs, or pass
`--no-import` for the form without imports. If a bundled library does not
import, the command writes that form and says which library failed.
`--objects` imports only what `--import` names, and `--records` imports
nothing.

Ordinary `decompile` declares a local in the graph that owns it. Only
that graph can use its bare name. Anchored links to other graphs, including
enclosing graphs, use a full path from the script root. For example,
`link anchor(Ready.Total) -> Total.pin[0];` and
`link anchor(Ready.Borrow.pout[0]) -> Lend.pin[0];` describe existing
connections. A parameter operation's port uses its record symbol, as in
`o_12.pin[0]`. In new source, pass each dependency explicitly with its
access role (`read` or `inout`).

When a saved parameter has no usable name, the export declares it once
with its saved type, as in
`ref "parameter": parameter<bool> = parameter(file_id: 773);`, and links
read it as `"parameter"`. A type takes the name the bundled
`types` library gives it. Check accepts any name for the same type, and a ref
without one. An `Op` node still saved as `Op` is named after its operation,
as in `node getWorldMatrix: Logics.Op;`; check still compares the saved name.
A name that a scope already has takes the next free number, in the order
the scope declares them: `Key_Event`, `Key_Event_2`, `Key_Event_3`.
Locals read as `local` lines with their values:

- int, bool and string values as literals, and a float, time or angle as
  the shortest decimal that names its saved 32-bit value, such as `4.3`,
  `250ms` or `90deg`;
- an object type as `none` or as the saved object it holds, by name when no
  other object in the file has that name and by file ID otherwise, as in
  `local "Target (Array)": Array = object("CurrentLevel");`;
- a message or attribute by its name, as in `message("Menu_Click")`, or by
  number when the file has that name more than once;
- a key by its name, as in `key("Esc")`;
- an enum by its member's name, as in `"Less than"`, and flags by theirs
  joined by ` | `, or as an integer when no names give the value back;
- several numbers with their type's name, as in `vec3(0.0, 1.0, 0.0)` or
  `"Vector 2D"(2.0, 4.0)`;
- a Registered Parameter by the word of the type it holds, as in `bool`, or
  as the bytes of that type's GUID;
- any other value of a fixed size as its bytes, as in `bytes"00000000"`, and
  a string saved in another encoding as the bytes of a `str`;
- a value kept as a chunk of its own, such as dependency options or a 2D
  curve, as `subchunk(bytes"...")`, and an entry of another manager's table,
  such as a font, by its number.

A new source can write enum and flags values by name and keys with `key()`
too. A local that gives only one pin of a native node its value, under that
pin's name and type, with nothing else reading or writing it, is written in
the node instead, and so is a value a NeMoFlow source saved for a pin, which
the file keeps under that pin's role:

```nmf
node Hide: Visuals.Hide with { pin Hierarchy = true; }
```

Detached source uses names derived from saved display names. For example,
two materials called `Coating` become `coatingMaterial` and
`coatingMaterial2`. The `name` fields keep the original strings. Matrices
are printed by row, repeated data wraps at a target width of 100 columns,
and nonzero packed colors and flags use hexadecimal. A single long string
or byte literal stays intact. Use `--objects --compact` to retain the older
indexed names and field layout. Both formats reserve script names when
allocating object symbols. References to scripts with spaces or reserved
names use quotes, as in `&"My Motion"` or `&"in"`.

In an anchored export you can change the value of a local, whether it is
written as a `local` line or in a node's `with`, and the four-byte `buffer`
fields of raw Integer and Boolean locals. This includes locals in nested
graphs and across scripts. A float takes any number, a time a duration such
as `2.5s` and an angle degrees such as `90deg`; a time or an angle without
its unit is refused, in a new source as well. Each is rounded to the 32-bit value the file stores, so
other digits for the same value change nothing, here and in the numbers of
`vec3(...)` and other types. An enum or flags value takes member names or
an integer, a key `key("A")` or its scan code, and a Registered Parameter
another type word or GUID's bytes. A string may change its
length. Several numbers take as many as their type has; bytes and a
`subchunk(bytes"...")` take others of the size the value keeps, and a
string saved as bytes others that end at their only zero byte. An object
takes `object(...)` of another object of the local's class, but not
`none`, which libnmo cannot write. A message or attribute takes another
name or number its table has, and another manager's entry another number.
A value the type cannot hold is refused, such as `2` for a bool, `1e39` for
a float, a time without a unit or a name that is no member or key; a raw
Boolean buffer must be 0 or 1. Settings, saved state and the other record
fields still assert the original document. A value may change its form, as
a scan code for `key("Esc")`: the sidecar places each record by the
statements before it, so it holds still. A sidecar from an older decompile
asks for the file to be decompiled again. The compiler validates the whole
edit before publishing the file.

A source that departs from what it was decompiled from says where a reader
finds the place: the script, the graphs down to it and the record's place
there, with what the source and the base write, as in `script Ready >
graph Inner, record 9: the source has link file_id(12) -> Pause.pin[0]
where the base has link Wait -> Pause.pin[0]`. A source from an older
decompile is told to decompile again.

### Verify a graph before publication

Use Python 3.9 or later with the build-tree CLI and its sibling
`nmf_evidence_probe`. The optional gate stages the graph in a private
directory, reopens it, repeats compilation and checks the external D6
evidence before publishing the directory. Start with a new destination.

```sh
for action in publish verify; do
  python3 -B tools/nmf_evidence.py "$action" examples/merge.nmf "$scratch/bundle" \
    --cli "$scratch/files/cli/nemoflow" --library library \
    --data-dir "$scratch/libnmo-install/share/libnmo/data" --store "$scratch/evidence"
done
```

The result is `bundle/graph.nms`. Add `--base FILE` for a managed overlay
with patch replay, or `--base FILE --bound` for an anchored source with
its original companion. Supply the same inputs and optional `--profile`
on verification. A successful check covers structural reconstruction for
that target and generation. Execution equivalence requires separate runtime
observations. Ordinary CLI output and the managed manifest format are unchanged.

### Read behavior graphs

```sh
"$cli" decompile "$scratch/merge.nms" --view -o "$scratch/merge.view.txt"
```

`decompile --view` writes a document's behavior graphs as text to read. It is
not NMF source and does not compile, it writes one file with no companion, and
it takes none of the source forms' options. Each script and graph lists its
inputs and outputs, then follows each input along its links. A node with one
output goes on at the same depth; the branches of the others go below their
outputs. The links of one output all start at once, so several of them go under
`together:`. `after N frames:` marks a delayed link, `emit` a link to an output
of the graph and `goto` a node written earlier, entered on the input it was
written for. A node written earlier and entered on another input reads as a
call on that input, such as `Physicalize on Unphysicalize(...)`; what its
outputs start stays where it was first written, which `// outputs as above`
notes when it has any. Where every branch of an
`if`, a `switch` or a node's outputs runs straight on into the same node, the
branches end there and that node follows them at the statement's depth.
Nodes that no input reaches come next, then the graphs a graph holds.

Common building blocks read as the statement they act as:

| Block | Reads as |
| --- | --- |
| `Op` | `target = operation(inputs)`, arithmetic as `a + b` |
| `Identity` | `a, b = x, y` |
| `Binary Switch`, `Test` | `if condition:` and `else:`, a comparison as `A != B` |
| `Switch On Parameter` | `switch value:`, a `case` per output labeled by its pin and `default:` for `None` |
| `Parameter Selector` | `target =` the choice for the input it is entered on |
| `Get Cell`, `Set Cell` | `if cell = Array[row, column]:` and `if Array[row, column] = value:`, which hold when the cell is there |
| `Delayer` | `wait time` |
| `Group Iterator` | `for each element in group:` |
| `Counter` | `for value from start to count:`, with `step n` when the step is not 1 |
| `Key Event`, from `On` | `watch key "Space"`, with `Pressed:` and `Released:` below |
| `Send Message` | `send message "Name" to object` |
| `Wait Message`, from `In` | `wait message "Name"` |
| `Sequencer`, when `Exit Reset` runs nothing | `switch next step of node:`, a `case` per output |
| `Sequencer` from `Reset`, when `Exit Reset` goes straight into `In` | `steps:`, a `step k:` per output, in turn |
| Other blocks with `Loop In` and `Loop Out` | `loop call:` |
| `Nop` | Nothing; its delay passes to what follows |

A node entered on another input, such as a `Key Event` on `Off`, reads as a
call. The link back to a loop's start reads `next` inside its body. A link
into the `In` of a `Sequencer` written already reads `next step`, and into
the `Reset` of one written as `steps:` reads `restart`, each with the node's
name outside its own steps; after the last step, `next step` runs the first
again. Into the `Reset` of one whose `Exit Reset` runs nothing, it reads
`reset node`. A statement that more than one way leads to ends with
`// node name`, so a `goto` can be found.

The `goto` lines left follow the graph's own shape, which a statement would
misread. Most meet a node that some but not all branches reach, often under
`together:`, where links that start at once may each run that node in the
same frame. Others go back to a node still being written, in a loop without
`Loop In` and `Loop Out` and often after a delay, or into a node written
under another of the graph's inputs. Across the 52 Ballance documents the
view writes 607 of them: 449 meetings, 118 ways back and 40 into another
input's flow.

Values read as a reader names them: enumerations and flags by the names the
`types` library gives, attributes and keys by name, saved data as `[Type]`,
and numbers, times, angles and several numbers as decompile writes them, as
`0.5`, `250ms`, `90deg` and `vec3(0.0, 1.0, 0.0)`. A local that no output writes reads as
its saved value; one that several inputs read is written once at the top of
its graph, as `const Force Value = 0.03`, and read by its name. An `Op` whose
result only the node it goes straight on to reads is written inside that
read. Another result reads as the parameter it writes, when nothing else
writes that parameter, or else by a short name made from its output or
operation, such as `cellValue` or `y`, numbered in the order the view
writes them, which the call making it shows after `=>`.

Text that is not UTF-8 reads as Windows-1252, the encoding Virtools files
usually keep; a character already in UTF-8 stays as it is, even in a string
that has both. With `--view`, `--encoding NAME` reads it in another, which
takes each string whole: UTF-8 in it is not kept apart, since a multi-byte
encoding such as GBK often has the same bytes for its own characters. The
names are the same on every system, without regard to case, dashes or
underscores: UTF-8, GBK or GB2312, GB18030, Big5, Shift_JIS, SJIS or
Windows-31J, EUC-KR, EUC-JP, KOI8-R, KOI8-U, ISO-8859-1 (Latin1), -2
(Latin2), -5, -7, -9 and -15, and `windows-NNN` or `cpNNN` for a code page.
Where systems differ, a name means Microsoft's code page, as a file written
on Windows has it: GBK is CP936 and Shift_JIS CP932. A byte sequence the
encoding does not define reads as U+FFFD, and another name, or an encoding
the system cannot convert, is refused.

#### Dispatch one pulse to several native inputs

A graph arrow connects pulse ports. A child name selects the only output
on the left or the only input on the right. Select a port explicitly when
that direction has several ports.

```nmf
start -> copy;
start -> inspect;
activation start: copy < inspect;
```

The activation declaration specifies the submission order of the immediate
destinations of one source. Their edges can be interleaved with other edges.
Priorities, the active stack and pending inputs determine when each child
runs. Use `copy.Done -> inspect;` when inspection requires a completed copy.
Delayed paths have their own countdown. Outer forks still see accesses
from all branches.

#### Reusable blocks, role banks and host effect contracts

`block`, `inline block` and nested `graph` declarations accept `float`
compile-time parameters alongside `int`, `bool` and `str`, as well as
fixed-size or variadic role banks (`object`, `script`, `read`, `write`,
`inout` and `bundle`):

```nmf
export block ConvexObject(
    object entity: Entity3D,
    object meshes[]: Mesh,
    mass: float = 1.0,
) {
    const count: int = len(meshes);
    in physicalize;
    out done;
    node body: Physicalize with {
        target Target: CK3dEntity = entity;
        pin Mass: float = mass;
        setting "Convex Count": int = count;
        generate item for i in 0..count {
            add pin ("convex " + str(i + 1)): CKMesh = meshes[i];
        }
    }
    physicalize -> body.Physicalize;
    body.Out1 -> done;
}
```

- `len(xs)` returns the compile-time length of a static list or role bank.
- Writable elements passed into `write xs[]: T` or `inout xs[]: T` keep
  explicit per-element markers at the call site, such as
  `dsts: [write d0, write d1]` or `slots: [inout s0, inout s1]`. Bundle
  banks accept either named bundle instances or inline `{ ... }` records,
  and track aliases and permissions per element and member.
- Static record presets support strict field-checked overrides with
  `{ Base with field: value, ... }`. Unknown, duplicate or type-incompatible
  override keys fail static checking. Inside `node ... with { ... }`,
  `generate` loops can emit repeated dynamic slots with computed string
  names via `add pin (expr): T = ...` or `add pout (expr): T writes ...`.
- Native `extern block` declarations carry declarative host-effect and
  cancellation contracts via `@[host_effects: [...]]` (`domain`, `access`,
  `target`, `pin`, `hierarchy`) and `@[cancel_inputs: [...]]`. When a
  targeted slot resolves statically — directly or through unwritten private
  `local` slots and nested `graph` input pins — to a single assembled `&ref`
  and any `hierarchy` pin resolves to `false` (including an omitted
  `Hierarchy = false` default such as `Show` or `Hide`), pulse conflict
  analysis isolates the effect to that specific object so disjoint targets
  commute without an `activation` order.

### Editing objects in an existing document

The [edit example](examples/document-edit.nmf) renames the platform, moves
it and changes its initial position in one of the two scenes. Run it against
the document built above.

```sh
"$cli" check examples/document-edit.nmf "$scratch/world.cmo"
"$cli" compile examples/document-edit.nmf "$scratch/world.cmo" -o "$scratch/edited.cmo"
"$cli" decompile --objects "$scratch/edited.cmo" -o "$scratch/edited.nmf"
```

All selectors in a batch refer to the original document. Use a unique
`object("name")` or a stored `object(file_id: 7)`. A stored ID anywhere in an
overlay requires the base file's SHA-256 on that overlay. The same applies
to `document()` edits of files, managers or plugin dependencies. Array
indices are zero-based unsigned integer literals. Repeated or overlapping
assignments fail together, including writes to fixed matrix elements.

Object edits take literal values, enum words, object selectors, vectors,
arrays and records. For example, `set rows[0][3] = object("lens");` stores a
reference to an existing object. In a new document the corresponding reference
uses the declared symbol `&lens`. A bare `default` is an enum value and
`"default"` is a string. The formatter preserves this distinction, the three
numeric components of `vec3(...)` and the optional `deg` suffix on `fov`.

For supported native layouts you can edit several objects at once while
preserving unknown sections. These edits include camera FOV and clipping
planes, world matrices, light range, material colors and render settings,
and scene member flags and existing initial positions. Clipping planes are
validated together after all assignments. A batch that only renames objects
or updates files and plugin dependencies can also use the lossless record
representation.

Other batches require a byte-exact `--objects` projection. The compiler
checks field types and relationships, rebuilds the document, reloads it
and verifies object identity, class and order before publishing. A verified
unchanged anchored build preserves the original container encoding, including
the saved maximum ID.

The native creation model includes `TargetCamera` and `TargetLight`, shared
entity targets, light color, kind and range, and independent material colors,
specular power, texture filters, blend factors and render flags.

An overlay batch can redirect references and delete several objects. Bind
each deletion to a stored file ID and the original SHA-256. References
within the deletion set are allowed. Incoming references from survivors
must be removed or redirected. For indexed documents with recognized
managers, the compiler verifies the complete preimage, drops the requested
declarations and regenerates table indices while retaining saved IDs.
Unknown manager layouts or surviving plugins without a verifiable ID
relocation table prevent deletion. You can also combine field edits with
whole-manager replacements by GUID. A batch cannot write the same manager
twice or combine these replacements with edits to the manager list.

### Indexed v8 and v9 documents

The [native document example](examples/native-document.nmf) shows
a graph, an indexed mesh and a shared parameter. Each object has a stored
`id` and a source symbol. Expressions like `&score` refer to the symbol.
The order of declarations controls file order. The `document` declaration
specifies the writer version, compression settings, managers and plugin
dependencies. Binary parameter values and names outside UTF-8 retain
their original bytes. The exporter rejects unsupported layouts.

Set `format: 8` or `format: 9` for the corresponding indexed layout.
For v9 the exporter first tries ordinary creation declarations, then the
indexed layout. Each candidate must independently rebuild the original bytes.

Plugin classes with IDs 94 through 255 support structured sections. The
following object contains an integer, a shared reference and a sequence
of references with a null entry.

```text
@[class: 145] extern class Widget: Object { sections: Sections; }
object widget: Widget {
    sections: [{tag: 8, words: [3, &targetA, [&targetA, none, &targetB]]}];
}
object targetA: Entity3D {}
object targetB: Entity3D {}
```

Tags and literal words are unsigned 32-bit integers. The compiler derives
section links, list lengths and relocation offsets. References bind to the
final saved IDs even when `document.objects` changes the order. Use
`set sections[0].words[2][2] = object("targetA");` in a widget overlay
to redirect the last reference. Ordinary creation also accepts a raw
`chunk` in place of `sections`. Plugin-specific field meanings and runtime
behavior require the corresponding plugin.

For a known private layout, define all fields in storage order.
For example, a library named `widgets.nmf` could contain this declaration.

```text
@[class: 145, section: 8, format: 9]
extern class Widget: Object {
    flags: uint;
    focus: Entity3D;
    peers: Objects;
}
```

Use `--library DIR decompile --objects --import widgets` to recover these
field names. The exported source contains the matched declaration and
rebuilds without the library. To edit a named field, include the declaration
with the overlay and write `set focus = object("targetB");`. The optional
`format` restricts the contract to v8 or v9. Supported fields include
`bool`, `int`, `uint`, `float`, `vec2`, `vec3`, `vec4`, `guid`, `str`, `color`, `matrix`,
native object references, `Objects`,
`ManagerInt` and `StateChunk`. A manager value stores its GUID and a uint.
A child state stores its class and sections with its own relocation tables.
Private `color` fields store four normalized binary32 components in RGBA
order. Private `matrix` fields store all 16 binary32 values in row order.
Use these types only for contracts that specify that exact layout.
For multiple sections, use `section: {caption: 7, axis: 9, rootGroup: 12}`.
Each key names the first field of a section and each value gives its tag.
A `str` stores a CK byte count and zero-terminated UTF-8 text, padded to
a word. `none` and `""` are distinct. A `guid` stores two consecutive words.
Unknown private layouts retain the generic representation when lossless.

Indexed scenes preserve member order, two initial-state slots per member,
activation flags, camera and environment. Mesh declarations can specify
`data_version` and `storage_class` independently of the document version.
The [v9 project audit](tests/document_v9_inventory.py) checks detached
rebuilds and edits that redirect every user of a shared texture before
removing it.

To edit pulse flow in a standalone document, combine `--objects` and
`--lift`. Rebuild in a directory containing just the generated source.

```sh
mkdir -p standalone
"$cli" decompile --objects --lift input.nmo -o standalone/scene.nmf
"$cli" compile --new standalone/scene.nmf -o scene.nmo
```

Hosted `script` declarations contain nested `graph` and native `node`
declarations. The exporter resolves unique prototype names through the host
catalog. Use arrows for pulses and named arguments for data dependencies.
A `node` owns a native computation and `writes` publishes its output. A `wire`
pulls a value on demand. Inside an `on` handler, `let` captures one value
and `emit` sends a pulse.

When declaration order reproduces the original document, the exporter can
put each file ID on its declaration. For example, these fragments come
from two separate v8 documents. Each file also declares its host object
and document settings.

```nmf
@[id: 20]
script Pass for world {
    @[id: 23] in Start;
    @[id: 26] out Finish;
    @[id: 39] link delayFinish = Start -> Finish { current_delay: 2, initial_delay: 7 };
}
```

Edit the two signed 16-bit delays on the link itself. Its file ID stays
39 even if you rename the link.

```nmf
@[id: 2]
script Compute for host {
    @[id: 3] in Run;
    @[id: 4] node n: "Bezier Progression" {
        @[id: 5] in trigger;
    }
    on Run as action_1 {
        emit n.in["trigger"];
    }
}
```

The node body lists its exact pulse slots in order. Here it has just one
input. Rebuilding requires the matching prototype catalog for the node's
version and flags. The compiler allocates the handler's internal objects.

In this form, give every hosted script, graph, node, pulse port and
explicit link a unique nonzero 32-bit unsigned ID. Ordinary objects share
that ID space. Declaration order determines file order. IDs can have gaps.

### Keeping editor drawings and file order

A hosted graph can save objects in a different order from its declarations.
The compiler uses the resolved prototype for standard pulse labels and
private parameter lanes. An ordinary node needs no `persist` attribute
when its private records and the node itself take the consecutive IDs
after the previous sibling, with one record per prototype slot.

For other instances, `persist` records the differences. This timer owns
five preceding objects. The graph also refers to its input's constant,
so the input keeps its name.

```nmf
@[persist: {id: 84, pack: 5, slots: {pins: [&timeToWaitInput]}}]
node delayer: Delayer with { pin "Time to Wait": Time = 1000ms; }
```

- `slots` identifies parameters that are declared separately, shared,
  named by expressions or saved in a different lane order. An empty
  list overrides a prototype lane. A pulse may give just its name when
  packed, or just its ID when the prototype supplies its label.
- A graph normally allocates links, inputs, outputs and finally the graph
  in consecutive ID order. In that case the port names and executable
  statements suffice. For exceptions, `edges` lists link IDs in activation
  order. A consecutive sequence can use `edges: {first: 3177, count: 28}`.
  Each connected pair consumes one ID, including each step of a chain
  and each destination of a fan-out. Statements determine endpoints,
  delays and activation order.
- `document.id_ranges` defaults to IDs 1 through `max_id` in order. For
  a dense file, list just the run starts in **file order**. Each run ends
  before the next numerically higher start or at `max_id`. For example,
  `[4, 2, 1, 5]` with `max_id: 8` saves 4, 2, 3, 1, 5, 6, 7, 8. Sparse
  files give inclusive ranges such as `[[10, 12], [5, 6]]`. The compiler
  checks every reconstructed ID and rejects overlaps or unclaimed objects.
- `document.editor` places boxes by ID, for example
  `{id: 115, position: [2040, 680], size: [40, 20]}`. Detailed `drawings`
  preserve bend points, styles, shared objects and comments. For example,
  `{link: {ref: 39}, points: [[67, 18]]}` draws link 39 with a bend.
  Reconnecting the link updates both endpoints unless a drawing overrides
  them explicitly. A lone ID saves an empty drawing section.
  `empty_drawings: true` saves one for every unlisted node.

The exporter accepts a projection only after an independent byte comparison.
For explicit route replacements, use `decompile --objects --lift --bindings`
to request the edit groups and their member IDs. That view also serves
as the fallback for layouts the shorter forms cannot reproduce. Keep its
`instance` references in sync when renaming declarations. The two declaration
forms cannot be mixed with `script_bindings`, `object_order` or document
`layout`.

For a standalone source file with fresh script identities, use the
default, readable output of the lift as input to the converter.

```sh
"$cli" decompile --objects --lift Menu.nmo -o lifted.nmf
python3 tools/nmf_unbind.py lifted.nmf -o Menu.nmf
verified_order=$("$NEMOFLOW_UNIT" native-order --root . --library library Menu.nmf)
"$NEMOFLOW_UNIT" compile --root . --library library --native-order "$verified_order" -o rebuilt.nmo Menu.nmf
"$NEMOFLOW_UNIT" audit --root . --library library Menu.nmf
```

The converter reads the canonical export before hand edits. It removes file
order, editor layout and unused parameters, declares immediate forks with
`activation` in physical submission order, keeps visit delays, and declares
shared storage in the owning graph. When a graph depends on native scheduling,
`native-order` derives the schedule witness either from an existing binary
(`nemoflow-unit native-order Menu.nmo`) or directly from a linked unit plan
(`nemoflow-unit native-order --root . --library library Menu.nmf`). The
compiler verifies the witness before publishing; changes to topology require
new evidence. Public names such as
`@[name: "Gameplay_Init"] script gameplayInit for &allGameplay` survive
source renaming. Particle emitters also use their public names for seeds.

`nemoflow-unit audit` emits an `audit-v1` report over the linked unit tree:

- `activation`: classifies each explicit `activation` contract as `REQUIRED`
  (a proven data or host-effect dependency), `OPAQUE` (an unannotated native
  prototype), or `COMMUTATIVE` (every reachable pair commutes and the
  ordering constraint can be removed).
- `inout`: reports `inout` formals that are never read (`NARROW_WRITE`),
  never written (`NARROW_READ`), or `UNUSED` across all specializations.
- `pout-snapshot`: flags `pout` ports read across pulse boundaries without
  guaranteed fresh publication (`LIVE` vs `DOMINATED` or `UNREFERENCED`).

This mode targets execution equivalence. New scripts receive fresh IDs.
In `format: 8` documents the compiler retains declared object IDs and
registers script dependencies before their consumers; even when newly
synthesized behaviors, links and parameters push the total object count past
`document.max_id`, declared objects keep their positions while generated
records register in graph traversal order. Keep the bound export to
reproduce the original file bytes, including the editor layout.

By default, the exporter starts with the graph inputs and follows pulse
connections to the next nodes. The physical order of outgoing links stays
intact. Short port lists and single relays fit on one line where possible.
For example, this excerpt starts a nested graph and forwards its pulse.

```nmf
graph inner {
    in enter_;

    node notify: virtools."Bezier Progression" { in trigger; }

    enter_ -> notify.in["trigger"];
}
```

In an event, the call names `any`, `all`, `message`, `rise`, `fall` and
`change`, and both parts of `lifecycle.start` and `lifecycle.stop`, may be
quoted. The formatter prints these names bare. For example, `"any"(Go, More)`
means `any(Go, More)`, while `"any"` alone names a single pulse.

A switch lists the saved integer labels in port order. In this excerpt
from the main menu, row zero activates the first button. An unmatched
value reaches the unconnected default output.

```nmf
switchOnParameterActiveRow -> {
    case 0 -> button1Pressed;
    case 1 -> button2Pressed;
    case 2 -> button3Pressed;
    case 3 -> button4Pressed;
    case 4 -> button5Pressed;
    default -> _;
}
```

For a generic `Show` or `Hide` node, the exporter uses the referenced
object, a constant lookup or the role of the input supplying the target.
For example, `getSkyLayer`, `showSkyLayer` and `hideSkyLayer` describe a
lookup and its two consumers. If another parameter writes the lookup key,
the initial string is insufficient to identify the object. A named output
or shared input can still describe the role, as in `hideButton`. Custom node
names and the original bindings survive the round trip.

Native parameter selectors in lifted assignments, comparisons and switches
use the saved input name when it is unique on that node. For example,
`add.pin["Left"] + add.pin["Right"]` selects the two operands in order.
The names are case-sensitive. A quoted `"1"` selects a name, while `1`
selects the second operand. Unnamed, repeated or undecodable names retain
numeric indices. The compact form always uses indices.

You can add a new `script` on an existing host or replace a dispatch body
with ordinary handler code. Both use the standalone script compiler.
In indexed documents, use `notify.in["trigger"]` to select the input
named `trigger`. A bare word in brackets denotes a constant expression.
For `in "start now";`,
write `emit notify.in["start now"];`. Rename the declaration and all
its uses together. Numeric selectors count from zero within a lane.
`notify.in["0"]` looks for a port named `0`, while `notify.in[0]` selects
the first input. A single event list cannot count one port twice by
mixing names and ordinals.

To run behavior code, replace the forwarding line with
`on enter_ as whenEnter { let n = 3; if n > 1 { emit notify.in["trigger"]; } }`.
The compiled handler reuses
the native child port. On subsequent export, the handler appears in the
form recognized from the resulting native graph. See the
[document model](docs/object-model.md) for limits and verification.

For standalone reconstruction at the record level, use
`"$cli" decompile --records input.cmo -o records.nmf` followed by
`"$cli" compile --new records.nmf -o rebuilt.cmo`. This preserves native
chunks per object and manager, plugin dependencies, and included files.
The compiler rebuilds offsets, compressed sections and checksums.
Use [the standalone check](tests/document_standalone.py) with
`--root DIR --cli PATH --data-dir DIR --library library --dispatch PATH` to
compare the unbound graphs, physical link order and script execution.
For the retail Ballance corpus, add `--retail` to require the specific
diagnostics when the native tables are simply dropped. Add `--project`
to replay menu settings and gameplay with all documents rebuilt. It
compares activation, execution, immediate and delayed links in sequence,
messages and player data across the two builds. The test checks the precise
conflict diagnostic before rebuilding with each verified schedule.

Run the [document audit](tests/document_inventory.py) with a local corpus to
verify independent object, script and record exports and check manager updates.
For the local Ballance tree, add
`--dispatch "$build/tests/test_nmf_document_dispatch" --project`. This compares
individual script entries, startup, all 13 level transitions and hosted scripts
with level dependencies. Each level run must enter gameplay, pause and resume.
The two engines load separate copies of the documents, share read-only media
and simulate progress in memory. Level 13 uses a simulated 3D pick. The audit
compares per-frame events, state, visibility and world matrices and checks
failed lookups against the groups declared by each level.

The [interaction replays](tests/document_replay.py) exercise the menus,
pause and resume, checkpoints, scoring, respawns, retry, level restart,
exit to the menu and the transition from level 2 to level 3. For the tutorial
and level 2, the host places the active ball at exported object positions.
The saved scripts handle proximity tests and the resulting state changes.
The tutorial checks the exact transitions from chapter 0 through 10, plus
separate skip and timeout paths. Other replays hold keys across frames,
wait through the credits and score animation, and confirm exit from the game.
Two runs set the saved `GameSettings` flags `Debug?` and `Godmode?` separately
in memory. The debug run needs an nmo-bb build that accepts the single-output
`Create System Font` in `base.cmo`.
Each engine reads a temporary database copy. Every save must match byte for
byte, and a fresh engine pair must recover the options and top ten scores.
The audit checks the frame and inputs of the saved graphs' sky-related
errors separately for each transition. After level 2 unloads, failed group
lookups are checked against the declarations in level 3.
These fixtures expect the local starting profile with full volume, clouds
enabled and room for a 2,057-point score in the level 2 rankings.

The additional host cases exercise the tutorial ramp and fall, releasing
held keys after a menu change, wood and paper ball contacts, respawn and
the seven checkpoints in level 12. The physics provider supplies samples to
the saved listeners. Database variants cover a 12-level profile, an incomplete
extension and a refused upgrade. The upgrade must preserve existing tables
byte for byte. The three-level profile expects exactly five missing sky
textures on each side. The original database stays read-only.

The report lists handler coverage by file, paired native errors and the sites
that still lack a successful execution. With `--project`, the audit writes
`<report-stem>-handlers.tsv` beside the report. It freezes coverage from the
original suite before running the extra inputs. Each previously unobserved
handler gets one row with its lifted source location, trigger, saved links,
observed links and matching replays. One hit counts the handler once, even
when it has several inputs or branches.

`<report-stem>-handlers-probes.tsv` records the next set of previously unseen
handlers. It distinguishes new project replays from isolated graph tests.
Each isolated test builds fresh engines from the original document and the
first independent compilation of its lifted source. It supplies graph inputs
or calls the upstream block with staged host state. Both sides must emit the
expected saved link and agree on the trace and saved objects' state. The
test never activates the producer's output or calls the destination directly.
The dispatch executable requires nmo-engine with `nmo_engine_set_io_active`.
The headless checks do not verify rendering or a full playthrough.

`<report-stem>-handlers-returns.tsv` lists one row per original block error,
including repeated calls in the same handler. The audit reproduces each
error in order, then repeats the entry in fresh engines with the missing
host values. If a companion is needed, each side loads its own copy of the
corresponding original or rebuilt document. The previous failing blocks
must execute again. A missing sound or texture must still take the failure
exit with a valid target. The missing `Gravity` test requires the specific
parameter error from `TT GetEnvironmentVariable`. The corresponding success
exits are checked separately with real media or a populated environment.
`<report-stem>-handlers-project.tsv` follows the isolated cases back to
`base.cmo`. Each row identifies the source handler and its saved trigger.
For a hit, it names the first matching replay and records the link and frame.
For a miss, it describes the outstanding condition. The audit checks for
unconnected inputs against the original BehaviorLink destinations, including
delayed links. It excludes nested branch links and runtime copies from the
new hits. The earlier three tables keep their original coverage boundaries.

The additional runs include tutorial pauses, key releases across menu
transitions, a refused score update, missing media, material-specific
collisions, and timed level obstacles. The sound host exposes the members
of `All_Musicfiles` as `Music` and sends messages to `All_Sound`.
The report separates that host fixture and the startup failures from runs
that reach the player menus. None of these runs calls a subgraph directly.

Run `python3 -B tests/test_document_inventory.py` to check the trace
diagnostics without the game files.

The CLI uses the building-block catalogs installed by libnmo. Set `--data-dir`
or `NMO_DATA_DIR` to select a catalog directory.

Sources see the original's parameter types and building blocks through
libraries of declarations: the standard declaration, `types`, and one library
per DLL (`import Logics as L;`). They are generated from libnmo's export into
`library/` and installed in `share/nemoflow/library`. Each `--library DIR` adds an explicit root. When given,
these roots form the entire library set, including `standard.nmf`.
A library ID must occur in exactly one root. With no explicit roots the CLI
uses `NMF_LIBRARY_DIR` or the bundled library. To regenerate them:
`nemoflow library generate --from path/to/libnmo/data -o library`. On Windows, add libnmo's `bin`
directory to `PATH` when using a shared build.

The exported `merge.level0.nmf` describes the saved graph structure and is bound
to the base file for structural round-trip checking. Runtime compatibility depends
on the building blocks and the host. The compiler checks required catalog
signatures before it writes a graph.

Use `nemoflow decompile GRAPH --lift -o lifted.nmf` to read verified Boolean
operations, signed integer comparisons, and range-proven integer arithmetic as
lazy `wire` expressions. Arithmetic lifting checks every reachable operand
range for overflow and zero divisors. It reads the initial values of private
literal slots only after verifying that their references permit direct reads.
The compiler's division, multiplication, and subtraction pattern can lift to
`%` when the repeated operands share their source and the quotient fits.
Independently referenced helpers remain visible. Wires can also lift through
bound graph inputs. The expression keeps the input reference, and the safety
proof follows its shared-source chain. Lifted `&&` and `||` preserve operand
order, which determines which sources the runtime reads.
The libnmo conditional pattern lifts to `condition ? yes : no` when the
branch helper is private and all operands pass the same pull proof. An
additional reader of the helper keeps the conditional in its structural form.
The export keeps the original operation IDs and base digest. Compiling the
unchanged view against its base reuses the saved graph. The compiler checks
expressions in the anchored view as base assertions. Operations with unproven
dependencies or extra output destinations retain their structural representation.

For a script consisting of an immediate chain of scalar `Identity` blocks,
`--lift` can express the public output copies as sequential assignments and
emit the completion pulse after the last copy. A chain that first captures
every `int` or `bool` value in distinct private storage, then writes each
public destination once in capture order, can lift to an `update` block. The
original graph is kept as raw provenance for same-base replays. The lifted
script body can also be compiled as standalone source.

`--lift` can recover `if` statements from closed, immediate control diamonds
with a Binary Switch or an exact Boolean equality or inequality Test.
Diamonds can be nested or sequential. Each join separates the two exclusive
arms from their shared continuation, which preserves the order of assignments
and condition reads. A Nop join can use distinct inputs for its two arms.

`--lift` can recover module-level `frame` and `message` handlers in standalone
scripts, including pulse emission and sequential assignments involving `int`
or `bool` ports, registers, and literals. Nested and sequential `if` statements
can test Boolean slots, negation, equality and inequality, or signed integer
comparisons. Compound `&&` and `||` conditions preserve short-circuit reads.
Comparisons in conditions and assignments can use checked integer arithmetic,
with its left-to-right sampling and fault paths preserved.
Straight and conditional `update` blocks lift when the graph completes every
selected sample before writing back and commits each destination in the order
of its last assignment. Checked integer samples preserve the fault path.
The lift can also recover Boolean and integer writes whose literal samples
were folded into the commit phase.
The pass verifies that both arms reach their shared continuation. It then
rebuilds the native graph to verify dispatch order, register initialization,
message re-arming, frame gating, and lifecycle cancellation. The export includes
an explicit `order` when needed to preserve dispatch or to validate shared
reads and writes.
The export keeps the original graph as raw provenance and leaves one-shot
`Wait Message` blocks in their native form. The same pass also
recognizes multiple subscriptions and message-driven state machines, as
described below.

Bind a native target through a named argument. To delay a pulse, name the
path when it needs an independent identity, for example
`Start -> Done delay visits(2) as queued;`. Each parallel path has its
own identity. The exact saved form preserves current and initial delay
separately, including a partially elapsed countdown. In standalone scripts
and managed regions `pulse Relay;` declares a local endpoint.

Handlers can send to it with `emit Relay;` and receive it with `on Relay as Received`.
Local pulses also work in `any(...)` and `all(...)` events.
Use `expose child.pin[0] as pin Input;` or `expose child.pout[0] as pout Result;`
to list the child's existing parameter on the parent graph in a standalone script
or a managed region. Exposed parameters follow the graph's own ports in each
data lane and keep their original owners and file IDs. Links can use their source aliases.
The six `int` comparisons use exact native parameter-operation signatures.
Checked `int` arithmetic guards overflow and division by zero before pulling an
unsafe native operation.
Native handlers support bounded integer `for` ranges, including descending and
inclusive ranges. Each entry samples the start, end, and step once, in order.
The step needs a provable nonzero sign and each range at most 8000 iterations.
A bound read at run time needs a limit: a conditional on the endpoint itself,
such as `0..(n > 200 ? 200 : n)`, or a guard on the `let` that the range names.
Nested ranges and their bodies count against the generated graph's budget.
Handlers can read linked `time` inputs such as `pin Delay: time = 6ms;`.
Each read captures the current value once and faults on NaN or infinity.
Changing the input affects later registrations. A failed registration leaves
the pending timer and its captured arguments in place.
Handlers in standalone scripts and managed regions can read and assign their own
`int` and `bool` data outputs.
For example, `Result = Amount + 1;` publishes the new `pout Result: int` value
after the right-hand side succeeds. Use `emit` to send a control pulse.
Integer outputs also support checked compound assignments such as `Result += 1;`.
An `update` block can mix plain assignments to registers and data outputs. It samples
all selected right-hand sides before committing the last assignment to each destination,
in execution order. A sampling error leaves all destinations in the block unchanged.
Declare a lazy data source with `wire Ready: bool = Count >= 3;` and connect it
to a declared input with `pin ready: bool from Ready;`. Wires in standalone and managed graphs accept
`int` and `bool` literals and data sources, comparisons, and boolean operators `!`, `&&`, and `||`.
Each input read evaluates its dependency chain with the current values.
Integer `+`, `-`, `*`, `/`, `%` and unary negation are available when their input
ranges prove every result fits in `int32` and every divisor is nonzero. For
example, `(Count / 2) + 1` is safe for every `int` value of `Count`.
Remainder uses division truncated toward zero, so `-7 % 3` is `-1` and
`7 % -3` is `1`. The range check also covers the quotient, including
the overflow at `INT32_MIN % -1`.
The compiler checks both operands of `&&` and `||`. At runtime, `&&` reads the
right operand only when the left is true, and `||` reads it only when the left
is false.

Use `--target nmo-ext --profile libnmo-wire-v1` when compiling or replaying a
`wire` that uses `condition ? a : b`. The condition must be `bool`, and the
branches must share type `int` or `bool`. Each evaluation reads the condition
once and pulls only the selected branch. This profile requires libnmo's lazy
selection operations.

### Connect pulses and handle events

`lookup.Found -> panel.open;` connects existing ports. A chain shares its
intermediate nodes. Use explicit labels such as `button."Mouse Down"` or
a numeric port if labels repeat.

For a child with several numbered ports, give them names in its `with`
block. These aliases are local to one direction on that child. They
preserve the original slot labels, saved activation and link order.

```nmf
node steering: "Binary Memory" with {
    in "In 0" as enable;
    in "In 1" as disable;
    out "Out 0" as enabled;
}
landed -> steering.enable;
steering.enabled -> readKeys;
```

Use `on` for a handler. The optional `as` name lets other declarations
refer to the handler, for example in an `order` constraint.

```nmf
script Score {
    in Start;
    in Stop;
    in Award;
    out Reached;
    lifecycle(start: Start, stop: Stop);
    reg lives: int = 2;
    reg score: int = 0;

    on Award {
        let bonus = lives * 100;
        score += bonus;
        if score >= 1000 { emit Reached; }
    }
}
```

Handlers follow lifecycle, batching and checked arithmetic rules. Direct
paths propagate pulses without entering a handler.

### Receive several messages

A module or state can wait for multiple message types and receivers. Handlers
in the same scope that listen for the same message on the same receiver share
one wait. Each delivery wakes all matching active scopes. A transition drops
the remaining events of the old activation, including a transition back to
the same state.

Stock `Wait Message` blocks suffice for mutually exclusive waits, a shared
delivery, or an explicit event `order`. When distinct deliveries can race and
there is no event order, compile and replay with
`--target nmo-ext --profile libnmo-message-v1`. This includes the wire profile
and adds a ticketed inbox that preserves manager delivery order. A delivery
ties its handlers in declaration order. See [two competing transitions](tests/messages/arrival.nmf)
and [the same choice with explicit order](tests/messages/ordered-waits.nmf).

For embedded hosts, register the prototype with
`nmf_libnmo_register_message_inbox(ctx)` and the executor with
`nmf_libnmo_engine_register_message_inbox(engine)`. The engine owns one-shot
tickets and their cancellation. Each batch runs a single copy of the handler
graph for each distinct delivery.

With `--lift`, standalone scripts can recover multiple `on` handlers,
`fsm` declarations, initial states, `goto` and event order. The reader follows
ready slots, re-arm links and state transitions. It emits the candidate only
when a fresh build matches every saved object record. If the graph omitted a
handler name, the reader chooses a free name such as `received_1`. An explicit
order can be a linearization of the original constraints. The arrival-ordered
inbox keeps its implicit ordering.

The `events.v15` projection follows lifecycle and pulse gates, edge samples,
state entry and exit, and timer registration, cancellation and firing. It
recovers `frames`, `time` and `wall` callbacks with their captured arguments.
It also recognizes bounded `for` loops from repeated tests and progressions
of folded index values. Every candidate goes through printing, parsing,
binding and compilation in a fresh document before the object comparison.

It also recognizes `case` over an integer or boolean,
grouped labels, shared continuations and early `return` paths. It follows
private `Nop` and `NeMoFlow Check Int v1` instances back to synchronous
`call` statements, preserving the order of argument reads. It can recover
internal `pulse` declarations, links and their delays, and `emit` and `on`
endpoints. A relay and a user-declared Nop can have the same native form.
Unused pulses can disappear entirely.

The reader follows lazy wire dependencies from
connected inputs, preserves block identities and string output defaults,
and reconstructs checked expressions and staged updates. When inlining
left argument captures that must run even if the result is unused, the
exporter can generate source `operation` definitions after the script.
Keep those definitions when compiling the detached file. Their names and
signatures describe the surviving computation. Inlining can erase the
original overloads, aliases and names.

All 84 standalone tests rebuild byte for byte on the first independent
compile. These include 53 host-independent scenarios, 27 variants, two
additional corpus programs and two integer boundary tests. After removing
only the sidecar digest, each export begins with `script` and needs no
attributes, imports or base file. Both the inline and registered engines
run every recovered program against the original interpreter trace.
See the [scenario breakdown](tests/libnmo-corpus.md).

The reader keeps folded stores literal. For example, a saved
integer `4` comes back as `n = 4;` and an inversion uses `!b`. A local
can supply a common Boolean constant to both a short-circuit expression
and an `update` assignment. Loop bounds and operation arguments can also
have ordinary local bindings. Every candidate must compile anew and
match every saved native record.

A local such as `let condition = true && b;` can be renamed along with
its uses without changing the file. For short-circuit results used directly
by a branch or assignment, the native compiler derives private labels from
the pre-fold control flow and the order of definitions and stores. Labels
do not change runtime storage or evaluation order.

The protocol regression builds a second copy of every detached program
after renaming its local bindings, loop indices and generated timer and
operation parameters. Both copies must reproduce the original file on
the first build and agree with the original interpreter in both runtimes.

A compiler can erase a local name, an empty loop, or the cause of a constant
fault. The recovered program can therefore use generated names, equivalent
bounds, or a checked expression such as `1 / 0` for an unconditional
arithmetic fault. When the rebuilt objects differ, the exporter keeps
the underlying graph. To build an independent script from a verified
standalone projection, remove its leading raw sidecar comment and compile
with `--new` and the same target profile.
See the [protocol roundtrip tests](tests/file_protocol_lift.cmake).

For managed files, `--lift` can also show a region's graph body, including
messages, timers, loops, edge events and state machines with host bindings.
It also recovers `if let Ok` and `if let Err` for DataArray results and
calls that reference a host entity. These require a host with the declared
objects when compiling and running the extracted script. The reader replays the committed
ledger against its original document and verifies the complete result before
using the recorded region source. The graph's `region_lift` anchor binds
that body to its owner and file ID. A changed assertion fails the check.
Keep the committed file group together. A loose file without that evidence
retains the structural export. See the [roundtrip and execution tests](tests/file_message_lift.cmake).

### Access a saved DataArray

Use `--target nmo-ext --profile libnmo-sync-v3` when compiling a managed overlay
that declares an `extern array`. The target must be a uniquely named DataArray
in the base file, and each declared column must be a uniquely named `int` column.
The generated graph checks the saved column signature on every access. Negative
or out-of-range rows return `Err(NotFound)`. A missing target, changed column
signature, or engine error stops the current handler.

An embedding application enables this lowering with
`nmf_libnmo_register_array_cells` and installs the native handlers with
`nmf_libnmo_engine_register_array_cells` before starting the libnmo engine.

### Bind a table view and call host operations

Use `--target nmo-ext --profile libnmo-sync-v3` for checked table operations.
A schema gives each field a physical ordinal and a representation. Two
separately declared schemas remain distinct even if every field matches.

```nmf
import Rows as R;

export schema Current for DataArray {
    number: int at 0;
    points: int at 5;
}

export action score(read current: Current) -> int rejects {
    let count = call R.count(table: current);
    if count == 0 { reject; }
    let points = fetch(current[0].points) else { reject; }
    return points;
}

script Demo {
    in go;
    local slot: CKDataArray = none;
    view read current: Current = slot;
    pout total: int = 0;

    on go {
        let points = call score(current: current) else { return; }
        total = points;
    }
}
```

The host must populate `slot` before the first request. A `read` argument
passes the position. Each operation checks the table it currently holds.
For a fixed table use `view object current: Current = &levels;` and an
`object current: Current` formal. Neither binding reads a cell. The host
authorizes content changes separately from permission to change a reference.

Checked reads and writes support direct `int`, `float`, `str` and existing
`Parameter<int>` and `Parameter<bool>` cells. Other registered parameter
types can constrain the layout by GUID. Access requires a supported codec.
A missing row takes the rejection path. A stale object, denied operation or
wrong representation faults the handler. Earlier writes remain visible.

Import the host contract modules explicitly from `library/`. Each module
declares its types, pure operations and synchronous actions with
`@[host_type: "..."] extern type`, `@[host_operation: "..."] extern operation`
and `@[host_action: "..."] extern action`. These attributes are restricted to
library modules so user code cannot forge host capabilities, and the six
files live alongside — rather than inside — the catalog declarations written
by `nemoflow-unit generate`.

| Module | Operations |
|---|---|
| `Rows` | `count`, `textAt`, `appendFlag`, `drop`, `removeEqual`, `removeBelow`, `removeAbove`, `removeUnequal` |
| `Video` | `listDrivers`, `listModes` rebuild the table and publish the installed value only on success |
| `Float32` | `fromInt`, `divide` and binary32 comparisons |
| `Input`, `Log`, `Text` | `isHeld`, `error`, `draw` |

Call `nmf_libnmo_register_array_cells` before loading and
[`nmf_libnmo_engine_register_views`](include/nmf/libnmo_engine.h) before
starting the engine. Keep one policy per engine. Check block, table, column,
permission and parameter identity in `allow`. Authorize structural changes
in `structure`. Advance the table generation on external layout changes,
reentry, unload, replacement or checkpoint restore. Reset the string arena
only at a quiescent boundary. The [host example](tests/resource_views.inc)
and [source examples](tests/test_resources.py) exercise this contract.
The structural verifier checks saved selectors and slots. The host still
checks live identities and permissions at each use.

### Call a private building block

The same `libnmo-sync-v3` profile enables synchronous `call` for private
`Nop` and `"NeMoFlow Check Int v1"` nodes. Declare the node without a body.
For example, `call check(actual: Count, expected: 3);` takes both values in
source order. `actual` is required and `expected` defaults to zero. The
handler continues only after the block returns successfully and emits its
completion pulse.

Embedders register the call prototypes with `nmf_libnmo_register_sync_calls`
and the executor with `nmf_libnmo_engine_register_sync_calls`.

### Schedule a wall timer

Use `--target nmo-ext --profile libnmo-wall-v1` for slots such as
`timer wake: wall { emit Done; }`. Register a slot with `after wake(250ms);`.
The libnmo monotonic clock advances while the engine or script is paused, and
the callback can run on the first eligible visit after resuming. Each visit
checks its pending wall timers against one timestamp after ordinary handlers
have run. A failed registration or clock read preserves the pending ticket.

Embedders register the prototypes with `nmf_libnmo_register_wall_timers`
and the executor with `nmf_libnmo_engine_register_wall_timers`. The engine
uses the platform clock by default for both inline and registered behaviors.
To supply a clock, call
`nmo_engine_set_monotonic_clock` before starting the engine.

### Read and move a saved Entity3D

Use `--target nmo-ext --profile libnmo-entity-v1` for managed graphs that bind
`extern object name: Entity3D = object("Saved Name");`. At Start the graph
captures a weak identity for the saved object. It checks that identity before
world position reads, `Translate` and `"Set Position"` calls, and directed
message registrations. A lost identity faults the action. A `vec3` register,
local, or timer capture stores all three position components together.

Embedders register the entity prototypes with `nmf_libnmo_register_entities`
and the executor with `nmf_libnmo_engine_register_entities`. Transform calls
also require the synchronous call prototype catalog.
The CLI entity profile also enables wall timers.

### Edit an existing graph

Given an edit source `edit.nmf` written for `base.nmo`, the following commands
check the edit, save it to a separate file, and verify patch replay.

```sh
"$cli" check edit.nmf base.nmo --managed
"$cli" compile edit.nmf base.nmo --managed -o edited.nmo --emit-patch edit.patch.json
"$cli" apply-patch edit.patch.json base.nmo -o replay.nmo
"$cli" compare edited.nmo replay.nmo
```

Managed edits track region identities. Keep the output, its commit manifest and
region map, and the `.flow-artifacts` directory together for subsequent edits and
recovery. Every managed edit writes a `regions.v49` map with a `dag.v1` layout
for each region. The schema 3 manifest lists the graph, map, original file and
any requested patch. Both the manifest and the patch carry the language revision. Replay checks the input hashes and verifies both the
resulting graph and region state before publication. Use `--require-schedule-preserved` on
compilation or replay to require a proof under the supported scheduling model.
An overlay can assert a saved node or graph with a nested `ref` path such as
`path(["Inner", { name: "Wait", occurrence: 1 }])`. The occurrence is zero-based
among same-named siblings in the original graph. Use `raw_name: bytes"..."` for
names stored as raw bytes. An overlay containing only refs checks those
bindings and preserves the graph. A managed region replaces an original edge
with a graph or a native node. Select one pulse input and one output by
ordinal or unique label, for example `bridge.in["Start"]` and `bridge.out[1]`.
Other ports can participate in internal behavior. Select the edge by
its endpoints and both saved delays, for example
`edge(src.out[0], dst.in[0], initial_delay: 3, current_delay: 2)`. Its incoming link
inherits both delays and the original file ID. A delayed anchor also keeps
its position in the parent's link order. The outgoing link fires immediately.
Each endpoint can be a typed native node or a graph. The endpoints must share
the same original parent, which can be nested. The ledger records both the
parent and the selected script. `delete region "Name";` restores the original
edge and route and reserves the deleted region's saved identities.
The compiler can split the saved route in the nested graph's editor body when
that body is stored in the enclosing script's interface chunk. The schedule
report marks enclosing-script coverage as unknown.
`check` and `compile` report saved data cycles as `W_FLOW_DATA_CYCLE`, with a
closed path of file object IDs for each witness. In `--format json` output,
see `data_cycles`. A Level 0 roundtrip preserves these saved connections.
Before saving, the compiler rejects a cycle containing a new dependency,
including one added inside a set of parameters that already formed a cycle.
`check` and `compile` report possible same-frame control cycles in the saved
graph as `W_FLOW_ZERO_DELAY`. The JSON `control_cycles` array gives each closed
path of pulse port file IDs. New paths through verified `Nop`, `Delayer`,
`Binary Switch`, `Identity`, `Keep Active`, and `Timer` blocks and graph ports
are checked before saving.
A connected `Binary Switch` condition can select either output in the same
frame. An unconnected condition uses the native `True` fallback.
`Identity` with paired parameter slots can publish its pulse in the same
frame. For synchronous pulse handlers, the compiler traces each trigger to
the `emit` statements reachable from its body.
`Keep Active` can emit during the current visit even when it also requests
another visit in the next frame. A generated timer graph's arming pulse
reaches the native acknowledgement before frame processing resumes.
A delay of `1` into a child graph's output can fire when the child returns to
its parent in the same frame.
Each invocation advances its own graph's countdown. A child reentered in the
same frame can deliver a longer delay or run a child activated on an earlier
return. The budget model follows reachable countdowns and pending pulses
from load and reset across successive visits in supported graphs.
`Delayer` can complete during its first frame when the wait fits that frame.
New declarations require finite, nonnegative saved wait values.
Both saved `Timer` layouts add the frame delta on `In` and `Loop In` and can
emit either output during that visit. The older integer layout truncates the
delta to milliseconds. Feedback can repeat indefinitely if the effective
delta is zero or the loop keeps restarting the timer.
For `Wait Message`, the budget model tracks registrations, `Stop`, and
pending deliveries. The same message wakes armed waits together when they
share a recipient. Fixed references and saved script attachments establish
recipient identity. The budget remains unknown when a target can change
or the model cannot tell whether two waits share a recipient.
For fresh visits through acyclic zero-delay `Nop` graphs, the compiler checks
the host's actual per-graph dequeue budget. It counts repeated executions and
pending merges in scheduler order. The default budget of 8000 permits 8001
dequeues. Managed edits use the budget saved in the base.
The file compiler also checks original and v2 `Counter` loops in zero-delay graphs
of Nops and Counters with stable integer inputs. It counts the reset visit,
loop iterations, and downstream nodes against each graph's own budget.
The original `Counter` uses the saved step directly and writes `Value` only
on `Loop Out`. Version 2 treats step zero as one and writes on both outputs.
Disconnected inputs use the native defaults for `Count`, `Start Index`, and `Step`.
New feedback through a Counter requires a proven bound or a frame delay.
When a managed edit adds a path into feedback that crosses region boundaries,
the budget check runs in the smallest graph that contains the whole cycle
component. Saved feedback with no budget proof is reported by file ID.

## License

NeMoFlow is distributed under the [MIT License](LICENSE). The bundled yyjson
source is from commit `6447536015f3d600f3d65323b10976103b337ca7` and is distributed
under its [MIT License](deps/yyjson/LICENSE).
