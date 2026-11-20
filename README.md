# NemoFlow

NemoFlow is a language and compiler for Virtools behavior graphs. Write a graph
in a `.nmf` file using native building blocks, pulse handlers, and reusable
modules. The file adapter can compile a standalone `.nms` script or edit a
managed region in an existing `.cmo` or `.nmo` file.

## Try NemoFlow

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
cmake --install "$scratch/core" --prefix "$scratch/install"

cmake -S examples/check-source -B "$scratch/example" \
  -DCMAKE_PREFIX_PATH="$scratch/install"
cmake --build "$scratch/example"
"$scratch/example/check-source" examples/merge.nmf
```

The last command reports one checked behavior. The [example consumer](examples/check-source)
uses `find_package(NemoFlow CONFIG REQUIRED)` and links `nemoflow::core`.

## Libraries and file support

| Component | Provides |
| --- | --- |
| `nemoflow::core` | Source formatting, parsing, local imports, static `module` and `generate` expansion, and checks for types, effects, and bounds. |
| `nemoflow::workflow` | Document staging and structural comparison through an adapter interface. |
| `nemoflow::libnmo` and `nemoflow` | Optional Virtools file adapter and command-line tool for export, compilation, managed edits, patch replay, and recovery. |

The file adapter is in development. It requires a compatible [libnmo](https://github.com/doyaGu/libnmo)
0.3 development installation with artifact filesystem, new-document editing, and
edit-delta serialization APIs. The public libnmo `main` branch currently lacks
these interfaces. The core and workflow libraries are available with the default
build.

### Build and try the file CLI

With a compatible libnmo installation, run the following from the repository root.
The CLI uses the building-block catalogs installed by libnmo. Set `--data-dir`
or the `NMO_DATA_DIR` environment variable to select a catalog directory. On Windows,
add libnmo's `bin` directory to `PATH` when using a shared build.

```sh
scratch=$(mktemp -d)
cmake -S . -B "$scratch/files" -DNEMOFLOW_WITH_LIBNMO=ON \
  -DCMAKE_PREFIX_PATH=/path/to/libnmo-install
cmake --build "$scratch/files"
(cd "$scratch/files" && ctest --output-on-failure)
cmake --install "$scratch/files" --prefix "$scratch/install"

cli="$scratch/install/bin/nemoflow"
"$cli" compile --new examples/merge.nmf -o "$scratch/merge.nms"
"$cli" decompile "$scratch/merge.nms" -o "$scratch/merge.level0.nmf"
"$cli" check "$scratch/merge.level0.nmf" "$scratch/merge.nms"
```

The exported `merge.level0.nmf` describes the saved graph structure and is bound
to the base file for structural round-trip checking. Runtime compatibility depends
on the building blocks and the host. The compiler checks required catalog
signatures and rejects unsupported features, including wall-clock timers.

### Edit an existing graph

Given an edit source `edit.nmf` written for `base.nmo`, the following commands
check the edit, save it to a separate file, and verify patch replay.

```sh
"$cli" check edit.nmf base.nmo --managed
"$cli" compile edit.nmf base.nmo --managed -o edited.nmo --emit-patch edit.patch.json
"$cli" apply-patch edit.patch.json base.nmo -o replay.nmo
"$cli" compare edited.nmo replay.nmo
```

Managed edits track region identities and generate artifact sidecars. Keep those
sidecars with the output for subsequent edits and recovery. Use
`--require-schedule-preserved` on compilation or replay to require a successful
proof for the supported scheduling model.

## License

NemoFlow is distributed under the [MIT License](LICENSE). The bundled yyjson
source is from commit `6447536015f3d600f3d65323b10976103b337ca7` and is distributed
under its [MIT License](deps/yyjson/LICENSE).
