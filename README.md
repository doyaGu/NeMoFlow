# NeMoFlow

**Object Graph & Behavior Language**

NeMoFlow is a statically typed, compositional language for describing,
synthesizing, analyzing, and transforming object graphs and their behavior.
Virtools is its first target.

The current toolchain focuses on Virtools behavior graphs. A `.nmf` file can
combine native connections, reusable blocks, pure source operations, pulse
handlers, and timed state machines. The file adapter can build a standalone
`.nms` script, export an existing graph for exact structural checking, or edit
a managed region in an existing `.cmo` or `.nmo` file.

The object model design extends this scope to native objects, shared resources,
scene membership, and document records. General `object` and `extern class`
declarations are proposed. Today, behavior definitions use `block` and
`extern block`. The proposed names are `behavior` and `extern behavior`.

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
cmake --install "$scratch/core" --prefix "$scratch/install"

cmake -S examples/check-source -B "$scratch/example" \
  -DCMAKE_PREFIX_PATH="$scratch/install"
cmake --build "$scratch/example"
"$scratch/example/check-source" examples/merge.nmf "$scratch/install/share/nemoflow/library"
```

The last command reports one checked behavior, runs it for reference from its
source and from its step form, and synthesizes its native graph. Its second
argument is where the libraries of declarations are (see below). The
[example consumer](examples/check-source) uses `find_package(NeMoFlow CONFIG REQUIRED)`
and links `nmf::core`.

## Libraries and file support

| Component | Provides |
| --- | --- |
| `nmf::core` | Source formatting, parsing, local imports, static `block` and `generate` expansion, and checks for types, effects, and bounds; the step form of behaviors, their reference interpreter, and native synthesis; libraries of declarations found by name (`nmf/library.h`) and generated from the original's export (`nmf/export.h`). |
| `nmf::build` | The host interface (`nmf/host.h`) and `nmf_build_script` (`nmf/build.h`), which makes a script in a host through it. |
| `nmf::workflow` | Document staging and structural comparison through an adapter interface. |
| `nmf::libnmo` and `nemoflow` | Optional Virtools file adapter and command-line tool for export, compilation, managed edits, patch replay, and recovery. |

The file adapter requires a libnmo 0.3 installation that exports the CMake
component `edit`. libnmo supplies document I/O,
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

### Embedding

Each part of the core has a public header in `include/nmf/`: `syntax.h`,
`behavior.h`, `steps.h`, `interpreter.h` and `native.h`, gathered by `core.h`.
They are C17 and can be included from C++. A host implements the callbacks of
`host.h`; [`examples/host-cpp`](examples/host-cpp) is one written in C++.

NeMoFlow can also be built as part of another CMake project, without
installing it first. It then builds its libraries only; `NMF_BUILD_TESTS`,
`NMF_BUILD_CLI` and `NMF_INSTALL` turn the rest back on.

```cmake
add_subdirectory(path/to/NeMoFlow nemoflow EXCLUDE_FROM_ALL)
target_link_libraries(app PRIVATE nmf::build)
```

Both examples take `-DNMF_SOURCE_DIR=path/to/NeMoFlow` to be built this way.

### Build and try the file CLI

Run the following from the NeMoFlow repository root with a separate libnmo
checkout that provides the `edit` component. If you already have a compatible
installation, use its prefix in the NeMoFlow configure step.

```sh
scratch=$(mktemp -d)
cmake -S /path/to/libnmo -B "$scratch/libnmo" \
  -DNMO_BUILD_TESTS=OFF -DNMO_BUILD_TOOLS=OFF
cmake --build "$scratch/libnmo"
cmake --install "$scratch/libnmo" --prefix "$scratch/libnmo-install"

cmake -S . -B "$scratch/files" -DNMF_WITH_LIBNMO=ON \
  -DCMAKE_PREFIX_PATH="$scratch/libnmo-install"
cmake --build "$scratch/files"
(cd "$scratch/files" && ctest --output-on-failure)
cmake --install "$scratch/files" --prefix "$scratch/install"

cli="$scratch/install/bin/nemoflow"
"$cli" compile --new examples/merge.nmf -o "$scratch/merge.nms"
"$cli" decompile "$scratch/merge.nms" -o "$scratch/merge.level0.nmf"
"$cli" check "$scratch/merge.level0.nmf" "$scratch/merge.nms"
```

The CLI uses the building-block catalogs installed by libnmo. Set `--data-dir`
or `NMO_DATA_DIR` to select a catalog directory.

Sources see the original's parameter types and building blocks through
libraries of declarations: the standard declaration, `types`, and one library
per DLL (`import Logics as L;`). They are generated from libnmo's export into
`library/` and installed in `share/nemoflow/library`. The CLI reads them from
each `--library DIR` in order, then from the installed directory, then from the
source tree's `library/`. To regenerate them:
`nemoflow library generate --from path/to/libnmo/data -o library`. On Windows, add libnmo's `bin`
directory to `PATH` when using a shared build.

The exported `merge.level0.nmf` describes the saved graph structure and is bound
to the base file for structural round-trip checking. Runtime compatibility depends
on the building blocks and the host. The compiler checks required catalog
signatures and rejects unsupported features, including wall-clock timers.
The six `int` comparisons use exact native parameter-operation signatures.
Checked `int` arithmetic guards overflow and division by zero before pulling an
unsafe native operation.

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
recovery. If the compiler rejects an older artifact's rule or profile, rebuild
from the original base and updated source. Use `--require-schedule-preserved` on
compilation or replay to require a proof under the supported scheduling model.

## License

NeMoFlow is distributed under the [MIT License](LICENSE). The bundled yyjson
source is from commit `6447536015f3d600f3d65323b10976103b337ca7` and is distributed
under its [MIT License](deps/yyjson/LICENSE).
