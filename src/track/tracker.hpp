#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "geom/polygon.hpp"
#include "track/box.hpp"
#include "track/kalman.hpp"
#include "vision/detection.hpp"

namespace sentinel::track {

struct TrackerOptions {
  float high_score_threshold = 0.5F;
  float low_score_threshold = 0.1F;
  float iou_match_threshold = 0.3F;
  float low_iou_match_threshold = 0.2F;
  int min_hits_to_confirm = 3;
  double confirm_window_seconds = 3.0;
  double max_lost_seconds = 2.0;
  double velocity_ema_alpha = 0.4;
  double confidence_ema_alpha = 0.3;
  float class_swap_penalty = 0.2F;
  int trajectory_points = 30;
  float kalman_q = 0.01F;
  float kalman_r = 0.1F;
  std::size_t max_hungarian_size = 100;
  float stationary_speed_threshold = 0.01F;  // frame widths / second
  float stationary_radius = 0.02F;            // anchor drift radius (normalized)
  float max_prediction_dt_seconds = 2.0F;
  int class_vote_memory = 20;
};

struct ZoneDefinition {
  std::string id;
  geom::Polygon polygon;
};

enum class TrackState { tentative, confirmed, lost, removed };

[[nodiscard]] std::string_view to_string(TrackState state) noexcept;

struct AnchorPoint {
  float x = 0.0F;
  float y = 0.0F;
  std::int64_t ts_mono_ms = 0;
};

struct ZoneDwell {
  bool inside = false;                // anchor currently inside the zone
  std::int64_t entered_mono_ms = 0;   // monotonic entry timestamp of the current visit
  float entry_anchor_x = 0.0F;        // anchor at entry (for displacement checks)
  float entry_anchor_y = 0.0F;
  double dwell_seconds = 0.0;         // current visit dwell (0 when outside)
  double max_dwell_seconds = 0.0;     // longest completed/current visit
};

struct Track {
  std::uint64_t id = 0;
  TrackState state = TrackState::tentative;
  int class_id = -1;
  std::string class_name;
  float confidence_ema = 0.0F;
  Box box;  // smoothed box in normalized analysis-frame coordinates
  std::int64_t first_seen_mono_ms = 0;
  std::int64_t last_seen_mono_ms = 0;  // last matched detection
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
  double age_seconds = 0.0;
  float anchor_x = 0.0F;
  float anchor_y = 0.0F;
  float velocity_x = 0.0F;     // widths / second (EMA smoothed, normalized per second)
  float velocity_y = 0.0F;
  float speed_norm = 0.0F;     // hypot(velocity_x, velocity_y)
  float heading_deg = 0.0F;    // atan2(velocity_y, velocity_x), [-180, 180]
  float acceleration_norm = 0.0F;
  double stationary_seconds = 0.0;
  std::deque<AnchorPoint> trajectory;
  std::map<std::string, ZoneDwell> zone_dwell;
};

// ByteTrack-lite + Kalman multi-object tracker (Sections 6.5 / 8.4):
// constant-velocity prediction, high/low-score two-stage Hungarian IoU
// association (greedy fallback above max_hungarian_size), TENTATIVE ->
// CONFIRMED -> LOST -> REMOVED lifecycle, class majority vote, EMA-smoothed
// kinematics, anchor trajectory, stationary accumulator and per-zone dwell.
// One instance per camera; not thread-safe.
class Tracker {
 public:
  explicit Tracker(TrackerOptions options = {}, std::vector<ZoneDefinition> zones = {});

  // Updates tracks with the detections of one analysis frame at `now_mono_ms`.
  void update(const std::vector<vision::Detection>& detections, std::int64_t now_mono_ms);

  // Snapshot of all non-removed tracks in ascending id order.
  [[nodiscard]] std::vector<Track> tracks() const;

  void reset();
  [[nodiscard]] std::uint64_t total_confirmed() const noexcept { return total_confirmed_; }
  [[nodiscard]] const TrackerOptions& options() const noexcept { return options_; }

 private:
  struct InternalTrack {
    InternalTrack(std::uint64_t track_id, const BoxState& initial_box, float q, float r)
        : id(track_id), filter(initial_box, q, r) {}

    std::uint64_t id = 0;
    TrackState state = TrackState::tentative;
    KalmanFilter filter;
    int class_id = -1;
    std::string class_name;
    float confidence_ema = 0.0F;
    std::int64_t first_seen_mono_ms = 0;
    std::int64_t last_matched_mono_ms = 0;
    std::int64_t last_predict_mono_ms = 0;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    float velocity_x = 0.0F;
    float velocity_y = 0.0F;
    float speed_norm = 0.0F;
    float heading_deg = 0.0F;
    float acceleration_norm = 0.0F;
    std::deque<AnchorPoint> trajectory;
    std::map<std::string, ZoneDwell> zone_dwell;
    std::deque<int> class_history;
    std::map<int, std::string> class_names;
    bool stationary_active = false;
    std::int64_t stationary_since_mono_ms = 0;
    float stationary_ref_x = 0.0F;
    float stationary_ref_y = 0.0F;
  };

  [[nodiscard]] std::vector<std::pair<std::size_t, std::size_t>> associate(
      const std::vector<std::size_t>& detection_indices,
      const std::vector<std::size_t>& track_indices,
      const std::vector<vision::Detection>& detections, float iou_threshold) const;
  void apply_detection(InternalTrack& track, const vision::Detection& detection,
                       std::int64_t now_mono_ms);
  InternalTrack make_track(const vision::Detection& detection, std::int64_t now_mono_ms);
  void update_stationary(InternalTrack& track, float anchor_x, float anchor_y,
                         std::int64_t now_mono_ms);
  void update_zone_dwell(InternalTrack& track, float anchor_x, float anchor_y,
                         std::int64_t now_mono_ms) const;

  TrackerOptions options_;
  std::vector<ZoneDefinition> zones_;
  std::vector<InternalTrack> tracks_;
  std::uint64_t next_id_ = 1;
  std::uint64_t total_confirmed_ = 0;
  std::int64_t last_update_mono_ms_ = 0;
};

}  // namespace sentinel::track
