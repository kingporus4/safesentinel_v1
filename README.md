# Safe Sentinel

Local-first edge appliance that watches existing CCTV/RTSP cameras and raises
explainable alerts for **wrong time / wrong place / wrong moment** events. It
runs on customer-owned hardware (CPU-only), ingests camera sub-streams
passively in read-only mode, and puts visual evidence behind every alert
(snapshot + clip).

The locked design baseline is
[`SYSTEM_ARCHITECTURE_AND_PLAN.md`](SYSTEM_ARCHITECTURE_AND_PLAN.md) (v1.2).

## Status: Phase 7 - Hardening, Observability, Packaging & Release Tooling

Implemented and covered by tests:

- CMake/Ninja project with pinned dependencies (including OpenCV 4.14.0, the
  hash-pinned LGPL FFmpeg shared build, and ONNX Runtime 1.32.0 CPU), compiler
  warning gates, sanitizer presets, and a Windows + Linux CI workflow.
- Core utilities (`sentinel::core`): `Result`/`Status` error model, version
  embedding, monotonic/wall clock helpers, ULID-style event ids, libsodium
  crypto (Argon2id, AES-256-GCM, SHA-256, HMAC-SHA256), metrics registry,
  secret-redacting structured logging (spdlog), and bounded queue.
- SQLite wrapper + forward-only migration framework with the locked v1 schema,
  the `baseline_meta` v2 migration and repositories for camera health, events,
  alerts, auth, config, system events and baseline statistics
  (`sentinel::store`, `sentinel::baseline`).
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
  (frames decoded/analyzed/evidence, PTS range, decode errors/reconnects). When
  `--config` points at an existing site config, the Phase 2 vision pipeline
  also runs (see "Vision Pipeline and Benchmark").
- Vision, motion gate, inference and tracking (`sentinel::vision`,
  `sentinel::track`, minimal `sentinel::geom` polygons):
  - ONNX Runtime 1.32.0 CPU pinned from the official hash-verified release
    archives. `DetectorModel` verifies the model SHA-256, validates the
    input/output contract, owns one shared session (two warm-up runs, sequential
    execution, configurable op threads) and `OnnxRuntimeBackend` adds
    per-worker preprocessing buffers and decode-error accounting.
  - Letterbox preprocessing (INTER_LINEAR, pad 114, RGB/BGR, `scale_0_1` /
    ImageNet normalization, NCHW/NHWC, float32, preallocated buffers).
  - Model adapters: `DfineAdapter` (NMS-free top-k outputs), `YoloV8Adapter`
    (raw head + class-agnostic NMS), `GenericNmsAdapter`; per-class confidence
    and minimum box width thresholds, class-map filtering, letterbox undo,
    clamping and NaN/Inf rejection.
  - Golden fixtures: recorded D-FINE Nano output tensors plus reference-decoded
    expected detections (`tests/fixtures/golden/dfine_nano_coco_v1/`) and a tiny
    contract ONNX model for model-free CI tests, generated by
    `tools/generate_vision_fixtures.py`.
  - `MotionGate`: grayscale downscale, adaptive background, absdiff/threshold/
    3x3 open, zone-union scope mask with margin, changed/blob ratios, active
    hold, heartbeat and lighting-change suppression with cooldown.
  - Privacy mask rendering for the analysis and evidence stages; polygon
    primitives (`point_in_polygon` with boundary-inclusive grid test,
    `rasterize_union_mask`).
  - `Tracker`: ByteTrack-lite + 8-state Kalman, two-stage Hungarian IoU
    association with greedy fallback, class-swap penalty, TENTATIVE ->
    CONFIRMED -> LOST -> REMOVED lifecycle, class majority vote, EMA-smoothed
    velocity/speed/heading/acceleration, anchor trajectory, stationary
    accumulator and per-zone dwell tracking.
  - `InferenceService`: bounded fair round-robin scheduler (one pending request
    per camera, newest frame replaces stale pending, drop-oldest overflow),
    worker pool with per-worker backends, `detect_latency_ms` / `queue_depth` /
    `frames_dropped` metrics.
  - Reference benchmark harness `sentinel-vision-bench` and dev-hardware report
    in `docs/benchmarks/phase2-dev-hardware.md`.
