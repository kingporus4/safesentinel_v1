# Third-Party Notices

Safe Sentinel is distributed as a closed-source commercial product. The default
build intentionally contains **no GPL, AGPL, or non-free components**. Every
third-party component is pinned by version and content hash (see
`cmake/Dependencies.cmake`, `vcpkg.json`, and `models/manifest.json`).

This file lists the components and their license obligations. Full license
texts for the components currently referenced are collected under `licenses/`.
The complete notice bundle for installers is reviewed before general
availability (see `SYSTEM_ARCHITECTURE_AND_PLAN.md` Section 18.5).

## Phase 0 foundation components (still linked)

| Component | Version | License | Copyright / notice | License text |
|---|---|---|---|---|
| nlohmann/json | 3.12.0 | MIT | Copyright (c) 2013-2025 Niels Lohmann | `licenses/nlohmann_json.txt` |
| pboettch/json-schema-validator | 2.4.1 | MIT | Copyright (c) 2016 Patrick Boettcher | `licenses/json_schema_validator.txt` |
| spdlog | 1.16.0 | MIT | Copyright (c) 2016 Gabi Melman | `licenses/spdlog.txt` |
| {fmt} (bundled in spdlog) | bundled | MIT | Copyright (c) 2012-present Victor Zverovich and {fmt} contributors | `licenses/fmt.txt` |
| libsodium | 1.0.22 | ISC | Copyright (c) 2013-2025 Frank Denis | `licenses/libsodium.txt` |
| SQLite amalgamation | 3.55.0 | Public domain | SQLite is in the public domain; courtesy notice only | - |
| GoogleTest | 1.17.0 | BSD-3-Clause | Copyright 2008, Google Inc. Test-only; not distributed | `licenses/googletest.txt` |

Windows builds link the official libsodium 1.0.22 MinGW/MSVC prebuilt static
archives (hash-pinned in `cmake/Dependencies.cmake`). Linux builds link the
system `libsodium` development package.

## Phase 1 media components

| Component | Version | License | Copyright / notice | License text |
|---|---|---|---|---|
| OpenCV (core, imgproc, imgcodecs; built statically from source) | 4.14.0 | Apache-2.0 | Copyright (C) 2000-2025 OpenCV Foundation, Intel, Willow Garage, NVIDIA, AMD, Itseez, and contributors | `licenses/opencv.txt`, `licenses/opencv_COPYRIGHT.txt` |
| FFmpeg libav: libavformat, libavcodec, libavutil, libswscale (+ runtime libswresample) | 8.1.4 (BtbN `autobuild-2026-12-20-12-53`, `ffmpeg-n8.1.4-43-gfc652537fd`) | LGPL-2.1+ (LGPL-only build, dynamic link) | FFmpeg developers; the pinned archive ships the LGPL-3.0 text | `licenses/ffmpeg_lgpl.txt` |

- OpenCV is fetched from the pinned 4.14.0 tarball and built statically with
  `BUILD_LIST=core,imgproc,imgcodecs`; optional third-party components (CUDA,
  OpenCL, IPP, FFmpeg/GStreamer backends, GUI) are disabled. It is linked into
  `sentinel_media` for the decoded-frame `cv::Mat` model and the deterministic
  test source. The notices file carries the OpenCV copyright statement and
  Apache-2.0 license text.
