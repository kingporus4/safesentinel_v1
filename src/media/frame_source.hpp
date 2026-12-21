#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <opencv2/core/mat.hpp>

namespace sentinel::media {

// Decoded frame handed from a capture adapter to sampling/vision (Section 6.2).
// Phase 1 header: requires OpenCV core, so it is not part of the Phase 0 build.
struct Frame {
  std::uint64_t seq = 0;           // per-camera monotonically increasing frame number
  std::int64_t pts_ms = 0;         // stream PTS in ms (may be unknown)
  std::int64_t recv_wall_ms = 0;   // UTC wall clock at receive
  std::int64_t recv_mono_ms = 0;   // steady clock
  int width = 0;
  int height = 0;
  cv::Mat bgr;                     // decoded frame (analysis resolution)
};

enum class SourceState {
  connecting,
  streaming,
  reconnecting,
  failed_auth,
  stopped,
  failed,
};

inline constexpr std::string_view to_string(SourceState state) noexcept {
  switch (state) {
    case SourceState::connecting: return "connecting";
    case SourceState::streaming: return "streaming";
    case SourceState::reconnecting: return "reconnecting";
    case SourceState::failed_auth: return "failed_auth";
    case SourceState::stopped: return "stopped";
    case SourceState::failed: return "failed";
  }
  return "unknown";
}

struct SourceHealth {
  SourceState state = SourceState::connecting;
  std::uint64_t frames_decoded = 0;
  std::uint64_t decode_errors = 0;
  std::uint64_t reconnects = 0;
  std::int64_t last_frame_mono_ms = 0;
  std::string last_error;
};

// Ingestion boundary (Section 6.2, 17.3): passive read-only adapters
// (ProcessFfmpegSource, FileSource, TestVideoSource, later LocalFrameSource /
// DesktopCaptureSource) sit behind this interface so the pipeline stays
// unchanged. Implementations are never shared across cameras.
class IFrameSource {
 public:
  virtual ~IFrameSource() = default;
  IFrameSource(const IFrameSource&) = delete;
  IFrameSource& operator=(const IFrameSource&) = delete;

  virtual bool start() = 0;
  virtual bool read(Frame& out, int timeout_ms) = 0;  // false: timeout or closed
  virtual void stop() = 0;
  [[nodiscard]] virtual SourceHealth health() const = 0;

 protected:
  IFrameSource() = default;
};

}  // namespace sentinel::media
