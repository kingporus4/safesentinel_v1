#pragma once

#include <cstdint>

#include "media/frame_source.hpp"

namespace sentinel::media {

struct FrameSelection {
  bool analysis = false;
  bool evidence = false;
};

class FrameSampler {
 public:
  FrameSampler(double analysis_fps, double evidence_fps);

  FrameSelection select(const Frame& frame);
  void reset();

  [[nodiscard]] double analysis_fps() const noexcept { return analysis_fps_; }
  [[nodiscard]] double evidence_fps() const noexcept { return evidence_fps_; }

 private:
  struct Track {
    double interval_ms = 0.0;
    double accumulator_ms = 0.0;
    std::int64_t last_ts_ms = 0;
    bool has_last = false;
  };

  static bool init_interval(double fps, double& interval_ms);
  static bool advance(Track& track, std::int64_t ts_ms);

  double analysis_fps_ = 0.0;
  double evidence_fps_ = 0.0;
  Track analysis_;
  Track evidence_;
};

}  // namespace sentinel::media