- Geometry, schedules and rules (Phase 3):
  - `sentinel::geom`: anchor extraction, segment intersection and direction-side
    line crossing, allowed-heading tolerance checks, 4-point DLT homography
    (ground-plane projection, metric distance, reprojection error), polygon
    primitives, and a timezone-aware `Schedule` evaluator (overnight windows,
    start-day `days` semantics, inclusive start/exclusive end boundaries,
    `include_dates`/`exclude_dates`, `full_day`, `site_holidays` calendar
    `exclude`/`include_only` modes, DST spring-forward gaps skipped and
    fall-back ambiguous times matching once). Config validation rejects unknown
    IANA timezones.
  - `sentinel::rules`: R1-R8 definitions and JSON parsing with Section 8.6
    defaults, typed parameter families, `rule_version` hashes, fused score
    (`s_conf`/`s_persist`/baseline sub-score), and evaluators for
    `zone_presence`, `loitering`, `stationary` (with per-zone/class
    `StationaryMemory` track-break continuation), `wrong_direction`, `proximity`
    (near-miss pairs with lost-track grace), `crowding`, `line_crossing` and
    `baseline_anomaly` (wired to the Phase 6 statistical baseline layer).
  - `RuleEngine` instance state machine (IDLE -> CANDIDATE -> ACTIVE ->
    COOLDOWN) with persistence hit windows, release grace, subject/zone/rule
    cooldown scopes, severity escalation after `escalate_after_seconds`,
    schedule gating, monotonic-clock state (wall-clock jumps never shorten
    cooldowns or dwell), throttled active updates and clean shutdown close.
  - `EventRepo`: event insert, progress update and close over the `events`
    table (SQLite WAL).
  - Shared `CameraPipeline` (privacy masks -> motion gate -> tracker -> rule
    engine) used by both `--simulate-video` and `run`.
- Runtime `run` now wired end-to-end: per-camera thread decodes -> `FrameSampler`
  -> analysis privacy masks -> `MotionGate` -> shared `InferenceService`
  (per-model worker pools, newest-frame replacement, one request in flight per
  camera) -> `Tracker` -> `RuleEngine` -> `EventRepo` rows plus structured
  `rules` logs and metrics (`frames_analyzed`, `detector_runs`,
  `frames_dropped`, `tracks_active`, `events_confirmed_total`,
  `detect_latency_ms`). A missing/corrupt detector model fails startup instead
  of running blind. `--simulate-video --config` emits a deterministic `events`
  array (confirmed/updated/closed, ULID ids from a synthetic epoch) alongside
  `tracks` and `zones`.
- Evidence and alerts (Phase 4):
  - Event store lifecycle: `EventRepo` now exposes evidence, notification and
    acknowledgement columns plus crash-recovery helpers (`close_active_events`,
    `mark_interrupted_clips`); new `AlertRepo` outbox and `SystemEventRepo`
    over the existing v1 schema (no migration needed).
  - Evidence Service (`sentinel::evidence`, Sections 6.11 / 8.10 / 10.3):
    - Per-camera JPEG pre-roll ring buffer sized `ceil(pre_seconds *
      evidence_fps) + 1`, fed by a bounded encode worker (64-frame FIFO queue,
      newest frames encoded to `<= max_width`, drop + metric when full, never
      blocking the camera loop). Evidence privacy masks and overlays (boxes,
      class/track, camera, timestamp) are burned in on the worker thread.
    - Atomic snapshot at event confirmation
      (`snapshots/YYYY/MM/DD/<event_id>.jpg`, site-local date; full analysis
      resolution with rule name/time banner; written `.tmp` -> rename).
    - Post-roll spool in `data/tmp/event_<id>/`; clip assembly via the ADR-002
      fallback chain (`libopenh264` H.264 in MP4 with `+faststart` -> native
      `mpeg4` in MP4 -> `mjpeg` in AVI), retried once across the chain and
      finalized atomically; `clip_status` transitions
      `pending -> ready | failed | skipped_disk_pressure` with no GPL codecs.
    - Startup recovery: stale spool dirs/`.tmp` files removed, active events
      closed (`closed_by_restart`), pending clips marked `failed`
      (`interrupted_clips`), with `system_events` entries.
    - Retention purge (`retention_days`, default 30) nulls purged paths while
      keeping event history; `max_storage_gb` budget and 80/90% disk watermarks
      pause clip assembly and purge oldest clips (low severity first).
  - Alert Dispatcher (`sentinel::alert`, Section 6.12): durable SQLite outbox
    with `event:channel:purpose` idempotency keys, per-channel severity
    filters, quiet-hours schedules (non-critical suppressed, critical always
    delivered), per camera/rule `max_alerts_per_hour` flood control
    (`suppressed` rows + metric, events always kept), retries with backoff
    1 s / 5 s / 30 s / 2 min / 10 min / 30 min (8 attempts default, honoring
    `Retry-After`), permanent-vs-retryable classification, Telegram
    `sendPhoto`/`sendVideo`/`sendMessage` (global 1 msg/s rate limit) and
    generic webhook channels, configurable templates, and `clip_ready` /
    `event_closed` follow-ups.
  - Webhook deliveries POST the Section 7.3 event JSON with
    `X-SafeSentinel-Timestamp` (Unix seconds) and `X-SafeSentinel-Signature` =
    hex HMAC-SHA256(secret, `"<timestamp>.<body>"`), plus
    `X-SafeSentinel-Event` and `X-SafeSentinel-Purpose`; optional
    `snapshot_base64` and `public_base_url` snapshot/clip links. Documented in
    `docs/phase4-evidence-and-alerts.md`.
  - Platform HTTP client: WinHTTP on Windows, libcurl on Linux (TLS
    verification enabled); cpp-httplib v0.72.0 (MIT, hash-pinned) provides the
    mock Telegram/webhook servers in integration tests and is ready for the
    Phase 5 embedded API.
  - Runtime `run` wiring: sampled evidence frames feed the ring buffer, rule
    confirmation writes the snapshot and opens the clip session, clip-ready
    callbacks and event closes enqueue outbox rows, the dispatcher runs in the
    background, and startup recovery runs before cameras start.
