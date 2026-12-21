#include "track/tracker.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "track/hungarian.hpp"

namespace sentinel::track {
namespace {

constexpr float kPi = 3.14159265358979323846F;
constexpr float kMaxAccelerationNorm = 50.0F;
constexpr float kMinBoxSide = 1e-4F;

Box box_from_state(const BoxState& state) {
  Box box;
  box.x1 = state.cx - state.w * 0.5F;
  box.y1 = state.cy - state.h * 0.5F;
  box.x2 = state.cx + state.w * 0.5F;
  box.y2 = state.cy + state.h * 0.5F;
  return box;
}

Box box_from_detection(const vision::Detection& detection) {
  return Box{detection.x1, detection.y1, detection.x2, detection.y2};
}

void validate_options(const TrackerOptions& options) {
  if (options.high_score_threshold < 0.0F || options.high_score_threshold > 1.0F ||
      options.low_score_threshold < 0.0F || options.low_score_threshold > 1.0F ||
      options.low_score_threshold > options.high_score_threshold) {
    throw std::invalid_argument("Tracker score thresholds are out of range");
  }
  if (options.iou_match_threshold < 0.0F || options.iou_match_threshold > 1.0F ||
      options.low_iou_match_threshold < 0.0F || options.low_iou_match_threshold > 1.0F) {
    throw std::invalid_argument("Tracker IoU thresholds must be in [0, 1]");
  }
  if (options.min_hits_to_confirm < 1 || options.confirm_window_seconds <= 0.0 ||
      options.max_lost_seconds < 0.0) {
    throw std::invalid_argument("Tracker lifecycle options are out of range");
  }
  if (!(options.velocity_ema_alpha > 0.0 && options.velocity_ema_alpha <= 1.0) ||
      !(options.confidence_ema_alpha > 0.0 && options.confidence_ema_alpha <= 1.0)) {
    throw std::invalid_argument("Tracker EMA alphas must be in (0, 1]");
  }
  if (options.class_swap_penalty < 0.0F || options.trajectory_points < 1 ||
      options.class_vote_memory < 1 || options.max_hungarian_size < 1) {
    throw std::invalid_argument("Tracker sizing options are out of range");
  }
  if (!(options.kalman_q > 0.0F) || !(options.kalman_r > 0.0F)) {
    throw std::invalid_argument("Tracker Kalman noise parameters must be positive");
  }
  if (options.stationary_speed_threshold < 0.0F || options.stationary_radius < 0.0F ||
      !(options.max_prediction_dt_seconds > 0.0F)) {
    throw std::invalid_argument("Tracker stationary/prediction options are out of range");
  }
}

}  // namespace

std::string_view to_string(TrackState state) noexcept {
  switch (state) {
    case TrackState::tentative:
      return "tentative";
    case TrackState::confirmed:
      return "confirmed";
    case TrackState::lost:
      return "lost";
    case TrackState::removed:
      return "removed";
  }
  return "unknown";
}

Tracker::Tracker(TrackerOptions options, std::vector<ZoneDefinition> zones)
    : options_(options), zones_(std::move(zones)) {
  validate_options(options_);
}

void Tracker::reset() {
  tracks_.clear();
  next_id_ = 1;
  total_confirmed_ = 0;
  last_update_mono_ms_ = 0;
}

Tracker::InternalTrack Tracker::make_track(const vision::Detection& detection,
                                           std::int64_t now_mono_ms) {
  BoxState initial;
  initial.cx = (detection.x1 + detection.x2) * 0.5F;
  initial.cy = (detection.y1 + detection.y2) * 0.5F;
  initial.w = std::max(detection.x2 - detection.x1, kMinBoxSide);
  initial.h = std::max(detection.y2 - detection.y1, kMinBoxSide);
  InternalTrack track(next_id_++, initial, options_.kalman_q, options_.kalman_r);
  track.state = TrackState::tentative;
  track.class_id = detection.class_id;
  track.class_name = detection.class_name;
  track.confidence_ema = detection.score;
  track.first_seen_mono_ms = now_mono_ms;
  track.last_matched_mono_ms = now_mono_ms;
  track.last_predict_mono_ms = now_mono_ms;
  track.hits = 1;
  track.class_history.push_back(detection.class_id);
  track.class_names[detection.class_id] = detection.class_name;

  const Box box = box_from_state(track.filter.state());
  const float anchor_x = std::clamp(box.center_x(), 0.0F, 1.0F);
  const float anchor_y = std::clamp(box.y2, 0.0F, 1.0F);
  track.trajectory.push_back(AnchorPoint{anchor_x, anchor_y, now_mono_ms});
  track.stationary_active = true;
  track.stationary_since_mono_ms = now_mono_ms;
  track.stationary_ref_x = anchor_x;
  track.stationary_ref_y = anchor_y;
  if (static_cast<std::uint64_t>(options_.min_hits_to_confirm) <= 1U) {
    track.state = TrackState::confirmed;
    ++total_confirmed_;
  }
  return track;
}

std::vector<std::pair<std::size_t, std::size_t>> Tracker::associate(
    const std::vector<std::size_t>& detection_indices,
    const std::vector<std::size_t>& track_indices,
    const std::vector<vision::Detection>& detections, float iou_threshold) const {
  std::vector<std::pair<std::size_t, std::size_t>> matches;
  const std::size_t detection_count = detection_indices.size();
  const std::size_t track_count = track_indices.size();
  if (detection_count == 0 || track_count == 0) {
    return matches;
  }
  std::vector<Box> detection_boxes(detection_count);
  for (std::size_t i = 0; i < detection_count; ++i) {
    detection_boxes[i] = box_from_detection(detections[detection_indices[i]]);
  }
  std::vector<Box> track_boxes(track_count);
  for (std::size_t j = 0; j < track_count; ++j) {
    track_boxes[j] = box_from_state(tracks_[track_indices[j]].filter.state());
  }
  std::vector<std::vector<double>> weights(detection_count,
                                           std::vector<double>(track_count, 0.0));
  for (std::size_t i = 0; i < detection_count; ++i) {
    const int detection_class = detections[detection_indices[i]].class_id;
    for (std::size_t j = 0; j < track_count; ++j) {
      double weight = static_cast<double>(box_iou(detection_boxes[i], track_boxes[j]));
      if (detection_class != tracks_[track_indices[j]].class_id) {
        weight -= static_cast<double>(options_.class_swap_penalty);
      }
      weights[i][j] = weight;
    }
  }
  if (detection_count <= options_.max_hungarian_size &&
      track_count <= options_.max_hungarian_size) {
    const std::vector<int> assignment = maximize_assignment(weights);
    for (std::size_t i = 0; i < detection_count; ++i) {
      const int column = assignment[i];
      if (column < 0) {
        continue;
      }
      const auto j = static_cast<std::size_t>(column);
      if (weights[i][j] >= static_cast<double>(iou_threshold)) {
        matches.emplace_back(detection_indices[i], track_indices[j]);
      }
    }
    return matches;
  }
  // Greedy fallback for large association problems.
  struct Candidate {
    std::size_t detection = 0;
    std::size_t track = 0;
    double weight = 0.0;
  };
  std::vector<Candidate> candidates;
  for (std::size_t i = 0; i < detection_count; ++i) {
    for (std::size_t j = 0; j < track_count; ++j) {
      if (weights[i][j] >= static_cast<double>(iou_threshold)) {
        candidates.push_back(Candidate{i, j, weights[i][j]});
      }
    }
  }
  std::sort(candidates.begin(), candidates.end(),
            [](const Candidate& a, const Candidate& b) { return a.weight > b.weight; });
  std::vector<char> detection_used(detection_count, 0);
  std::vector<char> track_used(track_count, 0);
  for (const Candidate& candidate : candidates) {
    if (detection_used[candidate.detection] != 0 || track_used[candidate.track] != 0) {
      continue;
    }
    detection_used[candidate.detection] = 1;
    track_used[candidate.track] = 1;
    matches.emplace_back(detection_indices[candidate.detection],
                         track_indices[candidate.track]);
  }
  return matches;
}

void Tracker::apply_detection(InternalTrack& track, const vision::Detection& detection,
                              std::int64_t now_mono_ms) {
  const float cx = (detection.x1 + detection.x2) * 0.5F;
  const float cy = (detection.y1 + detection.y2) * 0.5F;
  const float width = std::max(detection.x2 - detection.x1, kMinBoxSide);
  const float height = std::max(detection.y2 - detection.y1, kMinBoxSide);
  track.filter.update(cx, cy, width, height);
  ++track.hits;
  track.misses = 0;
  const std::int64_t previous_matched = track.last_matched_mono_ms;
  track.last_matched_mono_ms = now_mono_ms;

  const auto confidence_alpha = static_cast<float>(options_.confidence_ema_alpha);
  track.confidence_ema =
      (1.0F - confidence_alpha) * track.confidence_ema + confidence_alpha * detection.score;

  // Class majority vote over the recent hit window.
  track.class_names[detection.class_id] = detection.class_name;
  track.class_history.push_back(detection.class_id);
  while (static_cast<int>(track.class_history.size()) > options_.class_vote_memory) {
    track.class_history.pop_front();
  }
  std::map<int, int> counts;
  for (const int class_id : track.class_history) {
    ++counts[class_id];
  }
  int best_class = track.class_id;
  int best_count = counts.count(track.class_id) > 0 ? counts.at(track.class_id) : 0;
  for (const auto& [class_id, count] : counts) {
    if (count > best_count) {
      best_class = class_id;
      best_count = count;
    }
  }
  track.class_id = best_class;
  const auto name_it = track.class_names.find(best_class);
  if (name_it != track.class_names.end()) {
    track.class_name = name_it->second;
  }

  // EMA-smoothed velocity from the Kalman state.
  const float previous_vx = track.velocity_x;
  const float previous_vy = track.velocity_y;
  const BoxState& state = track.filter.state();
  const auto velocity_alpha = static_cast<float>(options_.velocity_ema_alpha);
  track.velocity_x = velocity_alpha * state.vcx + (1.0F - velocity_alpha) * track.velocity_x;
  track.velocity_y = velocity_alpha * state.vcy + (1.0F - velocity_alpha) * track.velocity_y;
  track.speed_norm = std::hypot(track.velocity_x, track.velocity_y);
  track.heading_deg =
      track.speed_norm > 1e-4F ? std::atan2(track.velocity_y, track.velocity_x) * (180.0F / kPi)
                              : 0.0F;

  const double dt = std::clamp(static_cast<double>(now_mono_ms - previous_matched) / 1000.0, 0.0,
                               static_cast<double>(options_.max_prediction_dt_seconds));
  if (dt > 1e-3) {
    const float delta_v =
        std::hypot(track.velocity_x - previous_vx, track.velocity_y - previous_vy);
    track.acceleration_norm =
        std::min(delta_v / static_cast<float>(dt), kMaxAccelerationNorm);
  } else {
    track.acceleration_norm = 0.0F;
  }

  if (track.state == TrackState::tentative) {
    const double window_ms = options_.confirm_window_seconds * 1000.0;
    if (track.hits >= static_cast<std::uint64_t>(options_.min_hits_to_confirm) &&
        static_cast<double>(now_mono_ms - track.first_seen_mono_ms) <= window_ms) {
      track.state = TrackState::confirmed;
      ++total_confirmed_;
    }
  } else if (track.state == TrackState::lost) {
    track.state = TrackState::confirmed;
  }

  const Box box = box_from_state(track.filter.state());
  const float anchor_x = std::clamp(box.center_x(), 0.0F, 1.0F);
  const float anchor_y = std::clamp(box.y2, 0.0F, 1.0F);
  track.trajectory.push_back(AnchorPoint{anchor_x, anchor_y, now_mono_ms});
  while (static_cast<int>(track.trajectory.size()) > options_.trajectory_points) {
    track.trajectory.pop_front();
  }
}

void Tracker::update_stationary(InternalTrack& track, float anchor_x, float anchor_y,
                                std::int64_t now_mono_ms) {
  const bool slow = track.speed_norm <= options_.stationary_speed_threshold;
  const float drift = std::hypot(anchor_x - track.stationary_ref_x,
                                 anchor_y - track.stationary_ref_y);
  if (!track.stationary_active || !slow || drift > options_.stationary_radius) {
    track.stationary_active = slow;
    track.stationary_ref_x = anchor_x;
    track.stationary_ref_y = anchor_y;
    track.stationary_since_mono_ms = now_mono_ms;
  }
}

void Tracker::update_zone_dwell(InternalTrack& track, float anchor_x, float anchor_y,
                                std::int64_t now_mono_ms) const {
  for (const ZoneDefinition& zone : zones_) {
    ZoneDwell& dwell = track.zone_dwell[zone.id];
    const geom::Point anchor{anchor_x, anchor_y};
    const bool inside = geom::point_in_polygon(anchor, zone.polygon);
    if (inside) {
      if (!dwell.inside) {
        dwell.inside = true;
        dwell.entered_mono_ms = now_mono_ms;
        dwell.entry_anchor_x = anchor_x;
        dwell.entry_anchor_y = anchor_y;
        dwell.dwell_seconds = 0.0;
      } else {
        dwell.dwell_seconds =
            std::max(0.0, static_cast<double>(now_mono_ms - dwell.entered_mono_ms) / 1000.0);
        dwell.max_dwell_seconds = std::max(dwell.max_dwell_seconds, dwell.dwell_seconds);
      }
    } else if (dwell.inside) {
      dwell.inside = false;
      dwell.entered_mono_ms = 0;
      dwell.entry_anchor_x = 0.0F;
      dwell.entry_anchor_y = 0.0F;
      dwell.dwell_seconds = 0.0;
    }
  }
}

void Tracker::update(const std::vector<vision::Detection>& detections,
                     std::int64_t now_mono_ms) {
  last_update_mono_ms_ = now_mono_ms;
  const std::int64_t max_lost_ms =
      static_cast<std::int64_t>(options_.max_lost_seconds * 1000.0);
  const double confirm_window_ms = options_.confirm_window_seconds * 1000.0;

  // 1. Expire tracks that can no longer be confirmed or recovered, then
  //    predict the remaining ones to the current timestamp.
  tracks_.erase(
      std::remove_if(tracks_.begin(), tracks_.end(),
                     [&](const InternalTrack& track) {
                       if (track.state == TrackState::lost) {
                         return now_mono_ms - track.last_matched_mono_ms > max_lost_ms;
                       }
                       if (track.state == TrackState::tentative) {
                         return static_cast<double>(now_mono_ms - track.first_seen_mono_ms) >
                                confirm_window_ms;
                       }
                       return track.state == TrackState::removed;
                     }),
      tracks_.end());
  for (InternalTrack& track : tracks_) {
    double dt = static_cast<double>(now_mono_ms - track.last_predict_mono_ms) / 1000.0;
    dt = std::clamp(dt, 0.0, static_cast<double>(options_.max_prediction_dt_seconds));
    track.filter.predict(static_cast<float>(dt));
    track.last_predict_mono_ms = now_mono_ms;
  }

  // 2. Split detections by score.
  const std::size_t existing_tracks = tracks_.size();
  std::vector<std::size_t> high_score;
  std::vector<std::size_t> low_score;
  for (std::size_t i = 0; i < detections.size(); ++i) {
    if (detections[i].score >= options_.high_score_threshold) {
      high_score.push_back(i);
    } else if (detections[i].score >= options_.low_score_threshold) {
      low_score.push_back(i);
    }
  }
  std::vector<std::size_t> all_tracks(existing_tracks);
  for (std::size_t i = 0; i < existing_tracks; ++i) {
    all_tracks[i] = i;
  }
  std::vector<char> track_matched(existing_tracks, 0);
  std::vector<char> detection_matched(detections.size(), 0);

  // 3. First association: high-score detections vs all tracks.
  for (const auto& [detection_index, track_index] :
       associate(high_score, all_tracks, detections, options_.iou_match_threshold)) {
    apply_detection(tracks_[track_index], detections[detection_index], now_mono_ms);
    track_matched[track_index] = 1;
    detection_matched[detection_index] = 1;
  }

  // 4. Second association: low-score detections vs unmatched tracks
  //    (ByteTrack recovery).
  std::vector<std::size_t> unmatched_tracks;
  for (std::size_t i = 0; i < existing_tracks; ++i) {
    if (track_matched[i] == 0) {
      unmatched_tracks.push_back(i);
    }
  }
  std::vector<std::size_t> unmatched_low;
  for (const std::size_t index : low_score) {
    if (detection_matched[index] == 0) {
      unmatched_low.push_back(index);
    }
  }
  for (const auto& [detection_index, track_index] :
       associate(unmatched_low, unmatched_tracks, detections,
                 options_.low_iou_match_threshold)) {
    apply_detection(tracks_[track_index], detections[detection_index], now_mono_ms);
    track_matched[track_index] = 1;
    detection_matched[detection_index] = 1;
  }

  // 5. New tentative tracks from unmatched high-score detections.
  for (const std::size_t index : high_score) {
    if (detection_matched[index] != 0) {
      continue;
    }
    tracks_.push_back(make_track(detections[index], now_mono_ms));
  }

  // 6. Lifecycle for unmatched existing tracks (new tracks are untouched).
  for (std::size_t i = 0; i < existing_tracks; ++i) {
    if (track_matched[i] != 0) {
      continue;
    }
    InternalTrack& track = tracks_[i];
    ++track.misses;
    if (track.state == TrackState::confirmed) {
      track.state = TrackState::lost;
    } else if (track.state == TrackState::lost &&
               now_mono_ms - track.last_matched_mono_ms > max_lost_ms) {
      track.state = TrackState::removed;
    } else if (track.state == TrackState::tentative &&
               static_cast<double>(now_mono_ms - track.first_seen_mono_ms) > confirm_window_ms) {
      track.state = TrackState::removed;
    }
  }
  tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                               [](const InternalTrack& track) {
                                 return track.state == TrackState::removed;
                               }),
                tracks_.end());

  // 7. Per-frame post-processing: anchors, stationary accumulator, zone dwell.
  for (InternalTrack& track : tracks_) {
    const Box box = box_from_state(track.filter.state());
    const float anchor_x = std::clamp(box.center_x(), 0.0F, 1.0F);
    const float anchor_y = std::clamp(box.y2, 0.0F, 1.0F);
    update_stationary(track, anchor_x, anchor_y, now_mono_ms);
    update_zone_dwell(track, anchor_x, anchor_y, now_mono_ms);
  }
}

