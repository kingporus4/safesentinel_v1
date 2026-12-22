# Phase 6 — Statistical Baseline, Homography Validation, Optional VLM Hook

Operational and verification notes for the Phase 6 deliverables (Sections 6.6,
6.9, 6.10, 8.9, 15.8 of `SYSTEM_ARCHITECTURE_AND_PLAN.md`).

## 1. Statistical baseline (`src/baseline/`)

### Data flow

1. `CameraPipeline` owns one `BaselineAggregator` per camera (created from the
   parsed `BaselineCameraConfig` in `VisionPipelineConfig`).
2. On every analysis frame the aggregator samples confirmed tracks inside each
   configured zone/class:
   - `object_count`: unique confirmed track ids whose anchor is inside the zone
     during the tumbling window (`bucket_minutes`, default 1 min);
   - `max_dwell_seconds`: maximum current zone dwell observed for those tracks;
   - `mean_speed`: mean normalized speed of confirmed tracks inside the zone.
3. When the wall clock crosses a tumbling-window boundary the finalized
   `BaselineWindowObservation`s are committed to `BaselineService` on that
   boundary frame. The service returns `BaselineEvaluation`s for `count`,
   `dwell` and `speed`; the pipeline replays the latest evaluations on
   subsequent frames with `at_boundary=false`.
4. Scoring happens **before** folding the current window into the bucket
   statistics (Section 8.9), then the window is folded with Welford's update
   (`n += 1`, incremental mean, `m2`).
5. Dirty statistics, metadata and raw window rows are batched and persisted by
   the service maintenance thread (default flush every 2 s, explicit `flush()`
   on stop/tests).

### Buckets, zone hash and warm-up

- Bucket key: `(camera_id, zone_id, class_name, dow_local, hour_local,
  zone_hash)` in `stats_hourly` (168 hour-of-week buckets per zone/class).
- `zone_hash` = first 12 hex chars of SHA-256 over zone id + normalized polygon
  vertices (6 decimals) + sorted class list. Changing zone geometry or the
  classes used by rules changes the hash; the first commit for a new hash
  deletes the old hash's statistics/metadata and raw windows for that
  zone/class, which cold-starts the affected profile.
- `baseline_meta` (schema migration v2) stores `first_seen_utc` and
  `last_drift_date` per `(camera, zone, class, zone_hash)`.
- A bucket can trigger only when the profile has been collecting for at least
  `warmup_days` (default 7) **and** the bucket has `n >=
  min_samples_per_bucket` (default 12). While warming up, all `s_b` scores are
  0 and R8 never fires. Profiles that have not yet seen data still appear in
  coverage with `warming_up` / day `0/7`.
- Disabled cameras and zones with `baseline.enabled: false` appear in the
  coverage table as `disabled` and never collect.

### Scoring and guards

- `sigma = sqrt(m2 / (n - 1))`, `sigma_eff = max(sigma, max(sigma_floor_min,
  sigma_floor_ratio * mean))` (defaults 0.5 and 10%).
- `z = (x - mean) / sigma_eff`; `delta_ok = (x - mean) >=
  min_absolute_delta[metric]` with defaults count `max(1,
  0.5*sigma_floor_min)`, dwell `15 s`, speed `0.01` normalized.
- `s_b = clamp((z - 1.5) / (z_threshold - 1.5), 0, 1)`, `z_threshold` default
  3.5. R8 fires at bucket boundaries (`at_boundary=true`) when `z >=
  z_threshold`, the delta guard passes and `s_b >= rule.min_score`; default R8
  persistence `{min_hits: 2, window_seconds: bucket_minutes*60,
  release_seconds: bucket_minutes*60}` gives one active event per
  `(zone, metric)`.
- Deterministic rules with `use_baseline: true` receive the maximum `s_b` of
  the cached evaluations matching the rule's zone/target classes as
  `metrics.baseline_score`; the existing fused score applies `w_base = 0.2`.
