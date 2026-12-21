# ADR-002: Evidence Clip Codec and Licensing Boundary

- **Status:** Accepted (Phase 0 architecture lock)
- **Date:** 2026-12-21
- **Deciders:** Safe Sentinel owner / architecture baseline v1.2
- **Related:** `SYSTEM_ARCHITECTURE_AND_PLAN.md` Sections 6.11, 14.3, 15.2,
  17.1 (O-04), 18.5; `src/evidence/clip_encoder.hpp`;
  `docs/adr/ADR-001-media-isolation.md`

## Context

Every confirmed alert must carry a playable evidence clip (default 5 FPS,
10 s post-roll, pre-roll + post-roll bounded by `max_clip_seconds`), while the
product is sold as closed-source commercial software. GPL/AGPL components in
the default build would block commercial distribution (risk R-08), and an
encoder that produces files unplayable in common browsers, VLC, or Windows
Media Player would make the evidence feature unusable in the field.

The locked baseline requires:

- Codec choice isolated behind `ClipEncoder` so the encoder can be swapped
  without touching capture, rules, or alerting.
- LGPL-only FFmpeg (dynamically linked, no `--enable-gpl`, no
  `--enable-nonfree`), with a permissive first-choice H.264 encoder and native
  FFmpeg fallbacks; zero GPL components in the default build.
- Playback validation in Chrome/Edge/Firefox HTML5 video, VLC, and Windows
  Media Player before the pilot gate.
- Legal/licensing review of the selected encoders before commercial GA.

## Decision

All clip encoding goes through the `ClipEncoder` interface. The default
selection order at runtime is:

1. **Primary: OpenH264 (H.264) in MP4** - OpenH264 encoder (BSD-2-Clause)
   muxed through the LGPL-only FFmpeg libavformat muxer, dynamically linked.
   Selected only when the OpenH264 runtime library is present, initializes,
   and passes the playback validation matrix below.
2. **Fallback 1: FFmpeg native MPEG-4 Part 2 (`mpeg4`) in MP4** - from the
   LGPL-only FFmpeg build, no external encoder dependency.
3. **Fallback 2: MJPEG in AVI** - universally decodable, largest files;
   used when neither H.264 nor MPEG-4 initialization succeeds.

Additional rules:

- **Excluded codecs:** `libx264` and every GPL/AGPL library, codec, or FFmpeg
  build option; `--enable-gpl`, `--enable-nonfree`, `--enable-libx264`, and
  GPL x264 binaries are forbidden in default builds and packaging. No AGPL
  model weights are bundled (D-FINE Nano is Apache-2.0; see
  `models/manifest.json`).
- **Selection behavior:** the evidence layer probes available encoders at
  startup, picks the first healthy one in the order above, and records the
  selected codec name in logs/metrics and event diagnostics. If a selected
  encoder fails during `encode()`, the operation returns an error and the
  evidence job may fall back to the next available encoder; if all fail, the
  snapshot is still saved and the event's clip status records the failure.
- **Atomic output:** `ClipEncoder` implementations write to a temporary
  container file next to the destination, finalize and close it, then rename
  it into place so partial clips never appear as `ready`.
- **FFmpeg obligations:** ship the LGPL-2.1+ license text and the exact
  corresponding FFmpeg source offer/relinkable dynamic libraries used in
  packaging; never statically link LGPL FFmpeg into the product binary. The
  FFmpeg build configuration is fixed in packaging scripts and reviewed before
  release.
- **OpenH264 caveat:** source is BSD-2-Clause, but prebuilt binary
  distribution (e.g., Cisco-provided binaries) carries separate terms that
  require legal review before commercial shipping. In addition, H.264 patent
  licensing (e.g., via a patent pool) is distinct from copyright licensing and
  must be reviewed before GA. If OpenH264 is not cleared, the FFmpeg native
  `mpeg4` fallback becomes the shipping default without changing any
  interfaces; the fallback list itself is locked.
- **Playback gate:** before pilot/GA, generated clips from each selected
  codec must be verified to play in Chrome, Edge, Firefox HTML5 video, VLC,
  and Windows Media Player. If the primary OpenH264 output fails any target
  player, switch the default to the FFmpeg native fallback before the gate.

## Alternatives Considered

| Option | Why not |
|---|---|
| `libx264` (or FFmpeg with `--enable-gpl`) | GPL-2.0; incompatible with closed-source commercial distribution without separate licensing. Excluded. |
| Bundled system `ffmpeg` binary found on `PATH` | Uncontrolled build flags and license state; fails reproducibility and compliance. Only our reviewed LGPL build is shipped. |
| Hardware encoders (NVENC/QSV/VAAPI) | Not available on the CPU-only N1xx/i3 reference hardware; may be added later as additional `ClipEncoder` implementations. |
| MJPEG-only from day one | Simplest and permissively licensed, but files are much larger and H.264 is expected for browser playback and storage efficiency; retained as last fallback. |

## Consequences

- **Positive:** codec decisions are isolated in one interface; the default
  stack contains only permissive/LGPL components; the product can degrade to
  universally playable MJPEG if an encoder is unavailable; compliance work is
  explicit and auditable through `THIRD_PARTY_NOTICES.md` and the model
  manifest.
- **Negative:** OpenH264 adds a binary dependency and legal review workload
  (binary terms + H.264 patents); multiple codec paths need playback testing;
  MPEG-4/MJPEG fallbacks have trade-offs (compatibility vs size).
- **Actions before GA:** confirm OpenH264 binary/H.264 patent terms with legal
  counsel; complete the five-player playback matrix; generate SBOM via
  `tools/check_licenses.py` and finalize `THIRD_PARTY_NOTICES.md`; verify no
  GPL/AGPL binaries in installers.
- **Phase 0 status:** decision recorded and `ClipEncoder` interface locked in
  `src/evidence/clip_encoder.hpp`; encoder implementations and playback
  validation arrive in Phase 4/7. Phase 0 ships no clip encoder.
- **Phase 4 status:** the FFmpeg libav implementation is in
  `src/evidence/ffmpeg_clip_encoder.cpp` (`FfmpegClipEncoder`): JPEG frames are
  converted with libswscale, encoded with `libopenh264` (H.264 yuv420p, MP4
  with `movflags=+faststart`), then `mpeg4` (MP4) and `mjpeg` (AVI, YUVJ420P)
  fallbacks. Startup probes candidates in this order (`clip_encoder_available`,
  `create_available_clip_encoders`); `EvidenceService` records the selected
  chain, retries once across it, writes `<final>.tmp` and finalizes atomically.
  Unit tests decode the generated MP4/AVI files with libavformat/libavcodec
  and check `moov` precedes `mdat`; the five-player manual playback matrix and
  the OpenH264 legal review remain open gates before GA.
