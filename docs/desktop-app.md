# Safe Sentinel Desktop App

`safe-sentinel-desktop` is the native desktop shell for Safe Sentinel. It hosts
the same local web UI (admin console and Guard Co-Pilot) in a dedicated
application window instead of a browser tab, without changing the embedded
HTTP server, authentication, or API.

- **Windows:** Win32 window + Microsoft Edge WebView2 (Evergreen Runtime).
- **Linux:** GTK 3 window + WebKit2GTK 4.1 (distribution libraries).

The shell is built by default (`SENTINEL_BUILD_DESKTOP=ON`) and packaged as
`bin/safe-sentinel-desktop.exe` on Windows and
`/opt/safe-sentinel/bin/safe-sentinel-desktop` on Linux.

## Modes

### Embedded engine (default)

Running `safe-sentinel-desktop` with no `--attach` starts the Safe Sentinel
runtime inside the desktop process on `127.0.0.1` with an ephemeral HTTP port
and points the window at it. Monitoring continues for as long as the desktop
process runs.

- First run seeds the site configuration from `configs/sentinel.example.json`
  (relative model paths resolved to absolute paths), stores the site state in
  the per-user directory, and shows a **Safe Sentinel - First-run setup** dialog
  with the one-time setup token. The token is also filled into the setup form
  automatically.
- `--config <path>` and `--data-dir <path>` override the per-user defaults.
- `--kiosk` starts the main window in fullscreen kiosk mode.

### Attach to an existing server (`--attach`)

```text
safe-sentinel-desktop --attach http://192.168.1.20:8080/
safe-sentinel-desktop --attach https://sentinel.example.local:8443/ --kiosk
```

`--attach <url>` skips the embedded engine and points the window at an existing
Safe Sentinel server (for example the Windows service or the Linux
`safe-sentinel` systemd unit). The setup token, if still needed, is read from:

- `SAFE_SENTINEL_SETUP_TOKEN` environment variable, then
- `C:\ProgramData\SafeSentinel\setup-token.txt` (Windows), or
- `/var/lib/safe-sentinel/setup-token.txt` (Linux).

## Command line

```text
safe-sentinel-desktop [options]

  --config <path>        Embedded mode: site configuration file
  --data-dir <path>      Embedded mode: data directory (DB, logs, clips)
  --attach <url>         Attach to an existing http:// or https:// server
  --kiosk                Start in fullscreen kiosk mode
  --version              Print version information and exit
  -h, --help             Show help and exit
```

Exit codes match `safe-sentinel`: `0` success, `1` invalid/unreadable
configuration, `2` usage error, `3` command unavailable in the desktop binary
(`--validate-config`, `--simulate-video`, `--diagnostics` live in
`safe-sentinel`), `4` startup failure, `70` unexpected fatal error. On Windows
help/version/errors are shown in message boxes (GUI subsystem); on Linux they
are printed to stdout/stderr.

## Per-user files

### Windows

