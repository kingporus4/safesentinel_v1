# Phase 5 - Embedded Server, Auth, Config Lifecycle, Web UI

Operational and verification notes for the embedded HTTP server (`src/api/`),
configuration lifecycle (`ConfigService`, `SecretStore`) and vanilla web UI
(`web/`). References: Sections 2.8, 6.14, 6.15, 11.2, 11.4, 15.7 and 18.2 of
`SYSTEM_ARCHITECTURE_AND_PLAN.md`.

## Running the UI

`safe-sentinel run` starts the HTTP server by default on `0.0.0.0:8080`
(`--bind`, `--port`, `SAFE_SENTINEL_BIND_ADDR`, `SAFE_SENTINEL_PORT`).

1. On first start (no admin user exists) the server prints a one-time setup
   token to the console (`SAFE_SENTINEL_SETUP_TOKEN` can pin it for
   automation). `GET /api/setup/status` reports `setup_required: true`.
2. Open `http://<host>:8080/`, enter the setup token, create the administrator
   (password >= 10 characters) and optionally set the site name/timezone.
   `POST /api/setup` is rejected with `409` once any admin exists.
3. Sign in at `/`:
   - `admin` lands in the admin console (all panels);
   - `operator` (guard) is redirected to `/guard` (Guard Co-Pilot). Operators
     cannot access config, users, logs, metrics, backup or diagnostics routes;
   - `viewer` gets read-only dashboard/cameras/preview/events/version.
   Admins can open "Open Guard Mode" from the sidebar to preview `/guard`.

The web root is `--web-root` if added (not exposed as a CLI flag; the runtime
option `RuntimeOptions::web_root` exists for embedding), otherwise it is
detected from `./web`, `<exe-dir>/web`, `<exe-dir>/../web` or the source tree
(`SENTINEL_SOURCE_DIR/web`) during development.

## Authentication, sessions and CSRF

- Passwords: Argon2id (64 MiB, t=3, p=1), min 10 chars, common-password block
  list, cannot equal the username.
- Sessions: 256-bit random token in cookie `safe_sentinel_session`
  (`HttpOnly; SameSite=Strict; Path=/`, plus `Secure` when
  `ApiContext::secure_cookies` is set for a TLS-terminating proxy); only the
  SHA-256 hash is stored in `sessions`; idle timeout 8 h, absolute expiry
  24 h, at most 10 concurrent sessions per user (oldest revoked).
- CSRF: every non-GET/HEAD/OPTIONS request requires `X-CSRF-Token` equal to
  `HMAC-SHA256(csrf_secret, token_hash)` where `csrf_secret` is generated once
  and stored in `settings`. The token is returned by `POST /api/auth/login` and
  `GET /api/auth/me`, and mirrored in the non-HttpOnly `safe_sentinel_csrf`
  cookie; mismatches return `403 csrf_failed`.
- JSON-only: body-parsing endpoints require `Content-Type: application/json`
  (`415 unsupported_media_type` otherwise); bodies are limited to 2 MiB by the
  HTTP server (`413 payload_too_large` with the JSON error model).
- Lockout: 5 failed logins per `username|remote_addr` in a row lock that pair
  for 5 minutes (`429 rate_limited`); unknown users still pay Argon2id time.
- Password reset/role change by an admin revokes the target's sessions; a
  self-service password change revokes all other sessions of that user.
- `audit_log` records `setup.*`, `auth.login`, `auth.login_failed`,
  `auth.logout`, `auth.password_change`, `user.create/update/delete`,
  `config.apply/rollback/import/export`, `camera.test/snapshot`,
  `event.feedback/ack/clip_download`, `alert.test/retry`, `baseline.reset`,
  `system.diagnostics/backup/restore`.
- Session cookies are `Secure` only when `secure_cookies` is enabled; this
  build has no built-in TLS listener (cpp-httplib is compiled without a TLS
  backend). Put the LAN UI behind a TLS reverse proxy if transport encryption
  is required, and do not expose the port to the internet.

## Secrets

`core::SecretStore` manages `data/secrets.enc` (JSON map of name ->
AES-256-GCM nonce/ciphertext, hex encoded). The master key comes from
`SAFE_SENTINEL_MASTER_KEY` (64 hex chars or base64 of 32 bytes) or a generated
`secrets.key` file (0600 best effort). Environment names referenced by the
config (`*_env`) resolve process environment first, then `secrets.enc`.
Secrets are redacted with `***REDACTED***` in API responses, exports,
diagnostics and history payloads; `ConfigService` restores redacted markers
from the current effective configuration on draft save/apply so an untouched
secret survives a UI round-trip.

