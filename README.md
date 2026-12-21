# Safe Sentinel

Local-first edge appliance that watches existing CCTV/RTSP cameras and raises
explainable alerts for **wrong time / wrong place / wrong moment** events. It
runs on customer-owned hardware (CPU-only), ingests camera sub-streams
passively in read-only mode, and puts visual evidence behind every alert
(snapshot + clip).

The locked design baseline is
[`SYSTEM_ARCHITECTURE_AND_PLAN.md`](SYSTEM_ARCHITECTURE_AND_PLAN.md) (v1.2).

## Status: Phase 0 - Architecture Lock & Foundations

Implemented and covered by tests:

- CMake/Ninja project with pinned dependencies, compiler warning gates,
  sanitizer presets, and a Windows + Linux CI workflow.
- Core utilities (`sentinel::core`): `Result`/`Status` error model, version
  embedding, monotonic/wall clock helpers, ULID-style event ids, libsodium
  crypto (Argon2id, AES-256-GCM, SHA-256, HMAC-SHA256), metrics registry,
  secret-redacting structured logging (spdlog), and bounded queue.
- SQLite wrapper + forward-only migration framework with the initial v1 schema
  (`sentinel::store`).
- Site configuration v1.0 draft-07 JSON Schema, example config, strict JSON
  loader, schema validation, and semantic validation (ids, geometry, schedules,
  cross-references, persistence sampling warnings).
- CLI executable `safe-sentinel` with `--validate-config`, `--version`, and
  `--help` (other runtime commands return exit code 3 until their phases land).
- Locked contract headers for the later modules: `IFrameSource`,
  `IDetectorBackend`, `IModelAdapter`, `RuleEvaluator`, `ClipEncoder`,
  `IVerifier`, and `Detection`.
- Default D-FINE Nano ONNX export tooling, `models/manifest.json`, and the
  tensor metadata fixture under `tests/fixtures/model_meta/`.
- ADRs for process-isolated media ingest and clip codec/licensing, plus
  third-party notices.

Not yet implemented (Phases 1-8): media capture/decoding, inference,
tracking, geometry/schedules, rule engine, baseline, evidence clips, alert
delivery, embedded HTTP API/Web UI, and the runtime supervisor.

## Prerequisites

- CMake 3.25+, Ninja, and a C++20 compiler (GCC 12+, Clang 16+, or MSVC 2022).
- Linux: `libsodium-dev` (e.g. `sudo apt-get install libsodium-dev`).
  Windows: no extra install; the hash-pinned libsodium 1.0.22 archive is
  fetched automatically.
- Network access on the first configure so CMake can fetch and verify the
  pinned third-party archives listed in `cmake/Dependencies.cmake`.
- Python 3.10+ is only needed for the offline model export tool.

## Build and Test

Windows (MinGW-w64 local development):

```powershell
cmake --preset windows-mingw-debug
cmake --build --preset windows-mingw-debug
ctest --preset windows-mingw-debug --output-on-failure
```

Linux (CI):

```bash
sudo apt-get install -y libsodium-dev ninja-build
cmake --preset linux-release
cmake --build --preset linux-release
ctest --preset linux-release --output-on-failure
```

Other presets: `windows-mingw-release`, `windows-msvc-release`,
`windows-msvc-asan`, `linux-debug`, `linux-asan`, `linux-ubsan`, `coverage`.
Binaries are written to `build/<preset>/bin/`.

## CLI

```text
safe-sentinel [options]

  --config <path>            Site configuration file (default: configs/sentinel.json)
  --data-dir <path>          Data directory (default: data)
  --port <1-65535>           HTTP port (default: 8080)
  --validate-config <path>   Validate a site configuration file and print a JSON report
  --simulate-video <path>    Offline simulation against a recorded video
  --diagnostics              Print the diagnostics bundle to stdout
  --version                  Print version information
  --help                     Print usage

Exit codes: 0 success, 1 invalid configuration, 2 usage error,
            3 command unavailable in this build.
```

`--validate-config` prints `{"ok", "errors", "warnings"}` and exits `0` for a
valid config (warnings allowed) or `1` when the file is unreadable/invalid:

```powershell
build\windows-mingw-debug\bin\safe-sentinel.exe --validate-config configs\sentinel.example.json
```

In this Phase 0 build, `run` (no action flag), `--simulate-video`, and
`--diagnostics` print a banner and exit with code `3`.

## Configuration

- Schema: `configs/schemas/site-config.schema.json` (draft-07, embedded into
  the binary at configure time).
- Example: `configs/sentinel.example.json` (validates with zero errors or
  warnings).
- Validation has two stages: draft-07 schema checks, then semantic checks
  (unique ids, polygons, directions, schedule coverage, cross-references,
  baseline coverage, and persistence sampling warnings).

## Models

`models/manifest.json` is the checked-in model registry. Model binaries are
excluded from git and verified by SHA-256 before use. To regenerate the
default model, its manifest entry, and the tensor metadata fixture:

```bash
python tools/export_models.py
```

This pins D-FINE Nano source revision
`c09540b2475cc6eff45b1e1322bbb28eea19bb26` and checkpoint SHA-256, exports a
fixed-batch (N=1) ONNX graph at opset 16, validates it with ONNX Runtime, and
writes `models/dfine_nano.onnx` plus metadata under
`tests/fixtures/model_meta/`. The export requires dev-only Python packages
listed in the script docstring. D-FINE is Apache-2.0.

## Repository Layout

```text
cmake/        dependency pins, warning/sanitizer settings, generation templates
configs/      example site config and JSON Schema
docs/adr/     architecture decision records
licenses/     third-party license texts
models/       model manifest (binaries excluded; fetch/export with checksum)
src/core/     foundational utilities (result, time, ids, crypto, logging, config)
src/store/    SQLite wrapper and migrations
src/app/      CLI parsing and commands
src/media/    frame source contract and capture adapters
src/vision/   detection contracts, motion gate, inference, model adapters
src/track/    tracking and kinematics
src/geom/     polygons, directions, homography, schedules
src/rules/    rule definitions, engine, evaluators, scoring
src/baseline/ statistical baseline
src/evidence/ evidence ring buffer, clip encoding, retention
src/alert/    alert dispatcher and channels
src/verify/   optional VLM verification contract
src/api/      embedded HTTP server and web UI backend
tests/        unit tests, fixtures, integration/mocks/perf/tools placeholders
tools/        offline model export and license checks
```

## Documentation and Compliance

- Architecture and roadmap: `SYSTEM_ARCHITECTURE_AND_PLAN.md`
- Decisions: `docs/adr/ADR-001-media-isolation.md`,
  `docs/adr/ADR-002-clip-codec-licensing.md`
- Third-party licenses and obligations: `THIRD_PARTY_NOTICES.md` and
  `licenses/`
- Licensing policy: no GPL/AGPL components in the default build; the default
  model is D-FINE Nano (Apache-2.0).