- FFmpeg is linked dynamically into two executables:
  - The separate `sentinel-media-child` executable links the shared LGPL
    libraries for **decoding** untrusted camera bitstreams outside the main
    engine address space (ADR-001).
  - Since Phase 4, `safe-sentinel` (through `sentinel_evidence`) also links the
    same dynamic LGPL libraries for **encoding and muxing evidence clips
    only**: `ffmpeg_clip_encoder.cpp` uses libavcodec's `libopenh264` H.264
    encoder (with native `mpeg4`/`mjpeg` fallbacks) and libavformat's `mp4`/
    `avi` muxers. The main process still never decodes a video bitstream:
    evidence frames are JPEGs decoded by OpenCV `imgcodecs`.
  - Windows: hash-pinned BtbN FFmpeg-Builds LGPL shared archive (SHA-256
    `3fb0f39d042aa5ad724ec7b32286dc25154c1b7843fa973cc46458648cdc022f`);
    both MinGW and MSVC import libraries come from the same archive. The
    runtime copies `avformat-62.dll`, `avcodec-62.dll`, `avutil-60.dll`,
    `swscale-9.dll`, and `swresample-6.dll` next to the executables.
  - Linux: distro packages `libavformat-dev`, `libavcodec-dev`,
    `libavutil-dev`, `libswscale-dev` (shared libraries).
  - The build never enables `--enable-gpl` or `--enable-nonfree`. Packaging
    must ship the license text, the exact corresponding FFmpeg source offer,
    and the relinkable shared libraries. The `avdevice`/`avfilter` DLLs and
    the `ffmpeg`/`ffplay`/`ffprobe` CLI binaries from the Windows archive are
    not part of the runtime set and must not be shipped.
  - The pinned FFmpeg build includes the OpenH264 encoder (`libopenh264`);
    OpenH264 is BSD-2-Clause, but binary distribution terms and H.264 patent
    licensing require legal review before GA. If it is not cleared, the
    ADR-002 fallback order (`mpeg4` in MP4, `mjpeg` in AVI) becomes the
    shipping default without interface changes.
- See `docs/adr/ADR-001-media-isolation.md` for the process boundary and
  `docs/adr/ADR-002-clip-codec-licensing.md` for the codec licensing boundary.

## Phase 2 vision components

| Component | Version | License | Copyright / notice | License text |
|---|---|---|---|---|
| ONNX Runtime (CPU execution provider, prebuilt shared library) | 1.32.0 | MIT | Copyright (c) Microsoft Corporation; the archive ships `ThirdPartyNotices.txt` | `licenses/onnxruntime.txt`, `licenses/onnxruntime_ThirdPartyNotices.txt` |

- ONNX Runtime is fetched from the pinned official release archives:
  Windows `onnxruntime-win-x64-1.32.0.zip` (SHA-256
  `aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127`) and
  Linux `onnxruntime-linux-x64-1.32.0.tgz` (SHA-256
  `bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503`).
  The CPU execution provider is the only provider linked; the GPU/provider
  bridge libraries in the Windows archive are not part of the runtime set.
- The Windows `onnxruntime.dll` links dynamically against the Microsoft Visual
  C++ runtime (`VCRUNTIME140*.dll`, `MSVCP140*.dll`). Packaging must include
  the redistributable or guarantee it is installed on the target machine.
  Linux must ship `libonnxruntime.so.1.32.0` (SONAME `libonnxruntime.so.1`).
- Model weights remain covered by the "Models and datasets" section below
  (D-FINE Nano, Apache-2.0); the model file is SHA-256 verified before load.

## Models and datasets

| Component | Version / revision | License | Obligation |
|---|---|---|---|
| D-FINE Nano COCO (`dfine_nano_coco_v1`, `dfine_nano.onnx`) | source commit `c09540b2475cc6eff45b1e1322bbb28eea19bb26`; checkpoint `dfine_n_coco.pth` SHA-256 `41973938d2784d38a9836990d805b8392855ebf611aba55f0f7add90e110744c` | Apache-2.0 | Include the Apache-2.0 license text and NOTICE attribution (`licenses/D-FINE.txt`); record source/checksum in `models/manifest.json`. |

The exported ONNX (SHA-256
`13ef4751802907ccd531d2f07c4cfd5792b4136ef79e868f676f948d7a08936d`) is
produced by `tools/export_models.py`. Model binaries are not committed; they
are exported or fetched and verified against `models/manifest.json`.

## Phase 4 evidence and alert components

