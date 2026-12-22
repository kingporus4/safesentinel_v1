#!/usr/bin/env bash
# Builds Linux release artifacts: tar.gz (portable + systemd unit) and .deb.
# Usage: scripts/package_linux.sh [--build-dir build/linux-release] [--out-dir dist]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/linux-release}"
OUT_DIR="${OUT_DIR:-$ROOT/dist}"
while [ "$#" -gt 0 ]; do
  case "$1" in
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

VERSION="${VERSION:-$(sed -n 's/^ *VERSION \([0-9][0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -n1)}"
if [ -z "$VERSION" ]; then echo "cannot determine project version" >&2; exit 1; fi
GIT_SHA="$(git -C "$ROOT" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
NAME="safe-sentinel-${VERSION}-linux-x64"
BIN_DIR="$BUILD_DIR/bin"

for required in safe-sentinel sentinel-media-child safe-sentinel-desktop; do
  if [ ! -x "$BIN_DIR/$required" ]; then
    echo "missing build output: $BIN_DIR/$required (desktop needs GTK3 + WebKit2GTK 4.1 dev packages; configure with SENTINEL_BUILD_DESKTOP=ON)" >&2
    exit 1
  fi
done

mkdir -p "$OUT_DIR"
STAGE="$OUT_DIR/$NAME"
DEB_ROOT="$OUT_DIR/deb-$NAME"
rm -rf "$STAGE" "$DEB_ROOT"

PKG="$STAGE/opt/safe-sentinel"
mkdir -p "$PKG/bin" "$PKG/lib" "$PKG/web" "$PKG/licenses" "$PKG/models" \
         "$PKG/configs" "$PKG/share/doc" "$STAGE/etc/safe-sentinel" \
         "$STAGE/usr/bin" "$STAGE/usr/share/applications" \
         "$STAGE/usr/share/icons/hicolor/256x256/apps" \
         "$STAGE/lib/systemd/system" "$STAGE/var/lib/safe-sentinel" \
         "$STAGE/packaging"

cp "$BIN_DIR/safe-sentinel" "$BIN_DIR/sentinel-media-child" "$BIN_DIR/safe-sentinel-desktop" "$PKG/bin/"
chmod 0755 "$PKG/bin/safe-sentinel" "$PKG/bin/sentinel-media-child" "$PKG/bin/safe-sentinel-desktop"

ONNX_LIB="$(find "$BUILD_DIR/_deps" -maxdepth 6 -type f -name 'libonnxruntime.so.1.32.0' 2>/dev/null | head -n1 || true)"
if [ -z "$ONNX_LIB" ]; then
  ONNX_LIB="$(find "$BUILD_DIR/_deps" -maxdepth 6 -type f -name 'libonnxruntime.so*' 2>/dev/null | head -n1 || true)"
fi
if [ -z "$ONNX_LIB" ]; then
  echo "cannot find libonnxruntime.so under $BUILD_DIR/_deps" >&2
  exit 1
fi
cp -a "$(dirname "$ONNX_LIB")"/libonnxruntime.so* "$PKG/lib/"
chmod 0644 "$PKG/lib"/libonnxruntime.so* 2>/dev/null || true

cp -a "$ROOT/web/." "$PKG/web/"
cp -a "$ROOT/licenses/." "$PKG/licenses/"
cp "$ROOT/models/manifest.json" "$PKG/models/manifest.json"
cp "$ROOT/configs/sentinel.example.json" "$PKG/configs/sentinel.example.json"
cp "$ROOT/README.md" "$ROOT/THIRD_PARTY_NOTICES.md" "$PKG/share/doc/"
cp -a "$ROOT/docs" "$PKG/share/doc/docs"
cp -a "$ROOT/configs/schemas" "$PKG/share/doc/schemas"
if [ -f "$OUT_DIR/sbom.cdx.json" ]; then
  cp "$OUT_DIR/sbom.cdx.json" "$PKG/share/doc/sbom.cdx.json"
fi

# Installed config points at the installed model location; site secrets stay in env.
sed 's#"models/dfine_nano.onnx"#"/opt/safe-sentinel/models/dfine_nano.onnx"#g' \
  "$ROOT/configs/sentinel.example.json" > "$STAGE/etc/safe-sentinel/sentinel.json"
cp "$ROOT/packaging/linux/sentinel.env.example" "$STAGE/etc/safe-sentinel/sentinel.env.example"
cp "$ROOT/packaging/linux/safe-sentinel.service" "$STAGE/lib/systemd/system/safe-sentinel.service"
chmod 0644 "$STAGE/lib/systemd/system/safe-sentinel.service"
chmod 0640 "$STAGE/etc/safe-sentinel/sentinel.json" "$STAGE/etc/safe-sentinel/sentinel.env.example"

cat > "$STAGE/usr/bin/safe-sentinel" <<'WRAPPER'
#!/bin/sh
export LD_LIBRARY_PATH=/opt/safe-sentinel/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
exec /opt/safe-sentinel/bin/safe-sentinel "$@"
WRAPPER
chmod 0755 "$STAGE/usr/bin/safe-sentinel"

cat > "$STAGE/usr/bin/safe-sentinel-desktop" <<'WRAPPER'
#!/bin/sh
export LD_LIBRARY_PATH=/opt/safe-sentinel/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
exec /opt/safe-sentinel/bin/safe-sentinel-desktop "$@"
WRAPPER
chmod 0755 "$STAGE/usr/bin/safe-sentinel-desktop"
cp "$ROOT/packaging/linux/safe-sentinel-desktop.desktop" \
   "$STAGE/usr/share/applications/safe-sentinel-desktop.desktop"
