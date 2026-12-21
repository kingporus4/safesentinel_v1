#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "media/frame_source.hpp"

namespace sentinel::media {

// Supervision policy for one FFmpeg decode child (ADR-001). The child owns the
// RTSP connection and all bitstream parsing/decoding; this process only
// supervises it and parses the length-prefixed BGR24 frame stream from the
// child's stdout. The child is never exposing decoded bitstream in-process.
struct ProcessFfmpegOptions {
  std::string input;                          // rtsp:// URL or file path
  bool rtsp = false;                          // pass RTSP transport+timeout options
  std::string rtsp_transport = "tcp";         // "tcp" | "udp"
  int width = 640;                            // analysis frame width
  int height = 360;                           // analysis frame height
  int stall_timeout_ms = 8000;                // no-frame deadline before kill+reconnect
  std::vector<int> reconnect_backoff_ms{1000, 2000, 5000, 10000, 30000};
  int failed_auth_retry_ms = 60000;           // slow retry after 401/403
  int io_timeout_ms = 8000;                   // child socket/open timeout
  bool pace_realtime = false;                 // pace frames to stream PTS
  bool loop = false;                          // loop file input
  std::uint64_t max_frames = 0;               // 0 = unlimited
  int max_consecutive_decode_errors = 50;
  bool reconnect_on_clean_exit = true;        // false: exit 0 = end of stream
  int graceful_stop_ms = 250;
  std::string child_executable;               // empty = default_media_child_executable()
  bool test_pattern = false;                  // deterministic synthetic source (no input)
  double test_pattern_fps = 10.0;
};

// Supervised FFmpeg child adapter (Section 6.2, ADR-001). Implementations are
// never shared across cameras and are not internally synchronized: one thread
// owns start/read/stop; health() may be called from a monitor thread.
class ProcessFfmpegSource final : public IFrameSource {
 public:
  explicit ProcessFfmpegSource(ProcessFfmpegOptions options);
  ~ProcessFfmpegSource() override;

  bool start() override;
  bool read(Frame& out, int timeout_ms) override;
  void stop() override;
  [[nodiscard]] SourceHealth health() const override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::media