- Embedded server, authentication and configuration lifecycle (Phase 5):
  - `sentinel::api` HTTP server (cpp-httplib v0.72.0, hash-pinned, in-process):
    static web root + HTML entry pages, JSON error model
    (`{"ok":false,"error":{code,message}}`), security headers (CSP, nosniff,
    frame deny, referrer/permissions policy, `Cache-Control: no-store` for API),
    default 2 MiB request body limit (413 JSON before handlers), JSON-only body
    enforcement (415 for `text/plain` forms), structured access logging.
  - Authentication/RBAC (`AuthService` + `AuthRepo`): first-run bootstrap token
    printed to the console (or `SAFE_SENTINEL_SETUP_TOKEN`) gating
    `POST /api/setup`, Argon2id password hashing with policy (>= 10 chars,
    common-password block list), 256-bit session tokens stored as SHA-256
    hashes in `sessions` with HttpOnly + SameSite=Strict cookies, 8 h idle /
    24 h absolute expiry, max 10 sessions per user (oldest revoked),
    constant-time CSRF tokens bound to the session (`X-CSRF-Token`, double
    submit cookie), 5-failure username+IP lockout for 5 minutes, account
    lockout/session revocation on password change, RBAC roles
    `admin`/`operator`/`viewer`, user management APIs and `audit_log` records
    for auth/user/config/evidence actions.
  - Encrypted secret store (`core::SecretStore`, `secrets.enc`): AES-256-GCM
    per-secret nonce, master key from `SAFE_SENTINEL_MASTER_KEY` (64 hex or
    base64) or a generated `secrets.key` (0600 best effort); referenced env
    names resolve process environment -> `secrets.enc`.
  - Configuration lifecycle (`ConfigService` + `ConfigRepo`): saved draft
    (`configs/draft.json`), schema + semantic + runtime validation with
    `{path, code, message}` error lists, atomic `POST /api/config/apply` that
    increments `config_version`, writes the site config, redacted
    `configs/active.json`, unredacted `configs/history/v<N>.json` rollback
    snapshots and redacted `config_history` rows, rollback as a new version,
    import/export (redacted), JSON schema download, and secret-marker
    restoration so redacted configs round-trip without leaking or losing
    literal secrets.
  - Hot reload (`Runtime::apply_config`): validates and stages models/services
    before touching running state; reconfigures camera runners in place when
    only zones/rules/pipeline settings changed (no media restart), restarts
    only cameras whose stream fields changed, starts/stops runners for
    added/removed cameras, reconfigures evidence camera contexts (keeping
    unchanged ring buffers), baseline camera profiles/global settings,
    verification config and alert channels/bindings/schedules, and prunes
    unused inference services.
  - REST and media endpoints (Section 18.2): health/readiness, setup/login/
    logout/me/password, users CRUD, config draft/validate/apply/history/
    rollback/export/import/schema, cameras list + RTSP/video connection test +
    snapshot capture through the isolated media child, low-FPS annotated
    `preview.jpg` via `PreviewHub` (rendered only while viewed), events
    filter/pagination/stats/detail, operator feedback and Guard ack, ID-locked
    id-based snapshot serving and clip streaming with HTTP Range (206) for
    `<video>` seeking, Guard Co-Pilot overview (plain-language cards, notices,
    guard_ui) and shift handover summary with overnight shift windows, alert
    outbox/test-send/manual-retry, real baseline coverage/reset APIs (Section
    6.9/18.2), system health/metrics/log tail/version, redacted diagnostics ZIP
    and online SQLite backup (store-only ZIP) with restore dry-run validation.
  - Vanilla HTML5/CSS/JS Web UI (`web/`, no build step, no external assets,
    CSP `script-src 'self'`):
    - Admin console (`index.html` + `admin.js` + `admin-config.js`): setup
      wizard, login, dashboard (camera health, unreviewed counts, 7-day event
      bars, outbox, baseline coverage), camera monitor with connection
      test/snapshot, live annotated preview polling, events feed + detail with
      snapshot/clip/video playback, verdicts and AI verification badge,
      baseline coverage/warm-up page with reset controls, users, system
      (health, logs, metrics, config history + rollback, import/export,
      backup/restore dry-run, diagnostics), version/licenses, and configuration
      editors sharing one draft/validate/apply/discard toolbar: cameras &
      streams, interactive canvas for zones, privacy masks and direction arrows
      (aspect-ratio letterbox aware, drag/right-click vertex editing, undo),
      rule template builder (type presets, classes, zones, schedule, channels,
      params/persistence/cooldown), schedules editor, alert channels + outbox,
      advanced raw JSON.
    - Guard Co-Pilot (`guard.html` + `guard.js` + `guard.css`, default landing
      for the operator role): calm green "All Clear — Watching N cameras"
      idle screen, plain-English alert cards ("Person near Loading Bay 2
      (2:44 AM)" with "Why this alert?" sentence; no track ids/z-scores/model
      names), gentle Web Audio chime (requires "Enable sound"), muted
      auto-play clip preview (configurable seconds) with snapshot fallback and
      "Clip ready in a few seconds" in-place update, big one-tap
      "Checked / Handled" and "Authorized / Ignore" actions with reason
      presets + note (keyboard shortcut A), amber plain-language notices, and
      an "End shift / Handover" summary with copy/print.
  - CLI/runtime wiring: `run` enables the HTTP UI (`--bind`, `--port`, env
    `SAFE_SENTINEL_BIND_ADDR` / `SAFE_SENTINEL_PORT`), prints the first-run
    setup token to the console, resolves the web root relative to the
    executable or working directory, and stops HTTP before camera/evidence
    shutdown.
