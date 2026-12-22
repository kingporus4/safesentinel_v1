#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "baseline/baseline_config.hpp"
#include "track/tracker.hpp"

namespace sentinel::baseline {

// One finalized tumbling-window observation per (camera, zone, class)
// (Section 6.9):
//  - object_count: unique confirmed track ids whose anchor entered the zone
//    during the window,
//  - max_dwell_seconds: maximum dwell observed for tracks inside the zone,
//  - mean_speed: mean normalized speed of confirmed tracks inside the zone.
struct BaselineWindowObservation {
  std::string camera_id;
  std::string zone_id;
  std::string class_name;
  std::string zone_hash;
  std::int64_t window_start_utc_ms = 0;
  std::int64_t window_end_utc_ms = 0;
  int object_count = 0;
  double max_dwell_seconds = 0.0;
  double mean_speed = 0.0;
};

// Per-camera tumbling window aggregator. Tracks are sampled on every
// analysis frame; when the wall clock crosses a `bucket_minutes` boundary the
// previous window is finalized and returned. One instance per camera pipeline;
// not thread-safe.
class BaselineAggregator {
 public:
  explicit BaselineAggregator(BaselineCameraConfig config);

  // Feeds the current confirmed track snapshot at `now_utc_ms`. Returns the
  // finalized observations when a window boundary was crossed, otherwise an
  // empty vector.
  [[nodiscard]] std::vector<BaselineWindowObservation> update(
      const std::vector<track::Track>& tracks, std::int64_t now_utc_ms);

  [[nodiscard]] const BaselineCameraConfig& config() const noexcept { return config_; }
  [[nodiscard]] std::int64_t bucket_ms() const noexcept { return bucket_ms_; }
  [[nodiscard]] bool has_window() const noexcept { return initialized_; }

 private:
  struct Profile {
    std::size_t zone_index = 0;
    std::string class_name;
    std::string zone_hash;
  };
  struct WindowState {
    std::set<std::uint64_t> track_ids;
    double max_dwell_seconds = 0.0;
    double speed_sum = 0.0;
    std::uint64_t speed_samples = 0;
  };

  void accumulate(const std::vector<track::Track>& tracks);
  [[nodiscard]] std::vector<BaselineWindowObservation> finalize_window() const;

  BaselineCameraConfig config_;
  std::int64_t bucket_ms_ = 60000;
  std::vector<Profile> profiles_;
  std::vector<WindowState> states_;
  bool initialized_ = false;
  std::int64_t window_start_utc_ms_ = 0;
};

}  // namespace sentinel::baseline
