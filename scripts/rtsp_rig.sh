#!/usr/bin/env bash
# Local RTSP loop rig for Phase 1 media ingest (Linux): MediaMTX + FFmpeg publisher.
#
# Usage:
#   scripts/rtsp_rig.sh start [--port 8554] [--no-auth] [--fixture PATH]
#   scripts/rtsp_rig.sh probe [--port 8554] [--no-auth] [--frames 10] [--timeout-sec 20] [--build-dir DIR]
#   scripts/rtsp_rig.sh auth-fail-probe [--port 8554] [--frames 10] [--timeout-sec 20] [--build-dir DIR]
#   scripts/rtsp_rig.sh status|stop [--port 8554] [--no-auth]
#
# The script starts a pinned MediaMTX server (v1.22.1, checksum verified) on
# 127.0.0.1:<port> and a looped FFmpeg publisher that pushes
# tests/fixtures/video/sample_160x90_10fps.mp4 to path /live. Reads require
# viewer:viewpass unless --no-auth is passed (use the same flag for start and
# probe). Also usable from the repo root on Windows via Git Bash/WSL.
#
# Environment variables passed to the gated integration test:
#   SENTINEL_RTSP_TEST_URL="rtsp://viewer:viewpass@127.0.0.1:8554/live"
#   SENTINEL_RTSP_BAD_AUTH_URL="rtsp://viewer:wrongpass@127.0.0.1:8554/live"
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RIG_ROOT="$REPO_ROOT/.tools/rig"
MTX_VERSION="v1.22.1"
MTX_TAR="mediamtx_v1.22.1_linux_amd64.tar.gz"
MTX_URL="https://github.com/bluenviron/mediamtx/releases/download/$MTX_VERSION/$MTX_TAR"
MTX_SHA="654fefeaefacec7af6b439ab918cddef24189111a50a6df23ee29aa0c0c31d13"
MTX_DIR="$RIG_ROOT/mediamtx-$MTX_VERSION"
MTX_EXE="$MTX_DIR/mediamtx"
CONFIG_PATH="$RIG_ROOT/mediamtx.generated.yml"
MTX_PID_FILE="$RIG_ROOT/mediamtx.pid"
FFMPEG_PID_FILE="$RIG_ROOT/ffmpeg.pid"

ACTION="${1:-start}"
if [[ $# -gt 0 ]]; then shift; fi

PORT=8554
NO_AUTH=0
FRAMES=10
TIMEOUT_SEC=20
BUILD_DIR=""
FIXTURE=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --port) PORT="$2"; shift 2 ;;
    --no-auth) NO_AUTH=1; shift ;;
    --frames) FRAMES="$2"; shift 2 ;;
    --timeout-sec) TIMEOUT_SEC="$2"; shift 2 ;;
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    --fixture) FIXTURE="$2"; shift 2 ;;
    -h|--help) sed -n '2,20p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "rtsp_rig.sh: unknown argument: $1" >&2; exit 2 ;;
  esac
done

ensure_mediamtx() {
  if [[ -x "$MTX_EXE" ]]; then
    return
  fi
  mkdir -p "$RIG_ROOT/downloads" "$MTX_DIR"
  local archive="$RIG_ROOT/downloads/$MTX_TAR"
  if [[ ! -f "$archive" ]]; then
    echo "Downloading MediaMTX $MTX_VERSION ..."
    curl -fsSL "$MTX_URL" -o "$archive"
  fi
  local actual
  actual="$(sha256sum "$archive" | awk '{print $1}')"
  if [[ "$actual" != "$MTX_SHA" ]]; then
    echo "MediaMTX checksum mismatch: $actual" >&2
    exit 1
  fi
  local extract="$RIG_ROOT/mediamtx-extract"
  rm -rf "$extract"
  mkdir -p "$extract"
  tar -xzf "$archive" -C "$extract"
  local found
  found="$(find "$extract" -type f -name 'mediamtx' | head -n 1)"
  if [[ -z "$found" ]]; then
    echo "mediamtx binary not found in archive" >&2
    exit 1
  fi
  cp "$found" "$MTX_EXE"
  chmod +x "$MTX_EXE"
}

write_rig_config() {
  mkdir -p "$RIG_ROOT"
  local users
  if [[ "$NO_AUTH" -eq 1 ]]; then
    users=$'authInternalUsers:\n  - user: any\n    pass:\n    ips: []\n    permissions:\n      - action: publish\n      - action: read'
  else
    users=$'authInternalUsers:\n  - user: any\n    pass:\n    ips: []\n    permissions:\n      - action: publish\n  - user: viewer\n    pass: viewpass\n    ips: []\n    permissions:\n      - action: read'
  fi
  cat > "$CONFIG_PATH" <<EOF
logLevel: warn
rtspAddress: 127.0.0.1:$PORT
rtmp: false
hls: false
webrtc: false
srt: false
api: false
metrics: false
pprof: false
playback: false
authMethod: internal
$users
paths:
  all_others:
EOF
}