- Statistical baseline, homography validation and optional VLM hook (Phase 6):
  - `sentinel::baseline` (Sections 6.9 / 8.9): per-camera tumbling-window
    aggregation (`object_count` unique confirmed tracks entering a zone,
    `max_dwell_seconds`, `mean_speed`), Welford statistics per
    `(camera, zone, class, local dow, hour, zone_hash)` in `stats_hourly`,
    `baseline_meta` (v2 migration) for warm-up/drift metadata and
    `baseline_windows` raw observations, robust sigma floor, absolute-delta
    guards, warm-up (7 days AND min samples; no anomalies while warming up),
    `zone_hash` invalidation when zone geometry/classes change, site-holiday
    exclusion, batched maintenance-thread persistence, daily EWMA drift
    adaptation at/after 03:00 site-local time with ±20% per-adaptation variance
    bounds, raw-window pruning (7 days) and `baseline_days` retention, and
    scoped reset/coverage reporting.
  - Rule/scoring integration: R8 `baseline_anomaly` receives boundary
    `BaselineEvaluation`s (class filtered by `target_classes`; cached
    evaluations replay with `at_boundary=false` so persistence is evaluated per
    bucket boundary; at most one active event per `(zone, metric)`), and
    deterministic rules with `use_baseline: true` receive the matched baseline
    sub-score in the fused score. `CameraPipeline`/`CameraRunner`/`Runtime`
    wire the aggregator/service through startup, shutdown and hot reload.
  - Accelerated 7-day simulation test (10,080 one-minute windows): cold-start
    silence including an injected day-2 spike, persisted day-7 spike detection
    (`z=96`, `s_b=1`), warm-up/coverage reporting, reset cold-start and EWMA
    drift bounds.
  - Homography validation: normalized image points, finite world points, >=4
    non-collinear correspondences and RMS reprojection error <= 1.0 m in both
    schema-adjacent semantic validation and rule parsing; metric
    speed/distance paths covered for stationary, loitering and proximity rules.
  - Optional VLM verification hook (`sentinel::verify`): `verification`
    config section (off/async/gated, OpenAI-compatible endpoint URL/env,
    API-key env, model, prompt template, timeout, `max_wait_ms`, per-camera/
    minute and global daily caps, minimum severity); `OpenAiCompatibleVerifier`
    sends the snapshot JPEG + prompt only (no clip); async attaches results
    after immediate alerting, gated holds alert enqueueing up to
    `max_wait_ms`; every transport/HTTP/parse/rate-limit/missing-endpoint path
    fails open and stores `verification_json` (`verified`/`rejected`/
    `unverified` + verdict/reason/confidence/mode); results appear in event
    API payloads, alert payloads and the admin event detail badge. No VLM is
    bundled.
  - Baseline UI: Admin **Baseline** page (coverage summary cards, per-zone/
    class state/warm-up day/sample/bucket counts, reset all and per-zone reset
    controls for admins, recent `baseline_anomaly` events), dashboard coverage
    card/system health summary and real `/api/baseline/coverage` /
    `/api/baseline/reset` endpoints; health includes a `verification`
    component.
