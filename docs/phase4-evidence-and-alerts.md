# Phase 4 - Evidence and Alerts

Operational notes for the evidence service, clip encoding, alert outbox and
mock-channel verification added in Phase 4 (Sections 6.11, 6.12, 8.10, 10.3 of
`SYSTEM_ARCHITECTURE_AND_PLAN.md`).

## Evidence pipeline

1. Every sampled evidence frame (analysis or motion-gated, sampled by
   `FrameSampler` at `evidence_fps`) is queued to the evidence worker
   (64-frame bounded FIFO; overflow drops the frame and increments
   `evidence_frames_dropped`). The worker applies evidence privacy masks,
   burns in boxes/labels/camera/site-local timestamp (unless
   `runtime.evidence.overlay=false`) and JPEG-encodes (`jpeg_quality`, width
   capped at `max_width`). Ring capacity follows Section 8.10:
   `ceil(pre_seconds * evidence_fps) + 1`.
2. On confirmed rule event (`EvidenceService::begin_event`):
   - snapshot is rendered at analysis resolution with evidence masks, overlay
     boxes (subject tracks highlighted), rule name and timestamp, encoded and
     written atomically to `snapshots/YYYY/MM/DD/<event_id>.jpg` (site-local
     date); `events.snapshot_path` stores the data-dir-relative path;
   - ring pre-roll frames are spooled to `data/tmp/event_<event_id>/`;
     `frame_<n>.jpg` are appended until `post_seconds` after confirmation or
     close (whichever is later), capped by `max_clip_seconds` and
     `max_clip_seconds * evidence_fps` frames.
3. When the session ends, the clip worker decodes the spooled JPEGs and calls
   the `ClipEncoder` chain in ADR-002 order:
   `libopenh264` (H.264 in MP4, `+faststart`) -> `mpeg4` (MP4) -> `mjpeg`
   (AVI). The chain is retried once; encoders normalize the final extension
   (`clips/YYYY/MM/DD/<event_id>.mp4` or `.avi`) and finalize from
   `<final>.tmp` via atomic rename. `events.clip_status` transitions
   `pending -> ready` with `clip_path` set, or `failed` /
   `skipped_disk_pressure` with `clip_path` null (snapshot is still kept).
4. Startup recovery (`EvidenceService::start`):
   - removes stale `data/tmp/event_*` directories and `*.tmp` files under
     `clips/` / `snapshots/`;
   - closes events left `active` (`closed_at_utc` = previous `updated_at_utc`)
     and records a `closed_by_restart` system event;
   - marks `pending` clips without a finalized path as `failed` and records an
     `interrupted_clips` system event.
5. Maintenance (background timer every 60 s, or `run_maintenance`):
   - deletes snapshots/clips of events started more than
     `evidence.retention_days` ago and nulls the path columns (event history is
     retained);
   - at `disk_critical_ratio` (90%) or above `max_storage_gb`, pauses new clip
     assembly and purges the oldest clips, low severity first, until usage is
     below `disk_warn_ratio` (80%) and within budget, clearing `clip_path`;
   - records `disk_warn` / `disk_critical` system events and the
     `evidence_disk_usage_ratio` gauge.

Example clip encoder fallback probe:

```cpp
auto encoders = sentinel::evidence::create_available_clip_encoders();
// Windows dev build: libopenh264, mpeg4, mjpeg; Linux CI: mpeg4, mjpeg.
```

## Alert outbox and channels

- `AlertDispatcher::on_event_confirmed` enqueues one `alerts` row per channel
  in the rule's `notify` list that passes `min_severity`
  (`idempotency_key = "<event_id>:<channel_id>:alert"`).
  `on_event_closed` enqueues `event_closed` rows for channels with
  `notify_on_close=true`; `on_clip_ready` (fired by `EvidenceService` after a
  clip is finalized) enqueues `clip_ready` rows for channels with
  `send_clip_followup=true`.
- Policy at enqueue time:
  - quiet hours: if the channel's `quiet_hours_schedule` is active at the
    event start and severity is not `critical`, the row is stored as
    `suppressed` (`last_error=quiet_hours`);
  - flood control: if the rule sets `max_alerts_per_hour` and the camera/rule
    already has that many `alert` notifications in the last hour, new rows are
    stored as `suppressed` (`last_error=flood_control`) and
    `alerts_suppressed_flood` increments. Events are always retained and stay
    `notified=false`.