| Component | Version | License | Copyright / notice | License text |
|---|---|---|---|---|
| cpp-httplib (header-only; embedded API server + mock HTTP servers in tests) | 0.72.0 | MIT | Copyright (c) 2017 yhirose; SHA-256 `9de44ef21c61ed0ab09d2f3d3ee31fb3d51b7c2926c6da4623f409df8ba2f510` | `licenses/cpp-httplib_LICENSE.txt` |
| libcurl (Linux only, system shared library: alert HTTP/HTTPS client) | distro package (`libcurl4-openssl-dev`) | curl (MIT-like) | Copyright (c) Daniel Stenberg and contributors; linked dynamically, not bundled | distro license (`/usr/share/doc/libcurl4/copyright`) |
| WinHTTP (Windows only: alert HTTP/HTTPS client) | OS component | Microsoft Windows SDK / OS terms | Part of Windows 10+; no third-party code linked | - |

- Alert delivery uses the platform HTTP stack (`src/alert/http_client.cpp`):
  WinHTTP on Windows and libcurl on Linux, with system certificate
  verification enabled for `https://` endpoints (Telegram Bot API, webhooks).
  The TLS stack is therefore the operating system's/distro's, not a bundled
  library. Linux packages must declare the `libcurl4` runtime dependency.
- cpp-httplib is compiled header-only (`HTTPLIB_COMPILE=OFF`) with OpenSSL,
  wolfSSL, MbedTLS, zlib, brotli and zstd support disabled. Since Phase 5 it
  powers the embedded HTTP API/Web UI server in `safe-sentinel` (`src/api/`)
  as well as the mock Telegram Bot API / webhook servers used by integration
  tests. Built-in TLS is not enabled in this build; the UI is intended for
  LAN use or behind a TLS reverse proxy.
- No GPL/AGPL codecs are linked: the shipped FFmpeg build is LGPL-only and the
  clip encoder chain is `libopenh264` (OpenH264, BSD-2-Clause) -> `mpeg4` ->
  `mjpeg` (see `docs/adr/ADR-002-clip-codec-licensing.md`).

## Phase 6 optional VLM verification hook

No VLM model, weights or client SDK are bundled or linked. The optional
`verification` feature calls an operator-configured OpenAI-compatible/local HTTP
endpoint using the platform HTTP client (WinHTTP on Windows / libcurl on Linux)
and sends only the event snapshot JPEG (base64 data URL), rule name and prompt
template. It is disabled by default (`verification.mode: "off"`). Operators are
responsible for the provider's terms and for reviewing what image data leaves
the site when enabling `async` or `gated` mode; endpoint URLs and API keys are
never returned by the API and the API key is resolved from an environment
variable or the encrypted secret store.

## Desktop shell components

| Component | Version | License | Copyright / notice | License text |
|---|---|---|---|---|
| Microsoft Edge WebView2 SDK (`WebView2.h`, `WebView2Loader.dll`) | 1.0.4402.50 | BSD-3-Clause | Copyright (C) Microsoft Corporation; the SDK archive ships `NOTICE.txt` with third-party notices | `licenses/webview2_LICENSE.txt`, `licenses/webview2_NOTICE.txt` |
| GTK 3 (Linux desktop shell; system shared libraries) | distro package (`libgtk-3-0t64` / `libgtk-3-0`) | LGPL-2.1-or-later | Copyright (C) GTK developers and contributors; linked dynamically, not bundled | distro license (`/usr/share/doc/libgtk-3-0t64/copyright`) |
| WebKitGTK 4.1 (`webkit2gtk-4.1`, `javascriptcoregtk-4.1`; Linux desktop shell; system shared libraries) | distro package (`libwebkit2gtk-4.1-0`) | LGPL-2.1-or-later / BSD-2-Clause | Copyright (C) WebKitGTK developers, Igalia, Apple, and contributors; linked dynamically, not bundled | distro license (`/usr/share/doc/libwebkit2gtk-4.1-0/copyright`) |

- The Windows desktop shell (`safe-sentinel-desktop.exe`) hosts the existing
  local web UI in a native window through the WebView2 loader. The loader DLL
  is staged next to the executable and redistributed under the BSD-3-Clause
  SDK license.
- The Microsoft Edge **WebView2 Runtime** is not bundled. Like the Windows
  App Runtime it is an Evergreen machine-wide component installed with Windows
  11 and current Windows 10 updates, or by an administrator from Microsoft's
  Evergreen Bootstrapper. The installer documentation lists it as a
  prerequisite on machines where it is absent.