- R8 rule parameters `metric`, `z_threshold`, `min_absolute_delta` (scalar or
  per-metric object) override the defaults; bucket class is filtered by the
  rule's `target_classes`.

### Drift adaptation, retention and reset

- Maintenance runs daily at/after 03:00 site-local time (`last_drift_date`
  prevents repeats on the same date): for each bucket, recent 7-day windows for
  the same local dow/hour drive `mean = (1-alpha)*mean + alpha*recent_mean`
  (`ewma_alpha` default 0.05) and `m2` moves toward recent sample variance by
  the same EWMA step, clamped to ±20% of the previous `m2` per adaptation.
- Raw `baseline_windows` rows are pruned after 7 days; `stats_hourly` rows are
  pruned after `retention.baseline_days`.
- `POST /api/baseline/reset` supports `scope: "all" | "camera" | "zone"`
  (`camera_id` required for `camera`, `zone_id` for `zone`, optional
  `camera_id` narrowing for `zone`), flushes pending state, deletes matching
  rows, clears in-memory caches and audits `baseline.reset`.
- Service metrics: `baseline_windows_total`, `baseline_anomalies_total`
  (camera/metric labels), `baseline_drift_runs_total`, `baseline_resets_total`.

### API and UI

`GET /api/baseline/coverage` (viewer+) returns:

```json
{
  "enabled": true,
  "warmup_days": 7,
  "min_samples_per_bucket": 12,
  "coverage_ratio": 0.0,
  "coverage_percent": 0.0,
  "summary": {"entries": 2, "warmed": 0, "warming_up": 1, "disabled": 1},
  "coverage": [
    {
      "camera_id": "cam_1", "zone_id": "bay", "zone_name": "Loading Bay",
      "class_name": "person", "zone_hash": "0123456789ab",
      "state": "warming_up", "warmup_day": 3, "warmup_days": 7,
      "samples": 180, "min_samples": 12, "buckets_expected": 168,
      "buckets": 3, "buckets_warmed": 0, "coverage": 0.0,
      "first_seen_utc": "2026-12-20T00:00:00.000Z",
      "last_updated_utc": "2026-12-22T12:00:00.000Z"
    }
  ]
}
```

The admin console has a **Baseline** page (Monitor group) showing the summary
cards, per-zone/class coverage table with `warming_up` day counters and
sample/bucket counts, reset-all and per-zone reset buttons (admin only), and
recent `baseline_anomaly` events. The dashboard shows baseline coverage and the
System health card shows warmed/warming-up counts.

## 2. Homography validation and world units

- Config parsing (`rules::parse_camera_rules` and core semantic validation)
  now rejects: mismatched or fewer than 4 correspondences, image points outside
  normalized `[0,1]`, non-finite world points, collinear/degenerate point sets,
  and a DLT fit whose RMS reprojection error exceeds `1.0 m`.
- Rules use world units when a homography is configured:
  - `stationary`: `max_speed_world_mps` (default 1.0) from trajectory ground
    distance / dt;
  - `loitering`: `max_radius_world` (meters) when configured;
  - `proximity`: `max_distance_world_m` when configured.
  Without a calibration or world threshold, normalized thresholds are used.
- Tests: `geom_homography_test`, `StationaryEvaluatorTest.UsesWorldSpeed...`,
  `LoiteringEvaluatorTest...` (world displacement), `MetricWorldTest`
  (proximity metric distance + normalized fallback), and homography validation
  tests in `rules_rule_config_test` / `core_config_test`.

## 3. Optional VLM verification hook (`src/verify/`)

Disabled by default and no VLM is bundled. Configuration (optional top-level
`verification` section):

