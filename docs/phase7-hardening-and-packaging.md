# Phase 7 — Hardening, Security, Packaging, Observability

Operational notes for the Phase 7 deliverables (Sections 11, 13, 15.9 of
`SYSTEM_ARCHITECTURE_AND_PLAN.md`).

## 1. Security review / red-team checklist

Audited and hardened in this phase (regression tests in
`tests/integration/api_red_team_test.cpp` plus existing auth/config suites):

| Area | Status / change |
|---|---|
| Auth bypass & sessions | Session cookie remains random 256-bit, SHA-256 stored, HttpOnly/SameSite=Strict; forged/expired/revoked sessions return 401; fresh tokens on each login (no fixation). CSRF cookie is now HttpOnly as well (the token is returned by login/me JSON, not read from a script). |
| CSRF / content type | Double-submit CSRF now requires `X-CSRF-Token` **and** matching `safe_sentinel_csrf` cookie and session-bound HMAC; missing/mismatched token or missing cookie returns `403 csrf_failed`. JSON endpoints reject non-JSON content types (415); payload limit still 2 MiB (413 JSON). |
| RBAC | Admin/operator/viewer matrix covered by existing integration tests (operator cannot edit config/system/logs; viewer is read-only; Guard ack requires operator+). |
| Path traversal / zip slip | Snapshot/clip serving is id-locked under `snapshots/`/`clips/` and rejects `..`/absolute paths. `read_zip` now rejects unsafe entry names (absolute, drive letter, backslash, `.`/`..` components) so restore dry-run refuses malicious archives (422). |
| SQL injection | Event filters and repositories use bound parameters; red-team test injects `' OR 1=1 --` into filters and gets zero rows. |
| XSS | Admin/Guard UI escapes all dynamic values with `esc()` (static CSP `script-src 'self'`, external JS only; no inline handlers/eval verified by `api_web_ui_test`). Server JSON payloads are never interpolated into HTML without escaping. |
| Secret leakage | Redaction covers sensitive JSON keys and free text (URL userinfo, Telegram bot tokens, `key=value`/`key: value`). Red-team test runs a runtime with literal webhook secret, RTSP credentials + query token, and a VLM API key env, then asserts none of them appear in `/api/config`, export, `/api/cameras`, health, logs API/file, events, or the diagnostics ZIP. |
| Audit trail | Login/outcomes, config apply/import/export/rollback, alert test/retry, camera test/snapshot, **event snapshot download** (added), clip download, feedback, ack, baseline reset, diagnostics, backup, restore are audited. |
| Transport / headers | Added `X-Permitted-Cross-Domain-Policies: none`, `Cross-Origin-Opener-Policy: same-origin`, `Cross-Origin-Resource-Policy: same-origin` alongside CSP, nosniff, frame-deny, no-referrer, Permissions-Policy, API `Cache-Control: no-store`; no CORS headers. |
| Login throttling | 5 failed logins per username+IP lock for 5 minutes with audit record (existing). |
| Secrets at rest | `secrets.enc` AES-256-GCM, master key env/key file; API never returns stored secret values or channel destination secrets. |

### Remaining security/release-infra items (not code gaps)

- Built-in TLS listener (`--tls-cert`/`--tls-key`) is not compiled because the
  pinned cpp-httplib build has TLS disabled; deploy LAN-only or behind a TLS
  reverse proxy. Configure `secure_cookies` in `ApiContext` when wiring TLS
  termination.
- Windows Authenticode signing and signed MSI build require the WiX toolset and
  release certificate in the release pipeline.
- Formal third-party penetration test / DPIA and legal review remain pre-GA
  owner actions (Section 18.5 / 11.5).
- `SAFE_SENTINEL_DISABLE_AUTH` is intentionally not implemented (no auth bypass
  switch exists in release builds).

## 2. Observability completion