- Hardening, observability, packaging and release tooling (Phase 7):
  - Security red-team pass and fixes: strict double-submit CSRF (header +
    matching HttpOnly `safe_sentinel_csrf` cookie + session-bound HMAC),
    HttpOnly session/CSRF cookies, additional security headers
    (`X-Permitted-Cross-Domain-Policies: none`, COOP/CORP same-origin),
    snapshot download auditing, zip-slip rejection in restore/archive parsing
    (`read_zip` rejects absolute/`..`/backslash entry names), and a dedicated
    `api_red_team_test` suite (headers, forged sessions, no session fixation,
    CSRF cookie requirement, SQL injection filters, traversal URLs, zip slip,
    and a secret-leak scan across config/export/cameras/health/logs/events/
    diagnostics).
  - Observability completion: `system` component in `/api/system/health`
    (process RSS/CPU via Windows psapi / Linux `/proc`, DB size, active log
    size), admin `GET /api/system/events` (limit/level filters, redacted
    details), **System notices** table on the admin System page, system events
    included in the redacted diagnostics ZIP, and `SAFE_SENTINEL_LOG_LEVEL`
    override (rotating file sink remains 10 MB × 10).
  - Packaging: `scripts/package_linux.sh` builds portable `.tar.gz` and `.deb`
    (hardened systemd unit, dedicated `safe-sentinel` user, `/opt` layout,
    `/etc/safe-sentinel` config/env template, `/var/lib/safe-sentinel` data,
    bundled `libonnxruntime.so*`, postinst/prerm/postrm preserve-or-purge
    semantics); `scripts/package_windows.ps1` builds the x64 zip and
    `packaging/windows/` provides `install-service.ps1`/`uninstall-service.ps1`
    (LocalService service, data ACL, setup token, private firewall opt-in,
    Start Menu shortcut, data-preserving uninstall) plus the WiX MSI template;
    optional multi-stage `Dockerfile`/`docker-compose.yml` (non-root UID 10001,
    `/data` + config volumes, healthcheck); `tools/check_licenses.py` verifies
    license texts/notices and generates a CycloneDX 1.5 SBOM; CI uploads Linux
    packages, Windows zip and SBOM artifacts.
  - Performance/soak/chaos: `scripts/soak_chaos.py` health/RSS/CPU soak sampler
    with JSON report, and `runtime_soak_chaos_test` (camera streaming + invalid/
    valid hot-reload chaos + health polling smoke).
  - Documentation set: install guide, operator quickstart, tuning guide,
    backup/restore, privacy notice template, support runbook and API reference
    (see `docs/`).
- Native desktop shell (`safe-sentinel-desktop`, Win32 + WebView2 on Windows,
  GTK 3 + WebKit2GTK 4.1 on Linux):
  - Embeds the Safe Sentinel runtime on a loopback ephemeral port with
    per-user config/data (`%LOCALAPPDATA%\SafeSentinel` on Windows,
    `$XDG_DATA_HOME/SafeSentinel` = `~/.local/share/SafeSentinel` on Linux), or
    attaches to an existing server with `--attach <url>`; `--config` and
    `--data-dir` override the embedded defaults.
  - First-run setup dialog shows the one-time token and autofills the setup
    form; single-instance activation; window geometry persistence; kiosk mode
    (`--kiosk`, `F11` toggle, `Esc` exit); Windows tray icon with Open / Guard /
    Kiosk / Quit and close-to-tray; same-origin `window.open` opens a new app
    window while external links go to the system browser; downloads go to the
    user's Downloads folder with sanitized, collision-free names; page
    permissions are denied; devtools only with
    `SAFE_SENTINEL_DESKTOP_DEVTOOLS=1`.
  - `web/desktop-bridge.js` exposes `window.SafeSentinelDesktop.notifyAlert`
    over WebView2 `chrome.webview.postMessage` or WebKit
    `window.webkit.messageHandlers.safeSentinel`; the Guard page notifies only
    for newly seen alerts (after its chime), the host shows suppressed-while-
    foreground native notifications (tray balloon on Windows, `GNotification` on
    Linux) with a 1.5 s debounce / 15 s per-event dedup, and notification clicks
    open Guard mode. Documented in `docs/desktop-app.md`.
  - Packaged in the Windows zip (`safe-sentinel-desktop.exe` +
    `WebView2Loader.dll`, Start Menu/WiX shortcut `--attach ... [--kiosk]`) and
    Linux `.deb`/`.tar.gz` (`/usr/bin/safe-sentinel-desktop` wrapper, `.desktop`
    entry, hicolor icon, `Recommends` GTK3/WebKitGTK); CI installs the
    GTK/WebKitGTK dev packages and smoke-checks the Linux desktop binary;
    `api_web_ui_test` covers the bridge/guard wiring.

Not yet implemented:

- Release-infra/field G7 steps: clean-VM install-and-run validation on fresh
  Windows 10/11 and Ubuntu 22.04/24.04 images, signed MSI build via
  WiX/Authenticode certificate, a real 72-hour soak on reference T1 hardware
  with pilot RTSP streams, and legal review of notices/LGPL/OpenH264 codec
  choice. Packaging scripts, SBOM checks and the soak harness are ready.
- Homography calibration wizard UI (click ground points + dimensions) and
  camera-world metric overlays remain backlog items; homography configuration
  and world-unit rules are implemented.
- Bundled local VLM model and provider-specific adapters are not included; the
  hook targets operator-configured OpenAI-compatible local/HTTP endpoints
  (disabled by default).
- Built-in HTTPS listener (`--tls-cert`/`--tls-key`): the pinned cpp-httplib
  target is compiled without a TLS backend; serve the LAN HTTP UI behind a TLS
  reverse proxy if encryption in transit is required (TLS support and
  self-signed setup tracked for Phase 7/8).
