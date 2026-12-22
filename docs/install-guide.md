# Safe Sentinel Installation Guide

Phase 7 packaging produces one installable package per platform (Windows x64
service package, Linux `.deb` / `.tar.gz`, optional Docker image) plus a
CycloneDX SBOM (`dist/sbom.cdx.json`).

## Prerequisites

- **Hardware:** x64 CPU (Intel N100/N150/i3 recommended for 5–8 cameras),
  8 GB+ RAM, SSD with 30–50 GB free for evidence, wired LAN, NTP-enabled clock.
- **Detector model:** the D-FINE Nano ONNX model (`models/dfine_nano.onnx`, see
  `models/manifest.json`) is not committed to the repository. Place it in the
  package's `models/` directory and verify its SHA-256 before starting. Startup
  refuses to run if the model is missing or the hash mismatches.
- **Linux runtime packages:** `libsodium23` (or newer), libcurl, FFmpeg shared
  libs (`libavformat`/`libavcodec`/`libavutil`/`libswscale`), `libgomp1`.
  `libonnxruntime.so.1.32.0` is bundled in `/opt/safe-sentinel/lib`.
- **Windows runtime:** Windows 10 22H2+ / Windows 11 x64; VC++ runtime DLLs are
  bundled in the zip when the build host exposes `VCToolsRedistDir`, otherwise
  install the Microsoft Visual C++ Redistributable (x64).

## Release artifacts

```bash
# Linux (from the repository root after building linux-release):
python3 tools/check_licenses.py --sbom dist/sbom.cdx.json
bash scripts/package_linux.sh --build-dir build/linux-release --out-dir dist
# -> dist/safe-sentinel-<version>-linux-x64.deb
#    dist/safe-sentinel-<version>-linux-x64.tar.gz
#    dist/sbom.cdx.json

# Windows (PowerShell after building windows-msvc-release):
python tools/check_licenses.py --sbom dist/sbom.cdx.json
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/package_windows.ps1 `
  -BuildDir build/windows-msvc-release -OutDir dist