- WebView2 is a Chromium-based browser engine: the web UI served by
  Safe Sentinel is local, same-origin, and Content-Security-Policy restricted
  to `'self'`; permission requests (camera, microphone, geolocation, etc.) are
  denied by the desktop host, and external links open in the default browser.
- The Linux desktop shell (`safe-sentinel-desktop`) uses the distribution's
  GTK 3 and WebKit2GTK 4.1 shared libraries. They are not bundled: the Linux
  packages declare them as `Recommends` (headless server installs do not need
  the desktop runtime libraries) and each distribution's own package supplies
  the license texts. The shell registers the same local bridge
  (`window.webkit.messageHandlers.safeSentinel`) as the Windows WebView2
  shell; permission requests are denied, external links open in the default
  browser, and downloads are saved to the user's Downloads folder with
  sanitized, collision-free file names.

## Planned runtime components (later phases; not linked yet)

| Component | License | Obligation / notes |
|---|---|---|
| OpenH264 | BSD-2-Clause (binary distribution terms and H.264 patent licensing require legal review) | Primary H.264 clip encoder candidate behind `ClipEncoder`, provided in Phase 4 through the FFmpeg `libopenh264` wrapper; pending legal clearance. If not cleared, ship the native `mpeg4`/`mjpeg` fallbacks. See `docs/adr/ADR-002-clip-codec-licensing.md`. |

Note: timezone rules come from the C++20 chrono tz database supplied by the
platform runtime (MSVC / libstdc++ tzdata); no timezone library or tzdata
snapshot is bundled by the project. Document the OS tzdata update process
before packaging.

Note: OpenCV `core` and `imgproc` are used by the Phase 2 vision pipeline
(`cv::Mat`, resize/color/morphology/masking); `imgcodecs` is used by the
Phase 4 evidence service for JPEG encode/decode of ring frames, snapshots and
clip frames. FFmpeg libav headers are included by `sentinel-media-child`
(decode) and `src/evidence/ffmpeg_clip_encoder.cpp` (encode/mux only).

## Excluded components

- `libx264` and any FFmpeg build with `--enable-gpl` or `--enable-nonfree`.
- AGPL-3.0 model weights (including Ultralytics YOLO releases) unless the
  customer or integrator holds a separate commercial license; none are bundled
  by default.

## Compliance actions before GA

1. Regenerate the final notice bundle and SBOM with `tools/check_licenses.py`.
2. Legal review of LGPL dynamic-linking obligations (FFmpeg: source offer and
   relinkable shared libraries), OpenH264 binary/H.264 patent terms, and the
   selected clip codec.
3. Verify no GPL/AGPL binaries or model weights appear in installers.
4. Confirm the shipped Windows FFmpeg DLL set is exactly the five libav/
   libswscale/libswresample DLLs and that the FFmpeg source offer points at
   the pinned BtbN build revision (the same DLLs serve the decode child and
   the main-process clip encoder).
5. Ship `onnxruntime.dll` together with the Microsoft Visual C++ runtime
   (`VCRUNTIME140*.dll`, `MSVCP140*.dll`) or an installer prerequisite /
   redistributable package; ship `libonnxruntime.so.1.32.0` on Linux.
6. Include `licenses/cpp-httplib_LICENSE.txt`, the libcurl license on Linux
   packages (`libcurl4` dependency), and the final OpenH264/H.264 legal
   decision in the installer notice bundle; complete the ADR-002 five-player
   playback matrix for the shipped clip codec.
7. Keep `licenses/webview2_LICENSE.txt` and `licenses/webview2_NOTICE.txt`
   together with `WebView2Loader.dll`, and record the Microsoft Edge WebView2
   Runtime (Evergreen) as a machine prerequisite in the desktop installer
   documentation and GA notice bundle.
8. Confirm the Linux desktop package keeps GTK 3 and WebKitGTK 4.1 as
   dynamically linked distribution dependencies (`Recommends`, not bundled)
   and that no GTK/WebKit binaries are copied into the Safe Sentinel archives.