- `--diagnostics` CLI command still prints a banner and exits `3`
  (the same redacted diagnostics ZIP is downloadable from
  `GET /api/system/diagnostics` in the admin console).
- Phase 2/3 gate leftovers: T1-like mini-PC benchmark and tuning, 24 h
  real-footage threshold review, rule-state persistence across process
  restarts (crashed active events are closed by Phase 4 startup recovery;
  in-flight rule state is not resumed).
- Phase 4/5 manual gates: codec playback matrix (Chrome/Edge/Firefox HTML5
  video, VLC, Windows Media Player), clean-VM walking-skeleton install, and an
  automated browser smoke test (Playwright-style; manual verification of the
  Guard and Admin console flows against simulated video is recommended).
  Local CI covers the same flows at API level plus static UI asset checks.

## Prerequisites

- CMake 3.25+, Ninja, and a C++20 compiler (GCC 12+, Clang 16+, or MSVC 2022).
- Linux: `libsodium-dev`, `libcurl4-openssl-dev`, FFmpeg libav development
  packages, and (for the desktop shell) `pkg-config`, `libgtk-3-dev` and
  `libwebkit2gtk-4.1-dev`:
  `sudo apt-get install -y libsodium-dev libcurl4-openssl-dev pkg-config libgtk-3-dev libwebkit2gtk-4.1-dev ffmpeg libavformat-dev libavcodec-dev libavutil-dev libswscale-dev`.
  Pass `-DSENTINEL_BUILD_DESKTOP=OFF` to skip the desktop target on headless
  build hosts (the Docker builder does this).
  Windows: no extra install. libsodium 1.0.22, OpenCV 4.14.0, the LGPL FFmpeg
  shared archive and ONNX Runtime 1.32.0 CPU are fetched automatically
  (ONNX Runtime is downloaded and hash-verified on Linux too). Running
  `safe-sentinel-desktop.exe` on Windows additionally needs the Microsoft Edge
  WebView2 Runtime (Evergreen, not bundled; present by default on Windows 11
  and current Windows 10).
- Network access on the first configure so CMake can fetch and verify the
  pinned third-party archives listed in `cmake/Dependencies.cmake`. The static
  OpenCV build and the ONNX Runtime archives make the first build noticeably
  longer.
- Python 3.10+ is only needed for the offline model export and vision fixture
  generation tools.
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
sudo apt-get install -y libsodium-dev ninja-build pkg-config \
  libgtk-3-dev libwebkit2gtk-4.1-dev ffmpeg \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libcurl4-openssl-dev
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
  --port <1-65535>           HTTP UI port (default: 8080)
  --bind <address>           HTTP UI bind address (default: 0.0.0.0; use 127.0.0.1 for local only)
  --validate-config <path>   Validate a site configuration file and print a JSON report
  --simulate-video <path>    Offline simulation against a recorded video
  --diagnostics              Print the diagnostics bundle to stdout
  --version                  Print version information
  --help                     Print usage

Exit codes: 0 success, 1 invalid or unreadable configuration, 2 usage error,
            3 command unavailable in this build,
            4 runtime startup or video simulation failed.
```

Desktop shell (`safe-sentinel-desktop`, see `docs/desktop-app.md`):

```text
safe-sentinel-desktop [--attach <url>] [--kiosk] [--config <path>] [--data-dir <path>]
```

Without `--attach` it starts an embedded engine on a loopback ephemeral port
and opens the web UI in a native window (Win32 + WebView2 on Windows, GTK 3 +
WebKit2GTK 4.1 on Linux); with `--attach http://host:8080/` it points at an
existing server. `--kiosk` starts fullscreen (`F11` toggles, `Esc` exits).
On Windows the close button hides to the tray and `safe-sentinel-desktop.exe` is
the Start Menu shortcut target created by `install-service.ps1` (add `-Kiosk`
for a kiosk shortcut); on Linux the `.deb`/`.tar.gz` install a
`safe-sentinel-desktop` wrapper, desktop entry and icon.

`--validate-config` prints `{"ok", "errors", "warnings"}` and exits `0` for a
valid config (warnings allowed) or `1` when the file is unreadable/invalid:

```powershell
build\windows-mingw-debug\bin\safe-sentinel.exe --validate-config configs\sentinel.example.json
```

`--simulate-video <path>` decodes the recorded file and prints a JSON summary.
Without a config it only decodes and samples (media-only summary). When
`--config` points at an existing site config, the shared `CameraPipeline` runs
on the sampled analysis frames: privacy masks (analysis stage) -> motion gate
-> detector (`runtime.inference.model_id`; the model path is resolved relative
to the working directory, `--data-dir`, or the config directory) -> tracker ->
rule engine -> zone dwell. The summary then also includes `tracks`, `zones`,
`events` (confirmed/updated/closed with deterministic ids from a synthetic
epoch), `detector_runs`, `gate_skips`, `detections_total`,
`backend_decode_errors` and `lighting_events`. The camera `stream.url` is
ignored in simulation; the file argument is the source.

