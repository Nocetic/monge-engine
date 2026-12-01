# monge-engine

The slicing engine behind Monge, an AI-assisted 3D printing slicer for macOS.

monge-engine is **Monge Core**, a platform-independent C layer, wrapped around the unmodified
[OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) 2.4.2 engine (libslic3r). It runs as its own
process: `monge-engine serve` reads requests and writes replies as JSON lines over stdin/stdout. The protocol is documented in
[`core/PROTOCOL.md`](core/PROTOCOL.md). The Monge app does not link the engine or import its headers;
it starts this program and talks to it through that protocol.

This repository is the complete corresponding source for the `MongeEngine.bundle` and
`OpenSCAD.bundle` helpers shipped inside Monge.app.

## Releases and corresponding source

Each Monge release has a tag here named `v` + the Monge version (for example `v0.1.0`). The engine and
OpenSCAD helper inside that Monge version are built from the tagged commit. The release page also carries
the complete source of what they are built on:

| Asset | Contents |
| --- | --- |
| `orcaslicer-2.4.2-8500fcd-source.tar.gz` | OrcaSlicer at commit `8500fcd`, unmodified |
| `orcaslicer-dependency-sources.tar` | Source archives of the libraries OrcaSlicer's dependency build downloads |
| `openscad-e11e0d0-source.tar.gz` | OpenSCAD at commit `e11e0d0` with its submodules, unmodified |
| `openscad-dependency-sources.tar` | Source archives of the libraries bundled with the OpenSCAD helper |
| `SHA256SUMS` | Checksums of the assets above |

## License

GNU Affero General Public License v3.0, see [`LICENSE`](LICENSE). OrcaSlicer, which this engine is
built on, is AGPL-3.0 too.

## What is here

| Path | Contents |
| --- | --- |
| `core/include/monge_core.h` | C API: sessions, profiles, settings, dependencies, validation, slicing, preview data, painting, multi-material |
| `core/src/` | Implementation and the `monge-engine` protocol server (`engine_main.cpp`) |
| `core/PROTOCOL.md` | The JSON-lines protocol the app uses |
| `core/tests/` | C tests (`python3 core/tests/run_tests.py <build_dir>`) |
| `core/build.py`, `core/package.py` | Build the engine library and assemble `MongeEngine.bundle` |
| `tools/orcabuild.py` | Reads compiler and linker flags from Orca's own build so tools link libslic3r the same way |
| `tools/orca-schema/` | Tools that export Orca's settings schema, translations and layout |
| `outputs/schema/`, `outputs/printers/` | Data derived from the OrcaSlicer repository (settings schema, translations, printer profiles and images). Printer images may belong to their manufacturers |
| `work/engine-smoke/input/` | Default profiles packaged with the engine |
| `scripts/openscad/` | Builds the headless OpenSCAD helper Monge uses for text-to-model designs |

Comments and docs are partly in Turkish; the code and identifiers are in English.

## Building (macOS, arm64)

1. **OrcaSlicer:** check out commit `8500fcdccaa10b5099ac20d252af3a7c560046f1` (2.4.2) unmodified and build it with
   Orca's own instructions (dependencies, then `build/arm64` with Ninja).
2. **Paths:** the scripts default to the layout we build in (`/Volumes/MongeDev/sources/OrcaSlicer`,
   `/Volumes/MongeDev/build/...`). Point `ORCA` in `tools/orcabuild.py` and `core/package.py` at your Orca
   checkout, or pass output directories as arguments.
3. **Engine:**
   ```bash
   python3 core/build.py <build_dir>
   python3 core/tests/run_tests.py <build_dir>
   MONGE_CORE_BUILD=<build_dir> python3 core/package.py <out>/MongeEngine.bundle
   ```

## OpenSCAD helper

Monge also ships a headless build of [OpenSCAD](https://github.com/openscad/openscad) (GPL-2.0-or-later,
see [`scripts/openscad/COPYING.openscad`](scripts/openscad/COPYING.openscad)). It is built from upstream commit
`e11e0d0634ab37d4b9c6eae9b74eaaf4d46408c1` with no source changes. [`scripts/openscad/build.py`](scripts/openscad/build.py)
holds the exact configure flags and how the bundle and its libraries are assembled. The libraries bundled with it
keep their own licenses.

## Contact

Nocetic Limited · Monge is not affiliated with OrcaSlicer, Bambu Lab or any printer manufacturer.
