#include "baseline/baseline_aggregator.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "geom/polygon.hpp"

namespace sentinel::baseline {
namespace {

std::int64_t align_down(std::int64_t now_utc_ms, std::int64_t bucket_ms) {
  if (now_utc_ms >= 0) {
    return (now_utc_ms / bucket_ms) * bucket_ms;
  }
  return -(((-now_utc_ms) + bucket_ms - 1) / bucket_ms) * bucket_ms;
}

}  // namespace

BaselineAggregator::BaselineAggregator(BaselineCameraConfig config)
    : config_(std::move(config)) {
  const double minutes = std::max(1.0, config_.config.bucket_minutes);
  bucket_ms_ = std::max<std::int64_t>(1000, static_cast<std::int64_t>(std::llround(minutes * 60000.0)));
  for (std::size_t zone_index = 0; zone_index < config_.zones.size(); ++zone_index) {
    const BaselineZoneConfig& zone = config_.zones[zone_index];
    if (!zone.enabled || zone.classes.empty()) {
      continue;
    }
    for (const std::string& class_name : zone.classes) {
      Profile profile;
      profile.zone_index = zone_index;
      profile.class_name = class_name;
      profile.zone_hash = zone.zone_hash;
      profiles_.push_back(std::move(profile));
    }
  }
  states_.resize(profiles_.size());
}

std::vector<BaselineWindowObservation> BaselineAggregator::finalize_window() const {
  std::vector<BaselineWindowObservation> observations;
  observations.reserve(profiles_.size());
  for (std::size_t i = 0; i < profiles_.size(); ++i) {
    const Profile& profile = profiles_[i];
    const BaselineZoneConfig& zone = config_.zones[profile.zone_index];
    const WindowState& state = states_[i];
    BaselineWindowObservation observation;
    observation.camera_id = config_.camera_id;
    observation.zone_id = zone.zone_id;
    observation.class_name = profile.class_name;
    observation.zone_hash = profile.zone_hash;
    observation.window_start_utc_ms = window_start_utc_ms_;
    observation.window_end_utc_ms = window_start_utc_ms_ + bucket_ms_;
    observation.object_count = static_cast<int>(state.track_ids.size());
    observation.max_dwell_seconds = state.max_dwell_seconds;
    observation.mean_speed =
        state.speed_samples > 0
            ? state.speed_sum / static_cast<double>(state.speed_samples)
            : 0.0;
    observations.push_back(std::move(observation));
  }
  return observations;
}

void BaselineAggregator::accumulate(const std::vector<track::Track>& tracks) {
  for (const track::Track& track : tracks) {
    if (track.state != track::TrackState::confirmed) {
      continue;
    }
    const geom::Point anchor{track.anchor_x, track.anchor_y};
    for (std::size_t i = 0; i < profiles_.size(); ++i) {
      const Profile& profile = profiles_[i];
      if (profile.class_name != track.class_name) {
        continue;
      }
      const BaselineZoneConfig& zone = config_.zones[profile.zone_index];
      const bool inside = geom::point_in_polygon(anchor, zone.polygon);
      if (!inside) {
        continue;
      }
      WindowState& state = states_[i];
      state.track_ids.insert(track.id);
      double dwell = 0.0;
      const auto dwell_it = track.zone_dwell.find(zone.zone_id);
      if (dwell_it != track.zone_dwell.end()) {
        dwell = dwell_it->second.inside ? dwell_it->second.dwell_seconds
                                        : dwell_it->second.max_dwell_seconds;
      }
      state.max_dwell_seconds = std::max(state.max_dwell_seconds, dwell);
      state.speed_sum += static_cast<double>(track.speed_norm);
      ++state.speed_samples;
    }
  }
}

std::vector<BaselineWindowObservation> BaselineAggregator::update(
    const std::vector<track::Track>& tracks, std::int64_t now_utc_ms) {
  if (profiles_.empty() || !config_.config.enabled) {
    return {};
  }
  const std::int64_t aligned = align_down(now_utc_ms, bucket_ms_);
  std::vector<BaselineWindowObservation> observations;
  if (!initialized_) {
    window_start_utc_ms_ = aligned;
    initialized_ = true;
  } else if (aligned > window_start_utc_ms_) {
    observations = finalize_window();
    states_.assign(profiles_.size(), WindowState{});
    window_start_utc_ms_ = aligned;
  }
  accumulate(tracks);
  return observations;
}

}  // namespace sentinel::baseline