- `GET /api/system/health` now includes `components.system` with process RSS
  (MB), lifetime CPU %, database size and active log size (Windows
  `GetProcessMemoryInfo`/`GetProcessTimes`; Linux `/proc/self/statm`/`stat`),
  alongside database, config, cameras, evidence, alerts, baseline/verification
  components and metrics snapshot.
- `GET /api/system/events?limit=&level=` (admin) returns redacted recent
  `system_events` (crash recovery, disk watermarks, alert failures, snapshot
  failures). The admin **System & Backup** page shows a **System notices**
  table (time/level/component/code/message) and process RSS/CPU in the health
  card; diagnostics bundles now include `system_events.json`.
- Log rotation remains `sentinel.log` via spdlog rotating sink (10 MB × 10 by
  default). `SAFE_SENTINEL_LOG_LEVEL` now overrides the runtime log level
  (`trace|debug|info|warn|error|critical`).
- Diagnostics bundle remains redacted (config, version, health, metrics, event
  metadata, system events, model manifest, last 200 KB logs; no clips/secrets).
- Health/readiness endpoints (`/api/health`, `/api/health/ready`) unchanged for
  liveness/readiness probes; degraded camera state is surfaced via camera
  health, guard notices and system events without marking readiness false for
  camera-only failures.
- Metrics endpoint (`GET /api/metrics`, admin) exposes the full registry
  (camera frames/drops/inference, tracker/rules/events, evidence, alert outbox,
  baseline windows/anomalies/drift/resets, verification requests/verdicts/rate
  limits).

## 3. Packaging and release artifacts

- **Linux (`scripts/package_linux.sh`):** builds `safe-sentinel-<ver>-linux-x64.tar.gz`
  and `.deb`. Layout: `/opt/safe-sentinel/{bin,lib,web,licenses,models,configs,share/doc}`,
  `/etc/safe-sentinel/sentinel.json` (model path rewritten) + `sentinel.env.example`,
  `/var/lib/safe-sentinel`, `/usr/bin/safe-sentinel` and
  `/usr/bin/safe-sentinel-desktop` wrappers, desktop entry + hicolor icon under
  `/usr/share/`, and a hardened systemd unit (`safe-sentinel` user,
  `NoNewPrivileges`, `ProtectSystem=strict`, `ProtectHome`, `PrivateTmp`,
  `ReadWritePaths=/var/lib/safe-sentinel /etc/safe-sentinel`, kernel/cgroup
  restrictions, `AF_INET/AF_INET6/AF_UNIX`). `/opt/safe-sentinel/bin` includes
  `safe-sentinel`, `sentinel-media-child` and `safe-sentinel-desktop` (GTK 3 +
  WebKit2GTK 4.1 system libraries, declared as `.deb` `Recommends`).
  `postinst` creates the user/data dirs/env template, refreshes icon/desktop
  caches when available and prints setup steps; `prerm` stops/disables the
  service; `postrm remove` preserves site data and `purge` removes it. Bundles
  `libonnxruntime.so*` in `/opt/safe-sentinel/lib`.
- **Windows (`scripts/package_windows.ps1` + `packaging/windows/`):** builds
  `safe-sentinel-<ver>-windows-x64.zip` (binaries incl.
  `safe-sentinel-desktop.exe` + `WebView2Loader.dll`, FFmpeg DLLs,
  `onnxruntime.dll`, VC++ runtime DLLs when `VCToolsRedistDir` is available,
  web/licenses/configs/docs, service scripts and WiX template).
  `install-service.ps1` copies to `C:\Program Files\SafeSentinel`, creates
  `C:\ProgramData\SafeSentinel` with a LocalService ACL, writes the initial
  config, generates/persists the first-run setup token in machine env + data
  dir, registers/starts the `SafeSentinel` service as
  `NT AUTHORITY\LocalService`, optionally adds a Private-profile firewall rule,
  creates a Start Menu shortcut to `safe-sentinel-desktop.exe --attach
  "http://127.0.0.1:<Port>/"` (with `--kiosk` when `-Kiosk` is passed), and
  prints instructions. `uninstall-service.ps1` stops desktop instances, removes
  the service/shortcut/install dir and preserves data unless `-RemoveData`.
  `safe-sentinel.wxs` is the WiX MSI template (including
  `DesktopAppShortcut`) for the signed release pipeline.
