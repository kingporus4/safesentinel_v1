# Safe Sentinel HTTP API Reference (v1)

All API routes except `/api/health`, `/api/health/ready`, `/api/setup/status`,
`/api/setup` (bootstrap) and `/api/auth/login` require an authenticated session
cookie. Responses are JSON with `Content-Type: application/json; charset=utf-8`
and `Cache-Control: no-store`. Errors use:

```json
{"ok": false, "error": {"code": "validation_error", "message": "..."}}
```

Common status codes: 400 invalid argument, 401 unauthorized, 403 forbidden /
`csrf_failed`, 404 not found, 409 conflict, 413 payload too large, 415
unsupported media type, 422 validation error, 429 rate limited, 5xx internal.

## Authentication and sessions

- Session cookie `safe_sentinel_session` (HttpOnly, SameSite=Strict, Path=/,
  8 h idle / 24 h absolute); CSRF cookie `safe_sentinel_csrf` (HttpOnly) plus
  request header `X-CSRF-Token` equal to the CSRF token returned by login/me
  for every non-GET API call (double-submit cookie required).
- State-changing JSON routes require `Content-Type: application/json`.
- Roles: `admin` > `operator` (Guard; API role string `"operator"`) >
  `viewer`.

| Method | Path | Role | Purpose |
|---|---|---|---|
| POST | `/api/setup` | setup token | Create first admin (`token`, `username`, `password`, optional `site_name`, `timezone`) |
| GET | `/api/setup/status` | none | `{setup_required, version}` |
| POST | `/api/auth/login` | none | `{username, password}` -> sets cookies, returns `csrf_token` and user |
| POST | `/api/auth/logout` | viewer+ CSRF | Revoke current session |
| GET | `/api/auth/me` | viewer+ | Current user, CSRF token, site name/timezone, version |
| POST | `/api/auth/password` | viewer+ CSRF | Change own password (`current_password`, `new_password`); revokes other sessions |

## Users (admin)

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/users` | List users |
| POST | `/api/users` | Create (`username`, `password`, `role`) |
| PATCH | `/api/users/{id}` | Update `role` and/or `password` |
| DELETE | `/api/users/{id}` | Delete user (cascades sessions) |

## Configuration (admin)

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/config` | Effective redacted config + version |
| GET/PUT/DELETE | `/api/config/draft` | Saved draft (redacted on GET; unredacted 0600 on disk) |
| POST | `/api/config/validate` | Schema + semantic + runtime validation report; accepts raw config or draft |
| POST | `/api/config/apply` | Atomic hot reload; increments `config_version`, writes history; returns report |
| GET | `/api/config/history` | Versions (no config payload) |
| POST | `/api/config/rollback/{version}` | Roll back as a new version |
| GET | `/api/config/export` | Redacted config download (audited) |
| POST | `/api/config/import` | Import config (redacted markers restore current secrets) |
| GET | `/api/schemas/site-config` | Embedded JSON Schema |

## Cameras (admin for test/capture; viewer+ for list/preview/health)

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/cameras` | List cameras (never returns literal stream URLs; `{transport, analysis_width, analysis_height, url_env, has_url}`) |
| POST | `/api/cameras/test` | Test `{url, transport?, width?, height?, timeout_seconds?}` via isolated media child; returns `{ok, width, height, snapshot_base64}` or error |
| POST | `/api/cameras/{id}/snapshot` | Capture JPEG snapshot (audited) |
| GET | `/api/cameras/{id}/preview.jpg` | Latest annotated preview JPEG (404 until requested/rendered) |
| GET | `/api/cameras/{id}/health` | Latest health row |

## Events and Guard Co-Pilot

| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/events` | viewer+ | Filters: `camera`/`camera_id`, `zone`/`zone_id`, `rule`/`rule_id`, `severity`, `status` (`active|closed|unreviewed|confirmed|false_positive|authorized|uncertain|all`), `from`, `to`, `limit` (1–200), `offset`; returns `{events,total,limit,offset}` |
| GET | `/api/events/stats?days=7` | viewer+ | `{total, active, unreviewed, since_days, by_severity, by_rule, by_day}` |
| GET | `/api/events/{id}` | viewer+ | Full event payload + feedback + `verification` |
| POST | `/api/events/{id}/feedback` | operator+ CSRF | `{verdict: confirmed|false_positive|authorized|uncertain, note?}` |
| POST | `/api/events/{id}/ack` | operator+ CSRF | `{action: checked|authorized, reason_code?, note?}` |
| GET | `/api/events/{id}/snapshot` | viewer+ | JPEG snapshot (id-locked under `snapshots/`, audited) |
| GET | `/api/events/{id}/clip` | viewer+ | Clip stream/download with Range/206 support (audited) |
| GET | `/api/notifications` | viewer+ | Plain new-alert cards for the global alert popup (`{alerts:[{event_id,title,detected,subtitle,why,severity,has_snapshot,has_clip,snapshot_url,clip_url,...}],count,server_time_utc}`) |
| GET | `/api/live/overview` | viewer+ | Client-friendly overview: `site_name, cameras{total,online,offline}, camera_list[{id,name,state,zones}], notices, all_clear, unresolved_count, alerts[], recent_events[]` |
| GET | `/api/guard/overview` | operator+ | All-clear state, plain alert cards, notices, `guard_ui` settings |
| GET | `/api/guard/shift-summary` | operator+ | Current/previous shift counts and unresolved items |

