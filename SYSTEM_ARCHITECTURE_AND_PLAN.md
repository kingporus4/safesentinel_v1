# Safe Sentinel — System Architecture & Master Build Plan

| Field | Value |
|---|---|
| Document | SYSTEM_ARCHITECTURE_AND_PLAN.md |
| Version | 1.2 (Architecture Baseline + Resilience/Packaging + Guard Co-Pilot UX Add-Ons) |
| Date | 2026-12-20 |
| Status | Approved planning baseline v1.2; Section 17 decisions locked; v1.1/v1.2 add hardening and Guard Co-Pilot UX add-ons only (no pivot); code generation waits for owner's planning closure |
| Product | Safe Sentinel |
| Basis | `core disscussion.txt` (all 534 lines of planning discussion) |
| Build mode | Direct production-grade build (no throwaway MVP) |
| Core language | C++20 |
| Default deployment | CPU-only edge node on customer premises; one installable platform package (MSI/deb) with bundled DLLs/SOs, web assets, and model |

---

## Table of Contents

1. [Executive Summary](#1-executive-summary)
2. [Product Definition and Scope](#2-product-definition-and-scope)
3. [Requirements](#3-requirements)
4. [Architecture Principles and Decisions](#4-architecture-principles-and-decisions)
5. [System Context and High-Level Architecture](#5-system-context-and-high-level-architecture)
6. [Component Architecture](#6-component-architecture)
7. [Data Architecture](#7-data-architecture)
8. [Algorithm and Rule Reference](#8-algorithm-and-rule-reference)
9. [Concurrency, Performance, and Capacity Planning](#9-concurrency-performance-and-capacity-planning)
10. [Reliability and Failure Handling](#10-reliability-and-failure-handling)
11. [Security, Privacy, and Compliance](#11-security-privacy-and-compliance)
12. [Testing and Validation Strategy](#12-testing-and-validation-strategy)
13. [Deployment, Packaging, and Operations](#13-deployment-packaging-and-operations)
14. [Repository Layout and Build System](#14-repository-layout-and-build-system)
15. [Implementation Roadmap](#15-implementation-roadmap)
16. [Risk Register](#16-risk-register)
17. [Decisions and Information Needed](#17-decisions-and-information-needed)
18. [Appendices](#18-appendices)

---

## 1. Executive Summary

Safe Sentinel is a commercial-grade, zero-training, CPU-first video anomaly detection system for factories, warehouses, and transportation yards. It monitors existing RTSP/IP CCTV cameras and detects **"wrong time, wrong place, wrong moment"** events by combining:

1. **Generic pretrained object perception** (ONNX object detector, no site-specific training).
2. **Persistent multi-object tracking** with kinematic state per track.
3. **Site-specific context** supplied as plain configuration: polygon zones, schedules, direction vectors, and declarative rules.
4. **A deterministic spatiotemporal rule engine** with persistence gating, cooldowns, and deduplication.
5. **A self-learning statistical baseline** that profiles normal traffic per `(camera, zone, class, day-of-week, hour)` and flags subtle deviations without labeled data.
6. **Evidence-first alerting**: every alert carries a snapshot and a pre/post-roll video clip, delivered to a web UI, Telegram, or generic webhooks.

The system is designed from day one for production constraints that generic "AI demo" projects ignore:

- Installs on existing customer hardware (standard x86 CPU mini-PC or office desktop, Windows or Linux).
- No GPU, no PyTorch, no Python runtime required at customer sites.
- No custom model training at deployment; a new site is configured by drawing polygons and setting schedules.
- Low false-alarm operation through motion gating, persistence gates, cooldowns, statistical safeguards, and optional VLM verification.
- Commercially clean default dependency path (Apache-2.0 / MIT / BSD components; no AGPL model or GPL encoder in the default build).
- Single native binary with an embedded web server for zone drawing, live preview, events, and administration.

The build is organized into nine phases (Section 15) with explicit deliverables, exit criteria, and a production gate before any customer pilot.

---

## 2. Product Definition and Scope

### 2.1 Problem Statement

Factories and transport yards operate dozens of CCTV cameras 24/7. A small guard team cannot watch every screen continuously; after roughly 20 minutes of screen-watching, attention collapses ("screen blindness"). Existing cameras record evidence after the fact but do not prevent theft, unauthorized access, unsafe near-misses, or wrong-way driving. Generic analytics products are expensive, cloud-dependent, require camera replacement, or flood operators with false alerts.

### 2.2 Product Promise

> "Turn any existing CCTV setup into a 24/7 exception-reporting guard that only interrupts a human when something is wrong in place, time, or behavior — and hands over the evidence clip immediately."

### 2.3 Target Customers and Buyer Personas

| Segment | Primary Pain | Buyer | Trigger to Buy |
|---|---|---|---|
| Transport yards / logistics hubs | Cargo theft, pilferage, unauthorized bay entry after hours | Yard owner / transport manager | A recent theft or insurer requirement |
| Mid-size factories / warehouses | Forklift-pedestrian near-misses, restricted-zone entry, night intrusion | Plant head / EHS manager | Safety incident, audit finding, shutdown risk |
| Industrial plants / campuses | Perimeter intrusion, after-hours activity | Security head / admin | Guard cost or guard unreliability |
| System integrators / CCTV installers | Needs a value-added analytics layer for existing camera installs | Integrator owner | Margin and differentiation on tenders |

### 2.4 Deployment Model

- **Edge node** on customer LAN, connected to cameras via RTSP/ONVIF.
- **Passive, read-only ingestion:** Safe Sentinel never modifies, reconfigures, or replaces the customer's existing NVR/DVR and never writes to it. It pulls RTSP sub-streams alongside existing clients; same-machine loopback/shared-memory and screen-tile sources are reserved behind `IFrameSource` for later adapters (Section 17.3).
- Local web UI served from the edge node on the LAN.
- Outbound-only internet access for Telegram/webhook alerts (optional).
- No cloud dependency required for core operation. Multi-site cloud management is a future layer, not a Phase 1 requirement.

### 2.5 Core Use Cases (Phase 1 Rule Set)

1. After-hours intrusion into a restricted zone or loading bay.
2. Loitering / abnormal dwell time of a person or vehicle in a zone.
3. Unauthorized truck/vehicle idling or parking in a zone beyond a time limit.
4. Wrong-way driving in a one-way lane.
5. Person-vehicle proximity / near-miss inside a zone while the vehicle is moving.
6. Crowd / occupancy spike in a zone above a configured threshold.
7. One-way line crossing / gate throughput counting (supporting feature for rules and reporting).
8. Statistical "wrong moment" anomaly: activity count, speed, or dwell outside learned normal range for that zone/hour.

### 2.6 Explicit Non-Goals (v1)

- No continuous 24/7 native-FPS recording/NVR replacement.
- No face recognition, biometric identification, or person identity tracking across sites.
- No AI model training pipeline inside the product.
- No automatic enforcement actions (e.g., payroll deductions, gate locks) — alerts are advisory.
- No cloud-only architecture, no mandatory subscription telemetry.
- No general-purpose scripting engine for custom rules in v1 (plugins come later).
- No guaranteed detection of every object category out of the box (see forklift note in Section 6.4).

### 2.7 Commercial and Licensing Goals

- Default model: **D-FINE Nano** (Apache-2.0) — commercially safe for closed-source sale.
- Avoid AGPL-3.0 models (Ultralytics YOLO11/YOLO26) in the shipped product unless a commercial Ultralytics license is purchased.
- Avoid GPL video encoders (e.g., libx264) in the default build unless legal review or a commercial license permits.
- All third-party components tracked in a license manifest (Section 18.5).

### 2.8 Guard Co-Pilot UX Add-On (v1.2, no pivot)

**Adoption principle:** the watchman/guard is the primary daily user of the alerts. The software must feel like a calm shift assistant that makes his night easier and keeps him out of trouble — never like a system watching him or replacing him. If it feels intimidating or noisy, guards mute it, cover cameras, or unplug the box; if it helps him, he protects it and relies on it every night.

**Role landing:**
- `admin` -> full admin dashboard (zones, schedules, thresholds, diagnostics).
- `operator` (watchman) -> Guard Co-Pilot full-screen view (`web/guard.html` or role-switched view) by default.
- `viewer` -> read-only event/history view.
- Admin may open "Preview Guard Mode"; operator has no access to config, diagnostics, raw logs, or user management.

**Guard Co-Pilot screen behavior:**
1. **Quiet by default ("All Clear"):** when idle, show a calm status — "All Clear — Watching 8 cameras" with a plain shift line ("Quiet shift • 0 active issues"). No wall of 16 feeds, no scrolling logs, no technical metrics.
2. **Plain-language alert cards:** human sentences such as "Person near Loading Bay 2 (2:44 AM)" or "Truck parked in Gate Lane for 12 min". Never show track IDs, z-scores, dwell decimals, model names, or error codes. Optional "Why this alert?" expands one plain sentence (e.g., "Person stayed in Loading Bay 2 for more than 3 seconds during the night schedule").
3. **One-tap guard actions:** big "Checked / Handled" button (acknowledge + confirmed) and big "Authorized / Ignore" button with reason presets ("Driver has permission", "Scheduled maintenance", "Known staff", "Other"). Actions persist to the backend with actor, timestamp, and optional note. `authorized` is stored separately from `false_positive` for later tuning analytics.
4. **Gentle evidence:** soft chime via Web Audio (requires a prior "Enable sound" gesture per browser autoplay policy; volume capped, never a siren), auto-play of a muted 10-second clip preview with one-tap unmute/replay, plus a large snapshot. If the clip is still assembling, show the snapshot with "Clip ready in a few seconds" and update in place. Audio is optional; visual alert never depends on sound permission.
5. **Plain-language system notices:** amber, non-jarring notices such as "Camera 4 is offline — check with IT" or "Storage is getting full — notify admin". Engineering jargon stays in the admin view.
6. **Shift handover summary:** site config defines shifts (`site.shifts`, e.g., day 06:00–18:00, night 18:00–06:00 local). At shift boundary or via "End shift / Handover", show a 3–5 line summary: alerts reviewed, checks, authorized/ignored, unresolved items, and counts from configured line-crossing/counting rules when present. Copy/print/save as text for the supervisor report. This is a reporting aid, not a guard performance score.
7. **Trust and respect:** no keystroke or attention surveillance, no "idle guard" scoring. Only operational acknowledge/feedback records are stored. Tone and visuals are supportive, not accusatory.
8. **Old-PC friendly:** low bandwidth (one snapshot + one clip at a time), usable at 1366×768, large click/touch targets, optional keyboard shortcuts (e.g., A = acknowledge), high-contrast text, externalized strings for localization.

**Backend mapping (minimal, fits existing core):**
- Event fields added: `acknowledged_at_utc`, `acknowledged_by`; `operator_status` gains `authorized` alongside `unreviewed|confirmed|false_positive|uncertain`; feedback verdict gains `authorized` (Section 7.4 DDL updated).
- Guard API: `GET /api/guard/overview`, `GET /api/guard/shift-summary`, `POST /api/events/{id}/ack` (`{action: "checked"|"authorized", reason_code?, note?}`), all `operator+`; existing `/api/events/{id}/feedback` remains for detailed verdicts. Both paths write audit + feedback records.
- Optional config (sane defaults without it): `site.shifts[] {id, name, start, end}` and `runtime.guard_ui {sound_enabled_default, chime_volume, autoplay_clip, clip_preview_seconds, show_offline_notices}`.
- No changes to detection, tracking, rules, evidence, or alert outbox pipelines. The Guard view reads the same events, snapshots, and clips through existing storage; new-alert push uses polling/SSE in Phase 5.

---

## 3. Requirements

### 3.1 Functional Requirements

| ID | Requirement | Priority |
|---|---|---|
| FR-01 | Ingest multiple camera streams over RTSP-over-TCP; support configurable reconnection and health state. | Must |
| FR-02 | Decode and analyze frames at a configurable analysis FPS lower than native FPS; support evidence capture FPS. | Must |
| FR-03 | Run a pretrained ONNX object detector via CPU inference with configurable model, input size, and thresholds. | Must |
| FR-04 | Assign persistent track IDs; compute ground anchor, velocity, heading, acceleration, dwell time, and trajectory history. | Must |
| FR-05 | Support user-defined normalized polygon zones per camera, with class filters, display color, severity hints, and optional direction vector. | Must |
| FR-06 | Support schedules with timezone, day-of-week mask, multiple time windows, overnight windows, date exclusions, and named holiday calendars. | Must |
| FR-07 | Evaluate declarative rule types: zone presence/intrusion, loitering, stationary/idling, wrong direction, proximity/near-miss, crowding, line crossing. | Must |
| FR-08 | Gate alerts with persistence (`min_hits` within window), release grace, cooldown, and deduplication per `(rule, zone, subject)`. | Must |
| FR-09 | Capture snapshot and pre/post-roll annotated clip per confirmed event; store atomically; serve from UI. | Must |
| FR-10 | Dispatch alerts to Telegram and generic webhooks through a persistent outbox with retries, per-channel severity filters, and delivery status. | Must |
| FR-11 | Persist events, feedback, configs, delivery attempts, and audit trail in SQLite (WAL). | Must |
| FR-12 | Provide an embedded web UI: setup wizard, camera manager, snapshot capture, polygon zone editor, schedule/rule editor, live preview, event feed with clips, system health. | Must |
| FR-13 | Validate and hot-reload configuration atomically with version increments and plain-language validation errors. | Must |
| FR-14 | Learn a rolling statistical baseline per `(camera, zone, class, day-of-week, hour)` and score deviations with warm-up period and drift adaptation. | Should |
| FR-15 | Provide an optional asynchronous VLM verification hook for high-severity alerts with fail-open behavior. | Optional (post-pilot) |
| FR-16 | Expose health, metrics, structured logs, and a downloadable diagnostics bundle. | Must |
| FR-17 | Require authentication for UI/API; support admin/operator/viewer roles; encrypt stored camera credentials. | Must |
| FR-18 | Support config export/import, backup/restore, and privacy mask zones excluded from evidence. | Must |
| FR-19 | Support offline model registration with SHA-256 verification and model version in events. | Must |
| FR-20 | Emit track-based event metadata (positions, dwell, speed, score, reason) to make every alert explainable. | Must |
| FR-21 | Support operator feedback (true positive / false positive / uncertain) stored for tuning and reporting. | Must |
| FR-22 | Support optional test/simulation runs over recorded video files without a live camera. | Should |
| FR-23 | Provide a Guard Co-Pilot view for the operator/watchman role: calm "All Clear" idle screen, plain-language alert cards, snapshot/clip auto-display, one-tap Checked/Authorized actions, gentle chime, plain system notices, and shift handover summary. | Must |

### 3.2 Non-Functional Requirements (Design Targets — Validate in Phase 8)

| ID | Attribute | Target |
|---|---|---|
| NFR-01 | Install footprint | Binary + assets + model <= 80 MB disk (model ~15 MB, binary target <= 40 MB, web assets < 1 MB, runtime deps documented). |
| NFR-02 | Runtime memory | <= 1.5 GB RSS for 8 cameras at 3 analysis FPS, 5 evidence FPS, 5 s pre-roll ring buffer. |
| NFR-03 | CPU budget | Average <= 35% of a 4-core x86 mini-PC for 8 gated cameras at 2–3 analysis FPS; benchmark-gated. |
| NFR-04 | Alert latency | Motion-to-rule-confirmation <= 150 ms p95 (excluding configured dwell/persistence); event record created <= 500 ms after confirmation. |
| NFR-05 | Clip latency | Final clip available <= post_seconds + 5 s after event release; early snapshot available immediately at confirmation. |
| NFR-06 | Stream recovery | Reconnect after network restoration within configured backoff max (default 30 s); camera state visible in UI. |
| NFR-07 | Reliability | Crash-free 72-hour soak; auto-restart as OS service; graceful shutdown with DB integrity. |
| NFR-08 | False alarms | Tuned pilot target: <= 3 false alerts per camera per 24 h at go-live, trending to <= 1 after 30 days of tuning. |
| NFR-09 | Detection quality | Pilot acceptance target: >= 85% recall on a curated violation test set for enabled rule types under documented conditions. |
| NFR-10 | Security | LAN web UI authenticated; RTSP secrets encrypted at rest; no unauthenticated config/event APIs; audit log for admin actions. |
| NFR-11 | Privacy | Privacy masks excluded from analysis and rendered masked in evidence; configurable retention and purge. |
| NFR-12 | Portability | Windows 10/11 x64 and Linux x64 (Ubuntu 22.04+/Debian 12+); OS-specific code isolated behind thin adapters. |
| NFR-13 | Maintainability | Modules <= ~400 lines average, clear interfaces, unit test coverage for geometry/schedule/rules/tracker/baseline. |
| NFR-14 | Upgrade | Signed installer/package; config schema migration on upgrade; rollback supported. |
| NFR-15 | Offline operation | Full functionality without internet; only alert delivery and optional VLM require external network. |

### 3.3 Constraints and Assumptions

- Customer cameras already exist and expose RTSP (sub-stream preferred). ONVIF discovery is a convenience, not a hard dependency in v1.
- Site hardware is CPU-only x86; optional hardware accelerators (OpenVINO/TensorRT) are future backends behind the same inference interface.
- Timezone-aware schedules use the host's tz database or bundled tz data; host clock assumed NTP-synced (warn if clock shifts detected).
- Pretrained COCO-class detector covers `person`, `bicycle`, `car`, `motorcycle`, `bus`, `truck` out of the box. **Forklift is not a COCO class**; v1 maps plant vehicles to `truck`/`car`/`bus` where acceptable, and supports drop-in custom ONNX models for forklift detection when a custom-trained model is available.
- No labeled anomaly dataset exists at deployment; deterministic rules + statistical baseline are the core; optional VLM is verification, not primary detection.
- Single-node capacity is the v1 target; multi-node fleet management is Phase 9+.

### 3.4 Compliance-Relevant Constraints

- Legal review required before sale in each jurisdiction for privacy/CCTV notice obligations (e.g., India DPDP Act, GDPR where applicable), clip retention, and employee monitoring.
- FFmpeg must be built/used in an LGPL-compatible configuration; no GPL components in the distributed default build unless the product license strategy changes.
- Model weights license must be recorded in the model manifest and verified at load time.

---

## 4. Architecture Principles and Decisions

### 4.1 Principles

1. **Perception is generic; context is configuration.** Never train per-site models when a polygon and a schedule can express the rule.
2. **Deterministic first, statistical second, generative last.** Rules are explainable and predictable; the baseline catches subtle deviations; VLM only verifies.
3. **Evidence-first.** No alert without a snapshot and a clip (or a clearly flagged clip-pending/failed state).
4. **Fail loud on infrastructure, fail quiet on optional intelligence.** Camera/DB/disk failures surface immediately; optional VLM failure never blocks or suppresses alerts.
5. **Cheap by default, burst-capable when needed.** Motion gating and low analysis FPS preserve CPU; active-zone scoping and hold-open windows prevent blind spots.
6. **Bounded resources everywhere.** Every queue, ring buffer, cache, and thread pool has an explicit limit and a defined overflow policy.
7. **Everything is versioned.** Config version, rule version, model version, and schema version are attached to every event.
8. **Explainable alerts.** Events carry measured metrics and the exact rule/condition that fired.
9. **Zero runtime surprises.** Single binary, pinned dependencies, explicit data directory, no implicit pip/npm installs at customer site.
10. **Security is local-first.** Least privilege, no external inbound ports by default, encrypted secrets, authenticated UI.
11. **Guard-first adoption UX.** The watchman's screen is a calm assistant, not a control room: quiet when idle, plain language, one-tap actions, evidence in seconds, and no surveillance of the guard. Complex engineering stays in the admin view.

### 4.2 Architecture Decision Records (Summary)

| ADR | Decision | Rationale | Alternatives Rejected |
|---|---|---|---|
| ADR-01 | Core in C++20, CMake, single native process. | Footprint, deployment simplicity, direct control of threads/memory, production CPU performance. | Python (runtime packaging friction); Go/Rust (CV/ONNX ecosystem maturity). |
| ADR-02 | ONNX Runtime CPU execution provider; model adapter layer per model family. | Stable C++ API, CPU-first, swappable backends (OpenVINO EP/TensorRT later). | OpenCV DNN only (limited ops/dynamic shapes); PyTorch (bloat). |
| ADR-03 | Default shipped model family: D-FINE Nano (Apache-2.0); YOLO families supported only if license permits. | Commercial safety and sharp box edges; warns integrators about AGPL. | Shipping YOLO11/YOLO26 by default (AGPL risk). |
| ADR-04 | Media ingest/decoding via FFmpeg libav (LGPL build), isolated in `media` module; clip encoding isolated behind `ClipEncoder`. | Robust RTSP handling, timestamps, clean license boundary, codec swappability. | OpenCV `VideoCapture` only (weaker reconnection/backpressure control). |
| ADR-05 | Local storage: SQLite WAL + filesystem for clips/snapshots. | Zero admin, ACID, embedded, backup-friendly. | PostgreSQL/TimescaleDB (operational burden on factory PCs). |
| ADR-06 | Embedded HTTP server serving static vanilla HTML/CSS/JS web UI. | No Node/Python runtime on site; tiny footprint; easy packaging. | Separate SPA server (extra runtime); desktop GUI (harder remote access). |
| ADR-07 | Multi-threaded single process: per-camera pipeline threads + shared bounded inference scheduler. | Shared model memory across cameras, fair CPU scheduling, simpler than multi-process. | Process-per-camera (higher RAM); thread-per-stage per camera (too many threads). |
| ADR-08 | Rules implemented as typed C++ rule evaluators driven by JSON configuration. | Predictable, testable, secure (no code execution from config); schema validation. | Embedded scripting (Lua/JS) in v1 (sandbox/security/support burden). |
| ADR-09 | JSON configuration with JSON Schema validation; secrets via env vars or encrypted secret store. | Auditable, diffable, UI-friendly. | YAML (parser ambiguity); binary config (not auditable). |
| ADR-10 | Evidence ring buffer stores JPEG-encoded frames at `evidence_fps` in RAM; assembled into clip on event. | Fits memory budget, avoids continuous disk writes, works on all hardware. | Raw frame ring (too much RAM); always-on segment recording (disk wear/encoder licensing). |
| ADR-11 | Alerts delivered via transactional outbox in SQLite with idempotent retries. | Survives restarts and internet outages; delivery is observable. | Fire-and-forget in-memory send (lost alerts). |
| ADR-12 | Coordinates stored normalized `[0,1]`; speeds/distances normalized per frame width unless homography calibration is enabled. | Resolution changes never break zones; no calibration required initially. | Pixel-only configs (break on resolution changes). |
| ADR-13 | Statistical baseline uses Welford mean/variance per `(camera, zone, class, day-of-week, hour)` with robust sigma floor and EWMA adaptation. | Zero training, bounded storage, interpretable, cold-start safe. | Per-camera autoencoders (data/compute burden); clustering (complexity/stability). |
| ADR-14 | Optional VLM verification runs asynchronously and fails open. | Never blocks detection or suppresses alerts on component failure. | Synchronous VLM gate (latency/cost); bundled local VLM (hardware burden). |

## 5. System Context and High-Level Architecture

### 5.1 Context Diagram

```
                        +-------------------------------------------------------+
                        |                  SAFE SENTINEL NODE                   |
                        |                                                       |
  [IP Cameras] --RTSP-->|  Ingest -> Decode -> Sample -> Motion Gate            |
  (N cameras,           |                                   |                   |
   sub-streams)         |                                   v                   |
                        |                         Shared Inference Scheduler    |
                        |                                   |                   |
                        |                                   v                   |
                        |                        ONNX Detector (D-FINE / YOLO)  |
                        |                                   |                   |
                        |                                   v                   |
                        |                    Tracker + Kinematics (ByteTrack)    |
                        |                                   |                   |
                        |              +--------------------+-----------------+ |
                        |              v                                      v |
                        |        Geometry & Schedule                  Statistical  |
                        |        (polygons, schedulers)               Baseline DB  |
                        |              |                                      | |
                        |              v                                      | |
                        |        Rule Engine  <--- baseline scores -----------+ |
                        |              |                                        |
                        |              v                                        |
                        |   Persistence Gate -> Event Creation                  |
                        |        |            |              |                  |
                        |        v            v              v                  |
                        |  Event Store   Evidence Service   Alert Outbox        |
                        |  (SQLite)      (ring buffer,      (SQLite queue)      |
                        |                 clips, snapshots)      |              |
                        |        |                               |              |
  [Operator] <--HTTP--> |  Embedded HTTP Server + Web UI         |              |
  (browser on LAN)      +----------------------------------------+--------------+
                                                               |
                                                               v
                                          [Telegram Bot API] [Generic Webhook]
                                          [Optional future: MQTT / Email / VMS]

  [Config UI] --> ConfigService (validate, version, hot reload) --> all components
  [Optional VLM] <-- async snapshot for high-severity events -- Verification Service
```

### 5.2 Data Flow (Per Frame, Typical Path)

1. **Ingest thread** reads RTSP packets, decodes video frames, attaches `receive_time` and stream PTS.
2. Frame sampler selects analysis frames to achieve `analysis_fps` (per camera, configurable).
3. **Motion gate** compares a downscaled grayscale frame with its background/previous frame; decides `run_detector` or `skip`.
4. If skipped, the frame still feeds the **evidence ring buffer** (if required by `evidence_fps`) and the loop continues.
5. If `run_detector`, frame is submitted to the **Inference Scheduler**, which batches/queues fairly across cameras and invokes ONNX Runtime.
6. Raw model outputs are decoded by the **Model Adapter** into detections `[class_id, score, x1, y1, x2, y2]` in normalized coordinates.
7. **Tracker** updates/creates tracks, applies Kalman prediction and assignment, computes anchor, velocity, acceleration, heading, dwell.
8. **Rule Engine** evaluates active rules for each track and rule instance; **Baseline** supplies statistical scores where configured.
9. Persistence gate confirms candidate -> creates/updates **Event** in SQLite; writes snapshot; marks evidence window.
10. **Evidence Service** assembles pre/post frames into an annotated clip; updates event clip path.
11. **Alert Dispatcher** reads the outbox and sends Telegram/webhook messages with retry/backoff.
12. **Web UI** receives live event updates (polling or SSE) and serves clips/snapshots.

### 5.3 Process and Thread Model (Single Node)

| Thread/Pool | Count | Responsibility |
|---|---|---|
| Main thread | 1 | Lifecycle, signal handling, supervision loop |
| Per-camera pipeline thread | 1 per enabled camera | Sampling, motion gate, tracker/rules on detection results, evidence capture hooks |
| Decode helper thread | 1 per camera (internal/FFmpeg) | Blocking network read/decode so pipeline never stalls on network |
| Inference worker pool | `runtime.inference.workers` (default 2) | Pull from shared scheduler queue, run ONNX Runtime, dispatch results |
| Evidence worker pool | 1–2 | JPEG encoding for ring buffer, clip muxing, snapshot writing |
| Alert dispatcher thread | 1 | Outbox polling, channel delivery, retries |
| Maintenance thread | 1 | Retention purge, checkpointing, baseline finalization, health checks |
| HTTP server threads | 2–4 | UI, API, static files, snapshot/MJPEG preview |
| Watchdog thread | 1 | Health heartbeats, camera thread restart, stuck-stream detection |

All inter-thread communication uses bounded queues. Policy on overflow: drop oldest analysis frame for that camera and increment `frames_dropped` metric; never block the decoder indefinitely.

---

## 6. Component Architecture

Each component below is a C++ module with a public header interface under `src/<module>/`, internal implementation, and unit tests under `tests/unit/<module>/`.

### 6.1 Application Supervisor (`src/app/`)

**Purpose:** Own process lifecycle, configuration loading, component wiring, supervision, and graceful shutdown.

**Responsibilities:**
- Parse CLI flags (`--config`, `--data-dir`, `--port`, `--validate-config`, `--simulate-video`, `--version`, `--diagnostics`).
- Initialize logging, crash handler, data directory layout, SQLite migrations.
- Load and validate configuration; reject invalid config with actionable errors.
- Spawn camera pipelines, inference pool, evidence, alert, maintenance, HTTP server.
- Periodic health snapshot to `camera_health` and metrics; restart failed camera threads with exponential backoff.
- Graceful shutdown on SIGINT/SIGTERM or Windows service stop: stop camera pipelines, flush in-flight events, finalize or abandon `.tmp` clips, close DB cleanly.

**Failure handling:** Top-level try/catch per camera thread; process-level crash handler writes a minimal crash report (module, last logs) then OS service restarts process. A stuck camera thread is detected via heartbeat and recreated.

### 6.2 Stream Ingestion (`src/media/`)

**Purpose:** Reliable multi-camera RTSP ingestion and decoding.

**Responsibilities:**
- Open RTSP URLs using FFmpeg libav with `rtsp_transport=tcp` default, configurable timeouts, and reconnect backoff sequence (`[1,2,5,10,30]` seconds capped).
- Decode to BGR24 frames resized to configured `analysis_width x analysis_height` preserving aspect ratio; coordinates normalized to full frame.
- Track health: state machine `CONNECTING -> STREAMING -> STALLED -> RECONNECTING -> FAILED_AUTH/DISABLED`.
- Detect stalls: no decoded frame for `stall_timeout_seconds` (default 8 s) -> reconnect.
- Timestamping: wall-clock receive time for event time; monotonic clock for durations; keep stream PTS for frame ordering.
- Support `file` source (test/simulation) implementing the same `IFrameSource` interface.
- Optional future: ONVIF discovery and main/sub-stream auto-selection helper (not required in Phase 1).

**Ingestion boundary (locked, Section 17.3):** Safe Sentinel runs on the customer's machine/LAN and ingests passively in read-only mode. It never modifies, reconfigures, or replaces the customer's NVR/DVR and never writes to it. Adapters behind `IFrameSource`:
- `FfmpegSource` — primary v1 adapter: read-only RTSP sub-stream pull from camera or NVR restream.
- `LocalFrameSource` — reserved later adapter: same-machine loopback RTSP, shared memory, or named pipe when Safe Sentinel coexists with existing VMS/viewing software.
- `DesktopCaptureSource` — reserved fallback adapter: crop individual camera tiles from a local monitor grid for locked analog/DVR-only sites.
- `TestVideoSource` / `FileSource` — recorded `.mp4` and deterministic local RTSP loop simulation for Phases 0–3; no live camera required until Phase 8.

Adding any adapter must not require changes to vision, tracking, geometry, rules, evidence, or alert modules.

**Media isolation add-on (v1.1, no pivot):** Untrusted camera bitstreams must not run inside the main engine process by default.
- Preferred design: one FFmpeg child process per camera or a dedicated decode-worker process pool, supervised with heartbeat + hard kill/restart; frames hand off through bounded shared-memory/pipe buffers. A decoder crash or native hang can never take down tracking, rules, evidence, or the UI.
- In-process libav on a camera thread remains allowed only if the Phase 0/1 spike and fuzz tests prove stability and the owner records an explicit decision; even then, per-camera thread isolation and optional crash guard remain.
- The process boundary sits behind `IFrameSource` (`ProcessFfmpegSource` wrapper), so `src/vision`, `src/track`, `src/geom`, `src/rules`, `src/evidence`, and `src/alert` are unchanged. Memory/IPC budgets for this boundary are validated in the Phase 2 benchmark.

**Key interfaces:**

```cpp
struct Frame {
  uint64_t seq;                 // per-camera monotonically increasing frame number
  int64_t pts_ms;               // stream PTS in ms (may be unknown)
  int64_t recv_wall_ms;         // UTC wall clock at receive
  int64_t recv_mono_ms;         // steady clock
  int width, height;
  cv::Mat bgr;                  // decoded frame (analysis resolution)
};

class IFrameSource {
 public:
  virtual bool start() = 0;
  virtual bool read(Frame& out, int timeout_ms) = 0;
  virtual void stop() = 0;
  virtual SourceHealth health() const = 0;
};
```

**Important details:**
- Do not run detection on every decoded frame at stream FPS. `FrameSampler` picks frames at target `analysis_fps`; evidence capture uses `evidence_fps` sampling from the same decode stream.
- When a camera runs at a low FPS (e.g., 8 fps) and `analysis_fps` is 3, sample evenly by frame index/time accumulator.
- Corrupt decode handling: skip frames, increment metric; > 50 consecutive corrupt frames triggers reconnect.
- Authentication errors (`401/403`) -> `FAILED_AUTH` state visible in UI; do not retry aggressively.

### 6.3 Motion Gate and Preprocessing (`src/vision/motion_gate.*`)

**Purpose:** Eliminate the vast majority of inference work during static/noisy periods without missing real events.

**Algorithm:**
1. Downscale grayscale frame to width `scale_width` (default 320 px, height proportional).
2. Maintain background approximation: `bg = (1-alpha)*bg + alpha*gray` updated only when frame is not in active hold (`alpha` default 0.02), or compare against previous sampled grayscale frame.
3. `diff = absdiff(gray, bg)`; threshold at `pixel_delta_threshold` (default 18); apply 3x3 open to remove speckle.
4. Restrict diff to the union of all enabled zone polygons (with margin) unless `gate_scope: all`. Avoids waking the detector for unrelated motion (trees, street traffic, smoke).
5. Compute `changed_ratio` and largest connected blob area (normalized to gate image).
6. Trigger when `changed_ratio >= min_changed_ratio` OR `largest_blob_area >= min_blob_area_ratio`.
7. **Active hold:** after any trigger, keep the detector running for `active_hold_seconds` (default 6 s) because a loitering person may stand motionless. Re-trigger extends hold.
8. **Heartbeat:** run detection at least once every `heartbeat_seconds` (default 5 s) even when nothing moves, so statically parked unauthorized vehicles or slowly appearing objects are still discovered.
9. **Lighting-change suppression:** detect global illumination shifts (mean brightness jump or large changed ratio with low structure change, IR cut day/night transition). Such frames refresh the background, are not treated as motion triggers for `lighting_cooldown_ms` (default 1500 ms), and increment `lighting_events` metric. Detection heartbeat still provides coverage.
10. Output signal: `bool run_detector` plus a `GateDecision` reason for diagnostics.

**Why this design:** On quiet cameras, inference runs at heartbeat cadence only (0.2 FPS), cutting CPU by ~90% vs continuous inference. Active zones and hold windows prevent the classic "motion gate missed a standing intruder" failure.

### 6.4 Inference Engine (`src/vision/inference.*`, `src/vision/model_adapter.*`)

**Purpose:** Execute pretrained ONNX detectors efficiently on CPU with pluggable model families.

**Responsibilities:**
- Own one shared `Ort::Session` per loaded model, configured with `intra_op_num_threads` (default 2–4 depending on cores), `inter_op_num_threads=1`, sequential execution mode, graph optimization `ORT_ENABLE_ALL`.
- Warm up the model at startup (2 dummy runs) and record model load latency and model hash.
- Provide `IDetectorBackend` with `detect(const cv::Mat& frame) -> std::vector<Detection>`; implement `OnnxRuntimeBackend`.
- **Shared Inference Scheduler:** bounded queue of `InferenceRequest {camera_id, frame_seq, cv::Mat, timestamp}`. Policy:
  - Fair scheduling across cameras (round-robin per camera, at most one queued request per camera; newest frame replaces stale pending frame for that camera).
  - Optional micro-batching (batch size up to `max_batch`, max wait 5 ms) only if the model is exported with dynamic batch; default batch 1 for simplicity and tail latency.
  - Drop-oldest policy on queue overflow with metric increment.
- **Model Adapter Interface** normalizes preprocessing and decoding per model family:
  - Preprocessing: resize/letterbox to `input_size`, color order (RGB/BGR), normalization (`scale_0_1`, `imagenet`), layout NCHW, dtype float32 (INT8 quantization handled at export or via QDQ model).
  - Decoding: `IModelAdapter::decode(const std::vector<Ort::Value>& outputs, const PreprocessMeta&) -> std::vector<Detection>` returning boxes in original frame normalized coordinates, class ids, scores.
  - Adapters: `DfineAdapter`, `YoloV8Adapter` (covers v11/v26 detection exports), `GenericNmsAdapter` fallback.
  - Golden tests: recorded output tensors from each supported exported model stored in `tests/fixtures/` (small binary fixtures generated by `tools/export_models.py` outside production code) so adapter decoding is regression-tested without needing real models in CI.

**Detections output contract:**

```cpp
struct Detection {
  int class_id;
  std::string class_name;
  float score;
  float x1, y1, x2, y2;  // normalized [0,1] in analysis frame
  float anchor_x, anchor_y; // bottom-center, normalized
};
```

**Per-class thresholds:** `confidence_threshold` map with `default`; optional per-class `min_box_width_norm` to suppress tiny false positives.

**Model registry and licensing:**
- `models/manifest.json` lists each model: id, family, path, sha256, input size, normalization, color order, class map, license, source URL, export tool version.
- Loader verifies sha256 before use; refuses mismatched files.
- UI displays model id, license, and class set.
- **Class coverage note:** COCO-pretrained D-FINE/YOLO covers `person`, `bicycle`, `car`, `motorcycle`, `bus`, `truck`. Forklifts are not a COCO class. Config maps vehicle rules to available classes; for true forklift detection, register a custom ONNX model via the same adapter interface — no engine changes required.

**Thread safety:** `Ort::Session::Run` is invoked only from inference workers; each worker owns its input/output buffers; no shared mutable state in adapters.

**Preprocessing performance details:**
- Use OpenCV `cv::resize` with `INTER_LINEAR`; letterbox padding value 114.
- Convert and normalize directly into a preallocated `float` tensor buffer; avoid per-frame heap allocations (reuse per-worker buffers).
- Optional optimization: export ONNX with INT8 QDQ quantization; validate recall on an internal sanity set before shipping quantized model.

### 6.5 Tracking and Kinematics (`src/track/`)

**Purpose:** Convert per-frame detections into stable, persistent tracks with motion state.

**Tracker design: ByteTrack-lite + Kalman (SORT-family) in pure C++.**

State per track:
- Box `[cx, cy, w, h]` normalized and velocity `[vx, vy, vw, vh]` (normalized units per second), plus anchor trajectory (last N anchor points with timestamps, N default 30).
- Class id / class name (majority vote over recent hits; class changes allowed only if consistently observed).
- `track_id` (uint64, per-camera monotonically increasing), `first_seen`, `last_seen`, `hits`, `misses`, `state` (`TENTATIVE`, `CONFIRMED`, `LOST`, `REMOVED`), `confidence_ema`.
- Derived metrics: `anchor_x`, `anchor_y` (bottom-center), `speed_norm` (widths/sec), `speed_world_mps` (if homography calibrated), `heading_deg`, `acceleration_norm`, `dwell_by_zone` map with entry timestamps, `stationary_since`.

**Algorithm steps per frame:**
1. Predict all existing tracks with Kalman constant-velocity model (dt from frame timestamps, clamped for gaps).
2. Split detections into high-score (`>= high_score_threshold`) and low-score sets.
3. First association: high-score detections vs predicted CONFIRMED/TENTATIVE tracks using IoU cost; solve assignment via Hungarian algorithm (small N; greedy fallback if N > 100). Accept matches above `iou_match_threshold` (default 0.3).
4. Second association: low-score detections vs unmatched tracks (ByteTrack recovery) with a lower IoU threshold.
5. Unmatched high-score detections spawn new TENTATIVE tracks.
6. Update matched Kalman states; smooth velocity with EMA (`velocity_ema_alpha`, default 0.4).
7. Track lifecycle:
   - TENTATIVE becomes CONFIRMED after `min_hits_to_confirm` detections (default 3) within `confirm_window_seconds` (default 3 s).
   - CONFIRMED unmatched tracks become LOST; kept for `max_lost_seconds` (default 2 s) for re-association; then REMOVED.
   - Class-mismatch penalty in assignment cost reduces truck<->person ID swaps.
8. Zone membership: for each enabled zone, test track anchor against polygon; maintain per-track per-zone entry time, current dwell, max dwell. Entry/exit edges update rule engine.

**Why anchor bottom-center:** approximates ground-contact point of feet/tires, avoiding perspective errors where a person's head overlaps a far polygon. All zone, line, and proximity checks use the anchor unless a rule explicitly requests box overlap.

**Occlusion & edge cases:**
- A truck occluding a person: `max_lost_seconds` allows re-association; lost tracks still count for dwell within a configured grace (`release_seconds` in rules).
- Track ID switches cause duplicate/merged events: mitigated by cooldown/dedupe by zone+rule and class consistency penalties; residual risk documented.
- Very low FPS (1–2 fps) limits velocity accuracy: rules expose `min_speed_samples` and default thresholds are validated at configured analysis FPS.

**Optional homography calibration (Phase 6/7):**
- Per camera, 4+ point correspondences from image coordinates to ground-plane coordinates (meters) produce a homography.
- With calibration, speed thresholds specified in m/s and distances in meters; otherwise normalized-to-frame-width units.
- Config stores calibration points; UI calibration tool can be added after core polygon editor.

### 6.6 Geometry, Polygons, and Calibration (`src/geom/`)

**Purpose:** Provide precise, testable geometric primitives used by rules.

**Components:**
- `Polygon`: normalized vertices `[(x,y)...]`; validation: 3..64 points, coordinates in `[0,1]`, no self-intersection, non-zero area. Point-in-polygon using ray casting / `cv::pointPolygonTest` in a scaled integer coordinate space for numerical robustness. Boundary handling: `boundary_inclusive` default true.
- `PolygonSet`: union/mask rasterization for motion gate scope and privacy masks.
- `LineSegment`: gate line crossings with side tests via cross product; crossing direction determined by signed side change.
- `DirectionVector`: `{from, to, tolerance_deg}` for wrong-way rules; allowed heading derived from vector; dot product `cos(theta)` with track heading compared to `cos(tolerance)`.
- `AnchorExtractor`: bottom-center of box; optional `anchor_offset` fraction (default 0) for unusual camera angles.
- `Homography`: DLT computation (>=4 points), reprojection error check, image->ground projection for anchors, metric distance/speed.
- `PrivacyMasker`: renders opaque masks onto a frame copy before JPEG encoding for evidence; optionally excludes masked regions from analysis.

**Numeric conventions:**
- All config coordinates normalized `[0,1]` relative to full analysis frame (x right, y down).
- Conversion to pixel coordinates only at boundaries (UI preview, overlay drawing).
- Speeds default normalized "frame widths per second" (`w/s`); distances in frame widths. With homography active, world units (m, m/s) are used and numeric thresholds interpreted in world units.

### 6.7 Schedule and Calendar Engine (`src/geom/schedule.*`)

**Purpose:** Correctly evaluate "wrong time" windows across timezones, days, overnight spans, and exceptions.

**Model:**

```json
{
  "id": "night_22_0530",
  "timezone": "Asia/Kolkata",
  "days": ["mon","tue","wed","thu","fri","sat","sun"],
  "windows": [{"start": "22:00", "end": "05:30"}],
  "include_dates": [],
  "exclude_dates": ["2027-01-26"],
  "calendar": "site_holidays"
}
```

**Semantics (must be unit-tested):**
- Evaluate using local date/time in `timezone` derived from UTC event time (`recv_wall_ms`).
- `days` refer to the local day on which the window **starts**.
- If `end <= start` (e.g., 22:00–05:30), the window spans midnight and ends the following local day. A Tuesday 02:00 timestamp matches a Monday-start window if Monday is in `days`.
- `end == start` is invalid unless `"full_day": true` (then matches 24 h).
- Boundaries: inclusive at start, exclusive at end (`[start, end)`).
- `exclude_dates` (ISO local dates) suppress the entire local day; `include_dates` force-match a date regardless of `days` (subject to window times).
- Named calendars (`site.holidays`) list local dates; a schedule's `calendar` reference excludes those dates. Optional `calendar_mode: "exclude" | "include_only"`.
- DST: times are local wall-clock; nonexistent times during spring-forward are skipped; ambiguous times during fall-back match once (first occurrence). Documented and tested for applicable timezones.
- Invalid timezone id fails config validation (IANA tz database via bundled tz library).

**Performance:** Schedules are validated at config load. Runtime checks convert to local time per evaluation (microseconds) with second-level memoization; maintenance thread may precompute minute-level bitsets for the next 7 days if profiling requires. Tests cover boundary seconds, midnight, month/year rollover, leap day, DST.

### 6.8 Rule Engine (`src/rules/`)

**Purpose:** Turn track states + geometry + schedules into explainable candidate anomalies.

**Core abstractions:**
- `RuleDefinition`: parsed rule config (id, name, type, enabled, severity, zones, classes, schedule id, params, persistence, cooldown, notify channels, optional baseline coupling). Each rule carries a `rule_version` hash of its effective config.
- `RuleEvaluator`: polymorphic per `type`; pure condition check producing `RuleSignal {matched, subject_key, metrics, reason}` plus rule-specific hysteresis parameters.
- `RuleInstance`: per `(rule_id, subject_key)` state machine: `IDLE -> CANDIDATE -> ACTIVE -> COOLDOWN`.
- `RuleEngine`: each processed frame, updates track-zone memberships, evaluates applicable rules for tracks (and pairs for proximity), feeds signals to instances, emits `ConfirmedEvent` callbacks when persistence passes, and `EventUpdate`/`EventClosed` callbacks for ongoing truth.

**Supported rule types (detailed semantics in Section 8.6):**
- `zone_presence` (intrusion / after-hours presence)
- `loitering` (dwell beyond threshold with optional displacement check)
- `stationary` (vehicle/object speed below threshold for dwell; idling / unauthorized parking)
- `wrong_direction` (heading opposite to allowed direction in zone/lane)
- `proximity` (pairwise anchor distance between class sets below threshold while vehicle speed above threshold)
- `crowding` (count of matching tracks in zone above threshold for dwell)
- `line_crossing` (anchor crosses segment in allowed/forbidden direction during schedule)
- `baseline_anomaly` (statistical outlier on zone metrics above threshold)
- `abandoned_object` (stationary object without nearby person for threshold; schema reserved)
- `absence` (expected no-show / patrol check; schema reserved)

**Design constraints:**
- Rules only see normalized track snapshots and compiled schedule state; no direct DB access.
- Every confirmed event includes `rule_id`, `rule_name`, `rule_version`, `metrics` (measured values vs thresholds), and `reason` string.
- Rule evaluation cost: O(#tracks × #zones) per analyzed frame, negligible (<1 ms for <100 tracks).
- Baseline coupling: rules with `use_baseline: true` add the statistical sub-score; dedicated `baseline_anomaly` rules fire solely on baseline deviation.

### 6.9 Statistical Baseline Layer (`src/baseline/`)

**Purpose:** Catch subtle "wrong moment" anomalies without training by learning normal traffic distributions online.

**Data model:** For each bucket `(camera_id, zone_id, class_name, dow_local, hour_local)` store per-metric Welford accumulators (object count, dwell, speed), plus `zone_hash`, `last_updated`, and baseline metadata. Observation unit is a tumbling window (`bucket_minutes`, default 1) per camera/zone/class:
- `object_count`: unique confirmed track IDs whose anchor entered the zone in that window.
- `max_dwell`: maximum dwell seconds observed for tracks in zone during the window.
- `mean_speed`: mean normalized (or m/s) speed of confirmed tracks in zone during the window.

Window values are folded into the hourly bucket's Welford statistics: `n += 1`, incremental mean and sum of squared deviations (`m2`).

**Cold start:** For the first `warmup_days` (default 7) per bucket, baseline is `WARMING_UP`; only deterministic rules alert. UI shows baseline coverage percentage.

**Scoring:**
- For current window metric `x`: `z = (x - mean) / max(sigma, sigma_floor)` where `sigma = sqrt(m2 / (n-1))`.
- `sigma_floor = max(sigma_floor_min, sigma_floor_ratio * mean)` (defaults 0.5 count, 10%) prevents tiny-variance explosions.
- Require `n >= min_samples_per_bucket` (default 12) and `x - mean >= min_absolute_delta` for the metric (guards 0->1 noise).
- Map z to `s_b` in `[0,1]` (e.g., `clamp((z - 1.5) / (z_threshold - 1.5), 0, 1)`); trigger only when `z >= z_threshold` (default 3.5) and deltas pass.
- Site holidays excluded from baseline updates by default; buckets keyed by local day-of-week and hour.
- **Drift adaptation:** EWMA update of stored mean/variance (`ewma_alpha`, default 0.05) during maintenance; seasonal shifts adapt over ~2–3 weeks. Changes to zone geometry/rules reset affected buckets (`zone_hash` mismatch).
- **Feedback loop:** operator false-positive feedback is stored and reported; auto-threshold mutation is not enabled in v1.

**Storage:** `stats_hourly` and `baseline_meta` tables in SQLite (Section 7.4). Updates batched in the maintenance thread to avoid per-frame DB writes.

**Safety rails:**
- Baseline never suppresses deterministic rule alerts; it can only add candidates or elevate score when enabled on a rule.
- Per-zone `baseline.enabled` override; reset via `POST /api/baseline/reset`.

### 6.10 Scoring, Fusion, and Optional VLM Verification (`src/rules/scoring.*`, `src/verify/`)

**Scoring:**
- Every candidate carries component scores in `[0,1]`: deterministic satisfaction, confidence margin, persistence strength, optional baseline score `s_b`.
- Fused score: `score = clamp(w_r*s_rule + w_b*s_b + w_c*s_confidence, 0, 1)` with defaults `w_r=0.7, w_b=0.2, w_c=0.1`; deterministic rules fire when matched and persisted (score recorded for explainability); baseline-coupled rules also require `score >= min_score` (default 0.6).
- Severity: `low | medium | high | critical`, configured per rule with optional escalation after `escalate_after_seconds` of continuous activity.

**VLM verification hook (optional, disabled by default):**
- Interface: `IVerifier::verify(const VerificationRequest&) -> VerificationResult {verdict: confirm|reject|unsure, reason, confidence}`.
- Modes: `off`, `async` (notification sent immediately; verification attached when ready), `gated` (hold notification up to `max_wait_ms`, default 4000; on timeout/error send as `unverified`).
- Request: event snapshot JPEG + rule name + concise prompt from configured template (no clip, for cost/latency).
- Backend (post-pilot): HTTP client to an operator-configured OpenAI-compatible/local VLM endpoint. No VLM bundled through Phase 7.
- Rate limits: per camera/minute and global daily cap. Failure policy: fail-open, log, metric increment.
- Results stored with event; UI shows verified/rejected/unverified badge.

### 6.11 Evidence Service (`src/evidence/`)

**Purpose:** Guarantee every alert has visual proof while keeping disk writes near zero.

**Ring buffer:**
- Per camera, `std::deque<BufferedFrame>` bounded by `ceil(pre_seconds * evidence_fps) + margin` frames.
- `BufferedFrame` stores JPEG bytes (quality default 82) capped at `evidence.max_width` (default 1280), capture timestamp, frame seq, and compact detection metadata for overlay rendering at clip assembly time.
- Evidence sampling: `evidence_fps` (default 5) independent from `analysis_fps`; motion-gated skipped frames still feed the evidence ring buffer.
- Memory estimate (per camera): steady pre-roll ~`pre_seconds * evidence_fps` JPEGs; e.g., 5 s × 4 fps × ~150 KB ≈ 3 MB; 8 cameras ≈ 24–40 MB. During active events, post-roll frames spool to `data/tmp/event_<id>/` rather than RAM.
- Optional: one full-resolution latest snapshot cached per camera for immediate event snapshot.

**Event evidence workflow:**
1. On candidate confirmation: write snapshot `<event_id>.jpg` at analysis/full resolution with burned-in overlay (boxes, class/track, rule name, timestamp, camera). Create `.tmp` clip job prepopulated with pre-roll frames from the ring buffer.
2. Post-roll: keep appending JPEG frames to temp spool until `post_seconds` elapsed since confirmation/close (bounded by `max_clip_seconds`, default 30).
3. Clip job assembles frames into MP4 via `ClipEncoder` (FFmpeg libav muxer; codec selected per licensing — see Section 18.5; fallback MJPEG `.avi` if encoder unavailable). Overlay optional (default on).
4. Atomic finalize: write `.../event_<id>.mp4.tmp`, close, fsync, rename; update event row (`clip_status: pending -> ready`).
5. Failure handling: disk watermark exceeded -> still save snapshot, mark clip `skipped_disk_pressure`; startup recovery cleans stale `.tmp` dirs.

**Retention & purge (maintenance thread):**
- Delete clips/snapshots older than `evidence.retention_days` (default 30) and null clip paths when purged; events retained per `retention.events_days` (default 365).
- Disk watermarks: `warn` at 80%, `critical` at 90% -> stop new clip assembly, purge oldest clips (low severity first), raise system alert in UI.
- Storage path `data/clips`; must reside on the same volume as data dir in v1.

**Privacy masks:** Privacy mask polygons are rendered opaque over evidence JPEG frames before encoding; if `exclude_from_analysis` is true, analysis runs on the masked image.

### 6.12 Alert Dispatcher (`src/alert/`)

**Purpose:** Reliable, observable delivery of alerts to humans and systems.

**Channels (v1):**
- `telegram`: Bot API `sendPhoto` (snapshot with caption: site, camera, rule, local time, severity, event id) immediately; optional clip follow-up (`send_video`) when clip is ready and `send_clip_followup: true`.
- `webhook`: HTTP POST JSON with HMAC-SHA256 signature (`X-SafeSentinel-Signature`, timestamp header), configurable headers, timeout, TLS verification. Payload: event object; optional base64 snapshot off by default (`include_snapshot_base64`); optional `snapshot_url`/`clip_url` using `public_base_url`.
- Reserved for later, same interface: `mqtt`, `email`, `whatsapp_cloud`.

**Outbox pattern:**
- Transactionally insert `alerts` rows per `(event, channel)` when an event is created/updated (`status=pending`).
- Dispatcher loop claims due rows in small batches; per-channel rate limits via token bucket (Telegram default 1 msg/s global; webhook concurrency 4).
- Retries: exponential backoff `1s, 5s, 30s, 2m, 10m, 30m` up to `max_attempts` (default 8) for retryable errors (network/timeout/5xx/429 honoring Retry-After). Permanent errors (invalid token, chat not found) mark `failed_permanent` and surface in UI health.
- Idempotency key = `event_id + channel + purpose` (`alert`, `clip_ready`, `event_closed`) to avoid duplicate sends across retries/restarts.
- Flood control: `max_alerts_per_hour` per camera/rule; excess event notifications are stored as suppressed (`notified=false`) with metric and UI badge — events themselves are always retained.
- Optional per-channel `quiet_hours` schedule: non-critical suppressed, critical always delivered.
- Every attempt recorded (status, HTTP code, truncated error) in `alerts` table.

**Message template:** Configurable with placeholders (`{site}`, `{camera}`, `{rule}`, `{severity}`, `{local_time}`, `{metrics_summary}`, `{event_id}`), sensible defaults built in.

### 6.13 Event Store and Audit (`src/store/`)

**Purpose:** Durable system of record.

- SQLite database `data/sentinel.db`: WAL mode, `busy_timeout=5000`, foreign keys ON, `synchronous=NORMAL`, `wal_autocheckpoint=1000`.
- Migrations: versioned SQL embedded in binary, applied transactionally at startup; `schema_migrations` table.
- Repositories: `CameraRepo`, `EventRepo`, `AlertRepo`, `StatsRepo`, `FeedbackRepo`, `AuditRepo`, `HealthRepo`, `ModelRepo`, `ConfigRepo`.
- Concurrency: one writer connection; HTTP/reader threads use read-only connections (WAL allows concurrent readers) with retry on `SQLITE_BUSY`.
- Event fields: `status`, `event_state` (`active|closed`), `operator_status` (`unreviewed|confirmed|false_positive|uncertain`), `clip_status`, `notified`, timestamps, `config_version`, `model_version`.
- Audit log for config changes, logins, feedback, retention purges, baseline resets, model changes.

**DDL:** see Section 7.4.

### 6.14 Configuration Service (`src/core/config.*`)

**Purpose:** Safe, validated, versioned, hot-reloadable configuration.

- Sources: `configs/sentinel.json` (site config); secret values referenced via env var names (`url_env`, `bot_token_env`) or encrypted `secrets.enc`.
- Validation pipeline: JSON parse -> schema validation -> semantic validation (unique IDs, valid polygons, schedule references, model exists, rule parameter ranges, zone references, channel references, runtime consistency like persistence window vs analysis FPS).
- Errors returned as `[{path, code, message}]`; UI highlights fields; CLI `--validate-config` prints and exits with code.
- Versioning: every valid apply increments `config_version`; snapshots stored in `config_history` and `configs/active.json`; rollback API restores a prior version.
- Hot reload: atomic `std::shared_ptr<const SiteConfig>` swap; pipelines detect config version change and rebuild affected per-camera state (tracker/rule engine reset if zones/rules changed; stream only restarts if stream fields changed).
- Secrets: AES-256-GCM encrypted file or environment variables; master key from `SENTINEL_MASTER_KEY` or OS-protected key file (0600/ACL). Redacted in logs, API responses, exports, diagnostics.
- Draft/apply UX: UI edits a draft; "Validate" shows errors; "Apply" increments version and switches atomically.

### 6.15 Embedded HTTP Server and Web UI (`src/api/`, `web/`)

**Purpose:** Zero-dependency browser UI for setup, monitoring, and operations.

**Server:** embedded header-only HTTP server (cpp-httplib or equivalent), default port 8080, LAN interface; TLS optional via OpenSSL with operator-provided cert; v1 documents LAN-only HTTP plus recommended TLS/reverse proxy, built-in self-signed cert generation tracked for Phase 7/8.

**Auth:** First-run setup wizard creates admin (password >= 10 chars, Argon2id hash). Cookie sessions: HttpOnly, SameSite=Strict, Secure when TLS, 256-bit random token stored hashed server-side; idle timeout 8 h; login rate limiting/lockout; CSRF token required for state-changing requests. Roles: `admin`, `operator` (watchman; default landing is Guard Co-Pilot), `viewer`.

**Web UI pages (vanilla HTML5/CSS/JS, Canvas API):**
1. **Setup Wizard:** admin creation, site/timezone, add first camera (RTSP URL test + snapshot), model status, first alert channel test.
2. **Dashboard:** camera health cards (state, FPS, last frame age, reconnects), baseline coverage, active alerts, recent events, system health (CPU/RAM/disk/DB/clip queue).
3. **Cameras:** add/edit/disable cameras, test connection, grab snapshot, stream settings, privacy masks, evidence overrides.
4. **Zone & Schedule Editor:** snapshot canvas; click to add vertices, drag, insert/delete, undo/redo; draw direction arrows; class chips; normalized coordinates display; rule builder from templates; schedule editor (days grid, time windows, timezone, excluded dates); save draft -> apply.
5. **Live Preview:** server-generated annotated JPEG preview (<= 3 fps, downscaled); overlays for boxes, track IDs, zone polygons, active rules.
6. **Events:** filterable feed (camera, zone, rule, severity, status, date); detail page with snapshot, clip player, metrics, reason, model/config version; operator verdict actions; download snapshot/clip; copy event id.
7. **Alerts & Channels:** channel CRUD, test send, severity filters, quiet hours, outbox status and failures.
8. **Baseline:** per-zone coverage table, ratings, reset, on/off settings, recent baseline anomalies.
9. **System:** model registry, config history/rollback, log tail, diagnostics bundle download, storage usage, backup/restore, version/license info.
10. **Guard Co-Pilot (operator default, `web/guard.html`):** calm full-screen "All Clear" idle state, plain-language alert cards with big "Checked / Handled" and "Authorized / Ignore" buttons, soft chime + auto-play 10 s clip preview with snapshot fallback, plain-language camera/storage notices, shift handover summary. No admin/config/log panels. Full behavior in Section 2.8.

**Preview streaming design:** latest annotated JPEG per camera updated at <= 3 fps, downscaled max 960 px; endpoint `GET /api/cameras/{id}/preview.jpg`. UI polls at 1–2 fps or uses multipart stream; low bandwidth on LAN.

**API surface:** see Section 18.2.

**Desktop shell host add-on (implemented):** `safe-sentinel-desktop` is an
optional native window around the same embedded web UI (no separate frontend,
no API changes): Win32 + Microsoft Edge WebView2 on Windows, GTK 3 + WebKit2GTK
4.1 on Linux. It either embeds the runtime on a loopback ephemeral port with
per-user config/data or attaches to an existing server with `--attach <url>`,
and adds tray/close-to-tray (Windows), kiosk mode (`--kiosk`, F11/Esc), native
alerts through `web/desktop-bridge.js`, same-origin new app windows, external
links in the default browser, downloads to the user's Downloads folder, denied
page permissions and first-run token display/autofill. See
`docs/desktop-app.md`.

### 6.16 Observability (`src/core/metrics.*`, `src/core/logging.*`)

- **Structured logs:** JSON lines to `data/logs/sentinel.log`, rotation 10 MB × 10, plus console in foreground; fields: ts, level, component, camera_id, event_id, thread, message, error_code. Secret redaction filter. Per-component levels configurable.
- **Metrics** (exposed via `/api/system/health` and `/api/metrics`):
  - Per camera: `frames_decoded`, `frames_analyzed`, `detector_runs`, `gate_skips`, `frames_dropped`, `decode_errors`, `reconnects`, `last_frame_age_ms`, `analysis_fps_actual`.
  - Inference: `detect_latency_ms` histogram (p50/p95/p99), `queue_depth`, `batch_size_avg`, active `model_id`.
  - Tracker/rules: `tracks_active`, `tracks_confirmed_total`, `rule_evals_total`, `candidates_total`, `events_confirmed_total`.
  - Evidence: `ring_buffer_bytes`, `clips_pending`, `clip_assembly_ms`, `clip_failures`.
  - Alerts: `outbox_pending`, `alerts_sent_total`, `alerts_failed_total`, per-channel last success.
  - System: RSS, CPU %, disk usage, DB size, uptime, build/version.
- **Health endpoints:** `/api/health` (liveness) and `/api/health/ready` (DB reachable, config valid, HTTP up). Camera failures surface as degraded component states, not unready.
- **Diagnostics bundle:** zip of redacted effective config, recent logs, health snapshot, schema version, model manifest, last 100 event metadata (no clips, no secrets), generated via UI/CLI.

### 6.17 Security Subsystem (`src/core/crypto.*`, auth in `api/`)

- Argon2id password hashing; constant-time comparisons.
- Sessions as above; logout invalidates; password change invalidates other sessions.
- AES-256-GCM secrets encryption (OpenSSL EVP or libsodium); master key never logged.
- Input validation: strict schema + size limits (config upload max 2 MB, snapshot upload max 10 MB); path traversal prevention via ID-based lookups and allow-listed roots; HTML escaping in UI (no `innerHTML` with unsanitized event data).
- Webhook URLs are admin-configured; validate scheme http/https, no redirects by default, timeouts enforced.
- Security headers: `X-Content-Type-Options: nosniff`, `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`, restrictive CSP, no CORS by default.
- Audit: login success/failure, config apply/rollback, camera add/delete, channel changes, feedback, exports, baseline reset.
- Packaging: optional code-signing in Phase 7/8; update package checksum verified against embedded public key.
- Service account: installer creates dedicated least-privilege service user; no inbound internet firewall rules by default.

---

## 7. Data Architecture

### 7.1 File and Directory Layout

Runtime data directory (default Linux `/var/lib/safe-sentinel`, Windows `C:\ProgramData\SafeSentinel`, override `--data-dir`):

```
<data-dir>/
├─ sentinel.db                 SQLite database (WAL files alongside)
├─ sentinel.db-wal / -shm
├─ configs/
│   ├─ active.json             effective site config (secrets redacted)
│   └─ history/                versioned config snapshots (JSON)
├─ models/
│   ├─ manifest.json
│   └─ dfine_nano.onnx (+ sha256 verified)
├─ snapshots/YYYY/MM/DD/<event_id>.jpg
├─ clips/YYYY/MM/DD/<event_id>.mp4
├─ tmp/                        in-progress clip spool dirs, cleaned on startup
├─ logs/sentinel.log (+ rotated)
└─ secrets.enc                 optional encrypted secret values (0600/ACL locked)
```

Install directory (read-only after install):

```
<install-dir>/
├─ safe-sentinel(.exe)
├─ web/                        index.html, app.js, styles.css, assets/
├─ models/                     default bundled model + manifest.json
├─ configs/sentinel.example.json
├─ licenses/                   third-party notices
└─ uninstaller
```

### 7.2 Site Configuration Schema (v1.0)

Top-level shape:

| Field | Type | Required | Notes |
|---|---|---|---|
| `schema_version` | string | yes | `"1.0"` |
| `site` | object | yes | name, timezone, locale, holidays[], optional shifts[] |
| `runtime` | object | yes | analysis_fps, evidence_fps, optional guard_ui, motion_gate, inference, tracker, evidence, baseline |
| `models` | map<id, ModelEntry> | yes | Model registry with path/hash/family/classes |
| `cameras` | array<Camera> | yes | Stream, zones, rules, privacy_masks, optional homography |
| `schedules` | array<Schedule> | yes | Referenced by rule `schedule` IDs |
| `alert_channels` | map<id, Channel> | yes | Telegram/webhook definitions |
| `retention` | object | yes | events_days, audit_days, logs_days, baseline_days |

**Camera fields:** `id` (slug), `name`, `enabled`, `stream {url_env | url, transport, analysis_width, analysis_height, stall_timeout_seconds, reconnect_backoff_seconds[]}`, `runtime_overrides` (optional per-camera overrides), `privacy_masks[] {id, polygon, exclude_from_analysis, exclude_from_evidence}`, `zones[]`, `rules[]`, optional `homography {image_points[], world_points[]}`.

**Zone fields:** `id`, `name`, `polygon` (normalized vertices), `color` (hex, UI), `severity_hint`, optional `direction {from, to, tolerance_deg}`, optional `baseline {enabled}`.

**Rule fields:** `id`, `name`, `type`, `enabled`, `severity`, `zones[]` (or `zone`), `target_classes[]`, `schedule` (id; `"always"` allowed), `params` (type-specific), `persistence {min_hits, window_seconds, release_seconds}`, `cooldown {seconds, scope: zone|subject|rule}`, `notify[]` (channel ids), optional `use_baseline`, `min_score`, `max_alerts_per_hour`, `escalate_after_seconds`.

**Channel fields:** `type` (`telegram|webhook`), type-specific fields (`bot_token_env`/`bot_token_secret`, `chat_id_env`/`chat_id`, `url_env`/`url`, `secret_env`/`secret`, `headers`), `min_severity`, `notify_on_close`, `attach_snapshot`, `send_clip_followup`, `quiet_hours_schedule`, `timeout_seconds`, `template`, `max_attempts`.

**Guard Co-Pilot fields (v1.2, optional with defaults):** `site.shifts[]` — `{id, name, start, end}` in site local time, non-overlapping, covering 24 h recommended (overnight `end <= start` allowed per schedule semantics); `runtime.guard_ui` — `{sound_enabled_default (bool, true), chime_volume (0–1, default 0.3), autoplay_clip (bool, true), clip_preview_seconds (1–30, default 10), show_offline_notices (bool, true)}`.

**Persistence defaults** if omitted: `{min_hits: 3, window_seconds: 2.0, release_seconds: 1.5}` (tuned for 2–5 FPS analysis). Validator warns when `window_seconds * analysis_fps < min_hits`.

**Validation rules (non-exhaustive):**
- IDs match `^[a-z0-9][a-z0-9_\-]{1,63}$` and are unique per scope.
- Polygons: 3–64 points, each coordinate in `[0,1]`, non-self-intersecting, area > 0.0001.
- `target_classes` refer to class names in the referenced model's `class_map` (warning if unknown, error if empty).
- `schedule` references an existing schedule id or `"always"`.
- `notify` references existing channel ids.
- `analysis_fps` in `[1, 6]`; `evidence_fps` in `[1, 10]`; `evidence_fps >= analysis_fps` recommended.
- `pre_seconds` in `[1, 20]`; `post_seconds` in `[1, 30]`; `max_clip_seconds <= 60`.
- Schedule windows use `HH:MM` 24-hour format; `days` non-empty unless `full_day`; valid IANA timezone.
- `site.shifts`: unique ids, `HH:MM` times, no overlapping windows; overnight (`end <= start`) allowed. `runtime.guard_ui.chime_volume` within `[0,1]`, `clip_preview_seconds` in `[1,30]`.
- Rule params validated per type (ranges in Section 8.6).

**Full reference example:**

```json
{
  "schema_version": "1.0",
  "site": {
    "name": "North Logistics Yard",
    "timezone": "Asia/Kolkata",
    "locale": "en-IN",
    "holidays": ["2027-01-26", "2027-03-10", "2027-08-15"],
    "shifts": [
      { "id": "day", "name": "Day Shift", "start": "06:00", "end": "18:00" },
      { "id": "night", "name": "Night Shift", "start": "18:00", "end": "06:00" }
    ]
  },
  "runtime": {
    "analysis_fps": 3,
    "evidence_fps": 5,
    "guard_ui": {
      "sound_enabled_default": true,
      "chime_volume": 0.3,
      "autoplay_clip": true,
      "clip_preview_seconds": 10,
      "show_offline_notices": true
    },
    "motion_gate": {
      "enabled": true,
      "scope": "active_zones",
      "scale_width": 320,
      "pixel_delta_threshold": 18,
      "min_changed_ratio": 0.0025,
      "min_blob_area_ratio": 0.0015,
      "active_hold_seconds": 6,
      "heartbeat_seconds": 5,
      "lighting_change_ratio": 0.45,
      "lighting_cooldown_ms": 1500,
      "background_alpha": 0.02
    },
    "inference": {
      "model_id": "dfine_nano_coco_v1",
      "workers": 2,
      "intra_op_threads": 2,
      "inter_op_threads": 1,
      "max_queue_depth": 16,
      "max_batch": 1,
      "confidence_threshold": { "default": 0.35, "person": 0.35, "truck": 0.40, "car": 0.40 },
      "min_box_width_norm": { "default": 0.0, "person": 0.012 }
    },
    "tracker": {
      "high_score_threshold": 0.5,
      "low_score_threshold": 0.1,
      "iou_match_threshold": 0.3,
      "low_iou_match_threshold": 0.2,
      "min_hits_to_confirm": 3,
      "confirm_window_seconds": 3.0,
      "max_lost_seconds": 2.0,
      "velocity_ema_alpha": 0.4,
      "trajectory_points": 30
    },
    "evidence": {
      "pre_seconds": 5,
      "post_seconds": 10,
      "max_clip_seconds": 30,
      "jpeg_quality": 82,
      "max_width": 1280,
      "overlay": true,
      "retention_days": 30,
      "max_storage_gb": 40,
      "disk_warn_ratio": 0.80,
      "disk_critical_ratio": 0.90
    },
    "baseline": {
      "enabled": true,
      "warmup_days": 7,
      "bucket_minutes": 1,
      "min_samples_per_bucket": 12,
      "z_threshold": 3.5,
      "sigma_floor_ratio": 0.1,
      "sigma_floor_min": 0.5,
      "ewma_alpha": 0.05
    }
  },
  "models": {
    "dfine_nano_coco_v1": {
      "path": "models/dfine_nano.onnx",
      "sha256": "REPLACE_WITH_ACTUAL_SHA256",
      "family": "dfine",
      "input_name": "images",
      "input_size": [640, 640],
      "color_order": "rgb",
      "normalization": "scale_0_1",
      "layout": "nchw",
      "dtype": "float32",
      "license": "Apache-2.0",
      "source": "https://github.com/Peterande/D-FINE",
      "class_map": {
        "0": "person", "1": "bicycle", "2": "car", "3": "motorcycle",
        "5": "bus", "7": "truck"
      }
    }
  },
  "cameras": [
    {
      "id": "yard_cam_04",
      "name": "Gate 2 - Loading Bay 2",
      "enabled": true,
      "stream": {
        "url_env": "SAFE_SENTINEL_CAM_YARD_04_URL",
        "transport": "tcp",
        "analysis_width": 1280,
        "analysis_height": 720,
        "stall_timeout_seconds": 8,
        "reconnect_backoff_seconds": [1, 2, 5, 10, 30]
      },
      "runtime_overrides": { "analysis_fps": 3 },
      "privacy_masks": [
        {
          "id": "neighbor_property",
          "polygon": [[0.0, 0.0], [0.16, 0.0], [0.16, 0.30], [0.0, 0.30]],
          "exclude_from_analysis": true,
          "exclude_from_evidence": true
        }
      ],
      "zones": [
        {
          "id": "loading_bay_2",
          "name": "Loading Bay 2",
          "polygon": [[0.164, 0.667], [0.508, 0.639], [0.562, 0.972], [0.141, 0.986]],
          "color": "#ff4d4d",
          "severity_hint": "high"
        },
        {
          "id": "gate_lane_in",
          "name": "Gate Inbound Lane",
          "polygon": [[0.55, 0.45], [0.95, 0.45], [0.98, 0.90], [0.52, 0.90]],
          "direction": { "from": [0.70, 0.85], "to": [0.70, 0.50], "tolerance_deg": 30 }
        }
      ],
      "rules": [
        {
          "id": "r_after_hours_bay2",
          "name": "After-hours intrusion in Loading Bay 2",
          "type": "zone_presence",
          "enabled": true,
          "severity": "high",
          "zones": ["loading_bay_2"],
          "target_classes": ["person"],
          "schedule": "night_22_0530",
          "params": { "min_dwell_seconds": 3, "min_confidence": 0.35 },
          "persistence": { "min_hits": 3, "window_seconds": 2.0, "release_seconds": 1.5 },
          "cooldown": { "seconds": 60, "scope": "zone" },
          "notify": ["telegram_security", "webhook_erp"]
        },
        {
          "id": "r_truck_idling_bay2",
          "name": "Unscheduled truck idling in Loading Bay 2",
          "type": "stationary",
          "enabled": true,
          "severity": "medium",
          "zones": ["loading_bay_2"],
          "target_classes": ["truck"],
          "schedule": "always",
          "params": { "max_speed_norm": 0.008, "min_dwell_seconds": 600, "min_confidence": 0.4 },
          "persistence": { "min_hits": 5, "window_seconds": 6.0, "release_seconds": 5.0 },
          "cooldown": { "seconds": 1800, "scope": "subject" },
          "notify": ["telegram_security"]
        },
        {
          "id": "r_wrong_way_gate",
          "name": "Wrong-way vehicle in inbound lane",
          "type": "wrong_direction",
          "enabled": true,
          "severity": "high",
          "zones": ["gate_lane_in"],
          "target_classes": ["truck", "car", "bus"],
          "schedule": "always",
          "params": { "tolerance_deg": 30, "min_speed_norm": 0.015, "min_track_age_seconds": 1.0 },
          "persistence": { "min_hits": 3, "window_seconds": 2.0, "release_seconds": 1.0 },
          "cooldown": { "seconds": 120, "scope": "zone" },
          "notify": ["telegram_security"]
        }
      ]
    }
  ],
  "schedules": [
    {
      "id": "night_22_0530",
      "timezone": "Asia/Kolkata",
      "days": ["mon", "tue", "wed", "thu", "fri", "sat", "sun"],
      "windows": [{ "start": "22:00", "end": "05:30" }],
      "exclude_dates": ["2027-01-26", "2027-03-10"]
    }
  ],
  "alert_channels": {
    "telegram_security": {
      "type": "telegram",
      "bot_token_env": "SAFE_SENTINEL_TELEGRAM_BOT_TOKEN",
      "chat_id_env": "SAFE_SENTINEL_TELEGRAM_CHAT_ID",
      "min_severity": "medium",
      "attach_snapshot": true,
      "send_clip_followup": false,
      "quiet_hours_schedule": null,
      "timeout_seconds": 10,
      "max_attempts": 8
    },
    "webhook_erp": {
      "type": "webhook",
      "url_env": "SAFE_SENTINEL_ERP_WEBHOOK_URL",
      "secret_env": "SAFE_SENTINEL_ERP_WEBHOOK_SECRET",
      "min_severity": "high",
      "include_snapshot_base64": false,
      "timeout_seconds": 5,
      "max_attempts": 8
    }
  },
  "retention": {
    "events_days": 365,
    "audit_days": 365,
    "logs_days": 30,
    "baseline_days": 400
  }
}
```

### 7.3 Event JSON Schema (API/Webhook Payload)

```json
{
  "event_id": "evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C",
  "schema_version": "1.0",
  "site": "North Logistics Yard",
  "camera_id": "yard_cam_04",
  "camera_name": "Gate 2 - Loading Bay 2",
  "zone_id": "loading_bay_2",
  "rule_id": "r_after_hours_bay2",
  "rule_name": "After-hours intrusion in Loading Bay 2",
  "rule_type": "zone_presence",
  "rule_version": "9f2c1d3e",
  "severity": "high",
  "score": 0.94,
  "reason": "person inside loading_bay_2 during night_22_0530 for 4.2s (threshold 3.0s); persistence 4/3 hits in 1.4s",
  "started_at_utc": "2026-12-20T21:14:03.212Z",
  "started_at_local": "2026-12-21T02:44:03.212+05:30",
  "closed_at_utc": null,
  "event_state": "active",
  "operator_status": "unreviewed",
  "subjects": [
    { "track_id": 183, "class_name": "person", "confidence": 0.71,
      "anchor": [0.332, 0.811], "speed_norm": 0.021, "dwell_seconds": 4.2 }
  ],
  "metrics": {
    "dwell_seconds": 4.2,
    "threshold_dwell_seconds": 3.0,
    "min_confidence_observed": 0.64,
    "baseline_z": null,
    "baseline_score": null
  },
  "evidence": {
    "snapshot": "snapshots/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.jpg",
    "clip": "clips/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.mp4",
    "clip_status": "pending",
    "pre_seconds": 5.0,
    "post_seconds": 10.0
  },
  "model_id": "dfine_nano_coco_v1",
  "model_family": "dfine",
  "config_version": 14,
  "notified": true,
  "verification": { "state": "unverified" }
}
```

### 7.4 SQLite Schema (v1)

```sql
PRAGMA journal_mode = WAL;
PRAGMA foreign_keys = ON;

CREATE TABLE schema_migrations (
  version INTEGER PRIMARY KEY,
  applied_at_utc TEXT NOT NULL
);

CREATE TABLE settings (
  key TEXT PRIMARY KEY,
  value_json TEXT NOT NULL,
  updated_at_utc TEXT NOT NULL
);

CREATE TABLE config_history (
  version INTEGER PRIMARY KEY,
  applied_at_utc TEXT NOT NULL,
  actor TEXT NOT NULL,
  source TEXT NOT NULL,          -- file | ui | rollback
  config_json TEXT NOT NULL,     -- redacted effective config
  note TEXT
);

CREATE TABLE models (
  id TEXT PRIMARY KEY,
  family TEXT NOT NULL,
  path TEXT NOT NULL,
  sha256 TEXT NOT NULL,
  license TEXT NOT NULL,
  input_size_json TEXT NOT NULL,
  class_map_json TEXT NOT NULL,
  registered_at_utc TEXT NOT NULL,
  active INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE cameras (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  enabled INTEGER NOT NULL DEFAULT 1,
  config_hash TEXT NOT NULL,
  config_version INTEGER NOT NULL,
  created_at_utc TEXT NOT NULL,
  updated_at_utc TEXT NOT NULL
);

CREATE TABLE events (
  id TEXT PRIMARY KEY,
  camera_id TEXT NOT NULL,
  zone_id TEXT,
  rule_id TEXT NOT NULL,
  rule_name TEXT NOT NULL,
  rule_type TEXT NOT NULL,
  severity TEXT NOT NULL CHECK (severity IN ('low','medium','high','critical')),
  event_state TEXT NOT NULL CHECK (event_state IN ('active','closed')),
  operator_status TEXT NOT NULL DEFAULT 'unreviewed'
    CHECK (operator_status IN ('unreviewed','confirmed','false_positive','authorized','uncertain')),
  acknowledged_at_utc TEXT,
  acknowledged_by TEXT,
  score REAL,
  reason TEXT,
  started_at_utc TEXT NOT NULL,
  closed_at_utc TEXT,
  started_at_local TEXT,
  subjects_json TEXT,
  metrics_json TEXT,
  snapshot_path TEXT,
  clip_path TEXT,
  clip_status TEXT NOT NULL DEFAULT 'pending'
    CHECK (clip_status IN ('pending','ready','failed','skipped_disk_pressure','disabled')),
  notified INTEGER NOT NULL DEFAULT 0,
  verification_json TEXT,
  model_id TEXT,
  config_version INTEGER,
  created_at_utc TEXT NOT NULL,
  updated_at_utc TEXT NOT NULL
);
CREATE INDEX idx_events_camera_time ON events(camera_id, started_at_utc DESC);
CREATE INDEX idx_events_status ON events(event_state, operator_status);
CREATE INDEX idx_events_rule ON events(rule_id, started_at_utc DESC);

CREATE TABLE event_feedback (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  event_id TEXT NOT NULL REFERENCES events(id) ON DELETE CASCADE,
  verdict TEXT NOT NULL CHECK (verdict IN ('confirmed','false_positive','authorized','uncertain')),
  note TEXT,
  actor TEXT NOT NULL,
  created_at_utc TEXT NOT NULL
);

CREATE TABLE alerts (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  event_id TEXT NOT NULL REFERENCES events(id) ON DELETE CASCADE,
  channel_id TEXT NOT NULL,
  purpose TEXT NOT NULL DEFAULT 'alert',  -- alert | clip_ready | event_closed
  idempotency_key TEXT NOT NULL UNIQUE,
  destination TEXT,
  payload_summary TEXT,
  status TEXT NOT NULL DEFAULT 'pending'
    CHECK (status IN ('pending','sent','failed_retryable','failed_permanent','suppressed','cancelled')),
  attempts INTEGER NOT NULL DEFAULT 0,
  max_attempts INTEGER NOT NULL DEFAULT 8,
  next_attempt_at_utc TEXT,
  last_error TEXT,
  http_status INTEGER,
  created_at_utc TEXT NOT NULL,
  sent_at_utc TEXT,
  updated_at_utc TEXT NOT NULL
);
CREATE INDEX idx_alerts_due ON alerts(status, next_attempt_at_utc);
CREATE INDEX idx_alerts_event ON alerts(event_id);

CREATE TABLE stats_hourly (
  camera_id TEXT NOT NULL,
  zone_id TEXT NOT NULL,
  class_name TEXT NOT NULL,
  dow_local INTEGER NOT NULL,       -- 0=Mon .. 6=Sun
  hour_local INTEGER NOT NULL,      -- 0..23
  zone_hash TEXT NOT NULL,
  n INTEGER NOT NULL DEFAULT 0,
  count_mean REAL, count_m2 REAL,
  dwell_mean REAL, dwell_m2 REAL,
  speed_mean REAL, speed_m2 REAL,
  updated_at_utc TEXT NOT NULL,
  PRIMARY KEY (camera_id, zone_id, class_name, dow_local, hour_local, zone_hash)
);

CREATE TABLE baseline_windows (
  camera_id TEXT NOT NULL,
  zone_id TEXT NOT NULL,
  class_name TEXT NOT NULL,
  window_start_utc TEXT NOT NULL,
  object_count INTEGER NOT NULL,
  max_dwell REAL,
  mean_speed REAL,
  PRIMARY KEY (camera_id, zone_id, class_name, window_start_utc)
);
CREATE INDEX idx_baseline_windows_time ON baseline_windows(window_start_utc);

CREATE TABLE camera_health (
  camera_id TEXT PRIMARY KEY,
  state TEXT NOT NULL,
  last_frame_utc TEXT,
  last_frame_mono_ms INTEGER,
  actual_analysis_fps REAL,
  reconnects INTEGER NOT NULL DEFAULT 0,
  last_error TEXT,
  updated_at_utc TEXT NOT NULL
);

CREATE TABLE system_events (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  ts_utc TEXT NOT NULL,
  level TEXT NOT NULL,
  component TEXT NOT NULL,
  code TEXT NOT NULL,
  message TEXT NOT NULL,
  detail_json TEXT
);
CREATE INDEX idx_system_events_time ON system_events(ts_utc DESC);

CREATE TABLE audit_log (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  ts_utc TEXT NOT NULL,
  actor TEXT NOT NULL,
  action TEXT NOT NULL,
  detail_json TEXT,
  remote_addr TEXT
);
CREATE INDEX idx_audit_time ON audit_log(ts_utc DESC);

CREATE TABLE sessions (
  token_hash TEXT PRIMARY KEY,
  user_id INTEGER NOT NULL,
  created_at_utc TEXT NOT NULL,
  expires_at_utc TEXT NOT NULL,
  last_seen_at_utc TEXT NOT NULL,
  revoked INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE users (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  username TEXT NOT NULL UNIQUE,
  password_hash TEXT NOT NULL,
  role TEXT NOT NULL CHECK (role IN ('admin','operator','viewer')),
  created_at_utc TEXT NOT NULL,
  last_login_at_utc TEXT
);

CREATE TABLE snapshot_index (
  event_id TEXT PRIMARY KEY REFERENCES events(id) ON DELETE CASCADE,
  file_path TEXT NOT NULL,
  created_at_utc TEXT NOT NULL
);
```

**Storage estimate:** ~600 bytes/event; 100 events/day/camera × 8 cameras × 365 days ≈ 175 MB/year (plus indexes); clips dominate disk (plan 20–40 GB quota, retention 30 days), baseline rows ~8 cameras × 5 zones × 6 classes × 168 buckets ≈ 40k rows.

### 7.5 Model Manifest (`models/manifest.json`)

```json
{
  "schema_version": "1.0",
  "models": [
    {
      "id": "dfine_nano_coco_v1",
      "family": "dfine",
      "file": "dfine_nano.onnx",
      "sha256": "<64-hex>",
      "input_size": [640, 640],
      "license": "Apache-2.0",
      "license_url": "https://github.com/Peterande/D-FINE/blob/master/LICENSE",
      "source_url": "https://github.com/Peterande/D-FINE",
      "export_tool": "tools/export_models.py",
      "export_date": "2026-12-20",
      "validated_onnxruntime": "1.20.x",
      "class_map": { "0": "person", "1": "bicycle", "2": "car", "3": "motorcycle", "5": "bus", "7": "truck" }
    }
  ]
}
```

### 7.6 Retention Matrix

| Data | Default Retention | Purge Owner | Notes |
|---|---|---|---|
| Events | 365 days | Maintenance thread | Remaining event rows keep metrics/reason with clip path nulled |
| Snapshots/clips | 30 days (`evidence.retention_days`) | Maintenance thread | Disk watermark can purge earlier (oldest, low severity first) |
| Alert outbox rows | 90 days | Maintenance thread | Failed permanent rows kept 90 days for diagnostics |
| Audit log | 365 days | Maintenance thread | Never silently truncated below 90 days |
| Structured logs | 30 days / 100 MB | Log rotator | JSON lines, 10 MB × 10 files |
| Baseline hourly stats | 400 days or continuously updated | Maintenance thread | Window table pruned to 7 days |
| Config history | Last 50 versions | Config service | Rollback source |
| tmp clip spool | On success/failure immediate; startup cleanup | Evidence service | Never older than 24 h |

---

## 8. Algorithm and Rule Reference

### 8.1 Coordinate and Unit Conventions

- **Normalized image coordinates:** `(x, y) in [0,1] x [0,1]` relative to the full analysis frame; origin top-left, x right, y down.
- **Box:** `(x1, y1, x2, y2)` normalized; width/height derived.
- **Anchor (ground point):** `( (x1+x2)/2, y2 )`. All zone, line, proximity, and distance rules use the anchor. Box-overlap variants must be explicit in rule params (`anchor_mode: "box"`, reserved).
- **Speed:** `speed_norm` in frame-widths per second (`sqrt(vx^2 + vy^2)` where vx, vy are in normalized x and y per second, y scaled by aspect? — see note). For stable geometry, velocities are computed in **width-normalized isotropic space**: `X = x`, `Y = y * (height_px / width_px)` so distances are in frame-width units regardless of aspect ratio. All rule thresholds documented as width-fractions unless world calibration exists.
- **World units:** If `camera.homography` is present, anchor pixels are projected through the homography to a ground plane in meters; speeds become `speed_world_mps`, distances `distance_meters`. Rules prefer `*_world` thresholds when calibration exists, else fall back to normalized params.
- **Dwell:** seconds since the subject's anchor continuously matched the zone/condition, computed from monotonic timestamps.

### 8.2 Detection Pipeline Contract

```
Frame (BGR, analysis size)
  -> Preprocess:
       - compute scale = min(input_w / W, input_h / H)
       - resize to (round(W*scale), round(H*scale)), INTER_LINEAR
       - pad to input_w x input_h (letterbox, 114 gray) or stretch per model manifest
       - color conversion BGR->RGB if manifest.color_order == rgb
       - normalize to float32 [0,1] or ImageNet mean/std per manifest
       - pack NCHW tensor into preallocated buffer
  -> Inference (ONNX Runtime, shared session, worker buffers)
  -> Adapter decode:
       - map raw boxes from model input coords back through letterbox transform to normalized frame coords
       - clamp [0,1], drop invalid boxes (x2<=x1 or y2<=y1)
       - apply score threshold (per-class or default) and min_box_width_norm
       - apply class-agnostic NMS only for adapters that require it (YOLO raw exports without one-to-one head/end-to-end; D-FINE NMS-free)
       - compute anchor
  -> Detections (class_id, class_name, score, box, anchor)
```

**Robustness rules:**
- Never trust model-provided class ids without mapping through `class_map`; unknown ids dropped and counted.
- NaN/Inf outputs -> drop frame detections, increment `decode_errors`.
- Golden-tensor tests lock exact decode outputs for each adapter fixture; export tooling must record model input/output metadata into `manifest.json`.

### 8.3 Motion Gate Pseudocode

```
state per camera: background_gate (float gray, downscaled), hold_until_mono, last_detect_mono, last_lighting_change_mono

on sampled frame at analysis cadence (or every evidence frame for gate evaluation budget):
  gray = cvtColor(frame, GRAY); gray = resize(gray, gate_w)
  if background_gate not initialized:
      background_gate = gray; return run_detector = true (warm start)
  mask = zone_union_raster (gate_w x gate_h), or all ones if scope == all
  diff = absdiff(gray, background_gate)
  lighting_shift = mean(gray - background_gate) over mask / 255 > lighting_change_ratio
  if lighting_shift:
      background_gate = gray; last_lighting_change_mono = now
      if now < last_lighting_change_mono + lighting_cooldown: return skip (unless heartbeat due)
  binframe = threshold(diff, pixel_delta_threshold)
  binframe = morphology_open(binframe, 3x3)
  binframe &= mask
  changed_ratio = count_nonzero(binframe) / count_nonzero(mask)
  largest_blob_ratio = max_contour_area(binframe) / area(mask)
  motion = changed_ratio >= min_changed_ratio or largest_blob_ratio >= min_blob_area_ratio
  if motion:
      hold_until_mono = now + active_hold_seconds
      background_gate = (1-alpha)*background_gate + alpha*gray   // slow update only while not holding? see below
  else if now > hold_until_mono:
      background_gate = (1-alpha)*background_gate + alpha*gray   // absorb lighting slowly while idle
  heartbeat = now - last_detect_mono >= heartbeat_seconds
  run_detector = motion or now < hold_until_mono or heartbeat
  if run_detector: last_detect_mono = now
  return run_detector
```

Notes:
- Background update pauses during active detection hold so a newly arrived stationary object does not get absorbed before the detector sees it; the heartbeat guarantees coverage.
- Gate runs at `analysis_fps` refreshed cadence; to keep evidence smooth, the same decision applies until the next sampled analysis frame.

### 8.4 Track Update, Kalman, and Association

**Kalman state:** `[cx, cy, w, h, vcx, vcy, vw, vh]`; measurement `[cx, cy, w, h]`. Constant-velocity transition with `dt` seconds. Process noise diagonal `[1,1,1,1,10,10,10,10] * q`, measurement noise `[1,1,1,1] * r`; defaults `q=0.01, r=0.1` normalized units, tunable in `tracker` config (reserved keys `kalman_q`, `kalman_r`).

**Association:**
1. Predict all tracks to current timestamp.
2. Build IoU matrix between high-score detections and predicted boxes of CONFIRMED/TENTATIVE tracks.
3. Maximize total IoU via Hungarian algorithm; accept pairs with `IoU >= iou_match_threshold` and class-compatibility (same class, or class change allowed with penalty `class_swap_penalty=0.2` subtracted from cost).
4. Remove matched; repeat with low-score detections using `low_iou_match_threshold` for unmatched tracks.
5. New TENTATIVE tracks from unmatched high-score detections.
6. For each matched track: Kalman update; `hits += 1`; `misses = 0`; `confidence_ema = (1-a)*confidence_ema + a*score` (`a=0.3`); class majority vote.
7. Unmatched tracks: `misses += 1`; Kalman predicts without update; if CONFIRMED and unmatched for `max_lost_seconds`, state -> LOST; after another `max_lost_seconds`, REMOVED.
8. Velocity for rules comes from Kalman state smoothed with EMA; `speed_norm = hypot(vcx, vcy)`; heading `atan2(vcy, vcx)`; acceleration from delta velocity / dt, clipped to avoid spikes.

**Kinematics outputs available to rules:** `track_id`, `class_name`, `age_seconds`, `confirmed`, `anchor`, `speed_norm`, `speed_world_mps`, `heading_deg`, `acceleration_norm`, per-zone `dwell_seconds`, `zone_enter_seq`, `misses_seconds`, `trajectory`.

### 8.5 Anchor-in-Polygon Test

```
point = anchor(track)  // normalized
scale to integer grid (e.g., 1e5) to avoid floating boundary issues
inside = pointInPolygon(point, polygon)  // ray casting; boundary counts as inside
```

- Entry event occurs on transition outside -> inside; exit on inside -> outside.
- For rule evaluation, `dwell_seconds` for a track in a zone resets only when the track leaves for > `release_seconds` or is REMOVED. Short occlusion gaps (LOST track) retain membership until `release_seconds` expires.
- Normalized polygons rasterized at `gate_scale_width` for motion gate scope and at preview resolution for UI overlays.

### 8.6 Rule Catalog (Exact Semantics and Parameters)

All rules share the common gating fields: `schedule`, `target_classes`, `min_confidence` (from inference thresholds unless overridden in `params`), `persistence`, `cooldown`, `severity`, `notify`, optional `use_baseline`, `min_score`. "Subject key" defines what counts as one instance for state/cooldown.

#### R1 — `zone_presence` (Intrusion / After-Hours Presence)

| Item | Definition |
|---|---|
| Trigger condition | Any target-class CONFIRMED track whose anchor is inside one of `zones` and whose `dwell_seconds >= min_dwell_seconds` (default 0) and schedule is active. |
| Parameters | `min_dwell_seconds` (0–3600, default 3), `min_confidence` (0–1), optional `require_stationary` (bool, default false), optional `anchor_mode` ("anchor" default). |
| Subject key | `track_id` (then zone-scoped cooldown dedupes). |
| Persistence default | `{min_hits: 3, window_seconds: 2.0, release_seconds: 1.5}`. |
| Cooldown default | `{seconds: 60, scope: "zone"}`. |
| Metrics recorded | `dwell_seconds`, `threshold_dwell_seconds`, `confidence`, `anchor`, `zone_id`. |
| Typical config | loading bay at night, restricted perimeter, machine danger zone. |

*Note on instant intrusions:* `min_dwell_seconds: 0` with `min_hits: 2` at analysis FPS 3 still requires ~0.67 s persistence, preventing single-frame false alarms. Use `min_hits: 1` only with high confidence thresholds and low-risk zones.

#### R2 — `loitering`

| Item | Definition |
|---|---|
| Trigger condition | Target track inside zone for `dwell_seconds >= min_dwell_seconds` AND net displacement from entry anchor `< max_radius_norm` (default 0.08 width) over the dwell period (or `max_radius_world` with calibration). |
| Parameters | `min_dwell_seconds` (default 60), `max_radius_norm` / `max_radius_world`, `min_speed_norm` optional (ignore parked vehicles if excluded by class list). |
| Subject key | `track_id`. |
| Persistence default | `{min_hits: 5, window_seconds: 5.0, release_seconds: 3.0}`. |
| Cooldown default | `{seconds: 300, scope: "subject"}`. |
| Metrics recorded | `dwell_seconds`, `displacement_norm`/`displacement_m`, `mean_speed`. |
| Notes | Dwell timer keeps running while standing still (motion gate hold + heartbeat needed). For vehicles use R3 instead. |

#### R3 — `stationary` (Vehicle Idling / Unauthorized Parking)

| Item | Definition |
|---|---|
| Trigger condition | Target track inside zone with `speed <= max_speed` continuously for `min_dwell_seconds`. Speed is EMA-smoothed to avoid Kalman jitter; requires track age >= `min_track_age_seconds` (default 1.0) and at least `min_speed_samples` (default 3) speed measurements. |
| Parameters | `max_speed_norm` (default 0.008 widths/s ≈ parked/idle) or `max_speed_world_mps` (default 1.0), `min_dwell_seconds` (default 300), `min_track_age_seconds`, `min_speed_samples`. |
| Subject key | `track_id`. |
| Persistence default | `{min_hits: 5, window_seconds: 6.0, release_seconds: 5.0}`. |
| Cooldown default | `{seconds: 1800, scope: "subject"}`. |
| Metrics recorded | `stationary_seconds`, `current_speed`, `mean_speed_during_stationary`, `threshold_speed`. |
| Notes | Because the tracker only sees frames when the camera pipeline decodes them, a stationary truck remains tracked via detections on motion-gate hold/heartbeat. If the detection drops for > max_lost, the track is removed; re-detection creates a new track, so **stationary rules must persist their own stationary-duration accumulator per zone/class when track continuity breaks**: the rule instance keeps a `StationaryMemory` keyed by a coarse grid cell (default 0.03 width) + class with last anchor and accumulated time. Config `allow_track_break_continuation: true` (default true) toggles this. Without it, 10-minute idling events would never fire at 3 FPS with frequent detection gaps. |

#### R4 — `wrong_direction` (One-Way Lane Violation)

| Item | Definition |
|---|---|
| Trigger condition | Zone has `direction {from, to, tolerance_deg}` or rule provides one. Track heading vector (from smoothed velocity) has `cos_angle(velocity, allowed_vector) < cos(tolerance_deg)` (i.e., moving more than tolerance degrees away from allowed direction), `speed >= min_speed_norm` over `min_travel_time_seconds`, track age >= `min_track_age_seconds`, anchor inside zone. |
| Parameters | `tolerance_deg` (0–180, default 30), `min_speed_norm` (default 0.015), `min_track_age_seconds` (default 1.0), optional inline `direction`. |
| Subject key | `track_id`. |
| Persistence default | `{min_hits: 3, window_seconds: 2.0, release_seconds: 1.0}`. |
| Cooldown default | `{seconds: 120, scope: "zone"}`. |
| Metrics recorded | `heading_deg`, `allowed_heading_deg`, `angle_error_deg`, `speed_norm`, `distance_travelled_norm` (gate require `min_distance_norm` default 0.02 to avoid flagging jitter). |
| Notes | Vehicles reversing slowly in a yard may trigger if inside a one-way lane; scope zone narrowly to the lane or raise `min_speed_norm`. |

#### R5 — `proximity` (Person–Vehicle Near-Miss)

| Item | Definition |
|---|---|
| Trigger condition | Pair (`trackA` in class set A, `trackB` in class set B, e.g., person + truck) in same zone (or any zone in `zones`) with anchor distance `<= max_distance` AND (`speed_B >= vehicle_min_speed_norm` or `relative_speed >= rel_speed_min`) for `min_dwell_seconds` (default 0.3). Optional `require_vehicle_moving: true`. |
| Parameters | `max_distance_norm` / `max_distance_world_m` (default 0.06 widths ≈ ~80 px at 1280), `class_a`, `class_b` (or use `target_classes` as A and `paired_classes` as B), `vehicle_min_speed_norm` (default 0.015), `min_dwell_seconds`, `ignore_lost_ms` (default 500). |
| Subject key | unordered pair `(min(trackA), max(trackB))`. |
| Persistence default | `{min_hits: 2, window_seconds: 1.0, release_seconds: 1.0}`. |
| Cooldown default | `{seconds: 120, scope: "zone"}`. |
| Metrics recorded | `distance_norm`/`distance_m`, `vehicle_speed`, `relative_speed`, `pair_track_ids`, `zone_id`. |
| Notes | Anchor-to-anchor distance is an approximation; crossing actors at different depths (one far high in frame, one near) can produce false proximity. Use world homography for metric accuracy or require both anchors inside a zone known to be at similar depth. Pair evaluation O(nA*nB); cap at 64×64 pairs with nearest-neighbor fallback. |

#### R6 — `crowding` (Occupancy Anomaly)

| Item | Definition |
|---|---|
| Trigger condition | Count of CONFIRMED tracks of `target_classes` whose anchors are inside zone (or union of zones) `>= max_count` continuously for `min_dwell_seconds` (default 5). |
| Parameters | `max_count` (>=1), `min_dwell_seconds` (default 5), optional `count_lost_grace_ms`. |
| Subject key | `zone_id` (one instance per zone/rule). |
| Persistence default | `{min_hits: 3, window_seconds: 3.0, release_seconds: 3.0}`. |
| Cooldown default | `{seconds: 300, scope: "zone"}`. |
| Metrics recorded | `current_count`, `threshold_count`, `count_duration_seconds`. |

#### R7 — `line_crossing` (Gate Direction / Counting)

| Item | Definition |
|---|---|
| Trigger condition | Track's anchor segment (previous anchor -> current anchor) intersects a configured segment `line {a, b}` and crossing direction matches `direction: "a_to_b" | "b_to_a" | "any"` during active schedule. Optional `count_only`. |
| Parameters | `line: {a:[x,y], b:[x,y]}` (normalized), `direction`, `min_speed_norm` optional, `classes` targets. |
| Subject key | `track_id` (edge once per crossing; direction recorded). |
| Persistence default | `{min_hits: 1, window_seconds: 1.0, release_seconds: 0.5}` (crossing is a discrete edge). |
| Cooldown default | `{seconds: 5, scope: "subject"}`. |
| Metrics recorded | crossed direction, point, speed. |
| Notes | Used for gate throughput dashboards and optionally as a rule for after-hours entry direction. |

#### R8 — `baseline_anomaly` (Statistical Wrong-Moment Detector)

| Item | Definition |
|---|---|
| Trigger condition | Zone/class window metric (`object_count`, `max_dwell`, `mean_speed`) robust z-score `>= z_threshold` with min samples, min absolute delta, schedule active, baseline warmed up. |
| Parameters | `metric` (`count|dwell|speed|any`), `z_threshold` override, `min_absolute_delta`, `use_baseline: true`. |
| Subject key | `zone_id + metric` (one active event per zone/metric). |
| Persistence default | `{min_hits: 2, window_seconds: bucket_minutes*60, release_seconds: bucket_minutes*60}` evaluated per bucket boundary. |
| Cooldown default | `{seconds: 900, scope: "zone"}`. |
| Metrics recorded | observed value, mean, sigma, z, samples, metric name. |
| Notes | Never fires during warm-up. Complements deterministic rules for unusual crowd sizes at odd hours, extended dwell beyond normal, or abnormal speed distributions. |

#### R9 — Reserved (Schema Defined, Post-Pilot)

- `abandoned_object`: stationary object (e.g., backpack/box class if model supports it, or any small vehicle) > dwell threshold with no person track within `owner_radius` for `owner_absent_seconds`.
- `absence`: expected presence not observed in a zone during a scheduled patrol window (no-show check).
- `tailgating`: two tracks crossing a gate line within `max_gap_seconds` with one authorized/present signal (future integration).

### 8.7 Rule Instance State Machine

```
States: IDLE, CANDIDATE, ACTIVE, COOLDOWN

IDLE:
  matched => CANDIDATE; hits = [now]; candidate_since = now
CANDIDATE:
  if !matched:
      drop hits older than window_seconds
      if now - last_match > release_seconds => IDLE (drop instance)
  if matched:
      add now to hits; prune hits older than window_seconds
      if count(hits) >= min_hits => ACTIVE; emit ConfirmedEvent; active_since = now
ACTIVE:
  if matched: update event metrics (throttled to <= 1 Hz UI/db update); update last_match
  if !matched and now - last_match >= release_seconds:
      emit EventClosed; enter COOLDOWN until now + cooldown.seconds; last_event = event_id
  (optional) if active_duration >= escalate_after_seconds and severity not yet escalated => escalate
COOLDOWN:
  suppress new candidate creation for this subject key until cooldown expires, then IDLE
```

**Keys and scopes:**
- `cooldown.scope = "subject"`: key is `(rule_id, subject_key)`.
- `cooldown.scope = "zone"`: any active/cooldown event in the same rule+zone suppresses new subjects (one event at a time per zone); the active event aggregates subjects/metrics.
- `cooldown.scope = "rule"`: one event at a time for the whole rule on that camera.
- At 3 analysis FPS, default `min_hits: 3, window_seconds: 2.0` requires a condition to persist at least ~0.7–1.0 s; 1-frame glitches never alert.

**Event updates:** While ACTIVE, the event row keeps latest `metrics_json` and `closed_at_utc = NULL`. On close, set `event_state='closed'`, `closed_at_utc`. Baseline-coupled rules output at bucket boundaries.

**Determinism:** All timestamps for state use monotonic ms; persisted timestamps use wall-clock UTC. Clock jumps (NTP) never shorten cooldowns or dwell; event wall times are converted from monotonic deltas anchored at start.

### 8.8 Scoring Math

For a deterministic candidate:
- `s_conf = clamp((mean_confidence - min_confidence) / (1 - min_confidence), 0, 1)`
- `s_persist = clamp(observed_hits / (min_hits + 1), 0, 1)`
- `s_base = 0` unless baseline enabled and bucket warmed; else per Section 6.9 mapping.
- `score = clamp(0.70 * 1.0 + 0.20 * s_base + 0.10 * (0.5*s_conf + 0.5*s_persist), 0, 1)` (weights configurable at `runtime.scoring`).
- Deterministic rules fire if matched and persisted regardless of score; score is for prioritization/display/analytics.
- `baseline_anomaly` rules fire when `s_base >= min_score` (default 0.6). For custom calibration later, a tiny logistic calibrator may be fitted on feedback labels; not in v1.

### 8.9 Baseline Math and Update Rules

```
For each bucket (camera, zone, class, dow_local, hour_local, zone_hash):
  values observed per window: count (int), max_dwell (s), mean_speed (norm)
  Welford update per metric:
    n += 1
    delta = x - mean
    mean += delta / n
    m2 += delta * (x - mean)

Scoring at end of current window (only if previous warmup done and n >= min_samples):
  sigma = sqrt(m2 / (n - 1))
  sigma_eff = max(sigma, max(sigma_floor_min, sigma_floor_ratio * mean))
  z = (x - mean) / sigma_eff
  delta_ok = (x - mean) >= min_absolute_delta[metric]
  score_z = clamp((z - 1.5) / (z_threshold - 1.5), 0, 1)
  anomalous = z >= z_threshold and delta_ok

Drift adaptation (daily at 03:00 local or maintenance tick):
  For buckets not modified by reset:
    mean = (1 - alpha) * mean + alpha * recent_7d_mean   // EWMA across daily aggregates
    m2/mad adjusted toward recent_7d_variance (bounded change ±20% per week)
```

Additional guards:
- At least 7 full days of data (`warmup_days`) AND `n >= min_samples_per_bucket` before a bucket can trigger.
- Metric-specific minimum deltas default: count `max(1, 0.5*sigma_floor_min)`, dwell 15 s, speed 0.01 norm.
- Maximum one active baseline event per `(zone, metric)`; UI shows bucket sample count and "warming up: day 3/7".
- `zone_hash` = first 12 hex chars of SHA-256 over zone id + normalized polygon vertices + class list; config change creating new zone id or polygon resets old buckets via new hash.

### 8.10 Clip Ring Buffer Sizing

```
ring_capacity_frames = ceil(pre_seconds * evidence_fps) + 1
memory_per_camera = ring_capacity_frames * avg_jpeg_bytes * safety_factor(1.25)
avg_jpeg_bytes ≈ max_width * max_height * 0.08 to 0.20 bytes/pixel (quality 82)
Example: 1280x720, quality 82, ~150 KB/frame, pre=5s, evidence_fps=5 -> 26 frames ≈ 3.9 MB*1.25 ≈ 4.9 MB/camera
8 cameras ≈ 39 MB steady-state ring memory.
Post-roll spool is written to disk (tmp), not held in RAM beyond active encode buffers.
```

Event clip frame count = `(pre_seconds + post_seconds) * evidence_fps` (max `max_clip_seconds * evidence_fps`), each frame timestamped for even pacing; clip duration encoded with `evidence_fps` frame rate. Snapshot is the full analysis-resolution frame at confirmation.

---

## 9. Concurrency, Performance, and Capacity Planning

### 9.1 Queues and Backpressure

| Queue | Bound | Producer -> Consumer | Overflow policy |
|---|---|---|---|
| Per-camera decode/analysis handoff | 2 frames | decode thread -> pipeline thread | drop oldest, `frames_dropped++` |
| Inference scheduler | `runtime.inference.max_queue_depth` (default 16), max 1 queued per camera | pipeline threads -> inference workers | replace that camera's stale pending frame |
| Detection result queue | 2 per camera | inference workers -> pipeline thread | latest wins, `results_dropped++` |
| Evidence ring buffer | `pre_seconds * evidence_fps + margin` | pipeline -> clip assembler | oldest evicted |
| Evidence encode queue | 64 frames | pipeline -> evidence workers | drop evidence frame + metric (never block pipeline) |
| Alert outbox | SQLite table (durable) | event creation -> dispatcher | DB bounded by retention; no data loss |
| HTTP request queue | server-configured | clients -> handlers | 503 on saturation |

### 9.2 Capacity Model and Hardware Tiers

Design targets (to be validated with the Phase 8 benchmark harness on real footage; D-FINE Nano ONNX CPU numbers depend on CPU, quantization, and thread count):

| Tier | Reference hardware | Cameras | Analysis FPS | Typical CPU (gated) | RAM | Notes |
|---|---|---|---|---|---|---|
| Dev | 8-core laptop/desktop | 1–4 | 3–5 | < 20% | 1–2 GB | File/simulation and live |
| T1 edge mini-PC | Intel N100/i3, 4 cores, 8 GB | 4–8 | 2–3 | 25–45% (motion-gated avg) | 1–1.5 GB | Sweet spot for yards; sub-streams required |
| T2 office PC | i5/i7/Ryzen 5/7, 6–8 cores, 16 GB | 8–16 | 2–3 | 30–55% | 1.5–2.5 GB | Tune gate/heartbeat; evidence FPS 3–5 |
| T3 server | 16 cores, 32 GB | 24–40 | 2–3 | 40–65% | 3–5 GB | Shard into multiple processes/nodes before exceeding |
| Optional GPU | Entry NVIDIA (future) | 32+ | 3–5 | 10–20% + GPU | 2–4 GB | TensorRT EP adapter; not required for v1 |

**Budget assumptions:**
- Detection runs at heartbeat baseline ~0.2 FPS/camera when idle (heartbeat 5 s) plus active bursts; average detection rate per camera is expected 0.3–1.0 per second on a busy yard, lower at night.
- If a site needs continuous detection (motion gate disabled), capacity halves or worse; sizing must assume `runtime.motion_gate.enabled=false` doubles/triples inference load.
- Per-camera decode uses sub-stream (<= 1280x720, ideally 640x360–704x576); decoding main 4K stream on CPU for analysis is out of scope and must be rejected/warned by sizing docs.
- ONNX Runtime intra-op threads must be <= physical cores - 1 to leave headroom for decode, evidence JPEG encoding, HTTP, SQLite.

### 9.3 Latency Budget (p95 Targets)

| Stage | Target | Notes |
|---|---|---|
| RTSP decode + sample | <= 60 ms after frame arrival | Sub-stream; buffered by OS network |
| Motion gate | <= 2 ms per sampled frame | 320 px grayscale ops |
| Detector inference | <= 45 ms on 4-core reference | D-FINE Nano CPU INT8/FP32; measured per site |
| Post-process + tracker + rules | <= 5 ms | < 100 detections; Hungarian small |
| Event DB insert + snapshot JPEG | <= 100 ms | Async clip assembly; snapshot from cached frame |
| Alert enqueue -> dispatcher | <= 100 ms idle poll / 500 ms max | SQLite outbox poll 250 ms |
| Clip finalization after post-roll | <= 5 s | Mux + overlay cost dominated by JPEG decode/re-encode |
| Preview JPEG update | <= 3 fps per camera on demand | Only for cameras currently viewed |

### 9.4 Scaling Strategy

- **Vertical:** increase `analysis_fps`/`workers` only until p95 inference exceeds budget; keep headroom for bursts.
- **Sharding:** split cameras across multiple `safe-sentinel` processes/nodes by camera group; SQLite DB per node initially.
- **Central management (Phase 9+):** optional cloud/on-prem controller aggregating events, configs, health across nodes, with node-local autonomy preserved.
- **Inference scheduler batching:** enable only if `max_batch > 1` with a dynamic-batch exported model and benchmark shows p95 improvement without starving a camera.

### 9.5 Resource Guardrails

- Queue/latency alarms logged as `system_events` when p95 latency > 2× target or queue depth > 80% for > 30 s.
- `frames_dropped` and `results_dropped` visible in dashboard.
- CI benchmark job records CPU/RAM/latency on reference fixtures; regression > 15% fails the build gate (Phase 8).

---

## 10. Reliability and Failure Handling

### 10.1 Failure Matrix

| Failure | Detection | System Response | Operator Visibility |
|---|---|---|---|
| Camera unreachable / RTSP refused | connect error | State `RECONNECTING`, exponential backoff `[1,2,5,10,30]s`, no crash | Camera card red, error message, reconnect count |
| RTSP authentication failure | 401/403 | State `FAILED_AUTH`, slow retry (60 s), no event spam | Camera card amber with "check credentials" hint |
| Stream stalls (network up, no frames) | stall timeout 8 s | Reconnect cycle, mark gap | Health metric, `system_events` entry |
| Camera FPS changes / resolution changes | stream params changed | Resize policy reapplies; config stays normalized; metric increment | Notice in logs |
| Decoder corrupt frames | decode error count | Skip; > 50 consecutive -> reconnect | Metric, throttled log |
| Native decoder crash or hang inside FFmpeg (malformed bitstream) | decode child/worker heartbeat missing or crash exit | Supervisor kills/reaps the isolated decode process and restarts it; sibling cameras and main engine unaffected (v1.1 process isolation) | `system_events`, camera reconnect count, UI state |
| ONNX model missing/corrupt | sha256/load failure | Fail startup with clear error; do not run blind | CLI + log + UI blocked setup |
| Inference worker crash/exception | worker thread watchdog | Restart worker; if repeated, degrade: mark camera detector unavailable, continue evidence/UI | Critical system event |
| SQLite busy/locked | error code | Retry with backoff (WAL); reads unaffected | Log if retries exhausted |
| SQLite corruption | integrity check on startup (`PRAGMA quick_check`) | Move DB aside to `sentinel.db.corrupt.<ts>`, recreate empty DB with system event/audit, preserve clips/snapshots | Login banner: "DB was recreated; history lost" |
| Disk full / watermark critical | usage check every 60 s | Stop clip assembly, purge oldest clips (low severity first), keep DB/snapshots; mark events `clip_status=skipped_disk_pressure` | Banner + critical system event |
| Evidence encoder failure | clip job error | Retry once; fallback MJPEG/MJPEG? fallback to snapshot-only clip marker; event still delivered with snapshot | `clip_status=failed`, UI badge; alerts still sent |
| Snapshot write failure | filesystem error | Event still saved; `snapshot_path` null; alert sent with text only | UI badge |
| Telegram/webhook outage | HTTP error/timeouts | Outbox retries with backoff up to max attempts; other channels unaffected | Alerts page shows pending/failed counts |
| Telegram invalid token / chat id | 400/403 | `failed_permanent` immediately, no endless retries | Channel "test" + banner |
| Internet down | connect timeout | Events stored, outbox pending; delivery resumes automatically | Dashboard outbox pending |
| Clock jump (NTP) | wall clock delta vs monotonic mismatch > 5 s | Event wall timestamps corrected going forward; cooldown/dwell unaffected (monotonic); warn logged | System event |
| Power loss | restart | SQLite WAL recovery; temp clip dirs cleaned; events `pending` clips marked `failed` after restart if partial | Startup recovery summary |
| HTTP server crash/port busy | bind error/thread exit | Fail startup with explicit port-in-use error or supervisor restart if runtime crash | Log, Windows service event |
| Config invalid on startup | validation | Refuse start with error list (do not silently fall back), except service logs clear error | CLI/UI not available; file-based error |
| Maintenance thread hang | heartbeat timeout | Watchdog logs and restarts maintenance thread | Critical system event |
| Alert flood / rule misconfig | rate counter | `max_alerts_per_hour` suppresses notifications (events still saved, `notified=false`) | Events show suppressed badge; metric |

### 10.2 Startup and Shutdown Sequence

**Startup:** load CLI -> init logging -> ensure data dirs -> open SQLite + migrations + quick_check -> load site config + validate + load models (sha256) -> load config history -> start maintenance -> start alert dispatcher -> start HTTP server -> start inference pool -> start cameras -> start watchdog -> log ready.

**Shutdown:** mark shutdown -> stop cameras (join with timeout) -> drain inference queue -> finalize active events/clips (bounded 10 s) -> stop dispatcher after current send -> checkpoint WAL -> close DB -> flush logs -> exit 0. If shutdown exceeds 30 s, OS service forced kill is tolerated; WAL recovery handles DB.

### 10.3 Crash Recovery

- On startup, events with `event_state='active'` from previous run are closed at `last_updated_utc` with note `"closed_by_restart"`.
- Alerts in `pending`/`failed_retryable` remain queued and are delivered (idempotency keys prevent duplicates).
- `tmp/event_*` directories are deleted; events with `clip_status='pending'` and no clip file are marked `failed` with reason `interrupted`.
- Ring buffers are in RAM and rebuilt within `pre_seconds` of startup (first clips after boot have shorter pre-roll; marked `pre_roll_seconds_actual`).

### 10.4 Data Integrity and Backup

- SQLite `PRAGMA integrity_check` on demand (CLI `--check-db`), `quick_check` on startup.
- Backup command/API: SQLite online backup API into `backup/sentinel-<ts>.db` plus `configs/` + `models/manifest.json` checksums (clips/snapshots optional); restore requires stopped service.
- Config export/import via UI; import validates before applying.
- Migrations are forward-only in production; downgrade requires restoring pre-upgrade backup (documented in release notes).

---

## 11. Security, Privacy, and Compliance

### 11.1 Threat Model (Summary)

| Asset | Threat | Mitigation |
|---|---|---|
| Web UI/API on LAN | Unauthorized access, config tampering | Auth, sessions, CSRF, role checks, login rate limiting, optional TLS, no default public exposure |
| Camera RTSP URLs & secrets | Credential leakage through config/export/logs | Env/encrypted secret store, redaction everywhere, never returned by API/logs/exports |
| Event clips/snapshots | Privacy breach, unauthorized download | Auth + role checks on clip/snapshot endpoints, path-ID lookup (no raw file paths), retention purge, privacy masks |
| Alert webhook payloads | Spoofing/tampering | HMAC signature + timestamp header; secret not in URL |
| Update workflow | Malicious package | Signed installer/package verification, checksums, documented key handling |
| Local data at rest | Disk theft | Optional full-disk encryption guidance; optional encrypted clips deferred (key management complexity); secrets encrypted |
| Logs/diagnostics | Secret/PII spill | Structured redaction filter, diagnostics bundle excludes secrets/clips, PII minimization (no faces recognized) |

### 11.2 Authentication, Authorization, and Session Details

- Bootstrap: first-run token printed to console or local-only first-run page (only when no admin exists; UI binds localhost during setup wizard or requires setup token supplied by installer). Default admin account with printed bootstrap token avoids shipping default credentials.
- Password policy: >= 10 characters, block list of common passwords, Argon2id with per-user salt (memory 64 MB, iterations 3, parallelism 1; tuned to <200 ms on target hardware).
- Session cookie `safe_sentinel_session`: random 256-bit; server stores SHA-256 hash; HttpOnly; SameSite=Strict; Secure if TLS; 8 h idle, 24 h absolute; max 5 concurrent sessions/user? (limit per user 10, oldest revoked).
- CSRF: double-submit token bound to session for non-GET requests; JSON-only APIs reject `text/plain` form posts.
- RBAC matrix:

| Action | admin | operator | viewer |
|---|---|---|---|
| View dashboard/events/clips/live | yes | yes | yes |
| Submit event verdict/ack | yes | yes | no |
| View raw config (redacted) | yes | no | no |
| Edit/apply config, cameras, zones, schedules | yes | no | no |
| Manage alert channels, test sends | yes | no | no |
| Reset baseline | yes | no | no |
| Download diagnostics/backup, restart guidance | yes | no | no |
| Manage users | yes | no | no |

- Logout invalidates session; password change revokes all sessions except current; account lockout after 5 failed logins for 5 minutes per username+IP with audit record.

### 11.3 Network and Deployment Hardening

- Default bind `0.0.0.0:8080` for LAN access with authentication; `--bind 127.0.0.1` supported. Firewall guidance: do not expose to internet; if remote access needed, use VPN.
- TLS: `--tls-cert`, `--tls-key`; optional built-in self-signed generation in UI tracked Phase 7/8. UI displays warning when served over plain HTTP on non-loopback.
- Outbound connections: Telegram API endpoint fixed (`api.telegram.org`), webhook URLs operator-configured validated `http`/`https`, no arbitrary redirects followed; optional allow-list in enterprise mode (Phase 9).
- No inbound callback ports required for alerts.
- Windows service runs as `LocalService`/dedicated user with data dir ACL; Linux systemd unit runs as `safe-sentinel` user with `NoNewPrivileges=true`, `ProtectSystem=strict`, `ReadWritePaths=<data-dir>`, `PrivateTmp=true`.
- Dependencies pinned with hashes (vcpkg manifest baseline + `CMakePresets.json`); SBOM generated in CI (CycloneDX or SPDX) for enterprise sales.

### 11.4 Secrets Management

- Order of resolution: environment variable (name referenced in config) > encrypted `secrets.enc` file > fail with actionable error (never plaintext secret in `sentinel.json`).
- `secrets.enc`: JSON map of secret name -> value encrypted with AES-256-GCM; nonce per secret; file permissions 0600; master key from `SENTINEL_MASTER_KEY` env or `secrets.key` file (0600/ACL) generated at install.
- Rotation: update env/encrypted value + restart or hot reload; UI never displays stored secret values, only "configured/not configured".
- Export/diagnostics/logs redact keys matching secret patterns and any configured secret literal values.

### 11.5 Privacy and Legal Design Requirements

- **Data minimization:** store only event clips/snapshots, not continuous footage; no audio; no facial recognition or biometric profiles; no cross-camera person re-identification in v1.
- **Purpose notice:** installer documentation includes a sample CCTV signage/notice template (jurisdiction-specific, to be legally reviewed by owner).
- **Privacy masks:** drawn in UI; applied before evidence JPEG encoding; optional analysis exclusion; tested visually in preview.
- **Retention controls:** admin-configurable retention days; manual "purge all clips" action (audited) for data subject requests/end of contract.
- **Access controls:** authenticated access only; clip download audited; user management local.
- **Data residency:** all footage and events stay on customer edge node unless alerts explicitly include snapshot in Telegram/webhook (config warning shown: "snapshot will be sent to Telegram/external webhook"). Default webhook `include_snapshot_base64=false`; Telegram attach optional.
- **Compliance checklist (pre-pilot):** legal review of monitoring notice/labor consultation requirements; DPA/terms from customer; data retention policy signed; DPIA template for enterprise deals (EU).

---

## 12. Testing and Validation Strategy

Production-grade means every layer has automated proof and operational validation before pilots. Testing is organized in five layers:

### 12.1 Test Pyramid and Ownership

| Layer | Scope | Tools | Runs | Gate |
|---|---|---|---|---|
| Unit tests | Geometry, schedules, state machines, tracker math, baseline math, config validation, ring buffer, scoring, auth crypto helpers | GoogleTest | Every commit + CI | 100% pass, >= 80% line coverage on core modules (geometry/rules/schedule/tracker/baseline/config) |
| Golden-tensor adapter tests | ONNX preprocessing transforms + adapter decode outputs | GoogleTest + binary fixtures in `tests/fixtures/` | Every commit + CI | Exact output match within 1e-4 |
| Integration tests | End-to-end pipeline over recorded/synthetic video files using `TestVideoSource` (no live cameras) | GoogleTest + test harness binary | Every PR + nightly | Expected event sequences match; clip files valid and playable; DB rows verified |
| System/performance tests | Multi-camera simulated RTSP load, latency, CPU/RAM, queue behavior, soak | Benchmark harness + FFmpeg/MediaMTX loop server | Nightly + release | Performance budgets within tolerance; 72 h soak zero crash/leak |
| Field pilot validation | Real site footage, rule tuning, false-alarm and recall measurement | Recording replay tool + operator feedback | Phase 8 | Pilot acceptance criteria met |

### 12.2 Unit Test Matrix (Must-Have Cases)

**Geometry (`tests/unit/geom/`)**
- Point inside/outside/on-edge/on-vertex of convex and concave polygons; normalized coordinates at 0/1 extremes.
- Self-intersecting polygon rejected; duplicate consecutive points normalized/rejected; fewer than 3 points rejected; > 64 points rejected; zero-area rejected.
- Anchor extraction for boxes touching frame edges; anchor_offset applied correctly.
- Line segment intersection: crossing, touching endpoint, collinear, parallel; direction sign correctness for both orientations.
- Direction vector: tolerance boundary at exactly `tolerance_deg`, opposite direction, zero-length velocity ignored.
- Homography: 4-point synthetic plane round-trip error < 1e-6; degenerate collinear points rejected.

**Schedules (`tests/unit/geom/schedule/`)**
- Normal daytime window boundaries inclusive/exclusive at exact second.
- Overnight window (22:00–05:30): matches at 22:00, 23:59, 00:00, 05:29, not 05:30; correct start-day for `days` filtering.
- Day-of-week filter with overnight window around Friday->Saturday and Sunday->Monday.
- `exclude_dates` suppresses full day including early-morning part of a previous-day window.
- `include_dates` adds a special day regardless of `days`.
- Leap day (2028-02-29); year rollover (Dec 31 -> Jan 1); DST spring-forward/fall-back for `Europe/Berlin` and `America/New_York`.
- Invalid timezone/config rejected.

**Tracker (`tests/unit/track/`)**
- Synthetic linear trajectory: track confirmed after `min_hits`, ID persists, speed/heading within tolerance.
- Occlusion gap up to `max_lost_seconds`: track recovered with same ID; beyond limit new ID.
- Crossing trajectories with distinct classes: class-swap penalty prevents ID exchange in scripted scenario.
- Stationary object with intermittent detections: stationary accumulator continues.
- Velocity EMA smoothing result matches reference calculation.

**Rules (`tests/unit/rules/`)**
- State machine: IDLE -> CANDIDATE -> ACTIVE -> COOLDOWN transitions; hits outside window pruned; release grace; cooldown expires; event close emitted exactly once.
- Each rule type R1–R8 with boundary values (dwell exactly threshold, speed exactly max, distance exactly max, count exactly threshold).
- `zone_presence` with schedule inactive -> no candidate; schedule becomes active while already inside zone -> dwell continues and fires after dwell threshold (defined behavior).
- `stationary` with track ID break continuation on/off.
- `wrong_direction` ignores low-speed/jitter; minimum travel distance enforced.
- `proximity` pair keys unordered; lost-track grace; pair cap behavior.
- `crowding` count changes across frames; hysteresis prevents flapping at threshold (optional `release_count_margin` default 1).
- Persistence: 1-frame spikes never confirm; hits spread beyond window never confirm.
- Cooldown scopes zone/subject/rule behave per spec.
- Deterministic reproducibility: same synthetic frame sequence produces identical event list.

**Baseline (`tests/unit/baseline/`)**
- Welford updates match naive mean/variance reference; n=1 m2=0; negative/zero variance handling with sigma floor.
- Warm-up completes only after `warmup_days` AND `min_samples`; no anomaly during warm-up.
- Spike detection: known distribution + injected spike -> z above threshold and delta guard; 0->1 count suppressed unless configured.
- `zone_hash` change resets bucket.
- EWMA drift adaptation bounds and direction.

**Config (`tests/unit/core/config/`)**
- Valid reference example parses with zero errors.
- Each validation rule has positive/negative tests (bad polygon, unknown schedule, duplicate ids, out-of-range fps, invalid channel type, missing model, bad class reference).
- Hot-reload version increments only on valid apply; failed validation leaves active config unchanged.
- Secrets never present in redacted serialization.

**Storage/evidence/alerts (`tests/unit/store/`, `evidence/`, `alert/`)**
- SQLite migrations from empty and from each prior version; read/write event round-trip; WAL concurrency smoke test.
- Ring buffer capacity/eviction exact; JPEG frames intact; snapshot written atomically.
- Outbox idempotency: duplicate event creation doesn't duplicate sends; retry schedule sequence; permanent error classification; rate limiting suppresses notifications but preserves event.
- Retention purge respects retention days and disk watermark ordering; no dangling FK rows.

**API/security (`tests/unit/api/`)**
- Auth required on all non-health endpoints; role matrix enforced (operator cannot edit config); CSRF rejection; session expiry; login lockout.
- Path traversal attempts on snapshot/clip endpoints rejected.
- Request size limits enforced.

### 12.3 Integration and Simulation Harness

- `TestVideoSource` feeds recorded MP4 files through the real pipeline (sampler, gate, detector, tracker, rules, evidence, DB) at deterministic timestamps; tests assert events with tolerances and validate produced MP4 with FFprobe.
- **Synthetic video generator** (`tests/tools/gen_synthetic.py`): draws moving rectangles/person sprites with class labels over static backgrounds at controlled paths, speeds, schedules. Used to generate fixtures for every rule type and regression cases. Not part of production code (development tooling can be Python; CI runs it only to regenerate fixtures, fixtures are committed).
- **Fixture corpus (committed, small):**
  - `static_idle.mp4` — 30 s static scene (expect zero detector runs beyond heartbeat, zero events).
  - `person_enters_bay_night.mp4` — expected R1 event.
  - `person_loiters.mp4` — expected R2 event.
  - `truck_idles.mp4` — expected R3 event with detection gaps.
  - `truck_wrong_way.mp4` — expected R4 event.
  - `person_truck_near_miss.mp4` — expected R5 event.
  - `crowd_gathers.mp4` — expected R6 event.
  - `line_cross_both_directions.mp4` — expected R7 counts.
  - `lighting_flash_then_quiet.mp4` — gate suppresses false motion during flash; no false events.
  - `track_occlusion.mp4` — ID preserved or duplicate suppressed; expected event count.
  - Real footage clips (optional private fixtures in `tests/fixtures/private/` not committed if customer-sensitive; CI uses synthetic plus any approved samples).
- **End-to-end assertions:** event count/type/zone/severity; snapshot JPEG exists and decodes; clip MP4 exists, duration within `[pre+post-tolerance, max_clip_seconds]`, resolution matches, frame count expected; alerts rows created per configured channel; webhook mock server receives signed payload; Telegram mock via HTTP test server replacing `api.telegram.org` base URL in test config.
- **Live RTSP simulation:** benchmark harness uses FFmpeg push to local MediaMTX (or FFmpeg `-listen 1` RTSP server) looping fixture streams; tests reconnect behavior (kill/restart stream server), auth failure, stall injection.

### 12.4 Performance, Soak, and Chaos Testing

**Benchmark harness (`tests/perf/bench_runner`)**
- Inputs: N simulated camera sources (file-backed, paced to `analysis_fps`), repeats, metrics output JSON.
- Measures: per-stage latency p50/p95/p99, inference throughput, CPU %, RSS, frames dropped, event latency, clip assembly time.
- Reference hardware documented (dev machine) + target mini-PC validation in Phase 8. CI benchmark on hosted runner is informational; release gate on reference mini-PC.
- Test profiles: Idle (static), Busy (motion in 30% frames), Burst (all cameras motion simultaneously), Continuous-inference (gate disabled worst case).
- Acceptance (T1 reference, 8 cams, 3 FPS analysis, 5 FPS evidence, gated): average CPU <= 35% 4-core budget (target; adjust after Phase 2 measurements), RSS <= 1.5 GB, inference p95 <= 45 ms, event latency p95 <= 150 ms, zero dropped frames under Idle/Busy.

**Soak tests (nightly, release-blocking 72 h)**
- 72 h run with 8 simulated cameras on reference mini-PC: no crash, RSS growth <= 10% after warmup, zero leaked file descriptors (checked periodically), SQLite integrity ok, alert outbox stable, retention purge exercised with accelerated clock.

**Chaos/fault injection (integration env)**
- Kill/restart RTSP server mid-stream -> reconnect succeeds, no process crash, clip pre-roll after reconnect flagged shorter.
- Process kill -9 during active clip -> on restart, stale event closed, tmp cleaned, DB okay.
- Simulated disk watermark -> clip assembly stops, purge runs, event still recorded, alert sent with snapshot.
- Simulated Telegram 500/429/timeouts -> retries with backoff; permanent 400 -> failed_permanent.
- Clock jump forward/backward (test hook) -> durations/cooldowns based on monotonic clock unchanged; wall timestamps reasonable.
- DB locked simulation / corrupted DB file -> recovery or clean error paths.
- Config apply during active events -> active events close/continue per defined migration policy (events carry old config version).

**Stream chaos and fuzz matrix (v1.1 add-on)**
- Malformed/hostile streams: truncated packets, corrupt H.264/H.265 NAL units, random junk bytes, expired session IDs, RTSP `DESCRIBE` without SDP, 401/403 mid-stream, server closing socket mid-frame.
- Network faults: packet loss 1–10%, jitter, TCP connection reset, bandwidth throttling below sub-stream bitrate, DNS/IP change, reconnect storms.
- Camera quirks: resolution change mid-stream, FPS change, H.265 sub-stream (measure decode CPU separately), Hikvision/Dahua/CP Plus style channel URLs, NVR restream session limits.
- Decoder containment: force-kill decode child process mid-stream -> supervisor restarts within backoff; verify other cameras' frame rates and event latency unaffected; no leaked child processes/shm segments.
- Fuzz targets: RTSP/FFmpeg boundary harness, model adapter decode inputs (corrupt/NaN/huge tensors), JPEG frame parser, config JSON parser (size/structure fuzzing). Run under ASan/UBSan in nightly CI; crash findings become deterministic regression tests.

### 12.5 Validation Gates by Phase

| Gate | Evidence Required |
|---|---|
| G0 Architecture locked | This document reviewed; schemas frozen for Phase 1; build skeleton compiles in CI |
| G1 Media pipeline | Live RTSP simulation + file tests pass; reconnect/stall/corrupt-stream tests and decode-process kill test pass; gate unit tests pass; packaging smoke test installs and runs the service on clean Windows + Linux VMs |
| G2 Detection/tracking | Golden adapter tests pass; synthetic tracking accuracy test passes; reference benchmark recorded; first real camera/footage sample reviewed for gate/threshold behavior and HEVC/H.264 decode cost |
| G3 Rules | All rule type unit/integration tests pass; 10-scenario rule fixture suite passes |
| G4 Evidence/alerts | Clip/snapshot integrity tests pass; codec playback verified on target players; outbox retry/mock delivery tests pass; full walking-skeleton path (install on clean VM -> simulated RTSP -> rule -> clip -> mock alert) passes |
| G5 UI/config | Full zone-draw -> apply -> event -> clip flow manual + Playwright-style smoke (browser automation optional) passes; API auth tests pass |
| G6 Baseline | Baseline unit tests + 7-day accelerated simulation pass; cold-start no false alarms verified |
| G7 Hardening | 72 h soak passes; chaos suite passes; security checklist reviewed; installers tested on clean Windows and Linux VMs |
| G8 Pilot/GA | Pilot acceptance metrics met (Section 12.6); release notes, backup/restore drill, support runbook done |

### 12.6 Field Pilot Protocol and Acceptance Criteria

1. **Recruit pilot site** (Section 2.3) with 4–8 cameras, existing NVR left untouched, signed pilot agreement including privacy notice.
2. **Baseline collection:** run in log-only mode (rules configured, notifications muted) for 7 days to verify stream stability, CPU/memory, gate behavior, baseline warm-up, and capture tuning feedback in UI.
3. **Rule calibration:** review events daily with site security; adjust confidence thresholds, min box size, zone polygons, dwell thresholds, schedules; log changes with config versions.
4. **Live pilot:** enable alerts for 14–30 days to security desk Telegram/webhook. Track weekly: true positives, false positives per camera per day, missed incidents (site-reported), clip availability, uptime, CPU/RAM.
5. **Pilot exit criteria (target):**
   - Crash-free operation for final 14 days; stream availability >= 99% during site network uptime.
   - False alerts <= 3 per camera per 24 h after calibration week (target <= 1 thereafter).
   - No missed incident in the agreed rule scope during final 2 weeks when subject is visible/detectable (under documented conditions).
   - Alert + clip delivered within latency targets for >= 95% of events; no lost alert outbox entries.
   - Site security sign-off and written calibration report; support runbook validated with at least one remote diagnostic session.
6. If criteria unmet: root-cause analysis, back to calibration or Phase 3/4 fixes; do not proceed to GA sales until resolved.

---

## 13. Deployment, Packaging, and Operations

### 13.1 Supported Platforms

| Platform | Version | Status | Packaging |
|---|---|---|---|
| Windows x64 | Windows 10 22H2+, Windows 11 | Tier-1 | MSI or WiX/Inno Setup installer + Windows Service (`SafeSentinel`) |
| Linux x64 | Ubuntu 22.04/24.04 LTS, Debian 12+ | Tier-1 | `.deb` (primary) + `.tar.gz` with systemd unit |
| Linux arm64 | Raspberry Pi 4/5, Jetson (CPU only initially) | Experimental (post-GA) | tarball + systemd |
| Docker | Any x64 host | Optional | `Dockerfile` + `docker-compose.yml` (volume for data, host network optional) |

### 13.2 Installer Responsibilities

**Packaging interpretation add-on (v1.1):** "single binary deployment" means **one installable service package** per platform (MSI / `.deb`), with all required DLLs/shared libraries, VC runtime, web assets, model, and licenses bundled inside the installer. It does not require one statically linked executable; FFmpeg, ONNX Runtime, OpenCV, libsodium, and friends may ship as DLLs/SOs inside the package. Clean-VM install-and-run is a Phase 1 gate and is repeated at G7.

**Windows MSI:**
- Install binary, web assets, model, licenses, example config to `C:\Program Files\SafeSentinel`.
- Create service `SafeSentinel` running as dedicated virtual service account or `LocalService`; data dir `C:\ProgramData\SafeSentinel` with ACL.
- Create Start Menu shortcut to open UI: the packaged desktop app
  `safe-sentinel-desktop.exe --attach "http://127.0.0.1:<Port>/"` (add
  `--kiosk` for a kiosk shortcut), falling back to the browser URL if the
  desktop binary is absent; firewall rule for LAN UI port (opt-in checkbox;
  default private networks only).
- First-run: service not started until site config created? Recommended flow: installer optionally launches browser setup wizard (local-only token printed to installer log/console) or starts service with setup mode (UI reachable only localhost until admin created).
- Uninstaller preserves data dir unless checkbox "remove all data and clips" selected; service removed cleanly.
- Code signing (Authenticode) before GA.

**Linux `.deb`:**
- Installs `/opt/safe-sentinel/` (binary, web, models, licenses), `/etc/safe-sentinel/sentinel.json` (example installed if absent), `/var/lib/safe-sentinel/` data dir, systemd unit `safe-sentinel.service` with hardening directives, user `safe-sentinel`.
- Also installs the optional desktop app (`safe-sentinel-desktop` wrapper,
  `.desktop` entry and icon; GTK 3/WebKit2GTK 4.1 runtime libraries listed as
  `Recommends`, not required on headless servers).
- Post-install prints URL and first-run token location; `systemctl status/enable` documented.
- Config file `/etc/safe-sentinel/sentinel.json` can reference env secrets via `/etc/safe-sentinel/sentinel.env` (EnvironmentFile, mode 0600).

**Docker (optional):**
- Multi-stage build from pinned base; runtime image contains binary + web + models; `/data` volume; env secrets; healthcheck hits `/api/health`; runs as non-root UID.

### 13.3 Configuration and Secret Provisioning at Install

- Installer generates or accepts site config; minimum required before start: site name/timezone, admin user, first camera stream, model present.
- Secret values supplied via env file (`SAFE_SENTINEL_*`) or created through UI (stored encrypted). Installer writes env template with comments.
- CLI validation command available before service start: `safe-sentinel --validate-config /etc/safe-sentinel/sentinel.json`.

### 13.4 Hardware Sizing Guidance (Sales/Deployment)

| Site | Recommended box | Notes |
|---|---|---|
| 1–4 cameras | Any existing Windows 10/11 office PC (i3/i5, 8 GB) or N100 mini-PC | Sub-streams; 8 GB RAM minimum |
| 5–8 cameras | Intel N100/N150/i3 mini-PC, 8–16 GB RAM, SSD, wired Ethernet | T1 reference; validate with benchmark |
| 9–16 cameras | i5/i7/Ryzen 5/7, 16 GB RAM, SSD | T2; consider lowering evidence_fps or analysis_fps |
| 17–32 cameras | Server-grade or 2× T2 nodes | Shard by camera group; optional GPU/TensorRT later |
| Storage | SSD/NVMe for DB + recent clips; size 30–50 GB free | Disk watermark logic protects against fill |

Always require: wired LAN to cameras/NVR, static IP or DHCP reservation for edge box, NTP-enabled host clock, UPS recommended, outbound HTTPS (443) for Telegram/webhook if internet alerts used.

### 13.5 Operations Runbook (Summary)

- **First setup:** install -> open UI via local link with bootstrap token -> create admin -> add camera (paste RTSP URL/sub-stream, test) -> capture snapshot -> draw zones -> add rules from templates -> add Telegram/webhook channel + test -> run log-only for warm-up period -> enable notifications.
- **Daily:** dashboard health, pending outbox, disk usage, unreviewed events; feedback verdicts.
- **Tuning:** adjust per-class confidence/min box size if false detections; shrink zones or add ignore margins at boundaries; adjust dwell/persistence; use event feedback reports.
- **Common issues:** camera `FAILED_AUTH` -> fix credentials env and restart; `STALLED` -> check network/camera sub-stream; clips failed -> check disk space and encoder logs; Telegram no messages -> channel test, verify token/chat id and internet egress; high CPU -> lower analysis_fps/evidence_fps, ensure gate enabled, reduce cameras per node.
- **Updates:** stop service -> run signed installer/package -> migrations apply on first start -> verify health -> rollback via backup if needed. Config schema migrations are automatic and logged.
- **Backup:** CLI/API backup of DB + configs + manifest; restore only while service stopped. Clips/snapshots optionally copied separately.
- **Diagnostics:** download bundle from UI or CLI `--diagnostics`; redacts secrets; includes logs, config, health, model manifest.

### 13.6 Licensing Compliance Plan

- Build FFmpeg without `--enable-gpl` (LGPL only) and dynamically link libav* libraries, or invoke separate FFmpeg executable if licensing/distribution demands (documented in Section 18.5). Default clip encoder must avoid GPL x264: use OpenH264 (BSD) or FFmpeg native `mpeg4`/`mjpeg` encoders; confirm playback compatibility in pilot devices. Legal review before GA.
- Ship third-party license notices in `licenses/` and About page.
- Model licenses recorded in manifest; D-FINE weights (Apache-2.0) default. No AGPL model in default package.

---

## 14. Repository Layout and Build System

### 14.1 Repository Structure

```
safe-sentinel/
├─ CMakeLists.txt
├─ CMakePresets.json
├─ vcpkg.json                       pinned dependencies manifest
├─ README.md                        build/deploy quickstart (later)
├─ LICENSE                          proprietary (or chosen license)
├─ THIRD_PARTY_NOTICES.md / licenses/
├─ cmake/
│  ├─ CompilerWarnings.cmake
│  ├─ Packaging.cmake
│  └─ Sanitizers.cmake
├─ configs/
│  ├─ sentinel.example.json
│  └─ schemas/
│     └─ site-config.schema.json
├─ models/
│  ├─ manifest.json                 (checked in)
│  └─ .gitkeep / model files fetched or LFS with checksums
├─ web/
│  ├─ index.html
│  ├─ css/styles.css
│  ├─ js/app.js, api.js, canvas-editor.js, events.js, live.js, settings.js
│  └─ assets/ (icons, fonts local)
├─ src/
│  ├─ main.cpp
│  ├─ core/                         config, logging, metrics, crypto, time, ids, events, version
│  ├─ media/                        frame source, ffmpeg source, sampler, test source
│  ├─ vision/                       motion_gate, preprocess, onnx runtime backend, model adapters
│  ├─ track/                        kalman, association, tracker, kinematics
│  ├─ geom/                         polygon, line, direction, homography, mask, schedule
│  ├─ rules/                        rule definitions, engine, instances, evaluators, scoring
│  ├─ baseline/                     welford, aggregator, scorer, repo
│  ├─ evidence/                     ring buffer, clip assembler, encoder interface, retention
│  ├─ alert/                        dispatcher, telegram, webhook, hmac, templates
│  ├─ store/                        sqlite wrapper, migrations, repositories
│  ├─ verify/                       optional VLM verification client interface
│  ├─ api/                          http server, routes, auth, sessions, static, preview
│  └─ app/                          supervisor, camera_pipeline, inference_scheduler
├─ tests/
│  ├─ unit/<module>/*_test.cpp
│  ├─ integration/*_test.cpp
│  ├─ fixtures/                     small media + golden tensors
│  ├─ tools/                        synthetic generator scripts (non-production)
│  ├─ perf/                         benchmark runner
│  └─ mocks/                        fake sources, mock HTTP server
├─ tools/
│  ├─ export_models.py              one-time offline ONNX export/checksum (dev-side)
│  └─ check_licenses.py
├─ packaging/
│  ├─ windows/                      WiX/Inno definitions
│  ├─ linux/                        debian/, systemd unit, env template
│  └─ docker/
├─ scripts/
│  ├─ build.ps1 / build.sh
│  ├─ test.sh
│  └─ run_dev.sh
└─ docs/
   ├─ adr/ (individual ADR files later)
   ├─ api.md
   └─ runbook.md
```

### 14.2 Build System

- CMake >= 3.25, C++20, `CMakePresets.json` presets: `windows-release`, `linux-release`, `linux-asan`, `windows-asan` (MSVC ASan), `linux-ubsan`, `coverage`.
- Dependencies via vcpkg manifest mode pinned baseline, or FetchContent with locked commit hashes if vcpkg unavailable; recommended vcpkg for reproducibility.
- Compiler warnings: `/W4 /permissive- /WX` on MSVC (selective suppressions documented), `-Wall -Wextra -Wpedantic -Wconversion -Werror` on GCC/Clang (or `-Werror` in CI only).
- Sanitizers in CI nightly (ASan + UBSan); coverage via llvm-cov/gcov.
- Static analysis: clang-tidy (bugprone, performance, modernize subsets) in CI warnings; optional clang-format enforced via pre-commit/CI check.
- Reproducible builds: pinned vcpkg baseline, source-date-epoch for binary version timestamp where feasible; version embedded from CMake project version + git SHA.
- Binary size control: `-O2` or `-Os` with LTO, strip symbols in release (keep separate PDB/DWARF debug symbols stored as artifacts), minimal OpenCV modules built (core, imgproc, imgcodecs, videoio not needed if using libav for capture; calib3d not needed; dnn not needed), ONNX Runtime shared or static per packaging choice.

### 14.3 Dependencies (Production Runtime)

| Dependency | Purpose | License (verify before ship) | Notes |
|---|---|---|---|
| C++20 standard library / compiler runtime | Core | Vendor runtime | MSVC runtime redistributable or static; Linux libstdc++ |
| OpenCV (core, imgproc, imgcodecs) | Resize, color conversion, grayscale, threshold, morphology, contours, JPEG encode/decode, overlays | Apache-2.0 | Build minimal modules; no contrib needed v1 |
| ONNX Runtime (CPU) | Inference | MIT | Pin version; static link possible on Linux, DLL on Windows |
| FFmpeg libavformat/libavcodec/libavutil/libswscale (LGPL build) | RTSP ingest/decode; clip muxing | LGPL-2.1+ (build without `--enable-gpl`) | Dynamic link and license notices; optional separate-process mode |
| OpenH264 (or FFmpeg native mpeg4/mjpeg) | Clip encoding without GPL | BSD-2-Clause (OpenH264) / LGPL (FFmpeg native) | Codec choice behind `ClipEncoder`; validate playback in pilot |
| SQLite3 | Embedded DB | Public domain | Amalgamation compiled in |
| nlohmann/json | JSON config/events | MIT | Header-only |
| cpp-httplib | Embedded HTTP server | MIT | Header-only; OpenSSL optional for TLS |
| spdlog + fmt (or equivalent) | Logging | MIT | Header-only option |
| libsodium (or OpenSSL) | Crypto: Argon2id, AES-GCM, random | ISC (libsodium) / Apache-2.0 (OpenSSL) | Prefer libsodium for simple API; OpenSSL only if TLS needs it |
| date library (Howard Hinnant) or tz library | Timezone conversion | MIT | Verify bundled tzdb update process |
| GoogleTest | Tests only | BSD-3-Clause | Not shipped |

### 14.4 CI Pipeline

Stages: configure -> build (Windows + Linux) -> unit tests -> golden adapter tests -> integration fixture tests -> coverage report -> clang-tidy -> package artifacts -> nightly perf/soak/chaos.
Branch protection: PR requires green build + tests; release tags require signed artifacts (Phase 7/8) and soak pass.
Model files: not built from source in production CI; fetched from approved artifact store with checksum check; unit tests use golden fixtures.

---

## 15. Implementation Roadmap

Production-grade means building in dependency order with exit gates, not demo-first. Estimates assume 1–2 experienced C++ engineers working full-time with AI coding assistance; adjust after Phase 0 measurement. Phases can partially overlap where dependencies allow (e.g., UI mockups during Phase 3).

### 15.1 Phase Overview

| Phase | Name | Duration | Depends on | Exit Gate |
|---|---|---|---|---|
| 0 | Architecture lock & foundations | 2 weeks | — | G0 |
| 1 | Media ingest, decode, simulation | 2 weeks | 0 | G1 |
| 2 | Vision: motion gate, inference, adapters, tracking | 3 weeks | 1 | G2 |
| 3 | Context & rule engine | 3 weeks | 2 | G3 |
| 4 | Event store, evidence, alerts | 2.5 weeks | 3 | G4 |
| 5 | Embedded server, auth, web UI & config lifecycle | 3.5 weeks | 4 | G5 |
| 6 | Statistical baseline, homography, optional VLM hook | 2 weeks | 3–5 | G6 |
| 7 | Hardening, security, packaging, observability | 3 weeks | 5–6 | G7 |
| 8 | Field pilot, calibration, GA | 4–6 weeks | 7 | G8 |
| 9 | Post-GA roadmap (not in initial commitment) | ongoing | 8 | — |

**Serial total:** ~24–30 weeks. With parallel C++ + UI/ops workstreams and overlap, realistic target for production pilot: **~18–22 weeks** for two engineers. Add contingency for field hardware/driver issues and pilot tuning.

### 15.2 Phase 0 — Architecture Lock & Foundations (2 weeks)

Tasks:
- Create repository, CMake project skeleton, presets, vcpkg manifest with pinned dependencies, `.clang-format`, `.editorconfig`, CI workflow skeleton.
- Setup module directories and empty interface headers from this document.
- Implement core utilities: logging (spdlog setup, file rotation, redaction hook), metrics registry, monotonic/wall clock helpers, ID generation (ULID/UUIDv7-style event ids), error/Result types, version embedding, CLI parsing.
- Implement SQLite wrapper + migration framework; initial migration from Section 7.4.
- Define JSON Schema for site config v1.0; implement JSON loader stub; write `configs/sentinel.example.json` and schema test.
- Export one default D-FINE Nano ONNX model offline; compute checksum; create `models/manifest.json`; record exact tensor names/shapes/dtypes in `tests/fixtures/model_meta/`.
- Media isolation spike (v1.1): prototype FFmpeg child-process vs decode-worker pool handoff on Windows + Linux; lock the default isolation choice as an ADR (target: no untrusted bitstream in main process).
- Codec/licensing check (v1.1): confirm LGPL-only FFmpeg dynamic-link obligations and OpenH264/H.264 usage terms; lock the first `ClipEncoder` candidate and fallback list.
- Prepare clean-VM test targets (Windows 10/11 and Ubuntu 22.04/24.04 VMs without dev tools) for the Phase 1 packaging smoke test.
- Set up test harness skeleton (GoogleTest, fixture dirs).
- Deliver **G0:** all targets build on Windows + Linux CI; unit test placeholder runs; schemas reviewed and frozen; isolation ADR and codec licensing note recorded; clean VMs ready.

### 15.3 Phase 1 — Media Ingest, Decode, Simulation (2 weeks)

Tasks:
- Implement `IFrameSource`; `FfmpegSource` using the locked process-isolation boundary (FFmpeg child process or decode-worker pool, supervisor heartbeat + hard kill/restart, bounded shared-memory/pipe handoff), RTSP-over-TCP default, timeouts, reconnect backoff state machine, stall detection, health reporting, wall/monotonic timestamps.
- Implement `FileSource` and `TestVideoSource` (deterministic timestamps, pacing options).
- Implement `FrameSampler` (analysis FPS and evidence FPS sampling).
- Implement stream health table updates, reconnect metrics, structured logs.
- Test environment: FFmpeg/MediaMTX loop server scripts under `scripts/`; integration tests for connect/streaming/stall/reconnect/auth-fail using local RTSP server with auth; corrupt-stream and decode-process kill/restart tests.
- Packaging smoke test (v1.1 add-on): create minimal platform installer prototypes (Windows MSI, Linux `.deb`) that install the binary + required DLLs/SOs + service; verify install, service start, and one simulated RTSP source on clean Windows and Linux VMs without dev tools.
- Deliver **G1:** live RTSP simulation on Windows + Linux works; reconnect within backoff; stall and corrupt-stream handling; decode-process kill/restart contained; file source deterministic; packaging smoke passes on clean VMs.

### 15.4 Phase 2 — Vision, Motion Gate, Inference, Tracking (3 weeks)

Tasks:
- Implement motion gate (downscale, adaptive background, difference threshold, morphology, zone mask, active hold, heartbeat, lighting change suppression) with unit tests on synthetic frames.
- Implement ONNX Runtime backend (`Ort::Session`, shared model, warm-up, worker pool, inference scheduler queue with fair round-robin + newest-frame replacement).
- Implement preprocessing (letterbox, resize, color, normalization, preallocated buffers) and adapters (`DfineAdapter`, `YoloV8Adapter`), plus contract tests with golden tensors; record latency.
- Implement tracker: Kalman filter, Hungarian association, ByteTrack-style low-score recovery, lifecycle, class vote, anchor/velocity/heading/acceleration/trajectory, zone dwell fields; optional `StationaryMemory`.
- Implement privacy mask rendering in analysis path.
- Build reference benchmark harness; run on dev hardware and one T1-like mini-PC; record p50/p95/p99 latency, CPU/RAM for 1/4/8 cameras (idle, busy, burst).
- Tune gate defaults and adapter decode to hit latency targets; document numbers.
- Early field-reality check (v1.1 add-on): acquire at least 24 hours (day + night) of real footage from one cheap IP camera/NVR restream (pilot yard or test camera) for motion-gate/threshold review; benchmark one H.265 sub-stream case and record decode CPU cost.
- Deliver **G2:** golden tests pass; tracking tests pass; integration: uploaded test video yields expected track/zone outputs; benchmark report checked in under `docs/benchmarks/` including HEVC vs H.264 decode cost; real-footage gate/threshold review notes recorded.

### 15.5 Phase 3 — Geometry, Schedules, Rule Engine (3 weeks)

Tasks:
- Implement normalized polygon validation, anchor-in-polygon, rasterized masks, line segments/direction vectors, homography class (math implemented; UI later).
- Implement schedule loader + evaluator with full test matrix (overnight, DST, exclusions, calendars, boundaries).
- Implement rule config parsing/validation per rule type.
- Implement rule instance state machine (persistence window, release grace, cooldown scopes, active event updates, escalation).
- Implement evaluators R1–R8 with unit tests; implement scoring formulas; integrate rule engine into camera pipeline with track snapshots.
- Implement synthetic video generator and fixture corpus (at least 10 scenarios); integration tests assert expected events.
- Deliver **G3:** all rule golden tests and synthetic fixture integration tests pass; deterministic replay produces identical event lists; rule evaluation latency measured (< 1 ms typical).

### 15.6 Phase 4 — Event Store, Evidence, Alerts (2.5 weeks)

Tasks:
- Finalize DB repositories and event lifecycle handling (active -> closed, feedback, `acknowledged_at_utc`/`acknowledged_by` and `authorized` status for Guard Co-Pilot, system_events, alerts outbox).
- Implement evidence ring buffer (JPEG encode off critical path via workers), snapshot writer, clip temp spool, clip assembler with `ClipEncoder` (FFmpeg libav muxer; OpenH264/MPEG-4 default decision, MJPEG fallback), overlays, atomic finalize, retention purge, disk watermarks, startup cleanup.
- Implement alert dispatcher: outbox polling, retries/backoff, idempotency keys, rate limits, quiet hours, Telegram channel, generic webhook channel with HMAC signing, templates.
- Implement mock Telegram/webhook test servers; integration tests for delivery, retries, failures, idempotency, flood suppression.
- Implement disk-full and crash recovery behavior in integration tests.
- Codec playback validation (v1.1 add-on): verify generated clips play in Chrome/Edge/Firefox HTML5 video, VLC, and Windows Media Player; if OpenH264 output fails any target player, switch fallback encoder behind `ClipEncoder` before the gate.
- Full walking-skeleton deployment test (v1.1 add-on): install from the prototype installer onto clean Windows and Linux VMs; run simulated RTSP -> motion gate -> D-FINE Nano -> tracker -> rule -> snapshot/clip -> mock Telegram/webhook; record install and run steps in `docs/`.
- Deliver **G4:** fixture event produces valid snapshot + playable clip; mock channels receive signed payloads; retry/outbox tests pass; retention/watermark tests pass; DB integrity after kill -9; full clean-VM walking-skeleton path passes on Windows and Linux.

### 15.7 Phase 5 — Embedded Server, Auth, Web UI, Config Lifecycle (3.5 weeks)

Tasks:
- Implement HTTP server + static asset serving + API routing + error model + request size limits + security headers.
- Implement auth: first-run bootstrap, user store, Argon2id, sessions, CSRF, RBAC middleware, login throttling, audit logging, user management APIs.
- Implement config service: schema validation error paths, draft/apply/rollback, version increments, hot reload notifications; secrets encryption/redaction.
- Implement remaining APIs (Section 18.2): cameras CRUD + connection test + snapshot; preview cache/JPEG updates; zones/schedules/rules editing via whole-config or focused endpoints; events list/detail/feedback; clips/snapshots serving; baseline views/reset; alerts outbox; health/metrics/system/diagnostics; backup.
- Build web UI (vanilla JS) pages per Section 6.15: setup wizard, dashboard, cameras, zone editor (canvas drawing with drag/undo/redo, direction arrow), schedule editor, rule template builder, live preview, events feed/detail with clip and feedback, channels, baseline, system.
- Build Guard Co-Pilot view per Section 2.8 (`web/guard.html`): operator default landing, quiet All Clear state, plain-language alert cards, one-tap Checked/Authorized actions, soft chime + muted auto-play clip preview, plain system notices, shift summary; implement `GET /api/guard/overview`, `GET /api/guard/shift-summary`, `POST /api/events/{id}/ack`; operator role blocked from admin/config/log routes.
- Preview overlay renderer server-side (boxes, track IDs, zones) at low FPS; UI canvas coordinate mapping tested.
- End-to-end manual + automated browser smoke tests (optional Playwright installed only in test tooling) for zone draw -> save -> apply -> simulated event appears -> clip plays -> feedback saved; plus guard-view smoke test (all-clear -> alert -> clip/snapshot -> Checked -> Authorized -> shift summary).
- Deliver **G5:** full configuration workflow works in browser against simulated video; auth/RBAC tests pass; config apply is atomic and rollback works; event/clip flow demonstrated; Guard Co-Pilot acceptance (calm idle screen, plain-language alert, evidence playback, one-tap actions persisted, shift summary generated, operator cannot reach admin/config/log views).

### 15.8 Phase 6 — Statistical Baseline, Calibration, VLM Hook (2 weeks)

Tasks:
- Implement baseline window aggregation (unique tracks entering zone per minute, max dwell, mean speed), Welford stats repository, warm-up logic, scoring, reset API, EWMA drift maintenance job, `zone_hash` invalidation.
- Integrate `baseline_anomaly` rule and `use_baseline` score component; UI baseline dashboard and warm-up indicators.
- Implement optional `IVerifier` HTTP client + modes + rate limits + fail-open behavior; no bundled VLM.
- Implement homography config validation and world-unit conversions; tests for metric speed/distance.
- Run accelerated 7-day baseline simulation; verify cold-start silence and controlled spike events.
- Deliver **G6:** baseline unit/simulation tests pass; warm-up UI visible; baseline events fire on injected anomalies; homography tests pass; VLM hook degrades safely when endpoint absent.

### 15.9 Phase 7 — Hardening, Security, Packaging, Observability (3 weeks)

Tasks:
- Security review against Section 11: Red Team checklist (auth bypass, path traversal, XSS in event rendering, CSRF, secret leaks in logs/exports, session fixation), dependency vulnerability scan, fix findings.
- Observability completion: metrics endpoint/health checks, log rotation, diagnostics bundle (redacted), system_events surfacing in UI, alert for degraded components.
- Packaging: Windows MSI with service + ACL + firewall optional + uninstaller; Linux .deb + systemd unit + env template; optional Docker; code signing certificate workflow; release versioning.
- Build/run on clean VMs: Windows 10/11 without dev tools, Ubuntu 22.04 fresh; document prerequisites.
- Performance tuning pass using Phase 2 harness on T1 mini-PC; verify NFRs; finalize defaults.
- 72-hour soak + chaos suite execution; fix all failures.
- Documentation: install guide, operator quickstart, tuning guide, backup/restore, privacy notice template, support runbook, API reference, license notices/About.
- Deliver **G7:** clean-VM install on Windows + Linux works; soak + chaos pass; security checklist signed off; installers signed/checksummed; docs complete.

### 15.10 Phase 8 — Field Pilot, Calibration, General Availability (4–6 weeks)

Tasks:
- Deploy at pilot site (on-prem edge box connected to sub-streams of 4–8 cameras); run log-only 7 days (baseline warm-up + stability data).
- Calibrate rules/zones/schedules/thresholds daily with site security; record config versions and decisions.
- Enable alert channels for 14–30 days; review every event (TP/FP) with site; iterate.
- Collect metrics vs pilot exit criteria (Section 12.6); produce pilot report.
- Fix issues found; add regression fixtures from any anonymized clip approved for test use (never commit sensitive footage without written approval).
- GA release: final installers, documentation, pricing/packaging collateral (sales), support process.
- Deliver **G8:** pilot acceptance signed; GA artifacts published.

### 15.11 Phase 9 — Post-GA Roadmap (Backlog)

Prioritized backlog (do not start before GA stability):
1. Multi-node/fleet management controller + aggregated dashboard (optional cloud/on-prem).
2. ONVIF discovery + camera auto-provisioning; NVR/VMS integration (MQTT, webhooks, Milestone/Hikvision event push).
3. Hardware backends: OpenVINO EP, TensorRT EP, hardware decode integration.
4. Optional local VLM verification packaged via llama.cpp/ONNX Runtime GenAI for offline use on higher-spec boxes.
5. Custom model pipeline: scripted export for forklift/helmet/vest/fire classes trained offline; model performance screen.
6. Continuous segment ring buffer for native-FPS clips; richer evidence timeline.
7. Calibration wizard UI for homography (click 4 ground points + dimensions).
8. Multi-camera fusion/re-identification (privacy-reviewed), cross-camera dedupe.
9. Rule plugin SDK (sandboxed WASM/Lua) for integrators.
10. Active learning loop from operator feedback (threshold suggestions only, human-approved).
11. Mobile-friendly PWA notifications; WhatsApp Cloud channel.
12. Multi-language UI/localization (Hindi and regional languages for India market).

### 15.12 Immediate Next Actions (After This Document Is Approved)

1. Owner finishes remaining planning inputs and explicitly closes planning; locked decisions are recorded in Section 17.
2. Run Phase 0 in a new git repository initialized in this folder (`git init`, directory skeleton, CMake, vcpkg manifest, CI).
3. Export default D-FINE Nano ONNX model once, record exact I/O metadata and checksum, commit manifest and golden fixtures.
4. Implement Phase 1 media ingest with local RTSP test rig and reconnect tests.
5. Build Phase 2 reference benchmark before writing UI, to lock hardware sizing assumptions with data.

---

## 16. Risk Register

| ID | Risk | Impact | Likelihood | Mitigation |
|---|---|---|---|---|
| R-01 | Night/IR/headlight false detections or lighting transitions cause false alarms | High (operator trust) | High | Motion lighting suppression, per-class confidence/min-box thresholds, persistence, pilot calibration, privacy/ROI zones, optional VLM |
| R-02 | Forklift/truck/custom plant vehicles not reliably detected by COCO models (forklift absent) | Medium–High (core use case) | High | Map to `truck`/`car`/`bus` where acceptable; design model registry for custom ONNX; plan offline custom-trained model for forklift; position rules accordingly |
| R-03 | Detection gaps break long-duration rules (stationary/idling/loitering) | Medium (missed events) | Medium–High | Motion gate hold, heartbeat detection, `StationaryMemory` continuity across track breaks, persistent dwell accumulators |
| R-04 | CPU performance on low-end site hardware misses capacity targets | High (deployment friction) | Medium | Sub-stream requirement, motion gating, benchmark on real mini-PC before sales commitments, lower FPS defaults, sharding guidance |
| R-05 | RTSP camera/NVR quirks (non-standard streams, auth, frequent disconnects) | Medium | High | FFmpeg dual timeout/backoff, per-camera health UI, on-site stream test checklist, support runbook, accept file fallback only for tests |
| R-06 | False-alarm flood from misconfigured rules/zone geometry | High (guards mute system) | Medium | Log-only pilot phase, persistence/cooldown/flood caps, review UI, operator feedback, zone preview overlay, defaults conservative |
| R-07 | Privacy/legal complaint or contract blocker | High | Medium | Signed pilot agreement, privacy notices, masks, retention, data minimization, legal review before sales, no face recognition |
| R-08 | Licensing contamination (AGPL model, GPL FFmpeg/x264) blocks commercial sale | High | Medium | Apache D-FINE default, LGPL-only FFmpeg, OpenH264/native encoder default, license manifest/check script, legal review before GA |
| R-09 | ONNX model export/decode mismatch or low recall after quantization | Medium | Medium | Golden tensor tests, FP32 default first, quantized only after recall validation, keep model manifest with export tool version |
| R-10 | Event/track ID switch causes duplicate or missed events | Medium | Medium | Cooldowns/merge window, class-swap penalties, zone-level dedupe, anchor proximity heuristics; document limits |
| R-11 | Alert delivery lost during internet/Telegram outage | Medium | Medium | SQLite outbox, idempotent retries, UI visibility, permanent vs retryable classification |
| R-12 | Clip evidence fails or is unplayable on customer's players/devices | Medium | Medium | Codec validation in pilot, H.264 preferred via OpenH264 if compatible, MJPEG fallback, validate with VLC/Windows Media Player/browser |
| R-13 | Disk fills from clips/logs and breaks recording/DB | High | Medium | Retention purge, disk watermarks at 80/90%, stop clips not events, alerting, SSD sizing guidance |
| R-14 | Secrets leak via logs, exports, diagnostics, or config files | High | Low–Medium | Env/encrypted store, centralized redaction, export/diagnostics tests, ACL locked files |
| R-15 | Single-node SQLite DB loss/corruption | High | Low | WAL, quick_check on startup, corruption recovery path, backup API, UPS recommendation |
| R-16 | Timezone/DST/clock bugs cause schedule errors or wrong alert times | Medium | Medium | Monotonic state timing, full schedule test matrix, host NTP requirement, clock-jump detection |
| R-17 | Scope creep delays GA (adding cloud, training, 30 FPS, mobile app early) | High (schedule) | High | Phase gates, explicit non-goals, backlog in Phase 9, change control against this document |
| R-18 | Solo/small team knowledge concentration and support burden | Medium | Medium | Documentation/runbook, diagnostics bundle, clean module boundaries, tests as specification, optional integrator training |
| R-19 | Browser UI bugs/edge cases slow field setup | Medium | Medium | Vanilla JS with focused tests, canvas coordinate tests, UAT at pilot, setup wizard validation errors |
| R-20 | Model/dependency updates break build/runtime | Medium | Medium | Pinned vcpkg baseline + lockfiles, CI on Windows/Linux, SBOM, deliberate upgrade cadence |
| R-21 | Customer denies camera sub-stream or RTSP credentials | Medium–High (sales blocker) | Medium | Qualification checklist, dealer/integrator channel, document credential/network prerequisites clearly |
| R-22 | Near-miss distance inaccurate without homography/perspective | Medium (rule quality) | Medium–High | Anchor distance default + zone scoping, homography Phase 6, tune `max_distance` at pilot, label as heuristic |
| R-23 | Config schema evolution breaks installed sites | Medium | Medium | Versioned schema, migration on upgrade, backups before upgrade, validation on startup, rollback path |
| R-24 | Guard distrust: watchman feels watched/replaced, mutes alerts, covers camera, or unplugs box | High (adoption fails) | Medium | Guard Co-Pilot UX (quiet All Clear, plain language, one-tap actions, gentle chime, no guard-performance surveillance); involve guards in pilot tuning; operator-only simple screen by default |

---

## 17. Decisions and Information Needed

**Status (locked 2026-12-20):** All decisions O-01 through O-15 below are resolved for planning baseline v1.0. No implementation code is generated until planning is explicitly closed by the owner; Phase 0 scaffolding remains ready to start on approval.

### 17.1 Locked Decisions (2026-12-20)

| ID | Decision |
|---|---|
| O-01 | Both Windows x64 and Linux x64 in CMake/CI from Day 1. Primary local dev environment: Windows x64. |
| O-02 | Pilot site: transportation / logistics yard, 4–8 existing IP cameras via RTSP sub-streams. No live camera feed during Phases 0–3; build against recorded sample `.mp4` files and local RTSP loop simulation (`TestVideoSource` / MediaMTX). Real yard footage arrives before Phase 8. |
| O-03 | Reference T1 hardware: Intel N100 / Core i3, 4 cores, 8–16 GB RAM, SSD, wired LAN, CPU-only. |
| O-04 | Clip codec/licensing: LGPL-only FFmpeg (dynamically linked) + OpenH264 (BSD) as primary H.264 clip encoder behind `ClipEncoder`, with FFmpeg native MPEG-4 / MJPEG fallback. Zero GPL components in default build. |
| O-05 | ONNX export: offline export of D-FINE Nano (`dfine_nano.onnx`, Apache-2.0) via `tools/export_models.py`, SHA-256 recorded in `models/manifest.json`, binary golden tensor fixtures in `tests/fixtures/`. |
| O-06 | Object classes: standard COCO classes (`person`, `truck`, `car`, `bus`, `motorcycle`) via D-FINE Nano. Model registry remains pluggable for custom forklift/PPE models later. |
| O-07 | Alerts: transactional SQLite outbox with Telegram Bot API + HMAC-signed generic Webhook in v1. |
| O-08 | No cloud fleet dashboard in v1; local LAN Web UI only. |
| O-09 | Working product name: Safe Sentinel; branding, EULA/pricing/company entity finalized before GA. |
| O-10 | English UI in v1, with UI strings externalized for later localization (e.g., Hindi/regional languages). |
| O-11 | Evidence clips: 5 FPS default (configurable); native-FPS continuous ring buffer stays Phase 9. |
| O-12 | Default clip retention: 30 days; privacy notice and site-specific legal review completed before pilot go-live. |
| O-13 | Windows installer signing certificate decision deferred to Phase 7; unsigned pilot builds labeled test-only if delayed. |
| O-14 | Builder owns pilot support/tuning; weekly review cadence; no 24/7 SLA until GA. |
| O-15 | Production-grade direct build, no throwaway MVP. Planning timeline baseline: 18–24 weeks to pilot-ready build. |

### 17.2 Locked Production Build Standards

- **No MVP shortcuts:** real SQLite WAL migration engine, Argon2id + AES-256-GCM crypto layer, structured JSON logging with secret redaction, and bounded-queue backpressure primitives are built as production components from Phase 0.
- **Compiler gates:** MSVC `/W4 /WX`; GCC/Clang `-Wall -Wextra -Wpedantic -Werror`; ASan/UBSan CMake presets created in Phase 0.
- **Interface contracts first:** `IFrameSource`, `IDetectorBackend`, `IModelAdapter`, `RuleEvaluator`, `ClipEncoder`, `IVerifier`, and `site-config.schema.json` are locked before business logic.
- **Tests alongside modules:** every Phase 0–7 deliverable ships with its GoogleTest suite under `tests/unit/<module>/` before the phase exit gate (G0–G8) can pass.

### 17.3 Locked Ingestion Clarification (No NVR/DVR Modification)

Safe Sentinel runs on the customer's local machine or adjacent LAN box and ingests streams **passively read-only**. It must never require modifying, reconfiguring, or replacing the customer's existing NVR/DVR, and never writes to it. `IFrameSource` stays strictly decoupled so ingestion adapters can be added without touching the vision or rule pipeline:

1. **Primary (v1):** direct read-only RTSP sub-stream pull from camera or NVR restream via `FfmpegSource` (multiple simultaneous RTSP clients supported by existing hardware).
2. **Same-machine path (reserved interface, later adapter):** `LocalFrameSource` for loopback RTSP, shared memory, or named-pipe ingestion when Safe Sentinel runs on the same PC as existing viewing/VMS software.
3. **Fallback (reserved, later adapter):** `DesktopCaptureSource` cropping individual camera tiles from a local monitor grid for locked analog/DVR-only sites.
4. No ingestion adapter may alter NVR/DVR configuration, recordings, or credentials; all camera access is read-only and observability/health reports live per source.

### 17.4 Original Decision Register (Historical Reference)

These decisions were resolved in 17.1; the table is retained to show the context and recommended defaults used for planning.

| ID | Question | Needed by | Recommended Default |
|---|---|---|---|
| O-01 | Primary OS for first build/pilot: Windows, Linux, or both? | Phase 0 | Build both in CI; pilot on whichever box site provides; Linux primary server target |
| O-02 | Does a pilot site exist now (e.g., father's transport company)? Can we access 4–8 camera substreams for testing, and under what written permission? | Phase 1–8 | Start relationship now; get written permission + sample recordings; order/borrow a T1 mini-PC |
| O-03 | What exact hardware will be the reference T1 box? | Phase 0 | Intel N100/i3, 4 cores, 8–16 GB RAM, SSD, wired LAN |
| O-04 | Clip encoder preference after legal review: OpenH264, FFmpeg native MPEG-4, or H.264 hardware encoders only? | Phase 4 | Default build LGPL-only + OpenH264 if license review confirms; MJPEG fallback; validate playback at pilot |
| O-05 | Who supplies/executes the one-time D-FINE Nano ONNX export (dev machine with Python/PyTorch)? | Phase 0 | Developer machine offline; export script + checksum committed; model artifact stored |
| O-06 | Is a custom forklift/PPE model required at pilot, or are COCO vehicle classes acceptable initially? | Phase 2–8 | Pilot with person + truck/car/bus classes; scope custom forklift model as separate small project if site needs it |
| O-07 | Alert channels at pilot: Telegram, WhatsApp, generic webhook, or all? | Phase 4 | Telegram + webhook first; WhatsApp Cloud when a business account is available |
| O-08 | Is remote access / cloud fleet dashboard required for first sale? | Phase 5–7 | No; LAN UI + outbound alerts only; keep fleet management Phase 9 |
| O-09 | Product name/brand, license/EULA, pricing, company entity for invoicing | Before GA | Working name Safe Sentinel; legal docs before pilot data collection |
| O-10 | UI language at pilot | Phase 5 | English first; externalize strings for Hindi/regional Phase 9 |
| O-11 | Evidence quality target: is 5 FPS clip sufficient for security review, or is 10–15 FPS/native-FPS required? | Phase 4 | Start 5 FPS at 1280 px; offer configurable 8–10 FPS; native-FPS continuous ring as Phase 9 |
| O-12 | Data retention and privacy notice requirements at pilot site / jurisdiction | Phase 7–8 | 30-day clip retention configurable; legal review + signed site policy before go-live |
| O-13 | Code signing certificate availability for Windows installer | Phase 7 | Decide budget; unsigned pilot builds labeled test-only if certificate delayed |
| O-14 | Who owns support/tuning during pilot, and what response SLA is promised? | Phase 8 | Builder owns; document weekly review cadence; no 24/7 SLA until GA |
| O-15 | Budget and timeline tolerance now that the $8 constraint is dropped | Phase 0 | Treat 18–24 weeks for pilot-ready build as planning baseline |

---

## 18. Appendices

### 18.1 Glossary

| Term | Meaning |
|---|---|
| Analysis frame | Frame used for motion gate/detection at `analysis_fps` |
| Anchor | Bottom-center point of a detection box `(mid_x, y2)`, used as ground contact |
| Baseline bucket | `(camera, zone, class, day-of-week, hour)` statistics group for statistical anomaly scoring |
| ByteTrack-lite | Lightweight two-stage detection association tracker using high/low confidence detections |
| Clip | MP4 (or fallback) assembled from pre/post evidence JPEG frames at `evidence_fps` |
| Cooldown | Period after an event closes during which new events for the same scope are suppressed |
| Config version | Monotonically increasing integer for applied site configuration |
| Dwell | Seconds a track anchor continuously satisfies a zone/condition |
| Event | Confirmed anomaly record with rule, metrics, reason, evidence |
| Evidence fps | Frame capture rate for the per-camera evidence ring buffer |
| Heartbeat detection | Periodic detector run regardless of motion |
| Motion gate | Cheap pre-filter that decides whether detector inference is needed |
| Normalized coordinates | `[0,1]` frame-relative coordinates independent of resolution |
| Outbox | SQLite table of pending alert deliveries with retry state |
| Persistence gate | `min_hits` within `window_seconds` requirement before confirming event |
| Ring buffer | Fixed-size in-RAM queue of recent JPEG evidence frames |
| Rule instance | Per-subject state machine instance tracking candidate/active/cooldown state |
| Schedule | Timezone-aware set of local days/windows/date exceptions |
| Subject key | Identity used for rule instance and cooldown: track id, zone, or pair id |
| Zone | User-drawn polygon on a camera image where rules apply |

### 18.2 HTTP API Surface (v1)

All endpoints return JSON unless noted; all except `/api/health` require authenticated session; non-GET require CSRF token.

**Auth/users**
| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/health` | public | Liveness |
| GET | `/api/health/ready` | public | Readiness |
| GET | `/api/setup/status` | localhost/public | Whether first-run setup needed |
| POST | `/api/setup` | bootstrap token | Create first admin + optional initial site fields |
| POST | `/api/auth/login` | public | Create session |
| POST | `/api/auth/logout` | any | Revoke session |
| GET | `/api/auth/me` | any | Current user/role |
| POST | `/api/auth/password` | any | Change own password |
| GET/POST | `/api/users` | admin | List/create users |
| PATCH/DELETE | `/api/users/{id}` | admin | Update role/password/delete |

**Config**
| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/config` | admin | Redacted effective config + version |
| GET | `/api/config/draft` | admin | Draft if present |
| PUT | `/api/config/draft` | admin | Save draft |
| POST | `/api/config/validate` | admin | Validate draft/body, return error list |
| POST | `/api/config/apply` | admin | Validate + increment version + hot reload |
| GET | `/api/config/history` | admin | List versions |
| POST | `/api/config/rollback/{version}` | admin | Apply prior version (new version) |
| GET | `/api/config/export` | admin | Redacted export download |
| POST | `/api/config/import` | admin | Validate + apply imported config |
| GET | `/api/schemas/site-config` | admin | JSON Schema for editor |

**Cameras/preview**
| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/cameras` | viewer+ | List cameras with health |
| POST | `/api/cameras/test` | admin | Test RTSP URL + return snapshot |
| POST | `/api/cameras/{id}/snapshot` | admin | Capture live snapshot for zone editor |
| GET | `/api/cameras/{id}/preview.jpg` | viewer+ | Latest annotated preview JPEG |
| GET | `/api/cameras/{id}/health` | viewer+ | Detailed health/metrics |

(CRUD on cameras/zones/rules is done through config draft/apply; optional convenience endpoints can wrap the same validation.)

**Events/evidence**
| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/events` | viewer+ | Filter/paginate: camera, zone, rule, severity, status, from, to |
| GET | `/api/events/{id}` | viewer+ | Event detail incl. subjects/metrics |
| POST | `/api/events/{id}/feedback` | operator+ | Detailed verdict + note (confirmed / false_positive / authorized / uncertain) |
| POST | `/api/events/{id}/ack` | operator+ | Guard Co-Pilot action: action checked or authorized, optional reason_code and note; sets ack fields/status |
| GET | `/api/events/{id}/snapshot` | viewer+ | JPEG snapshot |
| GET | `/api/events/{id}/clip` | viewer+ | MP4 stream/download |
| GET | `/api/events/stats` | viewer+ | Counts by day/rule/severity for dashboard |

**Guard Co-Pilot (operator+)**
| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/guard/overview` | operator+ | All-clear state, active alerts in plain form, shift info, plain-language camera/storage notices |
| GET | `/api/guard/shift-summary` | operator+ | Current or previous shift summary: reviewed, checks, authorized/ignored, unresolved items, configured counting totals |

**Alerts/baseline/system**
| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/alerts/outbox` | admin | Recent deliveries, filters |
| POST | `/api/alerts/test` | admin | Send test message through a channel id |
| POST | `/api/alerts/{id}/retry` | admin | Manual retry for failed retryable/permanent |
| GET | `/api/baseline/coverage` | viewer+ | Warm-up/coverage per zone/class |
| POST | `/api/baseline/reset` | admin | Reset scope (camera/zone/all) |
| GET | `/api/system/health` | viewer+ | Component states, metrics summary |
| GET | `/api/metrics` | admin | Full metrics JSON |
| GET | `/api/system/logs` | admin | Tail logs (limit, level filter) |
| GET | `/api/system/diagnostics` | admin | Diagnostics bundle download |
| POST | `/api/system/backup` | admin | Online DB + config backup archive |
| POST | `/api/system/restore` | admin | Restore (requires service stopped; dry-run validate) |
| GET | `/api/system/version` | viewer+ | Version, model info, license summary |

### 18.3 Default Thresholds Quick Reference

Starting values only; calibrate at pilot.

| Parameter | Default | Notes |
|---|---|---|
| analysis_fps | 3 | Per camera override allowed |
| evidence_fps | 5 | >= analysis_fps recommended |
| motion_gate.scale_width | 320 | Gate grayscale width |
| pixel_delta_threshold | 18 | 8-bit gray difference |
| min_changed_ratio | 0.0025 | Fraction of zone mask changed |
| min_blob_area_ratio | 0.0015 | Largest contour fraction of mask |
| active_hold_seconds | 6 | Keep detecting after motion |
| heartbeat_seconds | 5 | Forced detection cadence |
| lighting_change_ratio | 0.45 | Global mean shift fraction |
| tracker.min_hits_to_confirm | 3 | At 3 FPS ≈ 0.67–1 s |
| tracker.max_lost_seconds | 2 | Occlusion grace |
| confidence person/truck/car | 0.35 / 0.40 / 0.40 | Class-specific tuning |
| min_box_width_norm person | 0.012 | ~15 px at 1280 |
| evidence.pre_seconds / post_seconds | 5 / 10 | max_clip 30 s |
| evidence.retention_days / max_storage_gb | 30 / 40 | Disk watermarks 80/90% |
| baseline.warmup_days | 7 | Per bucket min 12 samples |
| baseline.z_threshold | 3.5 | With sigma floor and delta guard |
| persistence default | 3 hits / 2 s / 1.5 s release | Per rule override |
| cooldown default | 60 s zone / 120 s subject | Per rule override |
| alert retries | 8, backoff 1,5,30,120,600,1800 s | Permanent errors stop immediately |
| guard_ui.chime_volume / clip_preview_seconds | 0.3 / 10 s | Soft chime; muted clip autoplay; operator can change sound |
| guard_ui.autoplay_clip / show_offline_notices | true / true | Snapshot fallback until clip ready |

### 18.4 Environment Variables Reference

| Variable | Purpose |
|---|---|
| `SAFE_SENTINEL_CONFIG` | Path to site config file (or `--config`) |
| `SAFE_SENTINEL_DATA_DIR` | Path to data directory (or `--data-dir`) |
| `SAFE_SENTINEL_MASTER_KEY` | Base64/hex master key for `secrets.enc` (alternative to key file) |
| `SAFE_SENTINEL_CAM_<ID>_URL` | Camera RTSP URL placeholders referenced by `stream.url_env` |
| `SAFE_SENTINEL_TELEGRAM_BOT_TOKEN` | Telegram bot token (referenced by channel config) |
| `SAFE_SENTINEL_TELEGRAM_CHAT_ID` | Telegram chat id |
| `SAFE_SENTINEL_ERP_WEBHOOK_URL` | Example webhook URL secret |
| `SAFE_SENTINEL_ERP_WEBHOOK_SECRET` | Example webhook HMAC secret |
| `SAFE_SENTINEL_BIND_ADDR` / `--bind` | HTTP bind address (default `0.0.0.0`) |
| `SAFE_SENTINEL_PORT` / `--port` | HTTP port (default 8080) |
| `SAFE_SENTINEL_LOG_LEVEL` | Overrides log level |
| `SAFE_SENTINEL_DISABLE_AUTH` | Development/test only; forbidden in release build via compile flag |

### 18.5 Licensing and Compliance Checklist (Pre-GA)

| Component | License (expected) | Commercial closed-source use | Obligation / Action |
|---|---|---|---|
| D-FINE Nano model code/weights | Apache-2.0 | Yes | Include NOTICE/license text; record checksum and source |
| ONNX Runtime | MIT | Yes | Include copyright/license notice |
| OpenCV (minimal modules) | Apache-2.0 | Yes | Notice + license text |
| FFmpeg libav (LGPL build, dynamic link) | LGPL-2.1+ | Yes under LGPL conditions | Dynamic link, include license/source offer, allow relinking; verify no `--enable-gpl` or nonfree components |
| OpenH264 | BSD-2-Clause (binary license needs review for commercial use at scale; Cisco binary distribution terms) | Verify | Legal review; alternatively use FFmpeg native `mpeg4`/`mjpeg` or hardware encoders; encoder behind interface |
| libx264 | GPL-2.0 | No (unless product GPL or commercial license) | Excluded from default build |
| SQLite | Public domain | Yes | Optional courtesy notice |
| nlohmann/json, cpp-httplib, spdlog, fmt | MIT | Yes | Notice/license text |
| libsodium | ISC | Yes | Notice |
| date/tz library | MIT | Yes | Notice |
| GoogleTest (tests only) | BSD-3-Clause | Yes (not distributed) | Test-only license |
| vcpkg ports | Various permissive | Verify each shipped | SBOM + `THIRD_PARTY_NOTICES.md` generated and reviewed |
| Ultralytics YOLO models | AGPL-3.0 / Enterprise | Only with commercial license | Not in default build; allowed via `models` config only if site/integrator has license |
| VLM endpoint/client | Provider terms | Optional feature | Off by default; document data sent when enabled |

Actions before GA: generate SBOM, write `THIRD_PARTY_NOTICES.md`, legal counsel review of LGPL dynamic linking and codec choice, verify no AGPL/GPL binaries in installers, record all model licenses in manifest.

### 18.6 UI Wireframe Descriptions (for Phase 5 implementation)

- **Top bar:** product name, site name/timezone from active config version, health pill (green/amber/red), user menu.
- **Dashboard:** row of camera health cards (name, state, live thumbnail at 1 fps, last frame age, FPS, reconnect count); next row: active alerts count, events today, baseline coverage %, outbox pending, disk usage bar; recent event list with thumbnail, rule, time, severity badge.
- **Zone Editor:** left panel camera selector + snapshot button + zone/rule list; main area canvas with image fit, polygon points as draggable handles, click-to-add, right-click/delete key to remove, direction arrow handles; right panel zone name/color/classes and selected rule params; footer Validate / Save Draft / Apply; coordinate readout normalized with 3 decimals; overlay preview toggle.
- **Schedule Editor:** modal/table: schedule name, timezone, day toggle buttons (Mon–Sun), window rows (start/end), excluded dates chips, calendar selector; validation inline.
- **Rule Builder:** template cards (Intrusion, Loitering, Idling/Parking, Wrong-way, Near-miss, Crowding, Gate crossing, Baseline anomaly); selecting a card fills type/params form with defaults; fields have help text and units; zones/classes/channels multi-select from config.
- **Events:** sticky filter bar, list rows with snapshot thumbnail, camera, zone, rule, start local time, severity color, clip status badge, operator status; detail view with large clip player, snapshot download, metrics table, reason text, track list, verdict buttons, note field.
- **System:** tabs for Models, Config History (view/rollback buttons), Logs (virtualized tail), Storage/Retention, Backup, Diagnostics, About/License.

### 18.7 Document Change Control

- This is the build baseline. Changes to data schema, component interfaces, rule semantics, or phase gates require updating this document with a version bump and a short change note.
- ADR additions should be appended to Section 4.2 with rationale; locked decisions in Section 17 are revised only when the owner explicitly reopens them and the document version is bumped.
- Next document to produce after approval: `docs/api.md` (detailed request/response schemas) and `docs/config-schema.json` (machine-readable), then Phase 0 implementation files.

### 18.8 v1.1 Add-On Change Log (No Pivot)

Version 1.1 folds field-hardening findings into the existing core and phase gates. No new pipeline, module family, or scope pivot was introduced.

| Add-On | Where It Attaches | Existing Core Component | Version/Phase |
|---|---|---|---|
| Process-isolated media decoding with supervisor kill/restart | Behind `IFrameSource` inside `src/media/` | Same media module, same downstream pipeline | Phase 0 decision, Phase 1 build |
| Stream chaos/fuzz matrix (malformed streams, packet loss, H.265, NVR URL variants, decoder kill) | Test strategy and Phase 1 integration gates | Existing `tests/integration`, `tests/perf` | Sections 12.4, 15.3 |
| Packaging smoke tests on clean Windows/Linux VMs | Phase 1 gate and repeated at G4/G7 | Existing packaging and installer plans | Sections 12.5, 13.2, 15.3, 15.6 |
| "Single binary" clarified as one installer package with bundled DLLs/SOs | Deployment and installer section | Existing MSI/`.deb` packaging | Section 13.2 |
| Real footage + HEVC cost check before Phase 8 | Phase 2 gate input to motion-gate/threshold tuning | Existing vision/tracker benchmark and pilot prep | Sections 12.5, 15.4 |
| Early codec playback and licensing verification | Phase 0/1 licensing check, Phase 4 player validation | Existing `ClipEncoder` interface | Sections 15.2, 15.6 |

---

### 18.9 v1.2 Add-On Change Log — Guard Co-Pilot UX (No Pivot)

Version 1.2 adds the Guard Co-Pilot view as a role-specific UX layer over existing events, evidence, and auth. No detection, tracking, rule, evidence, or alert pipeline changes.

| Add-On | Where It Attaches | Existing Core Component | Version/Phase |
|---|---|---|---|
| Guard Co-Pilot operator landing view (`web/guard.html`) | Web UI page and operator role landing | Existing RBAC `operator` role + static web UI | Sections 2.8, 6.15, 15.7 (Phase 5) |
| Plain-language alert cards, All Clear state, one-tap Checked / Authorized | Guard view + event acknowledgment fields | Existing events table, feedback/audit APIs | Sections 2.8, 7.4, 18.2 (Phase 4 backend, Phase 5 UI) |
| Soft chime + muted auto-play clip preview | Guard view | Existing snapshot/clip endpoints | Sections 2.8, 18.3 |
| Shift handover summary | Guard view + optional `site.shifts` config | Existing event stats/counting rules | Sections 2.8, 7.2, 18.2 |
| System notices in plain language | Guard view | Existing `system_events`/camera health | Sections 2.8, 6.16 |
| Adoption-risk mitigation | Risk register | — | Section 16 (R-24) |

---

*End of SYSTEM_ARCHITECTURE_AND_PLAN.md — Version 1.2*

