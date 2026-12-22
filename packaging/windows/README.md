# Windows packaging notes

The CI release job builds a portable package with
`scripts/package_windows.ps1`, producing
`dist/safe-sentinel-<version>-windows-x64.zip` containing:

- `bin/` (`safe-sentinel.exe`, `safe-sentinel-desktop.exe`,
  `sentinel-media-child.exe`, `WebView2Loader.dll`, FFmpeg LGPL DLLs,
  `onnxruntime.dll`, and the VC++ runtime DLLs when available on the build host)
- `web/`, `licenses/`, `configs/`, `models/manifest.json`, `docs/`, `packaging/`

The desktop app (`safe-sentinel-desktop.exe`) is the primary UI on Windows
workstations. It needs the Microsoft Edge WebView2 Runtime (Evergreen), which
is already present on Windows 11 and current Windows 10; otherwise install it
once from Microsoft's WebView2 download page. The loader DLL is included in
the package.

## Install as a Windows service (pilot / unsigned package)

Run from an elevated PowerShell prompt after extracting the zip:

```powershell
.\packaging\windows\install-service.ps1 -Port 8080
# optional LAN access on Private firewall profile only:
.\packaging\windows\install-service.ps1 -Port 8080 -OpenFirewall
# optional kiosk launch for the Start Menu shortcut:
.\packaging\windows\install-service.ps1 -Port 8080 -Kiosk
```

The script copies the package to `C:\Program Files\SafeSentinel`, creates
`C:\ProgramData\SafeSentinel` with a LocalService ACL, writes
`C:\ProgramData\SafeSentinel\sentinel.json` from the example (rewriting the
model path), creates the `SafeSentinel` Windows service running as
`NT AUTHORITY\LocalService`, generates/persists the first-run setup token in
`C:\ProgramData\SafeSentinel\setup-token.txt` (machine environment
`SAFE_SENTINEL_SETUP_TOKEN`), optionally adds a Private-profile firewall rule,
adds a Start Menu shortcut to `safe-sentinel-desktop.exe --attach
http://127.0.0.1:<Port>/` (adding `--kiosk` with `-Kiosk`; it falls back to the
web UI URL if the desktop executable is missing), and starts the service.

The desktop app can also attach by hand:

```powershell
& "C:\Program Files\SafeSentinel\bin\safe-sentinel-desktop.exe" --attach http://127.0.0.1:8080/
```

Closing the window hides it to the system tray and monitoring continues; use
the tray menu to reopen the window, toggle kiosk mode, or quit. See
`docs/desktop-app.md` for modes, per-user files, the notification bridge and
security notes.

Before starting, place the detector model at
`C:\Program Files\SafeSentinel\models\dfine_nano.onnx` (verify SHA-256 against
`models/manifest.json`) and edit `C:\ProgramData\SafeSentinel\sentinel.json`.
Secrets should be supplied via Machine environment variables (for example
`SAFE_SENTINEL_CAM_YARD_04_URL`, `SAFE_SENTINEL_TELEGRAM_BOT_TOKEN`,
`SAFE_SENTINEL_ERP_WEBHOOK_URL`) or the Web UI encrypted secret store.

Uninstall:

```powershell
.\packaging\windows\uninstall-service.ps1
# remove data too:
.\packaging\windows\uninstall-service.ps1 -RemoveData -CloseFirewall
```

The data directory is preserved by default. Running desktop app instances in
the current session are stopped before the install directory is removed; the
app's per-user state under `%LOCALAPPDATA%\SafeSentinel` (window placement,
WebView2 profile) is left in place.

## MSI / code signing

`safe-sentinel.wxs` is the WiX source template for a per-machine MSI with a
`ServiceInstall`/`ServiceControl` element. The default CI does not compile it
because the WiX toolset is not a build dependency. For a GA release, harvest
the staged package (`heat`), build with WiX v3/v4, sign the MSI and binaries
with `signtool` using the release certificate, and verify on clean Windows
10/11 VMs. See `docs/install-guide.md`.
