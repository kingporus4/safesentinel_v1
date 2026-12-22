# Support Runbook

## Quick checks

- **Health:** `GET /api/health/ready` (unauthenticated readiness), or admin
  **System & Backup -> System health** for database, config version, cameras
  online, evidence codecs/disk/watermarks, outbox pending, verification mode,
  process RSS/CPU and DB/log sizes.
- **Logs:** `<data-dir>/logs/sentinel.log` (rotating 10 MB x 10) or admin
  **System & Backup -> Logs** (level filter, tail). System alerts/crashes are
  also listed under **System notices** (`/api/system/events`).
- **Diagnostics:** admin **Download diagnostics bundle** (`GET
  /api/system/diagnostics`) — redacted config, version, health, metrics, last
  100 events metadata, system events, model manifest, last 200 KB of logs. No
  clips or secrets.
- **Metrics:** admin **Load metrics** (`GET /api/metrics`) includes per-camera
  frames/analytics, inference latency/queue, tracker/rules/events, evidence,
  alerts and baseline counters.
- **Validation:** `safe-sentinel --validate-config <path>` before restarting
  after manual config edits.

## Common issues

| Symptom | Checks / actions |
|---|---|
| Camera card red / offline notice | Check RTSP URL env var is set for the service, camera reachable from the edge box (`ffprobe`/ping), sub-stream path and transport (`tcp`/`udp`), credentials. `FAILED_AUTH` retries slowly by design; fix env and restart. `STALLED` usually indicates network/camera reboot. |
| Camera `failed` with `url_env not set` | Add the environment variable to `/etc/safe-sentinel/sentinel.env` (Linux) or Machine environment (Windows), restart service. |
| Startup fails with missing/invalid model | Place `dfine_nano.onnx` in the configured path; verify SHA-256 matches `models/manifest.json`; validate config. |
| Startup fails with config error | Read `--validate-config` JSON report (schema/semantic errors with paths); fix via editor or restore previous config from backup/history. |
| Login fails / locked out | 5 failed logins for username+IP locks for 5 minutes (audit logged). Wait, or restart only if necessary; check clock/timezone. Reset admin password via a new user? Requires DB access; restore from backup or contact support. |
| No alerts delivered | Check channel **Test send**, outbox page (`pending`/`failed_*`/`suppressed` with reason: quiet hours, flood control, missing env), internet egress to Telegram/webhook, and system notices (`alert_failed_permanent`). |
| Disk usage warning / critical | Evidence service purges oldest low-severity clips first when over warning/budget; critical skips new clip assembly (`clip_status=skipped_disk_pressure`) while keeping snapshots/events. Free space or raise retention/budget in config; check `/var/lib/safe-sentinel` or `C:\ProgramData\SafeSentinel`. |
| Clips missing / `clip_status=failed` | Check FFmpeg shared libraries (Linux packages/system DLLs on Windows), disk space, evidence codec chain in health, and logs for encoder errors. Snapshots may still exist. |
| High CPU / dropped frames | Lower `analysis_fps`/`evidence_fps`, verify motion gate enabled/zone scope, reduce cameras per node, check `queue_depth`/`detect_latency_ms` and camera sub-stream resolution. |
| Baseline always warming up | Profiles need `warmup_days` elapsed AND `min_samples_per_bucket` per hour-of-week bucket. Verify camera runs across the day, check coverage page, reset after zone/class changes. |
| Baseline anomaly noise | Raise `z_threshold`/`min_absolute_delta` or rule `min_score`; tune zone boundaries; review holiday/one-off activity; reset affected zone after site changes. |
| VLM verification unavailable | Verification fails open (alerts still sent, badge unverified). Check `verification.mode`, endpoint URL env/API key env, network reachability and system health verification component; rate limits are `max_per_camera_per_minute`/`max_per_day`. |
| Database busy/corrupt | Startup runs `PRAGMA quick_check`; WAL is used. Restore from backup if corrupt; do not delete `sentinel.db` unless rebuilding site history. |
| Web UI blank / CSP issues | Ensure `web/` assets are present next to the executable/package and reverse proxy does not inject external scripts; CSP is self-only. |

## Recovery steps

1. Collect a diagnostics bundle and note config version before changes.
2. Check **System notices**, logs and health; preserve a copy of `<data-dir>`.
3. Try configuration rollback from the admin console (History -> Rollback) for
   config-related regressions; rollback only affects config, not events/baseline.
4. For service crashes/hangs: restart the service (`systemctl restart
   safe-sentinel` / `Restart-Service SafeSentinel`); startup recovery closes
   interrupted active events and unfinished clips and records `closed_by_restart`
   / `interrupted_clips` system events.
5. If the database is unreadable, restore from the most recent backup (see
   `docs/backup-restore.md`).
6. Escalate with the diagnostics bundle, approximate event times, config
   version, and hardware details.

## Escalation / contact

`<Support contact, hours, SLA, and secure upload instructions>`