chmod 0644 "$STAGE/usr/share/applications/safe-sentinel-desktop.desktop"
cp "$ROOT/assets/safe-sentinel.png" \
   "$STAGE/usr/share/icons/hicolor/256x256/apps/safe-sentinel.png"
chmod 0644 "$STAGE/usr/share/icons/hicolor/256x256/apps/safe-sentinel.png"

printf 'version=%s\ngit_sha=%s\nbuilt_utc=%s\n' "$VERSION" "$GIT_SHA" \
  "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "$STAGE/var/lib/safe-sentinel/.keep-version"
# .keep-version is metadata only; do not install it into the data directory.
mkdir -p "$STAGE/opt/safe-sentinel/share"
mv "$STAGE/var/lib/safe-sentinel/.keep-version" "$STAGE/opt/safe-sentinel/share/version.txt"
chmod 0644 "$STAGE/opt/safe-sentinel/share/version.txt"
rmdir "$STAGE/var/lib/safe-sentinel" 2>/dev/null || true
mkdir -p "$STAGE/var/lib/safe-sentinel"
chmod 0755 "$STAGE/var/lib/safe-sentinel"

cp "$ROOT/packaging/linux/postinst" "$STAGE/packaging/postinst"
chmod 0755 "$STAGE/packaging/postinst"
cat > "$STAGE/install.sh" <<'INSTALL'
#!/bin/sh
# Installs the portable Safe Sentinel tarball layout onto this host (run as root).
set -e
if [ "$(id -u)" -ne 0 ]; then echo "Run as root: sudo sh install.sh" >&2; exit 1; fi
DIR="$(cd "$(dirname "$0")" && pwd)"
cp -a "$DIR/opt/." /opt/
cp -a "$DIR/etc/." /etc/
cp -a "$DIR/usr/." /usr/
mkdir -p /lib/systemd/system
cp -a "$DIR/lib/systemd/system/." /lib/systemd/system/
mkdir -p /var/lib/safe-sentinel
sh "$DIR/packaging/postinst" configure
INSTALL
chmod 0755 "$STAGE/install.sh"

TAR_PATH="$OUT_DIR/$NAME.tar.gz"
tar -C "$OUT_DIR" -czf "$TAR_PATH" "$NAME"

# ---- Debian package -------------------------------------------------------
mkdir -p "$DEB_ROOT/DEBIAN"
cp -a "$STAGE/opt" "$STAGE/etc" "$STAGE/usr" "$STAGE/lib" "$DEB_ROOT/"
mkdir -p "$DEB_ROOT/var/lib/safe-sentinel"
cp "$ROOT/packaging/linux/postinst" "$DEB_ROOT/DEBIAN/postinst"
cp "$ROOT/packaging/linux/prerm" "$DEB_ROOT/DEBIAN/prerm"
cp "$ROOT/packaging/linux/postrm" "$DEB_ROOT/DEBIAN/postrm"
chmod 0755 "$DEB_ROOT/DEBIAN/postinst" "$DEB_ROOT/DEBIAN/prerm" "$DEB_ROOT/DEBIAN/postrm"
SIZE_KB="$(du -skc "$DEB_ROOT/opt" "$DEB_ROOT/etc" "$DEB_ROOT/usr" "$DEB_ROOT/lib" "$DEB_ROOT/var" | tail -n1 | awk '{print $1}')"
DEPENDS="libc6, libstdc++6, libsodium23 | libsodium26, libcurl4t64 | libcurl4, libgomp1, libavformat61 | libavformat60 | libavformat59, libavcodec61 | libavcodec60 | libavcodec59, libavutil59 | libavutil58 | libavutil57, libswscale8 | libswscale7 | libswscale6"
cat > "$DEB_ROOT/DEBIAN/control" <<CONTROL
Package: safe-sentinel
Version: $VERSION
Section: video
Priority: optional
Architecture: amd64
Maintainer: Safe Sentinel <support@safe-sentinel.local>
Installed-Size: $SIZE_KB
Depends: $DEPENDS
Recommends: libgtk-3-0t64 | libgtk-3-0, libwebkit2gtk-4.1-0
Homepage: https://github.com/kingporus4/safesentinel_v1
Description: Safe Sentinel CCTV anomaly detection node
 Local-first edge appliance for explainable CCTV anomaly alerts with evidence.
CONTROL
chmod 0644 "$DEB_ROOT/DEBIAN/control"
(
  cd "$DEB_ROOT"
  find . -type f ! -path './DEBIAN/*' | sed 's#^\./##' | sort | xargs md5sum > DEBIAN/md5sums
)
DEB_PATH="$OUT_DIR/$NAME.deb"
if dpkg-deb --help 2>/dev/null | grep -q -- '--root-owner-group'; then
  dpkg-deb --root-owner-group --build "$DEB_ROOT" "$DEB_PATH" >/dev/null
else
  dpkg-deb --build "$DEB_ROOT" "$DEB_PATH" >/dev/null
fi

rm -rf "$STAGE" "$DEB_ROOT"
echo "Packaged:"
echo "  $TAR_PATH"
echo "  $DEB_PATH"
