# Safe Sentinel

Local-first edge appliance that watches existing CCTV/RTSP cameras and raises
explainable alerts for **wrong time / wrong place / wrong moment** events. It
runs on customer-owned hardware (CPU-only), ingests camera sub-streams
passively in read-only mode, and puts visual evidence behind every alert
(snapshot + clip).

The locked design baseline is
[`SYSTEM_ARCHITECTURE_AND_PLAN.md`](SYSTEM_ARCHITECTURE_AND_PLAN.md) (v1.2).

## Status: Phase 1 - Media Ingest, Decode, Simulation

Implemented and covered by tests:

- CMake/Ninja project with pinned dependencies (including OpenCV 4.14.0 and the
  hash-pinned LGPL FFmpeg shared build), compiler warning gates, sanitizer
  presets, and a Windows + Linux CI workflow.
- Core utilities (`sentinel::core`): `Result`/`Status` error model, version
  embedding, monotonic/wall clock helpers, ULID-style event ids, libsodium
  crypto (Argon2id, AES-256-GCM, SHA-256, HMAC-SHA256), metrics registry,
  secret-redacting structured logging (spdlog), and bounded queue.
- SQLite wrapper + forward-only migration framework with the initial v1 schema
  and the `camera_health` repository (`sentinel::store`).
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
- Media ingest (`sentinel::media`):
  - `TestVideoSource` (deterministic frames, timestamps, pacing) and
    `FileSource` (recorded video files through the isolated decode child, with
    optional looping and real-time pacing).
  - `ProcessFfmpegSource`: supervised one-child-per-camera adapter behind
    `IFrameSource` (ADR-001). `sentinel-media-child` streams decoded BGR24
    frames (letterboxed to the configured analysis size) over stdout using a
    48-byte `SSFR` wire header. Stall timeout (default 8 s), reconnect backoff,
    slow auth retry, consecutive corrupt-frame limit, redacted stderr
    classification, and health counters.
  - `sentinel-media-child`: minimal FFmpeg libav child (RTSP-over-TCP default,
    rtsps/udp option, recorded files, deterministic `--test-pattern` mode). It
    dynamically links only the LGPL libav/libswscale libraries; the main
    executable never loads a bitstream decoder.
  - `FrameSampler` (analysis/evidence FPS accumulators).
  - `StreamHealthReporter` + `HealthRepo`: per-camera metrics
    (`frames_decoded`, `decode_errors`, `reconnects`, `last_frame_age_ms`,
    `analysis_fps_actual`), structured state-transition logs, and periodic
    `camera_health` table snapshots.
  - Local RTSP loop rig (`scripts/rtsp_rig.ps1`, `scripts/rtsp_rig.sh`;
    MediaMTX v1.22.1 + FFmpeg publisher, optional viewer auth) and the
    `sentinel-rig-probe` tool; env-gated RTSP integration tests
    (`SENTINEL_RTSP_TEST_URL`, `SENTINEL_RTSP_BAD_AUTH_URL`).
  - CI-safe integration tests spawn the real media child (test pattern and a
    committed MP4 fixture) plus a fake-child harness for stall, crash,
    auth-fail, protocol-error and reconnect paths.
- Minimal runtime (`safe-sentinel run`): validates the site config, prepares
  the data directory (`logs/`, `sentinel.db` with migrations + `quick_check`,
  redacted `configs/active.json`, `tmp/`, `snapshots/`, `clips/`, `models/`),
  supervises one media source per enabled camera through `CameraRunner`
  (`stream.url` / `stream.url_env`; RTSP or looped real-time paced file
  simulation), publishes `camera_health`, per-camera metrics and structured
  logs, and shuts down gracefully on SIGINT/SIGTERM (final health flush, WAL
  checkpoint, DB close).
- `--simulate-video <file>`: decodes a recorded file through the isolated media
  child, runs the analysis/evidence `FrameSampler`, and prints a JSON summary
  (frames decoded/analyzed/evidence, PTS range, decode errors/reconnects).

Not yet implemented:

- Vision, motion gate, tracking, geometry/schedules, rule engine, baseline,
  evidence clips, alert delivery, embedded HTTP API/Web UI (Phases 2-8). `run`
  currently ingests and reports health only; `--diagnostics` still exits with
  code 3.
- Phase 1 packaging smoke (Windows MSI / Linux `.deb` prototypes and service
  install on clean VMs).

## Prerequisites

- CMake 3.25+, Ninja, and a C++20 compiler (GCC 12+, Clang 16+, or MSVC 2022).
- Linux: `libsodium-dev` and FFmpeg libav development packages:
  `sudo apt-get install -y libsodium-dev ffmpeg libavformat-dev libavcodec-dev libavutil-dev libswscale-dev`.
  Windows: no extra install; the hash-pinned libsodium 1.0.22 archive, OpenCV
  4.14.0, and the LGPL FFmpeg shared archive are fetched automatically.
- Network access on the first configure so CMake can fetch and verify the
  pinned third-party archives listed in `cmake/Dependencies.cmake`. The static
  OpenCV build makes the first build noticeably longer.
- Python 3.10+ is only needed for the offline model export tool.
- Optional for the local RTSP rig: `ffmpeg` CLI on PATH (MediaMTX v1.22.1 is
  downloaded and checksum-verified by the rig scripts).

## Build and Test

Windows (MinGW-w64 local development):

```powershell
cmake --preset windows-mingw-debug
cmake --build --preset windows-mingw-debug
ctest --preset windows-mingw-debug --output-on-failure
```

Linux (CI):

