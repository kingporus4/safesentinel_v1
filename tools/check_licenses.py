#!/usr/bin/env python3
"""License/compliance checks and CycloneDX SBOM generation for Safe Sentinel.

Usage:
  python3 tools/check_licenses.py [--sbom dist/sbom.cdx.json]

Verifies that the expected third-party license texts exist and that
THIRD_PARTY_NOTICES.md names every shipped component (Section 18.5), then
optionally writes a CycloneDX 1.5 JSON SBOM.
"""
from __future__ import annotations

import argparse
import datetime as _dt
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

REQUIRED_LICENSE_FILES = [
    "cpp-httplib_LICENSE.txt",
    "D-FINE.txt",
    "ffmpeg_lgpl.txt",
    "fmt.txt",
    "googletest.txt",
    "json_schema_validator.txt",
    "libsodium.txt",
    "nlohmann_json.txt",
    "onnxruntime.txt",
    "onnxruntime_ThirdPartyNotices.txt",
    "opencv.txt",
    "opencv_COPYRIGHT.txt",
    "spdlog.txt",
    "webview2_LICENSE.txt",
    "webview2_NOTICE.txt",
]

# Pinned runtime/test components (keep in sync with cmake/Dependencies.cmake and
# THIRD_PARTY_NOTICES.md). Test-only components are still listed for SBOM
# completeness and flagged in properties.
COMPONENTS = [
    {
        "name": "nlohmann/json",
        "version": "3.12.0",
        "license": "MIT",
        "url": "https://github.com/nlohmann/json",
        "hash": "55f93686c01528224f448c19128836e7df245f72",
        "notice": "nlohmann/json",
        "scope": "required",
    },
    {
        "name": "json-schema-validator",
        "version": "2.4.1",
        "license": "MIT",
        "url": "https://github.com/pboettch/json-schema-validator",
        "hash": "9abddfa905bb4889cc4ae55f87adcaa71dd3bc23",
        "notice": "json-schema-validator",
        "scope": "required",
    },
    {
        "name": "spdlog",
        "version": "1.16.0",
        "license": "MIT",
        "url": "https://github.com/gabime/spdlog",
        "hash": "486b55554f11c9cccc913e11a87085b2a91f706f",
        "notice": "spdlog",
        "scope": "required",
    },
    {
        "name": "fmt",
        "version": "bundled-with-spdlog-1.16.0",
        "license": "MIT",
        "url": "https://github.com/fmtlib/fmt",
        "notice": "{fmt}",
        "scope": "required",
    },
    {
        "name": "libsodium",
        "version": "1.0.22",
        "license": "ISC",
        "url": "https://github.com/jedisct1/libsodium",
        "notice": "libsodium",
        "scope": "required",
    },
    {
        "name": "sqlite-amalgamation",
        "version": "3.55.0",
        "license": "Public Domain",
        "url": "https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip",
        "hash": "sqlite-amalgamation-3550000.zip",
        "notice": "SQLite",
        "scope": "required",
    },
    {
        "name": "googletest",
        "version": "1.17.0",
        "license": "BSD-3-Clause",
        "url": "https://github.com/google/googletest",
        "hash": "52eb8108c5bdec04579160ae17225d66034bd723",
        "notice": "GoogleTest",
        "scope": "optional",
    },
    {
        "name": "opencv",
        "version": "4.14.0",
        "license": "Apache-2.0",
        "url": "https://github.com/opencv/opencv",
        "notice": "OpenCV",
        "scope": "required",
    },
    {
        "name": "ffmpeg-libav",
        "version": "8.1.4-43-gfc652537fd",
        "license": "LGPL-2.1-or-later",
        "url": "https://github.com/BtbN/FFmpeg-Builds",
        "hash": "3fb0f39d042aa5ad724ec7b32286dc25154c1b7843fa973cc46458648cdc022f",
        "notice": "FFmpeg",
        "scope": "required",
    },
    {
        "name": "onnxruntime",
        "version": "1.32.0",
        "license": "MIT",
        "url": "https://github.com/microsoft/onnxruntime",
        "hash": "aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127",
        "notice": "ONNX Runtime",
        "scope": "required",
    },
    {
        "name": "cpp-httplib",
        "version": "0.72.0",
        "license": "MIT",
        "url": "https://github.com/yhirose/cpp-httplib",
        "hash": "9de44ef21c61ed0ab09d2f3d3ee31fb3d51b7c2926c6da4623f409df8ba2f510",
        "notice": "cpp-httplib",
        "scope": "required",
    },
    {
        "name": "microsoft-webview2-sdk",
        "version": "1.0.4402.50",
        "license": "BSD-3-Clause",
        "url": "https://learn.microsoft.com/microsoft-edge/webview2/",
        "hash": "Microsoft.Web.WebView2.1.0.4402.50",
        "notice": "Microsoft Edge WebView2",
        "scope": "required",
    },
    {
        "name": "gtk3",
        "version": "system",
        "license": "LGPL-2.1-or-later",
        "url": "https://www.gtk.org/",
        "notice": "GTK 3",
        "scope": "system",
    },
    {
        "name": "webkit2gtk-4.1",
        "version": "system",
        "license": "LGPL-2.1-or-later",
        "url": "https://webkitgtk.org/",
        "notice": "WebKitGTK",
        "scope": "system",
    },
    {
        "name": "dfine-nano-coco",
        "version": "dfine_nano_coco_v1",
        "license": "Apache-2.0",
        "url": "https://github.com/Peterande/D-FINE",
        "notice": "D-FINE",
        "scope": "model",
    },
]


