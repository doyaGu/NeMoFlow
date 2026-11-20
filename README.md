# NemoFlow

NemoFlow is a language and toolchain for Virtools behavior graphs. It compiles `.nmf` source files into native building blocks, edits managed regions in existing `.cmo` and `.nmo` files, and generates standalone `.nms` scripts.

## Build the core and workflow libraries

The build requires CMake 3.15 and a C17 compiler. It uses the bundled copy of yyjson.

```sh
cmake -S . -B /tmp/nemoflow-core
cmake --build /tmp/nemoflow-core
(cd /tmp/nemoflow-core && ctest --output-on-failure)
```

The installed CMake package provides the `nemoflow::core` and `nemoflow::workflow` targets through `find_package(NemoFlow CONFIG REQUIRED)`.

## Build the file adapter and CLI

Install libnmo 0.3 with the `io/nmo_artifact_fs.h` header, then pass its installation prefix to CMake.

```sh
cmake -S . -B /tmp/nemoflow-files \
  -DNEMOFLOW_WITH_LIBNMO=ON -DCMAKE_PREFIX_PATH=/path/to/libnmo-install
cmake --build /tmp/nemoflow-files
(cd /tmp/nemoflow-files && ctest --output-on-failure)
cmake --install /tmp/nemoflow-files --prefix /path/to/nemoflow-install
```

This build adds the `nemoflow::libnmo` target and the `nemoflow` executable. The CLI uses the building-block catalogs installed by libnmo. Use the `--data-dir` option or the `NMO_DATA_DIR` environment variable to select a different catalog directory. On Windows, add libnmo's `bin` directory to `PATH` when using a shared build.

```sh
nemoflow compile --new script.nmf -o script.nms
nemoflow decompile base.nmo -o base.nmf
nemoflow check edit.nmf base.nmo --managed
nemoflow compile edit.nmf base.nmo -o edited.nmo --emit-patch edit.patch.json
nemoflow apply-patch edit.patch.json base.nmo -o replay.nmo
nemoflow compare edited.nmo replay.nmo
nemoflow recover edited.nmo
```

To enable the legacy `nmo script` command, configure libnmo with `-DNMO_NEMOFLOW_SOURCE_DIR=/path/to/NemoFlow`.

## License

NemoFlow is distributed under the [MIT License](LICENSE). The bundled yyjson source is from commit `6447536015f3d600f3d65323b10976103b337ca7` and is distributed under its [MIT License](deps/yyjson/LICENSE).