- Dispatcher polling (`250 ms` default, or `dispatch_once()` in tests):
  - Telegram global rate limit 1 message/second; other rows stay pending.
  - Retryable outcomes (transport errors, HTTP 408/425/429/5xx, Telegram
    `ok=false` with 408/429/5xx) schedule the next attempt with backoff
    1 s, 5 s, 30 s, 2 min, 10 min, 30 min (clamped) or the `Retry-After`
    header / Telegram `parameters.retry_after` when present.
  - Permanent outcomes (HTTP 4xx other than 408/425/429, Telegram `ok=false`
    400/401/403/404) go straight to `failed_permanent` and record an
    `alert_failed_permanent` system event.
  - After `max_attempts` failed attempts the row moves to `failed_permanent`.
  - A successful `alert` row sets `events.notified=1`. Pending and
    `failed_retryable` rows survive restarts and are delivered on the next
    start.

### Webhook contract

`POST <url>` with `Content-Type: application/json` and the Section 7.3 event
JSON (`event_id`, `purpose`, `site`, `camera_id`, `zone_id`, `rule_*`,
`severity`, `score`, `reason`, timestamps, `subjects`, `metrics`, `evidence`,
`model_id`, `config_version`, `notified`, ...). Additional headers:

| Header | Value |
|---|---|
| `X-SafeSentinel-Timestamp` | Unix time in seconds (decimal string) |
| `X-SafeSentinel-Signature` | lowercase hex `HMAC-SHA256(secret, "<timestamp>.<raw body>")` |
| `X-SafeSentinel-Event` | event id |
| `X-SafeSentinel-Purpose` | `alert`, `clip_ready` or `event_closed` |

Configured `headers` are added verbatim. `include_snapshot_base64=true` adds
`evidence.snapshot_base64`; `public_base_url` adds `evidence.snapshot_url` and
`evidence.clip_url`.

### Telegram contract

`POST <telegram_api_base>/bot<token>/sendPhoto` (multipart: `chat_id`,
`caption`, `photo` JPEG from the snapshot) for `alert` when
`attach_snapshot=true` and the snapshot exists; `sendMessage` JSON otherwise.
`clip_ready` uses `sendVideo` (multipart `video` with the finalized clip);
`event_closed` uses `sendMessage`. Captions come from `template` (placeholders:
`{site}`, `{camera}`, `{rule}`, `{severity}`, `{local_time}`,
`{metrics_summary}`, `{event_id}`, `{zone}`, `{reason}`, `{score}`,
`{started_at}`, `{closed_at}`, `{snapshot}`, `{clip}`, `{purpose}`) or the
built-in defaults. The client uses WinHTTP on Windows and libcurl on Linux with
certificate verification enabled.

## Local verification

```powershell
cmake --build --preset windows-mingw-release
ctest --preset windows-mingw-release -R "Evidence|ClipEncoder|Alert|RuntimeTest"
```

What the tests cover:

- `evidence_atomic_file_test`, `evidence_overlay_test`,
  `evidence_ring_buffer_test`: atomic replace, overlays/JPEG, ring capacity;
- `evidence_clip_encoder_test`: probes the ADR-002 chain, generates MP4/AVI
  clips and decodes them back with libavformat/libavcodec (including MP4
  `moov` before `mdat`), odd dimensions, extension normalization and error
  paths;
- `evidence_service_test`: pre-roll eviction, snapshot/overlay/privacy masks,
  post-roll timing, close extension, hard deadline, tick finalization,
  disk-pressure skips, encoder fallback/retry, startup recovery, retention
  purge, watermark purge order, storage budget, unsafe ids;
- `store_alert_repo_test`, `alert_config_test`, `alert_payload_test`,
  `alert_channel_test`, `alert_dispatcher_test`: idempotent outbox, attempt
  tracking, severity filters, quiet hours, flood control, backoff sequence,
  `Retry-After`, permanent errors, Telegram rate limit, templates, HMAC,
  multipart encoding;
- `alert_http_integration_test`: real platform HTTP client against
  cpp-httplib mock Telegram and webhook servers (photo/video multipart,
  signed payloads, 429 + `Retry-After` retry, 401 permanent failure);
- `RuntimeTest.DeliversEvidenceAndMockWebhookAlertsAcrossRestart` and
  `RuntimeTest.RecoversInterruptedStateAndDeliversPendingOutboxOnStartup`:
  simulated camera -> detector -> tracker -> rule -> snapshot -> playable clip
  -> signed webhook (`alert`, `clip_ready`, `event_closed`), outbox delivery
  after restart and crash-recovery cleanup.

Manual gates still open before the G4 sign-off:

1. **Five-player codec playback matrix** for the selected encoder
   (Chrome/Edge/Firefox HTML5 `<video>`, VLC, Windows Media Player).
2. **Clean-VM walking skeleton**: install package, point `configs/sentinel.json`
   at the local RTSP rig (`scripts/rtsp_rig.ps1` / `.sh`) or the fixture MP4,
   configure mock Telegram/webhook channels, confirm snapshot + clip in
   `data/snapshots` / `data/clips` and signed deliveries in the mock server.