## Configuration lifecycle and hot reload

`ConfigService` keeps the effective document, a draft
(`data/configs/draft.json`, unredacted, 0600), versioned snapshots
(`data/configs/history/v<N>.json`) and redacted `config_history` rows plus
`configs/active.json`.

- `POST /api/config/validate` returns `{ok, errors:[{path, code, message}],
  warnings:[...]}` for schema, semantic and runtime-level checks.
- `PUT /api/config/draft` saves without validating; `DELETE` discards.
- `POST /api/config/apply` (body or saved draft) validates, hot-reloads the
  running node and only then persists the config file, snapshots, history row
  and incremented `config_version` (`422` with the error list on failure; the
  runtime and files stay untouched).
- `POST /api/config/rollback/{version}` re-applies a previous version as a new
  version (`source: "rollback"`); unredacted snapshot files are preferred,
  falling back to the redacted history payload with secret restoration.
- `POST /api/config/import` / `GET /api/config/export` (redacted download) and
  `GET /api/schemas/site-config`.

Hot reload in `Runtime::apply_config`:

1. Parses runtime, evidence, alert and per-camera vision configs; stages any
   missing detector model and inference service (validating SHA-256 and IO
   contracts) without mutating running state.
2. Reconfigures existing `CameraRunner`s in place (new pipeline config,
   inference service pointer and site timezone are applied at the top of the
   camera loop; the media child keeps running) when stream fields
   (`url`, `url_env`, `transport`, width/height, stall timeout, backoff) did
   not change; restarts the runner only when stream fields changed; starts and
   stops runners for added/removed or disabled cameras.
3. Reconfigures evidence camera contexts (an unchanged context keeps its
   pre-roll ring buffer; removed cameras release theirs) and atomically swaps
   alert channels, schedules, bindings and site metadata.
4. Prunes inference services/models no longer referenced and updates the
   stored runtime config.

## Endpoints

All endpoints follow the Section 18.2 list with the JSON error model
`{"ok":false,"error":{"code","message"}}` (config validation failures use
`{"ok":false,"errors":[...],"warnings":[...]}` with HTTP 422). Highlights:

- Health: `GET /api/health`, `GET /api/health/ready` (`{ready, checks}`).
- Auth/users: `/api/setup/status`, `/api/setup`, `/api/auth/login|logout|me|password`,
  `/api/users` CRUD.
- Config: `/api/config` (+ draft/validate/apply/history/rollback/export/import),
  `/api/schemas/site-config`.
- Cameras: `GET /api/cameras` (never exposes stream URLs),
  `POST /api/cameras/test` (returns JPEG base64), `POST /api/cameras/{id}/snapshot`
  (JPEG through the isolated media child), `GET /api/cameras/{id}/preview.jpg`
  (annotated zones + track boxes, rendered only while requested, <= 3 FPS),
  `GET /api/cameras/{id}/health`.
- Events: `GET /api/events` (filters: camera, zone, rule, severity, status,
  event_state, operator_status, from, to; pagination), `/api/events/stats`,
  `GET /api/events/{id}`, `POST /api/events/{id}/feedback`,
  `POST /api/events/{id}/ack` (`checked` -> confirmed, `authorized`),
  `GET /api/events/{id}/snapshot`, `GET /api/events/{id}/clip` (HTTP Range /
  206 supported; ID-locked path lookup under `data/clips`, download audited).
- Guard: `GET /api/guard/overview`, `GET /api/guard/shift-summary`
  (operator+; plain-language titles/explanations, no track ids/z-scores/model
  names; audit fallback window last 12 h when no `site.shifts` configured).
- Alerts: `GET /api/alerts/outbox`, `POST /api/alerts/test`,
  `POST /api/alerts/{id}/retry`.
- Baseline placeholders: `GET /api/baseline/coverage`, `POST /api/baseline/reset`.
- System: `GET /api/system/health`, `/api/metrics`, `/api/system/logs`,
  `/api/system/version`, `GET /api/system/diagnostics` (redacted config, health,
  metrics, last 100 event metadata, models, log tail; store-only ZIP),
  `POST /api/system/backup` (online SQLite backup + redacted config + model
  manifest ZIP, also saved under `data/backup/`), `POST /api/system/restore`
  (dry-run archive validation by default; live restore returns `409`).

