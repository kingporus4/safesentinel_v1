#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

#include "media/frame_source.hpp"

namespace sentinel::media {

struct TestVideoOptions {
  int width = 640;
  int height = 360;
  double fps = 10.0;
  std::uint64_t max_frames = 0;
  bool pace_realtime = false;
  std::int64_t pts_origin_ms = 0;
};

class TestVideoSource final : public IFrameSource {
 public:
  explicit TestVideoSource(TestVideoOptions options = {});
  ~TestVideoSource() override;

  TestVideoSource(const TestVideoSource&) = delete;
  TestVideoSource& operator=(const TestVideoSource&) = delete;

  bool start() override;
  bool read(Frame& out, int timeout_ms) override;
  void stop() override;
  [[nodiscard]] SourceHealth health() const override;

 private:
  TestVideoOptions options_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool running_ = false;
  std::uint64_t emitted_ = 0;
  std::int64_t next_due_mono_ms_ = 0;
  std::int64_t last_frame_mono_ms_ = 0;
  SourceState state_ = SourceState::stopped;
};

}  // namespace sentinel::media