## Alerts, baseline, system

| Method | Path | Role | Purpose |
|---|---|---|---|
| GET | `/api/alerts/outbox` | admin | Outbox rows (`status`, `channel`, `limit` filters) |
| POST | `/api/alerts/test` | admin CSRF | `{channel_id}` -> `{ok, status, http_status, error}` |
| POST | `/api/alerts/{id}/retry` | admin CSRF | Requeue failed/pending alert |
| GET | `/api/baseline/coverage` | viewer+ | Enabled, warm-up/coverage entries per camera/zone/class, summary, ratios |
| POST | `/api/baseline/reset` | admin CSRF | `{scope: all|camera|zone, camera_id?, zone_id?}`; audited |
| GET | `/api/health` | none | Liveness (`status`, `version`, `uptime_s`, `time_utc`) |
| GET | `/api/health/ready` | none | Readiness checks (database, config, http) |
| GET | `/api/system/health` | viewer+ | Component states, process RSS/CPU, DB/log sizes, metrics snapshot |
| GET | `/api/metrics` | admin | Full metrics registry JSON |
| GET | `/api/system/events` | admin | Recent `system_events` (`limit`, `level` filters, redacted detail) |
| GET | `/api/system/logs` | admin | Tail JSON log lines (`limit`, `level`) |
| GET | `/api/system/diagnostics` | admin | Redacted diagnostics ZIP (no clips/secrets) |
| POST | `/api/system/backup` | admin CSRF | Online SQLite backup -> store-only ZIP (redacted config; saved under `backup/`) |
| POST | `/api/system/restore` | admin CSRF | Raw zip body; `dry_run` default true validates safe entries + SQLite header + config; live restore returns 409 |
| GET | `/api/system/version` | viewer+ | Version/build/site/model/licenses |

## Security headers

All responses include `X-Content-Type-Options: nosniff`,
`X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`, restrictive CSP
(`default-src 'self'; img-src 'self' data: blob:; media-src 'self' blob:;
style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self';
frame-ancestors 'none'; base-uri 'self'; form-action 'self'`),
`Permissions-Policy: camera=(), microphone=(), geolocation=()`,
`X-Permitted-Cross-Domain-Policies: none`, `Cross-Origin-Opener-Policy:
same-origin`, `Cross-Origin-Resource-Policy: same-origin`; no CORS headers are
emitted.

## Rule and clip notes

- `target_classes: ["*"]` means **any object class** in the camera model's
  `class_map` (expanded at rule parse time; semantic validation accepts `*`).
- `max_event_seconds` (0–86400, optional) rotates a continuously active rule
  event: at the interval it emits `closed` for the current event and a fresh
  `confirmed` event with a new id, producing a new snapshot + clip + popup
  without waiting for cooldown. The Guided Setup wizard enables it by default
  so continuous presence produces fresh 10-second clips.
- `events.subjects_json` is an array of detected tracks with `track_id`,
  `class`/`class_name`, `confidence`, `anchor`, `speed_norm`, and zone dwell
  metadata; alert/notification cards expose a plain `detected` summary.
- Example config default evidence is 5 s pre / 5 s post / 10 s max clip; the
  wizard writes equivalent values for its selected clip length.
- Built-in `/live` page (viewer+) is the client-facing overview with live
  camera tiles and plain alert detail; `/guard` remains the operator Co-Pilot.
