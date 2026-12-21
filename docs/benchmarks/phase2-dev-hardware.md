# Phase 2 Vision Benchmark - Dev Hardware (2026-12-21)

Reference benchmark run for the Phase 2 vision stack (`DetectorModel` +
`OnnxRuntimeBackend` + `InferenceService` worker pool + preprocessing +
`DfineAdapter` decode) using `sentinel-vision-bench` with the real exported
D-FINE Nano model.

## Environment

| Item | Value |
|---|---|
| Hardware | Intel Core i5-3470 @ 3.20 GHz (4 cores / 4 threads, Ivy Bridge, no AVX2), 8 GB RAM |
| OS | Windows 10 Pro x64 |
| Toolchain | MinGW-w64 GCC 16.2.0, CMake Release (`-O3`) |
| ONNX Runtime | 1.32.0 CPU execution provider (prebuilt shared library) |
| Model | `models/dfine_nano.onnx` (D-FINE Nano COCO, SHA-256 `13ef4751...a08936d`, 640x640 input, 300 NMS-free outputs) |
| Session config | `intra_op_threads = 2`, `inter_op_threads = 1`, sequential execution, `ORT_ENABLE_ALL`, 2 warm-up runs |
| Worker pool | 2 workers (each with its own preprocessor buffer and `OnnxRuntimeBackend` sharing the session) |
| Frames | 640x360 synthetic BGR frames (4 variants), 4000-byte style synthetic scene; preprocessing included |
| Queue | `max_queue_depth = 16`, newest frame replaces stale pending frame per camera, drop-oldest on overflow |
| Model load | 1065.8 ms including two warm-up runs |

This run is on **dev hardware**, not the T1-like mini-PC target. T1 validation
and tuning remain open Phase 2 gate items.

## Reproduction

```powershell
cmake --build --preset windows-mingw-release --target sentinel-vision-bench
.\build\windows-mingw-release\bin\sentinel-vision-bench.exe --seconds 2.0 --cameras 1,4,8 --workers 2 --out bench.json
```

Scenarios (per camera analysis cadence, `analysis_fps = 3`):

- **idle** - heartbeat cadence only (0.2 FPS per camera): one request per
  camera at t=0 within a 2 s run.
- **busy** - continuous analysis cadence (3 FPS per camera).
- **burst** - 3 FPS per camera plus a 3-frame burst per camera every second
  (newest-frame replacement / overflow drops absorb the burst).

## Results (2 s per scenario)

| Scenario | Cameras | Submitted | Processed | Dropped | p50 ms | p95 ms | p99 ms | CPU % | RSS MB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| idle | 1 | 1 | 1 | 0 | 227.4 | 227.4 | 227.4 | 25.7 | 128.9 |
| idle | 4 | 4 | 4 | 0 | 370.0 | 389.0 | 389.0 | 100.9 | 164.5 |
| idle | 8 | 8 | 8 | 0 | 367.6 | 415.8 | 415.8 | 207.6 | 164.5 |
| busy | 1 | 6 | 6 | 0 | 220.8 | 225.3 | 225.3 | 145.2 | 164.5 |
| busy | 4 | 24 | 14 | 10 | 372.0 | 381.9 | 381.9 | 285.4 | 164.5 |
| busy | 8 | 48 | 18 | 30 | 366.3 | 377.7 | 377.7 | 286.2 | 164.5 |
| burst | 1 | 12 | 6 | 6 | 220.3 | 223.5 | 223.5 | 145.9 | 164.5 |
| burst | 4 | 48 | 14 | 34 | 362.1 | 381.6 | 381.6 | 283.7 | 164.5 |
| burst | 8 | 96 | 18 | 78 | 363.1 | 385.5 | 385.5 | 285.7 | 164.5 |

Latency is measured around `IDetectorBackend::detect()` per inference
(`detect_latency_ms` histogram). `CPU %` is process CPU time / wall time over
the whole scenario (2 worker threads run inference concurrently, so values
above 100% are expected). `RSS MB` is the process working set at scenario end.

## Observations

- **Model footprint:** RSS grew from ~129 MB (idle, 1 camera before two
  concurrent inferences allocated both worker buffers) to ~164 MB after the
  first concurrent inferences and stayed flat across scenarios.
- **Single camera at 3 FPS** (333 ms frame interval) fits in the budget on
  this dev CPU with 2 intra-op threads: p50 221 ms, no drops, ~145% CPU.
- **4 and 8 cameras at continuous 3 FPS** exceed this dev CPU's capacity at
  `intra_op_threads=2`: p50 latency 362-372 ms > 333 ms cadence and CPU
  saturates at ~285%. The scheduler behaves as designed: stale pending frames
  are replaced (and overflow drops the oldest pending camera), so no queue
  growth or unbounded latency occurs (burst submits 96, processes 18, drops
  78, p99 stays under 386 ms).
- **Why 4-8 cameras can still be viable in production:** the motion gate runs
  the detector only on motion frames plus the 5 s heartbeat, so typical scenes
  sit at the `idle` profile (0.2 FPS per camera) instead of continuous busy,
  and the gate's active-hold/heartbeat parameters bound detector load.
- **Tuning candidates before the T1 gate:** raise `intra_op_threads` to 3-4
  on 4-core targets, run 1 worker x N intra-op vs N workers x 1-2 intra-op,
  confirm a newer CPU with AVX2 (N100/i3) lowers per-frame latency, and
  evaluate INT8 QDQ export (plan Section 6.4 optional optimization).
- **Open Phase 2 gate items:** benchmark on a T1-like mini-PC, 24 h real
  footage gate/threshold review, and latency-budget tuning against the
  targets in Section 9 of the plan.