```powershell
# export the default model first: python tools/export_models.py
build\windows-mingw-release\bin\safe-sentinel.exe --config configs\sentinel.example.json --simulate-video tests\fixtures\video\sample_160x90_10fps.mp4
```

Media-only summary (no config file at the `--config` path):

```powershell
build\windows-mingw-release\bin\safe-sentinel.exe --simulate-video tests\fixtures\video\sample_160x90_10fps.mp4
```

With no action flag, `safe-sentinel --config <path> --data-dir <path>` runs the
full node until SIGINT/SIGTERM, including the embedded HTTP server and Web UI
(default `http://<host>:8080/`, `--bind`/`--port` or `SAFE_SENTINEL_BIND_ADDR`
/ `SAFE_SENTINEL_PORT` override):

- on first start, prints a one-time setup token to the console and shows the
  setup wizard at `/` (creating the first administrator and optionally setting
  the site name/timezone); after setup, administrators land in the admin
  console, operators are taken straight to the Guard Co-Pilot view at `/guard`,
  and viewers get read-only access;

- validates the site config (invalid/unreadable config prints the JSON
  validation report and exits `1`);
- loads the detector model(s) and fails startup with a clear error when a model
  is missing or its SHA-256 does not match;
- creates the data directory layout and opens `<data-dir>/sentinel.db`
  (migrations + `quick_check`);
- writes the redacted effective config to `<data-dir>/configs/active.json`;
- starts one `CameraRunner` per enabled camera. Sources come from `stream.url`
  or `stream.url_env`: `rtsp://`/`rtsps://` URLs use the isolated RTSP child,
  anything else is treated as a looped, real-time paced recorded file. A
  missing `url_env` variable marks that camera `failed` without stopping other
  cameras;
- per camera: sampled analysis frames go through analysis privacy masks, the
  motion gate, the shared inference worker pool, the tracker and the rule
  engine; confirmed/updated/closed rule events are persisted to the `events`
  table and logged as structured `rules` records;
- starts the configuration lifecycle service (draft/validate/apply/rollback,
  hot reload), authentication service, alert dispatcher, evidence service,
  statistical baseline service (window commits, Welford batches, drift
  maintenance), optional VLM verification service and HTTP API; configuration
  applied from the UI is hot-reloaded (cameras whose stream fields did not
  change are reconfigured in place; evidence, baseline, verification and alert
  configuration are updated atomically);
- updates `camera_health`, per-camera metrics and JSON logs in
  `<data-dir>/logs/sentinel.log`;
- on stop, stops the HTTP server first, joins camera threads (closing active
  rule events), stops the baseline and verification services (flushing pending
  baseline windows/metadata), stops evidence/alert workers, flushes final
  health rows, checkpoints the WAL and closes the database.

`sentinel-media-child` must sit next to `safe-sentinel` in `bin/` (or be
overridden with `SAFE_SENTINEL_MEDIA_CHILD`). `--diagnostics` still prints a
banner and exits with code `3`; the redacted diagnostics ZIP is available from
the admin console or `GET /api/system/diagnostics`. See
`docs/phase5-server-auth-ui.md` for the API/UI walkthrough and security notes,
and `docs/phase6-baseline-and-verification.md` for baseline math/config, the
optional VLM verification hook and homography validation.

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

## Vision Pipeline and Benchmark

Libraries: `sentinel::geom` (minimal polygon primitives), `sentinel::vision`
(letterbox preprocessing, D-FINE/YOLOv8/generic-NMS adapters, ONNX Runtime
model + backend, motion gate, privacy masks, inference scheduler) and
`sentinel::track` (Kalman, Hungarian assignment, tracker). Unit and golden
tests run in CI; tests requiring the real D-FINE model skip automatically when
`models/dfine_nano.onnx` is absent (`python tools/export_models.py` regenerates
it; SHA-256 is verified before load).

Selection and tuning come from the site config: `runtime.analysis_fps`,
`runtime.motion_gate`, `runtime.inference` (`model_id`, thresholds, minimum box
widths, op threads), `runtime.tracker`, camera `zones` / `privacy_masks`, and
per-camera `runtime_overrides`.

Reference benchmark harness:

```powershell
cmake --build --preset windows-mingw-release --target sentinel-vision-bench
.\build\windows-mingw-release\bin\sentinel-vision-bench.exe --seconds 3 --cameras 1,4,8 --workers 2 --out bench.json
```

It runs `idle` (heartbeat 0.2 FPS/camera), `busy` (3 FPS/camera) and `burst`
(3 FPS + periodic 3-frame bursts) scenarios through `InferenceService` +
`OnnxRuntimeBackend` and reports JSON lines with latency percentiles
(`detect_latency_ms`), processed/dropped counts, process CPU % and RSS.
Recorded numbers, environment and notes: `docs/benchmarks/phase2-dev-hardware.md`.

Vision test fixtures are generated by:

```bash
python tools/generate_vision_fixtures.py [--video <clip> --frame <n>]
```