std::vector<Track> Tracker::tracks() const {
  std::vector<Track> result;
  result.reserve(tracks_.size());
  for (const InternalTrack& internal : tracks_) {
    Track track;
    track.id = internal.id;
    track.state = internal.state;
    track.class_id = internal.class_id;
    track.class_name = internal.class_name;
    track.confidence_ema = internal.confidence_ema;
    track.box = box_from_state(internal.filter.state());
    track.first_seen_mono_ms = internal.first_seen_mono_ms;
    track.last_seen_mono_ms = internal.last_matched_mono_ms;
    track.hits = internal.hits;
    track.misses = internal.misses;
    track.age_seconds =
        std::max(0.0, static_cast<double>(last_update_mono_ms_ - internal.first_seen_mono_ms) /
                          1000.0);
    const float anchor_x = std::clamp(track.box.center_x(), 0.0F, 1.0F);
    const float anchor_y = std::clamp(track.box.y2, 0.0F, 1.0F);
    track.anchor_x = anchor_x;
    track.anchor_y = anchor_y;
    track.velocity_x = internal.velocity_x;
    track.velocity_y = internal.velocity_y;
    track.speed_norm = internal.speed_norm;
    track.heading_deg = internal.heading_deg;
    track.acceleration_norm = internal.acceleration_norm;
    track.stationary_seconds =
        internal.stationary_active
            ? std::max(0.0,
                       static_cast<double>(last_update_mono_ms_ - internal.stationary_since_mono_ms) /
                           1000.0)
            : 0.0;
    track.trajectory = internal.trajectory;
    track.zone_dwell = internal.zone_dwell;
    result.push_back(std::move(track));
  }
  return result;
}

}  // namespace sentinel::track