# -> dist/safe-sentinel-<version>-windows-x64.zip
```

Linux package layout:

| Path | Purpose |
|---|---|
| `/opt/safe-sentinel/bin` | `safe-sentinel`, `sentinel-media-child` |
| `/opt/safe-sentinel/lib` | bundled `libonnxruntime.so*` |
| `/opt/safe-sentinel/web` | admin console + Guard Co-Pilot assets |
| `/opt/safe-sentinel/licenses`, `models/manifest.json`, `configs`, `share/doc` | notices, model manifest, example config, docs/SBOM |
| `/etc/safe-sentinel/sentinel.json` | site config (rewritten model path; writable by service for UI apply) |
| `/etc/safe-sentinel/sentinel.env` | secrets/environment template (0600 root-owned) |
| `/var/lib/safe-sentinel` | SQLite DB, events, snapshots, clips, logs, secrets.enc, backups |
| `/lib/systemd/system/safe-sentinel.service` | hardened systemd unit |
| `/usr/bin/safe-sentinel` | wrapper setting `LD_LIBRARY_PATH` for CLI validation |

## Linux `.deb` install

```bash
sudo apt install ./dist/safe-sentinel-<version>-linux-x64.deb
sudo editor /etc/safe-sentinel/sentinel.json
sudo editor /etc/safe-sentinel/sentinel.env       # camera URLs, Telegram/webhook secrets, optional VLM key
sudo install -m 0644 dfine_nano.onnx /opt/safe-sentinel/models/dfine_nano.onnx
sha256sum /opt/safe-sentinel/models/dfine_nano.onnx   # compare with models/manifest.json
safe-sentinel --validate-config /etc/safe-sentinel/sentinel.json
sudo systemctl enable --now safe-sentinel
journalctl -u safe-sentinel -f
# First run: open http://<host>:8080/ and use the setup token printed to the journal,
# or set SAFE_SENTINEL_SETUP_TOKEN in /etc/safe-sentinel/sentinel.env beforehand.
```

Uninstall:

```bash
sudo apt remove safe-sentinel     # preserves /var/lib/safe-sentinel and /etc/safe-sentinel
sudo apt purge safe-sentinel      # removes config and all site data/clips
```

The portable `.tar.gz` contains the same tree plus `install.sh` (run as root).
The systemd unit runs as the dedicated `safe-sentinel` user with
`NoNewPrivileges=true`, `ProtectSystem=strict`, `PrivateTmp=true`,
`ProtectHome=true`, kernel/control-group hardening, and `ReadWritePaths` limited
to the data directory and `/etc/safe-sentinel` (needed for hot config apply).

## Windows zip install / service

Extract `safe-sentinel-<version>-windows-x64.zip` and run from an elevated
PowerShell prompt:

```powershell
.\packaging\windows\install-service.ps1 -Port 8080
# optional Private-profile firewall rule:
.\packaging\windows\install-service.ps1 -Port 8080 -OpenFirewall
```

The script copies the package to `C:\Program Files\SafeSentinel`, creates
`C:\ProgramData\SafeSentinel` with a LocalService ACL, writes the initial
`sentinel.json` from the example (model path rewritten), registers and starts
the `SafeSentinel` service as `NT AUTHORITY\LocalService`, stores a generated
first-run token in `C:\ProgramData\SafeSentinel\setup-token.txt` and Machine
environment `SAFE_SENTINEL_SETUP_TOKEN`, adds a Start Menu shortcut, and prints
the URL/token. Place the model in
`C:\Program Files\SafeSentinel\models\dfine_nano.onnx` before starting.

Uninstall (data preserved by default):

```powershell
.\packaging\windows\uninstall-service.ps1
# remove site data too:
.\packaging\windows\uninstall-service.ps1 -RemoveData -CloseFirewall
```

`packaging/windows/safe-sentinel.wxs` is the WiX MSI template; a signed MSI is
built in the release pipeline with the WiX toolset and `signtool` (not part of
the default CI build), then tested on clean Windows 10/11 VMs.

## Docker (optional)

```bash
docker build -t safe-sentinel:local .
# or: docker compose up -d
```

The runtime image runs as non-root UID 10001, exposes port 8080, mounts
`/data` (events/clips/DB) and `/etc/safe-sentinel` (site config; seeded from the
example on first start), and defines a `HEALTHCHECK` against `/api/health`.
Supplies camera/alert/VLM secrets through environment variables (see
`docker-compose.yml`). Place the ONNX model by extending the image or mounting
it at `/opt/safe-sentinel/models/dfine_nano.onnx`. A local VLM endpoint on the
Docker host is reachable via `http://host.docker.internal:<port>/...` (Linux:
add `extra_hosts: ["host.docker.internal:host-gateway"]`).

## Network, ports, and TLS

- Default UI bind is `0.0.0.0:8080` with authentication; use `--bind 127.0.0.1`
  or `SAFE_SENTINEL_BIND_ADDR` to restrict to loopback.
- Do **not** expose port 8080 directly to the internet. For remote access use a
  VPN, or terminate TLS at a reverse proxy (nginx/Caddy/IIS) and forward to the
  local HTTP listener. Built-in TLS is not compiled into this build; when behind
  TLS termination, the session cookies should be marked `Secure` (tracked
  configuration item).
- Only outbound connections are required: Telegram Bot API / operator webhook
  URLs (HTTPS 443), camera RTSP sub-streams (LAN), and optionally the configured
  OpenAI-compatible VLM endpoint.
- Linux firewall guidance: allow TCP 8080 only from the site LAN (or keep
  loopback + reverse proxy); Windows installer firewall rule is opt-in and
  Private-profile only.

## First-run flow

1. Open `http://<host>:8080/`, enter the one-time setup token, create the admin
   account (password >= 10 chars) and set site name/timezone.
2. Cameras: test the RTSP sub-stream URL, capture a snapshot, draw zones/privacy
   masks, add rules from templates.
3. Alert channels: configure Telegram/webhook via environment/secret store and
   use the channel test button.
4. Validate and apply the configuration; run log-only for the 7-day baseline
   warm-up, then enable notifications.