```bash
sudo apt-get install -y libsodium-dev ninja-build ffmpeg \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev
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

Exit codes: 0 success, 1 invalid or unreadable configuration, 2 usage error,
            3 command unavailable in this build,
            4 runtime startup or video simulation failed.
```

`--validate-config` prints `{"ok", "errors", "warnings"}` and exits `0` for a
valid config (warnings allowed) or `1` when the file is unreadable/invalid:

```powershell
build\windows-mingw-debug\bin\safe-sentinel.exe --validate-config configs\sentinel.example.json
```

`--simulate-video <path>` decodes the recorded file and prints a JSON summary:

```powershell
build\windows-mingw-release\bin\safe-sentinel.exe --simulate-video tests\fixtures\video\sample_160x90_10fps.mp4
```

With no action flag, `safe-sentinel --config <path> --data-dir <path>` runs the
minimal ingestion runtime until SIGINT/SIGTERM (`--port` is reserved for the
HTTP UI, Phase 5):

- validates the site config (invalid/unreadable config prints the JSON
  validation report and exits `1`);
- creates the data directory layout and opens `<data-dir>/sentinel.db`
  (migrations + `quick_check`);
- writes the redacted effective config to `<data-dir>/configs/active.json`;
- starts one `CameraRunner` per enabled camera. Sources come from `stream.url`
  or `stream.url_env`: `rtsp://`/`rtsps://` URLs use the isolated RTSP child,
  anything else is treated as a looped, real-time paced recorded file. A
  missing `url_env` variable marks that camera `failed` without stopping other
  cameras;
- updates `camera_health`, per-camera metrics and JSON logs in
  `<data-dir>/logs/sentinel.log`;
- on stop, joins camera threads, flushes final health rows, checkpoints the WAL
  and closes the database.

`sentinel-media-child` must sit next to `safe-sentinel` in `bin/` (or be
overridden with `SAFE_SENTINEL_MEDIA_CHILD`). `--diagnostics` still prints a
banner and exits with code `3`.

## Configuration

- Schema: `configs/schemas/site-config.schema.json` (draft-07, embedded into
  the binary at configure time).
- Example: `configs/sentinel.example.json` (validates with zero errors or
  warnings).
- Validation has two stages: draft-07 schema checks, then semantic checks
  (unique ids, polygons, directions, schedule coverage, cross-references,
  baseline coverage, and persistence sampling warnings).

## Media Ingest and Local RTSP Rig

`sentinel-media-child` is built next to `safe-sentinel` in `bin/`. The
supervisor locates it besides the running executable, or uses the
`SAFE_SENTINEL_MEDIA_CHILD` environment variable override.

Media foundation, process supervision, and real-child integration tests run in
normal CI (no network required). The RTSP rig tests are opt-in because they
need a local server. On Windows (PowerShell):

```powershell
cmake --build --preset windows-mingw-release --target sentinel-rig-probe
pwsh scripts/rtsp_rig.ps1 start
pwsh scripts/rtsp_rig.ps1 probe
pwsh scripts/rtsp_rig.ps1 auth-fail-probe
$env:SENTINEL_RTSP_TEST_URL = "rtsp://viewer:viewpass@127.0.0.1:8554/live"
$env:SENTINEL_RTSP_BAD_AUTH_URL = "rtsp://viewer:wrongpass@127.0.0.1:8554/live"
ctest --preset windows-mingw-release -R MediaRtspRigTest --output-on-failure
pwsh scripts/rtsp_rig.ps1 stop
```

On Linux:

```bash
cmake --build --preset linux-release --target sentinel-rig-probe
scripts/rtsp_rig.sh start
scripts/rtsp_rig.sh probe
SENTINEL_RTSP_TEST_URL="rtsp://viewer:viewpass@127.0.0.1:8554/live" \
SENTINEL_RTSP_BAD_AUTH_URL="rtsp://viewer:wrongpass@127.0.0.1:8554/live" \
  ctest --preset linux-release -R MediaRtspRigTest --output-on-failure
scripts/rtsp_rig.sh stop
```

The rig downloads MediaMTX v1.22.1 into `.tools/rig/` (SHA-256 verified) and
uses the `ffmpeg` CLI as the looped publisher of
`tests/fixtures/video/sample_160x90_10fps.mp4`. Reads require
`viewer:viewpass` unless `-NoAuth` / `--no-auth` is passed to both the start
and probe commands; the bad-auth URL exercises the `failed_auth` path.
`SENTINEL_RTSP_TEST_URL` may embed real camera credentials — keep it out of
shell history in production environments.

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
src/store/    SQLite wrapper, migrations, HealthRepo (camera_health)
src/app/      CLI parsing, validate-config, StreamHealthReporter
src/media/    IFrameSource contract, SSFR wire format, ChildProcess, FrameSampler,
              ProcessFfmpegSource, FileSource, TestVideoSource, error classifier
src/media_child/  isolated FFmpeg libav decode child executable
src/vision/   detection contracts, motion gate, inference, model adapters
src/track/    tracking and kinematics
src/geom/     polygons, directions, homography, schedules
src/rules/    rule definitions, engine, evaluators, scoring
src/baseline/ statistical baseline
src/evidence/ evidence ring buffer, clip encoding, retention
src/alert/    alert dispatcher and channels
src/verify/   optional VLM verification contract
src/api/      embedded HTTP server and web UI backend
scripts/      local RTSP loop rig (MediaMTX v1.22.1 + FFmpeg publisher)
tests/        unit tests, fixtures, integration tests, test helper executables,
              opt-in RTSP rig tests, mocks/perf placeholders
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
