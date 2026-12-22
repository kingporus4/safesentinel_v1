# Guided Setup, Live Overview, and Alert Popups

This document describes the first-run watchman/client experience added after
Phase 7 hardening:

## 1. Guided Setup (admin only)

Open **Configuration → Guided Setup** from the admin console, or it opens
automatically after first-run legal/admin creation (`POST /api/setup` redirects
admins to `#setup`). The wizard walks through five plain-language steps:

1. **Connect stream** — paste an RTSP URL or recorded file path, give the camera
   a name, press **Test stream** to see a snapshot (advanced transport/size
   collapsed), then Next.
2. **Draw work area (Wrong Place)** — draw a polygon (`Draw area`), drag a box
   (`Draw box`), use `Whole view`, drag corners, drag an edge dot to add a
   corner, right-click a corner to remove it, undo/redo/clear; optionally draw
   an **Allowed direction** arrow for wrong-way watches; name the area.
3. **What to watch (Wrong Moment)** — **Anything that moves** (`*`, all model
   classes) is the default; also People / Vehicles / choose classes. Event
   presets: appears, stays too long, vehicle parked, too many gather, moving the
   wrong way. Sensitivity: Quick / Balanced / Strict (maps to persistence,
   cooldown, min confidence). Optional **Keep alerting while it is still there**
   (default on) creates a fresh clip + popup every clip length while matched.
4. **When to watch (Wrong Time)** — All the time (24/7), At night
   (22:00–05:30), Outside working hours (18:00–06:00), or Custom days & hours
   (day chips + start/end, overnight supported). Time zone comes from
   `site.timezone`; a normal schedule object is written to the config.
5. **Clip & start** — clip length 5/10/15/20 seconds (default 10; writes
   `runtime.evidence.pre_seconds/post_seconds/max_clip_seconds` = 5/5/10 for a
   10 s clip around each detection), soft sound toggle, optional alert channel
   selections, plain review, then **Start watching** applies the draft/config
   atomically via `/api/config/apply`. The success screen links to Live
   Overview and Add another watch.

The wizard keeps the existing advanced editors (Zones, Masks & Rules) available
for power users; skipping goes to the dashboard.

### Class-agnostic rules

Rules accept `target_classes: ["*"]`. Runtime rule parsing expands `*` to all
classes in the camera model's `class_map`; evaluator `class_in_set` also treats
`*` as any class. Semantic validation does not warn for `*`. Baselines profile
all expanded classes. Guard/notification cards derive the plain detected label
from event subjects, falling back to "Activity" for zone-level rules.

### Repeated clips for continuous presence

Rules may set `max_event_seconds` (schema: 0–86400, 0 = off). While a rule stays
matched and the active event reaches that age, `RuleEngine` emits `closed` for
the current event and immediately `confirmed` for a fresh event id (no cooldown
suppression). Each fresh event gets its own snapshot + clip + popup. The wizard
sets `max_event_seconds = clip_seconds` when "Keep alerting while it is still
there" is on.

### Event metadata

`CameraRunner` now writes `events.subjects_json` as an array of detected tracks:
`track_id`, `class`, `class_name`, `confidence`, `anchor`, `speed_norm`, and
(inside the event zone) `dwell_seconds`/`inside`. Alert cards include a plain
`detected` label (e.g., `Person`, `Car`, `Activity`).

## 2. Live Overview (`/live`)

`GET /live` (viewer+ after sign-in) is a client-friendly page with no technical
configuration:

- Header: site name, status pill (`All quiet · N of M cameras online` or
  `N alerts need attention`), clock, Sound on/off, Guard mode link, Admin
  console link (admin only), Sign out.
- Camera grid: live annotated preview images (`/api/cameras/{id}/preview.jpg`
  polled continuously while the page is open), friendly camera/zone names,
  simple `Live`/offline state.
- **Happening now**: active unreviewed alerts (last 24 h) with snapshot
  thumbnail, plain title, detected object, time, click to open detail.
- **Recent activity**: last 10 events (any state) with plain titles and status
  labels.
- Alert detail modal: snapshot immediately, clip autoplays once ready (polled
  in place, no page reload), plain Detected/Where/When/Duration/Status info,
  plain "Why this alert" sentence and one-tap **Checked / Handled** /
  **Authorized / Ignore** actions for operator/admin roles. Viewer role sees
  read-only detail. No raw JSON/config/rule-id noise is shown in the main view.

APIs:
- `GET /api/live/overview` (viewer+) — same shape as Guard overview plus
  `camera_list[{id,name,state,zones}]` and `recent_events[]` (plain cards).
- `GET /api/notifications` (viewer+) — `{alerts:[plain cards], count,
  server_time_utc}` for new-alert polling.

## 3. Non-blocking alert popups

`web/alert-center.js` + `alert-center.css` are loaded on the admin console
(`/`) and Live Overview (`/live`); Guard has its own full-screen alert card and
keeps native notifications. The center polls `/api/notifications` every 2.5 s:

- First successful poll marks existing alerts as seen (no popup storm).
- New alerts slide into a fixed bottom-right micro-card stack (max 4 visible):
  severity, time, plain title, `Camera · Detected: X`, snapshot right away,
  then a looping muted clip as soon as the clip is ready, plain why sentence,
  **View**, **Checked**, **Authorized** (operator/admin only), dismiss.
- Cards never navigate/reload/pause the live camera previews; View opens the
  event in `/live#event=<id>`.
- New alerts also call the desktop bridge (`SafeSentinelDesktop.notifyAlert`)
  so the native Windows tray balloon / Linux desktop notification is raised
  (existing 1.5 s debounce / 15 s per-event dedup; suppressed while foreground
  by the native shell where applicable). `desktop-bridge.js` is now loaded on
  `/`, `/live`, and `/guard`.
- Soft chime respects the shared Sound setting; the Live page has a header
  Sound On/Off toggle (stored in `localStorage` `ss_alert_sound`).

## 4. Example clip run

For a local one-clip trial, the earlier generated `configs/my-clip.json` works
with repeated 10-second clips if the rule includes `max_event_seconds: 10` and
`runtime.evidence` is pre 5 / post 5 / max 10. The Guided Setup wizard writes
both automatically.
