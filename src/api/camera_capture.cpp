#include "api/camera_capture.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <opencv2/imgcodecs.hpp>

#include "core/redact.hpp"
#include "media/process_ffmpeg_source.hpp"

namespace sentinel::api {
namespace {

bool is_rtsp_url(const std::string& url) {
  return url.rfind("rtsp://", 0) == 0 || url.rfind("rtsps://", 0) == 0;
}

}  // namespace

core::Result<CapturedSnapshot> capture_snapshot(const std::string& url,
                                                const std::string& transport, int width,
                                                int height, int timeout_ms,
                                                const std::string& child_executable) {
  if (url.empty()) {
    return core::Error{core::ErrorCode::invalid_argument, "camera URL is empty", "camera_capture"};
  }
  const int bounded_timeout = std::clamp(timeout_ms, 500, 60'000);
  media::ProcessFfmpegOptions options;
  options.input = url;
  options.rtsp = is_rtsp_url(url);
  options.rtsp_transport = transport == "udp" ? "udp" : "tcp";
  options.width = std::clamp(width, 160, 1920);
  options.height = std::clamp(height, 120, 1080);
  options.stall_timeout_ms = bounded_timeout;
  options.io_timeout_ms = bounded_timeout;
  options.reconnect_backoff_ms = {300};
  options.failed_auth_retry_ms = 60'000;
  options.pace_realtime = false;
  options.loop = false;
  options.max_frames = 5;
  options.graceful_stop_ms = 200;
  options.child_executable = child_executable;
  options.reconnect_on_clean_exit = false;

  media::ProcessFfmpegSource source(options);
  if (!source.start()) {
    const media::SourceHealth health = source.health();
    return core::Error{core::ErrorCode::io_error,
                       "cannot open camera stream: " +
                           (health.last_error.empty() ? std::string("source failed to start")
                                                      : core::redact::text(health.last_error)),
                       "camera_capture"};
  }

  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(bounded_timeout + 1000);
  CapturedSnapshot snapshot;
  std::string last_error;
  bool have_frame = false;
  media::Frame frame;
  while (std::chrono::steady_clock::now() < deadline) {
    if (source.read(frame, 100) && !frame.bgr.empty() && frame.bgr.type() == CV_8UC3) {
      std::vector<std::uint8_t> encoded;
      const std::vector<int> params{cv::IMWRITE_JPEG_QUALITY, 88};
      try {
        if (cv::imencode(".jpg", frame.bgr, encoded, params) && !encoded.empty()) {
          snapshot.jpeg = std::move(encoded);
          snapshot.width = frame.bgr.cols;
          snapshot.height = frame.bgr.rows;
          have_frame = true;
          break;
        }
      } catch (const cv::Exception&) {
        last_error = "cannot encode snapshot";
      }
    }
    const media::SourceHealth health = source.health();
    if (!health.last_error.empty()) {
      last_error = core::redact::text(health.last_error);
    }
    if (health.state == media::SourceState::failed ||
        health.state == media::SourceState::failed_auth ||
        health.state == media::SourceState::stopped) {
      break;
    }
  }
  source.stop();
  if (!have_frame) {
    return core::Error{core::ErrorCode::io_error,
                       "no frame captured" +
                           (last_error.empty() ? std::string{} : ": " + last_error),
                       "camera_capture"};
  }
  return snapshot;
}

}  // namespace sentinel::api