- **Docker (`Dockerfile`, `docker-compose.yml`, `packaging/docker/entrypoint.sh`):**
  multi-stage build from Ubuntu 24.04; runtime runs as non-root UID 10001,
  copies binaries + bundled ONNX Runtime, seeds config on first start, exposes
  8080, mounts `/data` and `/etc/safe-sentinel`, healthcheck hits `/api/health`.
  Manual CI job builds the image on `workflow_dispatch`.
- **SBOM & license checks (`tools/check_licenses.py`):** verifies required
  license texts and `THIRD_PARTY_NOTICES.md` component coverage, checks
  `Dependencies.cmake` never enables GPL/nonfree FFmpeg, and writes CycloneDX
  1.5 `sbom.cdx.json` (pinned versions/revisions/licenses). CI runs it on both
  platforms and uploads `linux-packages`, `windows-package`, and SBOM artifacts.
- Versioning: package names use the CMake project version; `share/version.txt`
  records version, git SHA and build timestamp; binary `--version` includes
  version + git SHA + build type.

## 4. Performance / soak / chaos

- `scripts/soak_chaos.py` launches `safe-sentinel` with a site config, polls
  `/api/health/ready` and `/api/health`, samples RSS/CPU/DB/log sizes, stops
  cleanly with SIGTERM, and writes a JSON report with health failure counts and
  RSS first/last/min stats. Intended for pre-release 72-hour runs:
  `--duration 259200 --interval 10`.
- `tests/integration/runtime_soak_chaos_test.cpp` is a bounded CI smoke:
  camera enabled on the fixture video + tiny model, health/watch polling, chaos
  via repeated invalid config applies (422, version unchanged) interleaved with
  valid hot reloads (camera stays `streaming`), clean shutdown.
- Existing chaos paths remain covered by tests: media child crash/stall/auth
  recovery, startup recovery of active events/interrupted clips, alert backoff /
  Retry-After / permanent failure, disk watermark skip/purge, invalid config
  apply rollback, and restart persistence.
- Local measurements and tuning notes: `docs/benchmarks/phase7-hardening.md`.

## 5. Documentation set

- `docs/install-guide.md` — packages, service install, Docker, firewall/TLS,
  first-run.
- `docs/operator-quickstart.md` — Guard Co-Pilot and admin console usage.
- `docs/tuning-guide.md` — FPS, detection thresholds, rules, baseline,
  homography, alert noise.
- `docs/backup-restore.md` — backup contents, dry-run validation, offline
  restore, updates/rollback.
- `docs/privacy-notice-template.md` — CCTV monitoring notice draft for legal
  review/localization.
- `docs/support-runbook.md` — diagnostics, common incident playbook, recovery.
- `docs/api-reference.md` — HTTP API v1 reference and security headers.
- `docs/desktop-app.md` — native desktop shell (`safe-sentinel-desktop`) modes,
  bridge protocol, per-user files, packaging and limitations.

## 6. G7 status

Implemented and locally/CI verifiable: security hardening + red-team tests,
observability additions, Linux/Windows/Docker packaging scripts, SBOM/license
checks, soak harness + CI smoke, documentation set, full build/tests/CI.

Release-infra/field steps that require external resources (tracked for release
sign-off): clean-VM install-and-run on Windows 10/11 and Ubuntu 22.04/24.04
fresh images, signed MSI build with WiX/Authenticode certificate, built-in TLS
listener, a real 72-hour soak on reference hardware with pilot RTSP streams,
and legal review of notices/LGPL/OpenH264/codec choice.
