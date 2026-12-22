# Safe Sentinel Operator Quickstart

Safe Sentinel watches existing CCTV/RTSP sub-streams read-only and raises
plain-language alerts when deterministic rules or the statistical baseline see
something unusual ("wrong time, wrong place, wrong moment").

## Sign in

- Admins open the admin console at `/`; after first-run setup admins go through
  the **Guided Setup** wizard (connect stream -> draw area -> what to watch ->
  when -> clip & start). Operators are taken directly to the Guard Co-Pilot at
  `/guard`; viewers get read-only admin views.
- **Live Overview** (`/live`, all signed-in roles) is the simple client/watchman
  screen: live camera tiles, calm status, active alerts and recent activity,
  with plain alert details and one-tap Checked / Authorized. New alerts also
  appear as non-blocking micro popups (snapshot then 10-second clip) on Admin
  and Live pages while camera views keep running.
- First run requires the one-time setup token (console/journal output or
  `SAFE_SENTINEL_SETUP_TOKEN`).

## Guard Co-Pilot (`/guard`, operators)

- **All Clear** means no unreviewed alerts in the last 24 hours; camera/storage
  notices appear as calm amber banners.
- Alert cards show a plain title ("Person near Loading Bay 2 (10:30 AM)"), a
  one-sentence explanation, snapshot/clip evidence, and two big actions:
  - **Checked / Handled** (`A` shortcut): review the clip and mark it handled
    (recorded as confirmed) with an optional reason preset/note.
  - **Authorized / Ignore**: activity was expected (recorded as authorized).
- Enable sound once per browser for the soft chime; clip previews autoplay
  muted and fall back to the snapshot. If a clip is still being assembled the
  card shows "Clip ready in a few seconds" and updates in place.
- **End shift / Handover** opens a plain summary (counts, unresolved items,
  per-rule totals) with copy/print for the next guard.

## Admin console (`/`, admins/viewers)

- **Dashboard:** cameras online, unreviewed events, baseline coverage, outbox
  pending, 7-day event trend, camera health, recent events.
- **Cameras:** health, connection test against a new RTSP/video URL, snapshot.
- **Live Preview:** annotated low-FPS preview with zones and track overlays.
- **Events:** filter by camera/severity/status/date; detail shows snapshot,
  video player, metrics/reason, AI verification badge, operator verdict and
  feedback history.
- **Baseline:** per-zone/class warm-up progress ("day 3 / 7"), sample/bucket
  counts, recent baseline anomalies and scoped reset controls. Profiles are
  silent while warming up (7 days and min samples); only deterministic rules
  alert during warm-up.
- **Configuration** (admins): everything edits a draft; Validate -> Apply is
  atomic with rollback history. Pages: Zones/Masks/Rules canvas editor, Cameras
  & Streams, Schedules, Alert Channels & Outbox, Advanced JSON (schema
  download/import/export/rollback).
- **Users:** create admin/operator/viewer accounts, reset passwords (revokes
  other sessions), delete users.
- **System & Backup:** health (including process RSS/CPU), system notices,
  logs, metrics, config history/rollback, redacted diagnostics bundle,
  online SQLite backup, restore dry-run validation.
- **Version & Licenses:** build/version, active model checksum prefix, license
  summary.

## Alert channels

- **Telegram:** bot token + chat id from environment/secret store; snapshot
  attachment optional; quiet-hours schedule optional.
- **Webhook:** JSON event payload signed with HMAC-SHA256
  (`X-SafeSentinel-Timestamp`, `X-SafeSentinel-Signature`); snapshot base64 off
  by default; optional clip follow-up.
- Use **Test send** on the channels page and watch the outbox for retries;
  permanent failures are marked and surfaced in system notices.

## Optional VLM verification

Disabled by default (`verification.mode: "off"`). When configured with an
OpenAI-compatible endpoint, `async` keeps alerts immediate and attaches a
verified/rejected/unverified badge afterwards; `gated` holds alerts up to
`max_wait_ms` and fails open (alert still sent, marked `unverified`) on
timeout, endpoint absence, errors or rate limits. No footage is sent anywhere
unless a channel or VLM endpoint is explicitly configured.