```json
"verification": {
  "mode": "off",
  "endpoint_url_env": "SAFE_SENTINEL_VLM_URL",
  "api_key_env": "SAFE_SENTINEL_VLM_API_KEY",
  "model": "qwen2.5-vl-3b",
  "prompt_template": "CCTV alert '{rule_name}'. Does this snapshot show a real security concern? Reply with JSON only: {\"verdict\":\"confirm|reject|unsure\",\"reason\":\"...\",\"confidence\":0.0}",
  "timeout_seconds": 10,
  "max_wait_ms": 4000,
  "max_per_camera_per_minute": 2,
  "max_per_day": 100,
  "min_severity": "high"
}
```

- `endpoint_url` or `endpoint_url_env` must resolve to an OpenAI-compatible
  chat-completions URL (e.g. `http://127.0.0.1:8080/v1/chat/completions`).
  If enabled with no resolvable endpoint, startup/config apply succeeds with a
  warning; the service reports `available: false` and behaves as fail-open
  (events are stored as `unverified`, alerts are never delayed or blocked).
- **Modes**:
  - `off`: no requests, alerts unaffected.
  - `async`: alert dispatch happens immediately; the verification worker sends
    the event snapshot JPEG + prompt later and stores the result on the event.
  - `gated`: for events whose severity >= `min_severity`, alert enqueueing is
    held until verification completes or `max_wait_ms` elapses (the HTTP call
    timeout is bounded to `min(timeout_seconds, max_wait_ms)`); on timeout,
    transport/HTTP error or invalid response the result is stored as
    `unverified` and the alert is enqueued anyway.
- **Rate limits**: sliding 60 s per camera and global daily cap (site-local
  date). Rate-limited events are stored as `unverified` with reason
  `rate_limited_camera` / `rate_limited_day` and alert immediately.
- **Stored result** (`events.verification_json`, included in API event detail,
  alert payload `verification`, and the admin event detail badge):

  ```json
  {"state":"verified|rejected|unverified","verdict":"confirm|reject|unsure",
   "reason":"...","confidence":0.91,"mode":"async|gated","model":"...",
   "checked_at_utc":"2026-12-22T12:00:00.000Z"}
  ```

- The request body is an OpenAI-style `chat/completions` payload with a
  `data:image/jpeg;base64,...` snapshot and `Authorization: Bearer <api_key>`
  when the key env is set. Response content is parsed as JSON (with fenced
  code blocks accepted), falling back to keyword classification
  (`confirm`/`reject`/`unsure`).
- Health: `GET /api/system/health` includes a `components.verification`
  object (`mode`, `available`, `min_severity`, rate-limit settings; endpoint
  URLs and keys are never returned).
- Metrics: `verification_requests_total`, `verification_verdicts_total`
  (state label), `verification_rate_limited_total`.
- UI: the admin Events detail shows an **AI verification** badge
  (`verified` / `rejected` / `unverified`) with reason/confidence when present.

## 4. Verification run

- Baseline unit suites: Welford vs naive reference, sigma floor, warm-up gating,
  0->1 count suppression, delta guard, EWMA bounds/direction, zone hash
  sensitivity, Welford repository round-trips/reset scopes.
- Aggregator/service suites: tumbling window counts/dwell/mean speed, zone hash
  reset, coverage/warm-up day reporting, daily drift adaptation, and an
  accelerated 7-day simulation (10,080 windows) confirming cold-start silence
  (including an injected day-2 spike), a persisted day-7 spike firing with
  `z=96`, and reset cold-start.
- Rule integration: R8 boundary-only persistence, target-class filtering, and
  deterministic `use_baseline` sub-score scoring.
- Verification: config parsing/range validation, OpenAI-compatible request /
  response parsing / fail-open paths, async and gated modes, gated timeout
  bounding, per-camera and daily rate limits, endpoint-absent degradation, and
  runtime health reporting.
- API: real coverage/reset endpoint tests in `api_media_system_test`, invalid
  reset scopes (422), disabled-profile reporting, and health verification
  component.

Known limitations: calibration wizard UI for homography remains a post-GA
backlog item; no local VLM is packaged (bring your own OpenAI-compatible
endpoint).
