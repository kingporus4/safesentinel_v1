# ADR-001: Process-Isolated Media Ingest (FFmpeg Child Process per Camera)

- **Status:** Accepted (Phase 0 architecture lock)
- **Date:** 2026-12-21
- **Deciders:** Safe Sentinel owner / architecture baseline v1.2
- **Related:** `SYSTEM_ARCHITECTURE_AND_PLAN.md` Sections 6.2, 15.2, 17.1, 17.3, 18.2;
  `src/media/frame_source.hpp`

## Context

Safe Sentinel ingests untrusted RTSP bitstreams (H.264/H.265 and camera/NVR
quirks) on a customer-owned Windows or Linux edge box. Codec parsing and
decoding happen in native code (FFmpeg libav, kernel/driver-adjacent paths) where
a malformed stream or codec bug can crash, hang, or exhaust memory. A decoder
failure must never take down tracking, rules, evidence, alerting, or the HTTP
UI, and must never corrupt the event store.

Constraints from the locked baseline:

- Passive, read-only RTSP ingestion; never modify customer cameras or NVR/DVR.
- FFmpeg is built LGPL-only (no `--enable-gpl`, no `--enable-nonfree`) and
  dynamically linked in the later phases.
- Reference hardware: 4-core Intel N100 / Core i3, 8-16 GB RAM, 4-8 cameras,
  CPU-only; target analysis FPS 3 (1-6 configurable), evidence FPS 5.
- Everything downstream consumes decoded BGR frames behind `IFrameSource`
  (`start`, `read`, `stop`, `health`) and must stay independent of the capture
  adapter.
- Phase 0/1 requirement: lock the default isolation mechanism in an ADR; no
  untrusted bitstream decoding in the main engine process.

## Decision

1. **Default media boundary:** one supervised FFmpeg child process per enabled
   camera (`ProcessFfmpegSource` implementing `IFrameSource`). The child owns
   the RTSP connection and all bitstream parsing/decoding. The main process
   never links a bitstream decoder into its own address space.
2. **Transport:** decoded frames are streamed from the child over its stdout
   pipe as length-prefixed binary records (sequence, stream PTS, capture
   timestamps, width, height, pixel format, payload length, then tightly packed
   BGR24 pixels). The parent validates record bounds before copying into
   `media::Frame::bgr`. The blocking OS pipe is the backpressure mechanism: a
   slow consumer stalls the child instead of growing an unbounded queue. No
   unbounded buffering exists on either side; frames are dropped at the
   sampler, not by queue growth.
3. **Supervision and liveness:** the supervisor uses frame arrival as the
   primary heartbeat and child-process liveness as secondary. Missing frames
   beyond the camera `stall_timeout_seconds` (default 8 s) trigger a hard kill
   and reconnect. Restart attempts follow the configured
   `reconnect_backoff_seconds` (`[1, 2, 5, 10, 30]` default) with no tight
   retry loop. Children are killed and reaped as process groups (POSIX) or via
   Windows Job Objects so no orphan FFmpeg process survives supervisor exit or
   crash; leftover children from a prior crash are cleaned up at startup.
4. **Health and error states:** `SourceHealth` surfaces `connecting`,
   `streaming`, `reconnecting`, `failed_auth`, `stopped`, `failed`, frame and
   decode-error counters, reconnect count, and last error. Authentication
   failures (HTTP 401/403 or equivalent stderr classification) map to
   `failed_auth` and are surfaced in the UI without aggressive retries.
   RTSP transport defaults to TCP (`stream.transport`), with reconnect/stall
   behavior matching the site config.
5. **RTSP input hygiene:** camera URLs and credentials come from environment
   variables referenced by config (`stream.url_env`); URLs are never logged
   unredacted. Child stderr is captured with bounded buffering, redacted, and
   mapped to metrics/logs rather than forwarded raw to operators.
6. **Transport seam/future options:** pipe framing is private to `src/media`.
   A bounded shared-memory ring transport may later replace the pipe behind
   the same `IFrameSource` contract if Phase 2 measurements show pipe copy
   cost is material. A decode-worker process pool handling several cameras per
   worker is a permitted future refactor behind the same interface, but it is
   not the default.

## Alternatives Considered

| Option | Why not (now) |
|---|---|
| In-process FFmpeg/libav decode on a per-camera thread | A codec memory-safety bug or native hang takes down the whole engine; highest blast radius. Only allowed after an explicit owner-written decision following a stability/fuzz spike (Section 6.2). |
| Decode-worker process pool (shared-memory ring handoff) | Lower process count and copy overhead, but shared-memory ring synchronization and orphan cleanup on two OS families is substantially more complex in Phase 1, and one worker crash still drops several cameras at once. Retained as a performance-driven revision behind `IFrameSource`. |
| OpenCV `VideoCapture` | No control over RTSP-over-TCP, reconnect backoff, stall timeouts, auth classification, timestamps, or licensing boundary. |
| External `ffmpeg` CLI without supervisor (manual invocations) | No deterministic backpressure, liveness detection, health model, or guaranteed cleanup. |

## Consequences

- **Positive:** decoder crash/hang is contained to one camera child; engine
  and evidence DB remain consistent; clear licensing boundary (FFmpeg runs as
  a separate program / dynamically linked LGPL libraries); straightforward
  testing via killing or stalling the child process.
- **Negative:** 1 child process per camera (up to 8 extra processes on T1
  hardware); fixed-format BGR copy across the pipe has a per-frame CPU and
  memory-bandwidth cost that must be measured; stderr classification and
  timestamp handling add supervisor complexity; startup/shutdown ordering must
  be careful on Windows (Job Objects) and Linux (process groups).
- **Validation in Phase 1/2:** integration tests for connect, stream, stall,
  reconnect, auth failure, corrupt stream, and decoder child kill/restart on
  Windows and Linux; Phase 2 benchmark records per-camera CPU/RAM and pipe
  overhead on T1-like hardware. If budgets fail, re-evaluate transport
  (shared memory) or pool model with a follow-up ADR.
- **Phase 0 status:** this ADR records the isolation decision; implementation
  and the Windows/Linux RTSP loop rig arrive in Phase 1, and the handoff
  measurements are validated in the Phase 2 benchmark. Phase 0 does not ship
  any media decoder in the build.
