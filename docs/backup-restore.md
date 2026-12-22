# Backup and Restore

## What to back up

| Data | Location (Linux / Windows) | Included in API backup? |
|---|---|---|
| SQLite database (events, configs history, auth, alerts, baseline) | `<data-dir>/sentinel.db` (online backup via SQLite backup API) | yes (`sentinel.db` in zip) |
| Site config (redacted) | `<data-dir>/configs/active.json`, history; source config path | yes (`configs/sentinel.json` redacted) |
| Model manifest | `models/manifest.json` | yes (`models/manifest.json`) |
| Encryption key/secret store | `<data-dir>/secrets.key`, `secrets.enc` | **no** — copy separately with 0600 ACL |
| ONNX model file | `models/dfine_nano.onnx` | no — fetch/export and verify SHA-256 |
| Snapshots and clips | `<data-dir>/snapshots`, `<data-dir>/clips` | no — copy separately if needed |
| Logs | `<data-dir>/logs` | not needed (diagnostics bundle tails logs) |

## Create a backup (admin)

- **Web UI:** System & Backup -> **Create & download backup** (POST
  `/api/system/backup`, CSRF protected, audited as `system.backup`). The API
  returns a store-only ZIP and saves a copy under
  `<data-dir>/backup/sentinel-<timestamp>.zip`.
- The archive contains an online SQLite snapshot (consistent while the service
  runs), the redacted effective config, model manifest, and backup metadata
  (`version`, `schema_version`, `config_version`, timestamp). Secret values are
  never written into the archive; restore the environment/secret store
  separately.
- Back up `secrets.key`/`secrets.enc` and `models/dfine_nano.onnx` out-of-band
  to a secure location if you need a complete disaster-recovery set.

## Validate a backup (dry run)

**System & Backup -> Restore archive -> Validate archive** (or POST
`/api/system/restore?dry_run=1` with `Content-Type: application/zip` and the
archive body). The dry run checks that the archive is a valid store-only ZIP
with safe entry names (no path traversal), contains a valid `sentinel.db`
SQLite header and a JSON object `configs/sentinel.json`, and lists the files.
Live restore over the API is intentionally refused with `409 conflict`.

## Restore procedure (service stopped)

1. Stop the service:
   - Linux: `sudo systemctl stop safe-sentinel`
   - Windows: `Stop-Service SafeSentinel` (or `sc.exe stop SafeSentinel`)
2. Create a safety copy of the current data directory.
3. Extract the backup archive to a temporary directory.
4. Replace `<data-dir>/sentinel.db` with the archive's `sentinel.db` (remove
   stale `sentinel.db-wal`/`sentinel.db-shm`). Snapshots/clips referenced by
   events are not in the archive; restore those directories from your file
   backup if you need playback.
5. Restore the site configuration from `configs/sentinel.json` (this copy is
   redacted: replace `***REDACTED***` markers with the real secrets or restore
   from your secret manager/env file) and verify the model SHA-256 against
   `models/manifest.json`.
6. Validate: `safe-sentinel --validate-config <config path>`.
7. Start the service and check `/api/health/ready`, events, outbox and logs.
   Database migrations run automatically on start; back up first when
   upgrading across versions.

## Updates and rollback

- Stop the service, install the new signed/portable package, start it, verify
  health and migrations, then confirm events/alerts.
- If needed, roll back to the previous config version from the admin UI
  (Configuration History -> Rollback) or restore the pre-upgrade backup.
- Baseline statistics survive restarts; use Baseline -> Reset after restoring
  older data if camera/zone geometry changed.