It writes the tiny contract ONNX model (`tests/fixtures/models/`) and, when
`models/dfine_nano.onnx` exists, the recorded D-FINE golden output tensors plus
expected detections (`tests/fixtures/golden/dfine_nano_coco_v1/`).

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
src/store/    SQLite wrapper, migrations (v1 + baseline_meta v2), HealthRepo,
              EventRepo, SystemEventRepo, AlertRepo, AuthRepo, ConfigRepo
src/app/      CLI, validate-config, StreamHealthReporter, runtime, CameraPipeline,
              vision/rule/evidence config parsing, --simulate-video
src/media/    IFrameSource contract, SSFR wire format, ChildProcess, FrameSampler,
              ProcessFfmpegSource, FileSource, TestVideoSource, error classifier
src/media_child/  isolated FFmpeg libav decode child executable
src/vision/   preprocessing, model adapters, DetectorModel, OnnxRuntimeBackend,
              motion gate, privacy masks, InferenceService
src/track/    Kalman filter, Hungarian assignment, ByteTrack-lite tracker
src/geom/     polygons, anchor/line/direction geometry, homography, timezone
              schedule evaluator
src/rules/    rule definitions/config, evaluators R1-R8, StationaryMemory,
              rule engine state machine, event lifecycle, scoring
src/baseline/ baseline math/config/zone_hash, BaselineRepo, window aggregator,
              BaselineService (Welford, warm-up, drift, reset, coverage)
src/evidence/ evidence ring buffer, overlays/JPEG, atomic files, FFmpeg libav clip
              encoder (libopenh264/mpeg4/mjpeg), EvidenceService (snapshots,
              spool, retention, watermarks, recovery)
src/alert/    alert outbox dispatcher, Telegram/webhook channels, templates,
              HMAC payload signing, WinHTTP/libcurl HTTP client
src/verify/   IVerifier contract, verification config/HTTP client (OpenAI-
              compatible), VerificationService (off/async/gated, rate limits,
              fail-open, verification_json)
src/api/      embedded HTTP server, auth/RBAC, config lifecycle, REST/media routes,
              Guard presenter, preview cache, diagnostics/backup ZIP
web/          vanilla HTML5/CSS/JS admin console (index.html, admin.js,
              admin-config.js), Guard Co-Pilot view (guard.html, guard.js) and
              the native-shell bridge (desktop-bridge.js)
src/desktop/  native desktop shell: Win32 + WebView2 host (main.cpp,
              desktop_shell.cpp, webview_host.cpp, tray.cpp) and Linux GTK 3 +
              WebKit2GTK 4.1 host (main_linux.cpp, desktop_shell_linux.cpp)
assets/       Safe Sentinel application icon (.ico for Windows, .png for Linux)
third_party/webview2/  vendored WebView2 SDK headers, x64 loader DLL and licenses
packaging/    Windows install/uninstall service scripts + WiX MSI template,
              Linux postinst/prerm/postrm + hardened systemd unit + env template +
              desktop entry, Docker entrypoint
scripts/      local RTSP loop rig, Linux/Windows packaging scripts, soak harness
tools/check_licenses.py  license verification + CycloneDX SBOM generator
Dockerfile / docker-compose.yml  optional container build/runtime
docs/benchmarks/  Phase 2 reference benchmark reports and Phase 7 hardening notes
docs/desktop-app.md  desktop shell modes, bridge protocol, packaging, limits
tests/        unit tests, golden fixtures, integration tests (media pipeline,
              mock Telegram/webhook HTTP delivery, API red-team, runtime soak),
              test helper executables, vision bench/tools
```

## Documentation and Compliance

- Architecture and roadmap: `SYSTEM_ARCHITECTURE_AND_PLAN.md`
- Decisions: `docs/adr/ADR-001-media-isolation.md`,
  `docs/adr/ADR-002-clip-codec-licensing.md`
- Phase 4 evidence and alerts: `docs/phase4-evidence-and-alerts.md`
- Phase 5 server, auth and web UI: `docs/phase5-server-auth-ui.md`
- Phase 6 baseline, homography validation and VLM hook:
  `docs/phase6-baseline-and-verification.md`
- Phase 7 hardening, observability and packaging:
  `docs/phase7-hardening-and-packaging.md`
- Installation/operations/API: `docs/install-guide.md`,
  `docs/operator-quickstart.md`, `docs/guided-setup-and-live-overview.md`,
  `docs/desktop-app.md`, `docs/tuning-guide.md`,
  `docs/backup-restore.md`, `docs/support-runbook.md`, `docs/api-reference.md`,
  `docs/privacy-notice-template.md`
- Performance/soak notes: `docs/benchmarks/phase2-dev-hardware.md`,
  `docs/benchmarks/phase7-hardening.md`
- Third-party licenses and obligations: `THIRD_PARTY_NOTICES.md` and
  `licenses/` (checked by `tools/check_licenses.py`, CycloneDX SBOM generated in
  CI)
- Licensing policy: no GPL/AGPL components in the default build; the default
  model is D-FINE Nano (Apache-2.0).
