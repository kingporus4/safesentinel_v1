#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "evidence/clip_encoder.hpp"

namespace sentinel::evidence {

// Codec preference from ADR-002 (LGPL-only default build, no GPL codecs).
enum class ClipCodec { openh264, mpeg4, mjpeg };

struct ClipCodecCandidate {
  ClipCodec codec;
  std::string_view encoder_name;  // FFmpeg encoder name
  std::string_view container;     // libavformat muxer short name
  std::string_view extension;     // container file extension (lowercase)
  int qscale = 0;                 // AV_CODEC_FLAG_QSCALE quality (non-H.264)
};

// Fixed priority order: libopenh264 (MP4) -> mpeg4 (MP4) -> mjpeg (AVI).
std::span<const ClipCodecCandidate> clip_codec_candidates() noexcept;

const ClipCodecCandidate& clip_codec_candidate(ClipCodec codec) noexcept;

// True when the encoder and muxer exist in the linked FFmpeg build and a probe
// encoder context opens successfully for a small frame.
bool clip_encoder_available(ClipCodec codec);

// FFmpeg libav ClipEncoder: encodes JPEG frames through a libavcodec video
// encoder and muxes them with libavformat. No bitstream decoder is involved.
//
// encode() normalizes request.output_path to this codec's container extension
// (e.g. "event.mp4" becomes "event.avi" for MJPEG), writes to "<final>.tmp",
// closes and finalizes the container, then atomically replaces the final path
// via evidence::atomic_replace_file(). The returned path is the finalized one.
class FfmpegClipEncoder final : public ClipEncoder {
 public:
  explicit FfmpegClipEncoder(ClipCodec codec);

  [[nodiscard]] ClipCodec codec() const noexcept { return codec_; }
  [[nodiscard]] std::string_view codec_name() const noexcept override;
  [[nodiscard]] std::string_view container() const noexcept;
  [[nodiscard]] std::string_view extension() const noexcept;
  [[nodiscard]] core::Result<std::filesystem::path> encode(
      const ClipEncodeRequest& request) override;

 private:
  ClipCodec codec_;
};

// Probes the ADR-002 chain and returns an encoder for every healthy codec, in
// priority order (first = preferred). May be empty if FFmpeg lacks all codecs.
std::vector<std::unique_ptr<ClipEncoder>> create_available_clip_encoders();

// First encoder from create_available_clip_encoders(), or nullptr when none of
// the candidates is usable.
std::unique_ptr<ClipEncoder> create_best_clip_encoder();

}  // namespace sentinel::evidence
