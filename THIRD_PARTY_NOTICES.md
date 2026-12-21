# Third-Party Notices

Safe Sentinel is distributed as a closed-source commercial product. The default
build intentionally contains **no GPL, AGPL, or non-free components**. Every
third-party component is pinned by version and content hash (see
`cmake/Dependencies.cmake`, `vcpkg.json`, and `models/manifest.json`).

This file lists the components and their license obligations. Full license
texts for the components currently referenced are collected under `licenses/`.
The complete notice bundle for installers is reviewed before general
availability (see `SYSTEM_ARCHITECTURE_AND_PLAN.md` Section 18.5).

## Components linked in the Phase 0 build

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

## Models and datasets

| Component | Version / revision | License | Obligation |
|---|---|---|---|
| D-FINE Nano COCO (`dfine_nano_coco_v1`, `dfine_nano.onnx`) | source commit `c09540b2475cc6eff45b1e1322bbb28eea19bb26`; checkpoint `dfine_n_coco.pth` SHA-256 `41973938d2784d38a9836990d805b8392855ebf611aba55f0f7add90e110744c` | Apache-2.0 | Include the Apache-2.0 license text and NOTICE attribution (`licenses/D-FINE.txt`); record source/checksum in `models/manifest.json`. |

The exported ONNX (SHA-256
`13ef4751802907ccd531d2f07c4cfd5792b4136ef79e868f676f948d7a08936d`) is
produced by `tools/export_models.py`. Model binaries are not committed; they
are exported or fetched and verified against `models/manifest.json`.

## Planned runtime components (later phases; not linked in Phase 0)

| Component | License | Obligation / notes |
|---|---|---|
| OpenCV (core, imgproc, imgcodecs only) | Apache-2.0 | License text + NOTICE in distribution. Phase 2. |
| ONNX Runtime (CPU) | MIT | Copyright notice in distribution. Phase 2. |
| FFmpeg libavformat/libavcodec/libavutil/libswscale | LGPL-2.1+ (LGPL-only build, dynamic link) | Build without `--enable-gpl`/`--enable-nonfree`; ship license text, source offer, and relinkable shared libraries. See `docs/adr/ADR-002-clip-codec-licensing.md`. Phase 1/2. |
| OpenH264 | BSD-2-Clause (binary distribution terms and H.264 patent licensing require legal review) | Primary H.264 clip encoder candidate behind `ClipEncoder`; pending legal clearance. See `docs/adr/ADR-002-clip-codec-licensing.md`. Phase 4. |
| cpp-httplib | MIT | Copyright notice in distribution. Phase 5. |
| Timezone data / date library | MIT | Copyright notice; document tzdb update process. Phase 3. |

## Excluded components

- `libx264` and any FFmpeg build with `--enable-gpl` or `--enable-nonfree`.
- AGPL-3.0 model weights (including Ultralytics YOLO releases) unless the
  customer or integrator holds a separate commercial license; none are bundled
  by default.

## Compliance actions before GA

1. Regenerate the final notice bundle and SBOM with `tools/check_licenses.py`.
2. Legal review of LGPL dynamic-linking obligations, OpenH264 binary/H.264
   patent terms, and the selected clip codec.
3. Verify no GPL/AGPL binaries or model weights appear in installers.