| Path | Purpose |
|---|---|
| `%LOCALAPPDATA%\SafeSentinel\sentinel.json` | Embedded-mode site config (seeded on first run) |
| `%LOCALAPPDATA%\SafeSentinel\data\` | Embedded-mode DB, logs, snapshots, clips |
| `%LOCALAPPDATA%\SafeSentinel\desktop.json` | Main window position/size/maximized state |
| `%LOCALAPPDATA%\SafeSentinel\webview2\` | WebView2 user-data folder |
| `%ProgramData%\SafeSentinel\setup-token.txt` | Service install first-run token (used by `--attach`) |

Web assets are located relative to the executable (`web/` next to `bin/` or in
the package root) or the working directory; config seeding looks for
`configs/sentinel.example.json` in the same places. When no per-user config
exists and the example is found, the model paths are resolved against the
working directory, data directory, executable location and package layout.

### Linux

`$XDG_DATA_HOME/SafeSentinel` (default `~/.local/share/SafeSentinel`):

| Path | Purpose |
|---|---|
| `sentinel.json` | Embedded-mode site config (seeded on first run) |
| `data/` | Embedded-mode DB, logs, snapshots, clips |
| `desktop.json` | Main window position/size/maximized state |
| `webkit/` | WebKitGTK website data |
| `webkit-cache/` | WebKitGTK cache |
| `cookies.sqlite` | Persistent session cookies |

The Linux desktop shell resolves `web/` and `configs/` from the executable
(`/opt/safe-sentinel/bin` -> `/opt/safe-sentinel/web`), the working directory or
the source tree (development builds).

## Window behavior

| Feature | Windows (WebView2) | Linux (WebKitGTK 4.1) |
|---|---|---|
| Single instance | Named mutex; second launch activates the running window | GtkApplication (`org.safesentinel.Desktop`) single instance |
| Close button | Hides to the notification-area tray; monitoring continues | Quits the app and stops the embedded engine (no tray on Linux) |
| Tray / app menu | Open Safe Sentinel, Open Guard Mode, Kiosk mode (F11), Quit | Application actions (`app.guard` via notification click); no tray icon |
| Kiosk mode | `--kiosk`, `F11` toggle, `Esc` exits; borderless topmost fullscreen on the nearest monitor, placement restored on exit | `--kiosk`, `F11` toggle, `Esc` exits; undecorated fullscreen, decoration restored on exit |
| Alerts when unfocused | Tray balloon: `Safe Sentinel - <Severity> alert` + `title - camera`; click opens Guard window | Desktop notification (`GNotification`, default action opens Guard window) |
| Debounce / dedup | 1.5 s debounce, 15 s dedup per `event_id` | Same |
| Same-origin `window.open` / `target=_blank` | Opens a new app window | Opens a new app window using a related WebKit view |
| External links (`http`, `https`, `mailto`) | Default system browser / mail client | Default system handler |
| Downloads | Saved to the user's Downloads folder with sanitized, collision-free names (`name (N).ext`) | Same (`$XDG_DOWNLOAD_DIR` -> `~/Downloads` -> temp dir) |
| Permissions (camera, mic, geolocation, notifications, ...) | Automatically denied | Automatically denied |
| Web process / renderer failure | WebView2 process failure: restarts the control (browser process) or reloads the page | `web-process-terminated`: reloads the page |
| DevTools | Enabled when `SAFE_SENTINEL_DESKTOP_DEVTOOLS=1` | Enabled when `SAFE_SENTINEL_DESKTOP_DEVTOOLS=1` |
| Web engine switches | Background/occlusion timer throttling disabled; autoplay allowed without a user gesture | WebKitGTK defaults (no extra engine switches) |
| Initial window | 1440x900, minimum 900x600, DPI-scaled, saved geometry | 1440x900, minimum 900x600, saved geometry |
| Window title | Follows the page title (`Safe Sentinel` until loaded) | Follows the page title (`Safe Sentinel` until loaded) |

If the initial page fails to load, the host shows one warning dialog and lets
the web engine display its error page. In `--attach` mode the dialog tells the
operator to check the service; in embedded mode it suggests restarting Safe
Sentinel.

## Native notifications bridge

`web/desktop-bridge.js` exposes a tiny API to the web UI:

```js
window.SafeSentinelDesktop.available       // true inside a desktop shell
window.SafeSentinelDesktop.notifyAlert(alert)
```

- Outside a desktop shell all calls are harmless no-ops (normal browser use is
  unaffected).
- `notifyAlert` requires an `event_id`; `title` defaults to `"New alert"`,
  `camera` comes from `alert.camera_name || alert.subtitle`, and `severity`
  defaults to `"alert"`. Inputs are stringified and truncated to 192/200/200/40
  characters.
- Transport:
  - Windows: `window.chrome.webview.postMessage({type: 'notify', event_id, title, camera, severity})`.
  - Linux: `window.webkit.messageHandlers.safeSentinel.postMessage(JSON.stringify(message))`
    (the host registers the script message handler named `safeSentinel`).
- The Guard Co-Pilot page (`guard.js`) calls `notifyAlert` only for newly seen
  (unseen) alerts after the initial load, right after its own Web Audio chime;
  if the desktop engine is unavailable (for example a page opened in a normal
  browser) the call is skipped.
- Host handling is strict: the message must be a JSON object with
  `type == "notify"`; unknown fields/types are ignored. Notifications are
  suppressed while any app window is active/foreground. This is a one-way
  channel: there is no reply or privileged command surface for the page.

## Security notes

- The page is served from the local Safe Sentinel HTTP server on loopback
  (embedded mode) or the configured `--attach` origin. No remote content is
  loaded into the app window.
- The web UI keeps its `Content-Security-Policy` (`script-src 'self'`); the
  desktop shell injects no inline scripts. Setup-token autofill is performed by
  the host through script evaluation after navigation completes.
- The bridge exposes no filesystem/OS APIs; downloads use the host's normal
  download handler and require a user action on the page.
- DevTools are disabled unless the operator explicitly sets
  `SAFE_SENTINEL_DESKTOP_DEVTOOLS=1` (or `y`/`Y`) in the environment.
- Windows WebView2 Runtime is a machine prerequisite (Evergreen, not bundled).
  Linux packages declare GTK 3 and WebKit2GTK 4.1 as `Recommends`; headless
  installs do not need them. See `THIRD_PARTY_NOTICES.md`.

## Building

- The shell is controlled by `-DSENTINEL_BUILD_DESKTOP=ON|OFF` (default `ON`).
- **Windows:** `safe-sentinel-desktop` links `sentinel::app` plus Win32/GDI/
  shell/OLE/DWM libraries and uses the vendored WebView2 SDK under
  `third_party/webview2/`. The build stages `WebView2Loader.dll` next to the
  executable. Build with `cmake --preset windows-msvc-release` or
  `windows-mingw-release`.
- **Linux:** requires `pkg-config`, `libgtk-3-dev`, `libwebkit2gtk-4.1-dev`
  (Ubuntu 24.04 package names):
  `sudo apt-get install -y pkg-config libgtk-3-dev libwebkit2gtk-4.1-dev`.
  The Docker builder configures with `-DSENTINEL_BUILD_DESKTOP=OFF` because the
  container image is headless.
- CI (`linux-release`, `linux-sanitizers`) installs the GTK/WebKitGTK
  development packages, runs `safe-sentinel-desktop --version` / `--help` in
  the CLI smoke step and verifies the desktop binary and desktop entry are
  present in the packaged tarball.

## Packaging and launch

### Windows zip

`scripts/package_windows.ps1` adds `bin/safe-sentinel-desktop.exe` and
`bin/WebView2Loader.dll` to the zip. The Start Menu shortcut created by
`packaging/windows/install-service.ps1` targets the desktop app with
`--attach "http://127.0.0.1:<Port>/"` (plus `--kiosk` when `-Kiosk` is passed)
and falls back to the web UI URL if the executable is missing. The WiX template
(`packaging/windows/safe-sentinel.wxs`) includes the equivalent
`DesktopAppShortcut`. `uninstall-service.ps1` stops running desktop instances
before removing files.

Launch from the Start Menu, or manually:

```powershell
& "C:\Program Files\SafeSentinel\bin\safe-sentinel-desktop.exe" --attach http://127.0.0.1:8080/
# embedded mode with per-user data:
& "C:\Program Files\SafeSentinel\bin\safe-sentinel-desktop.exe"
```

### Linux `.deb` / `.tar.gz`

`scripts/package_linux.sh` adds:

- `/opt/safe-sentinel/bin/safe-sentinel-desktop`
- `/usr/bin/safe-sentinel-desktop` (wrapper that sets `LD_LIBRARY_PATH` to
  `/opt/safe-sentinel/lib` for the bundled `libonnxruntime.so`)
- `/usr/share/applications/safe-sentinel-desktop.desktop`
- `/usr/share/icons/hicolor/256x256/apps/safe-sentinel.png`

The `.deb` `Recommends: libgtk-3-0t64 | libgtk-3-0, libwebkit2gtk-4.1-0`
declares the desktop runtime libraries without forcing them onto headless
server installs. The desktop entry launches `safe-sentinel-desktop` (embedded
mode) from the applications menu; `postinst` refreshes the icon cache/desktop
database when the tools are available.

```bash
safe-sentinel-desktop                              # embedded engine, per-user data
safe-sentinel-desktop --attach http://127.0.0.1:8080/   # use the systemd service
```

If no graphical display is available (`DISPLAY` / `WAYLAND_DISPLAY` missing),
the Linux binary prints an error and exits with code `4`.

## Limitations

- Linux has no notification-area tray integration: close the window to quit.
  Native desktop notifications still work while the app is running (clicking
  one opens Guard mode). Closing the main window stops an embedded engine; use
  the systemd service plus `--attach` for always-on monitoring.
- The Windows `--attach` shortcut assumes the service is listening on
  `http://127.0.0.1:<Port>/`; TLS-terminated remote servers can be used by
  launching the desktop app manually with the appropriate `--attach` URL.
- An embedded engine runs on an ephemeral loopback port; there is no option to
  pin that port (use the service + `--attach` when a fixed URL is required).