def project_version() -> str:
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    match = re.search(r"project\(safe_sentinel\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)", text)
    if not match:
        raise SystemExit("cannot determine project version from CMakeLists.txt")
    return match.group(1)


def git_sha() -> str:
    try:
        out = subprocess.check_output(
            ["git", "-C", str(ROOT), "rev-parse", "--short=12", "HEAD"], text=True
        )
        return out.strip()
    except Exception:
        return "unknown"


def check() -> list[str]:
    errors: list[str] = []
    licenses_dir = ROOT / "licenses"
    for name in REQUIRED_LICENSE_FILES:
        path = licenses_dir / name
        if not path.is_file() or path.stat().st_size == 0:
            errors.append(f"missing or empty license file: licenses/{name}")
    notices_path = ROOT / "THIRD_PARTY_NOTICES.md"
    if not notices_path.is_file():
        errors.append("missing THIRD_PARTY_NOTICES.md")
        return errors
    notices = notices_path.read_text(encoding="utf-8")
    for component in COMPONENTS:
        marker = component["notice"]
        if marker not in notices:
            errors.append(f"THIRD_PARTY_NOTICES.md does not mention {marker!r}")
    deps = (ROOT / "cmake" / "Dependencies.cmake").read_text(encoding="utf-8")
    for line in deps.splitlines():
        stripped = line.strip()
        if stripped.startswith("#"):
            continue
        if "--enable-gpl" in line or "--enable-nonfree" in line or "-enable-gpl" in line:
            errors.append("cmake/Dependencies.cmake appears to enable GPL/nonfree FFmpeg")
            break
    return errors


def make_sbom() -> dict:
    version = project_version()
    sha = git_sha()
    timestamp = _dt.datetime.now(_dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    components = []
    for item in COMPONENTS:
        component = {
            "type": "library" if item["scope"] != "model" else "machine-learning-model",
            "name": item["name"],
            "version": item["version"],
            "licenses": [{"license": {"id": item["license"]}}],
            "externalReferences": [{"type": "website", "url": item["url"]}],
            "properties": [
                {"name": "safe-sentinel:scope", "value": item["scope"]},
                {"name": "safe-sentinel:notice", "value": item["notice"]},
            ],
        }
        if item.get("hash"):
            component["properties"].append(
                {"name": "safe-sentinel:pinned-revision-or-hash", "value": item["hash"]}
            )
        components.append(component)
    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "version": 1,
        "metadata": {
            "timestamp": timestamp,
            "tools": [
                {"vendor": "Safe Sentinel", "name": "check_licenses.py", "version": version}
            ],
            "component": {
                "type": "application",
                "name": "safe-sentinel",
                "version": f"{version}+{sha}",
                "licenses": [{"license": {"name": "Proprietary"}}],
            },
        },
        "components": components,
    }


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sbom", type=Path, help="write a CycloneDX 1.5 JSON SBOM here")
    args = parser.parse_args(argv)
    errors = check()
    if errors:
        for error in errors:
            print(f"ERROR: {error}", file=sys.stderr)
        return 1
    print("License checks passed: all required license texts and notices are present.")
    if args.sbom:
        args.sbom.parent.mkdir(parents=True, exist_ok=True)
        args.sbom.write_text(json.dumps(make_sbom(), indent=2) + "\n", encoding="utf-8")
        print(f"Wrote CycloneDX SBOM: {args.sbom}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