## Web UI

`web/` is plain HTML5/CSS/ES2020 with no build step and no external assets
(CSP `script-src 'self'`, `img-src 'self' data: blob:`, `media-src 'self'
blob:`); all event handlers are attached from external scripts.

**Guard Co-Pilot (`/guard`)** polls `/api/guard/overview` every 3 s:

- quiet green "All Clear — Watching N cameras" state with the current shift;
- plain-language cards (e.g. "Person near Loading Bay 2 (2:44 AM)") with a
  "Why this alert?" sentence, snapshot, and when ready a muted auto-play clip
  preview (duration `runtime.guard_ui.clip_preview_seconds`) with replay and
  unmute buttons; while the clip is pending the snapshot stays visible with
  "Clip ready in a few seconds…" and the video replaces it in place once ready;
- big "Checked / Handled" and "Authorized / Ignore" buttons (reason presets:
  Driver has permission, Scheduled maintenance, Known staff, Other + note);
  keyboard `A` marks checked;
- soft two-tone Web Audio chime for new alerts after "Enable sound" (volume
  `runtime.guard_ui.chime_volume`, capped);
- amber plain notices from the overview (camera offline, storage warning);
- "End shift / Handover" builds a 3-5 line summary from
  `/api/guard/shift-summary` with copy and print actions.

**Admin console (`/`, admin/viewer)** — sidebar pages: Dashboard, Cameras
(monitor + test connection + snapshot), Live Preview, Events (filters, detail,
video playback, verdicts), Zones, Masks & Rules (canvas editor with snapshot
background, aspect-ratio letterbox mapping, click-to-add polygons, vertex drag,
right-click vertex delete, undo, direction arrows, privacy mask toggles, rule
template builder), Cameras & Streams, Schedules, Alert Channels & Outbox,
Advanced JSON, Users, System & Backup, Version & Licenses. Configuration pages
share the draft toolbar (Undo, Save draft, Validate, Apply changes, Discard
draft) and show validation errors with JSON paths.

## Verification

Automated (local + CI):

- `core_secrets_test`, `store_auth_repo_test`, `store_config_repo_test`,
  store EventRepo/AlertRepo extensions;
- `api_auth_service_test`, `api_config_service_test`,
  `api_guard_presenter_test`, `api_zip_archive_test`,
  `app_cli_web_options_test`;
- `api_auth_config_test`: setup/login/logout flow, cookies/CSRF/content-type/
  payload-limit enforcement, RBAC, lockout, user management and password
  flows, config draft/validate/apply/rollback/import/export with redaction,
  hot reload enabling/reconfiguring/disabling a simulated camera and preview
  publication;
- `api_media_system_test`: events filters/pagination/stats, feedback/ack,
  snapshot + clip Range streaming, Guard overview/ack/shift summary, alert
  outbox/test/retry, camera test/snapshot/preview and baseline placeholders,
  system health/logs/version, diagnostics ZIP, backup ZIP and restore dry-run;
- `api_web_ui_test`: static assets served with security headers and without
  external dependencies or inline handlers.

Manual browser smoke (recommended before G5 sign-off):

1. Run `safe-sentinel --config configs/sentinel.json --data-dir data` with a
   simulated camera (`stream.url` pointing at the fixture MP4 or the local RTSP
   rig) and the tiny/D-FINE model available.
2. Complete the setup wizard; confirm the admin console loads and create a
   second `operator` user under Users.
3. Under Zones, Masks & Rules draw a zone, a privacy mask and a direction
   arrow, build a `zone_presence` rule, then Validate and Apply; confirm the
   config version increments and the camera keeps streaming (hot reload).
4. In Live Preview confirm the annotated preview appears within a few seconds.
5. In Events confirm the simulated event shows snapshot and clip (play/seek),
   submit a verdict.
6. In a private window sign in as the operator: confirm redirect to `/guard`,
   the calm All Clear screen, a new alert card with chime (after Enable sound),
   Checked/Authorized actions persisting and removing the card, and the
   handover summary copy/print.

Known limitations: baseline views/reset were placeholders in Phase 5 and are
now implemented by the Phase 6 baseline layer (see
`docs/phase6-baseline-and-verification.md`); no built-in TLS listener,
`--diagnostics` CLI still exits `3`, and automated browser tests (Playwright)
are not part of this phase.
