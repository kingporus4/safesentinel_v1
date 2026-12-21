#include "media/test_video_source.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <stdexcept>

#include <opencv2/core.hpp>

#include "core/time.hpp"

namespace sentinel::media {
namespace {

constexpr int kBackgroundBlue = 20;
constexpr int kBackgroundGreen = 24;
constexpr int kBackgroundRed = 28;
constexpr int kMarkerBlue = 60;
constexpr int kMarkerGreen = 200;
constexpr int kMarkerRed = 250;

std::int64_t frame_pts_ms(const TestVideoOptions& options, std::uint64_t index) {
  const auto offset =
      static_cast<std::int64_t>(std::llround(static_cast<double>(index) * 1000.0 / options.fps));
  return options.pts_origin_ms + offset;
}

cv::Mat render_frame(const TestVideoOptions& options, std::uint64_t index) {
  cv::Mat frame(options.height, options.width, CV_8UC3,
                cv::Scalar(kBackgroundBlue, kBackgroundGreen, kBackgroundRed));
  const int size = std::max(8, std::min(options.width, options.height) / 6);
  const int travel = std::max(1, options.width - size);
  const int x = static_cast<int>(index % static_cast<std::uint64_t>(travel + 1));
  const int y = (options.height - size) / 2;
  if (x >= 0 && x + size <= options.width && y >= 0 && y + size <= options.height) {
    cv::Mat box = frame(cv::Rect(x, y, size, size));
    box.setTo(cv::Scalar(kMarkerBlue, kMarkerGreen, kMarkerRed));
  }
  return frame;
}

}  // namespace

TestVideoSource::TestVideoSource(TestVideoOptions options) : options_(options) {
  if (options_.width < 16 || options_.height < 16 || options_.width > 4096 ||
      options_.height > 4096) {
    throw std::invalid_argument("TestVideoSource dimensions out of range");
  }
  if (!std::isfinite(options_.fps) || options_.fps <= 0.0 || options_.fps > 120.0) {
    throw std::invalid_argument("TestVideoSource fps must be in (0, 120]");
  }
}

TestVideoSource::~TestVideoSource() { stop(); }

bool TestVideoSource::start() {
  std::lock_guard<std::mutex> lock(mutex_);
  emitted_ = 0;
  last_frame_mono_ms_ = 0;
  next_due_mono_ms_ = core::mono_now_ms();
  running_ = true;
  state_ = SourceState::streaming;
  return true;
}

void TestVideoSource::stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ && state_ == SourceState::stopped) {
      return;
    }
    running_ = false;
    state_ = SourceState::stopped;
  }
  cv_.notify_all();
}

bool TestVideoSource::read(Frame& out, int timeout_ms) {
  std::uint64_t index = 0;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!running_) {
      return false;
    }
    if (options_.max_frames != 0 && emitted_ >= options_.max_frames) {
      running_ = false;
      state_ = SourceState::stopped;
      return false;
    }

    if (options_.pace_realtime) {
      const auto now = core::mono_now_ms();
      if (next_due_mono_ms_ > now) {
        const auto wait_ms = next_due_mono_ms_ - now;
        if (timeout_ms >= 0 && wait_ms > timeout_ms) {
          return false;
        }
        cv_.wait_for(lock, std::chrono::milliseconds(wait_ms),
                     [this] { return !running_; });
        if (!running_) {
          return false;
        }
      }
      const auto after_wait = core::mono_now_ms();
      const double interval_ms = 1000.0 / options_.fps;
      next_due_mono_ms_ = std::max(next_due_mono_ms_ + static_cast<std::int64_t>(std::llround(interval_ms)),
                                   after_wait + 1);
    }

    index = emitted_;
    ++emitted_;
    last_frame_mono_ms_ = core::mono_now_ms();
  }

  out.seq = index;
  out.pts_ms = frame_pts_ms(options_, index);
  out.recv_wall_ms = core::utc_now_ms();
  out.recv_mono_ms = core::mono_now_ms();
  out.width = options_.width;
  out.height = options_.height;
  out.bgr = render_frame(options_, index);
  return true;
}

SourceHealth TestVideoSource::health() const {
  std::lock_guard<std::mutex> lock(mutex_);
  SourceHealth health;
  health.state = state_;
  health.frames_decoded = emitted_;
  health.last_frame_mono_ms = last_frame_mono_ms_;
  return health;
}

}  // namespace sentinel::media
