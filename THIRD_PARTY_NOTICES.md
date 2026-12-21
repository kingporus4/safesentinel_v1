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
- FFmpeg is **not** linked into the main engine or into `safe-sentinel`. Only
  the separate `sentinel-media-child` executable links the shared LGPL
  libraries:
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
- See `docs/adr/ADR-001-media-isolation.md` for the process boundary and
  `docs/adr/ADR-002-clip-codec-licensing.md` for the codec licensing boundary.

## Models and datasets

| Component | Version / revision | License | Obligation |
|---|---|---|---|
| D-FINE Nano COCO (`dfine_nano_coco_v1`, `dfine_nano.onnx`) | source commit `c09540b2475cc6eff45b1e1322bbb28eea19bb26`; checkpoint `dfine_n_coco.pth` SHA-256 `41973938d2784d38a9836990d805b8392855ebf611aba55f0f7add90e110744c` | Apache-2.0 | Include the Apache-2.0 license text and NOTICE attribution (`licenses/D-FINE.txt`); record source/checksum in `models/manifest.json`. |

The exported ONNX (SHA-256
`13ef4751802907ccd531d2f07c4cfd5792b4136ef79e868f676f948d7a08936d`) is
produced by `tools/export_models.py`. Model binaries are not committed; they
are exported or fetched and verified against `models/manifest.json`.

## Planned runtime components (later phases; not linked yet)

| Component | License | Obligation / notes |
|---|---|---|
| ONNX Runtime (CPU) | MIT | Copyright notice in distribution. Phase 2. |
| OpenH264 | BSD-2-Clause (binary distribution terms and H.264 patent licensing require legal review) | Primary H.264 clip encoder candidate behind `ClipEncoder`; pending legal clearance. See `docs/adr/ADR-002-clip-codec-licensing.md`. Phase 4. |
| cpp-httplib | MIT | Copyright notice in distribution. Phase 5. |
| Timezone data / date library | MIT | Copyright notice; document tzdb update process. Phase 3. |

Note: OpenCV imgproc/imgcodecs and FFmpeg's muxing/encoding side are part of
the Phase 1 pinned build inputs but are not yet exercised by evidence or clip
code (Phases 2-4). The FFmpeg libav headers are included by
`sentinel-media-child` only.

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
   the pinned BtbN build revision.
