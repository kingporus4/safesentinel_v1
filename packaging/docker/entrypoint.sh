#!/bin/sh
# Container entrypoint: seeds the site config from the packaged example once,
# rewrites the model path for the image layout, then starts the node.
set -e
CONFIG="${SAFE_SENTINEL_CONFIG:-/etc/safe-sentinel/sentinel.json}"
DATA_DIR="${SAFE_SENTINEL_DATA_DIR:-/data}"
if [ ! -f "$CONFIG" ]; then
  mkdir -p "$(dirname "$CONFIG")"
  sed 's#"models/dfine_nano.onnx"#"/opt/safe-sentinel/models/dfine_nano.onnx"#g' \
    /opt/safe-sentinel/configs/sentinel.example.json > "$CONFIG"
  echo "Seeded $CONFIG from the packaged example config."
fi
mkdir -p "$DATA_DIR"
exec /opt/safe-sentinel/bin/safe-sentinel \
  --config "$CONFIG" \
  --data-dir "$DATA_DIR" \
  --bind "${SAFE_SENTINEL_BIND_ADDR:-0.0.0.0}" \
  --port "${SAFE_SENTINEL_PORT:-8080}" \
  "$@"