stop_from_pid_file() {
  local file="$1"
  if [[ -f "$file" ]]; then
    local pid
    pid="$(head -n 1 "$file" 2>/dev/null || true)"
    if [[ -n "$pid" ]]; then
      kill "$pid" 2>/dev/null || true
    fi
    rm -f "$file"
  fi
}

pid_alive() {
  local file="$1"
  if [[ ! -f "$file" ]]; then
    return 1
  fi
  local pid
  pid="$(head -n 1 "$file" 2>/dev/null || true)"
  [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null
}

wait_port() {
  local port="$1"
  local attempts=50
  for ((i = 0; i < attempts; i++)); do
    if (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
      exec 3>&- 3<&-
      return 0
    fi
    sleep 0.1
  done
  return 1
}

resolve_probe() {
  if [[ -n "$BUILD_DIR" && -x "$BUILD_DIR/bin/sentinel-rig-probe" ]]; then
    echo "$BUILD_DIR/bin/sentinel-rig-probe"
    return
  fi
  local found
  found="$(find "$REPO_ROOT/build" -type f -name 'sentinel-rig-probe' -perm -u+x 2>/dev/null | head -n 1 || true)"
  if [[ -z "$found" ]]; then
    echo "sentinel-rig-probe not found. Build it first: cmake --build --preset linux-release --target sentinel-rig-probe" >&2
    exit 1
  fi
  echo "$found"
}

rig_url() {
  if [[ "$NO_AUTH" -eq 1 ]]; then
    if [[ "$1" == "bad" ]]; then
      echo "rtsp_rig.sh: auth-fail-probe requires auth; do not pass --no-auth" >&2
      exit 2
    fi
    echo "rtsp://127.0.0.1:$PORT/live"
  elif [[ "$1" == "bad" ]]; then
    echo "rtsp://viewer:wrongpass@127.0.0.1:$PORT/live"
  else
    echo "rtsp://viewer:viewpass@127.0.0.1:$PORT/live"
  fi
}

case "$ACTION" in
  start)
    if ! command -v ffmpeg >/dev/null 2>&1; then
      echo "ffmpeg CLI not found on PATH (needed as the rig publisher)" >&2
      exit 1
    fi
    if [[ -z "$FIXTURE" ]]; then
      FIXTURE="$REPO_ROOT/tests/fixtures/video/sample_160x90_10fps.mp4"
    fi
    if [[ ! -f "$FIXTURE" ]]; then
      echo "Fixture not found: $FIXTURE" >&2
      exit 1
    fi
    stop_from_pid_file "$FFMPEG_PID_FILE"
    stop_from_pid_file "$MTX_PID_FILE"
    ensure_mediamtx
    write_rig_config

    ( cd "$RIG_ROOT" && exec "$MTX_EXE" "$CONFIG_PATH" </dev/null >"$RIG_ROOT/mediamtx.out.log" 2>"$RIG_ROOT/mediamtx.err.log" ) &
    echo $! > "$MTX_PID_FILE"
    if ! wait_port "$PORT"; then
      echo "MediaMTX did not start listening on port $PORT (see $RIG_ROOT/mediamtx.err.log)" >&2
      exit 1
    fi

    ( cd "$RIG_ROOT" && exec ffmpeg -hide_banner -loglevel warning -re -stream_loop -1 -i "$FIXTURE" \
      -c copy -rtsp_transport tcp -f rtsp "rtsp://127.0.0.1:$PORT/live" \
      >"$RIG_ROOT/ffmpeg.out.log" 2>"$RIG_ROOT/ffmpeg.err.log" </dev/null ) &
    echo $! > "$FFMPEG_PID_FILE"
    sleep 0.8

    echo "RTSP rig started (MediaMTX $MTX_VERSION)."
    echo "  good URL: $(rig_url good)"
    if [[ "$NO_AUTH" -eq 0 ]]; then
      echo "  bad-auth URL: $(rig_url bad)"
    fi
    echo "Logs: $RIG_ROOT"
    ;;
  stop)
    stop_from_pid_file "$FFMPEG_PID_FILE"
    stop_from_pid_file "$MTX_PID_FILE"
    echo "RTSP rig stopped."
    ;;
  status)
    if pid_alive "$MTX_PID_FILE"; then
      echo "mediamtx: running (PID $(head -n 1 "$MTX_PID_FILE"))"
    else
      echo "mediamtx: stopped"
    fi
    if pid_alive "$FFMPEG_PID_FILE"; then
      echo "publisher: running (PID $(head -n 1 "$FFMPEG_PID_FILE"))"
    else
      echo "publisher: stopped"
    fi
    echo "  good URL: $(rig_url good)"
    ;;
  probe)
    PROBE="$(resolve_probe)"
    exec "$PROBE" --url "$(rig_url good)" --frames "$FRAMES" --timeout-ms $((TIMEOUT_SEC * 1000))
    ;;
  auth-fail-probe)
    PROBE="$(resolve_probe)"
    exec "$PROBE" --url "$(rig_url bad)" --expect-auth-fail --timeout-ms $((TIMEOUT_SEC * 1000))
    ;;
  *)
    echo "rtsp_rig.sh: unknown action: $ACTION" >&2
    exit 2
    ;;
esac
