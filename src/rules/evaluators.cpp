#include "rules/evaluators.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "geom/geometry.hpp"
#include "geom/polygon.hpp"
#include "rules/scoring.hpp"
#include "rules/stationary_memory.hpp"

namespace sentinel::rules {
namespace {

using sentinel::track::Track;
using sentinel::track::TrackState;

std::string format_seconds(double value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.2f", value);
  return std::string(buffer);
}

const ZoneRuleView* find_zone(const RuleContext& context, std::string_view zone_id) {
  if (context.zones == nullptr) {
    return nullptr;
  }
  for (const ZoneRuleView& zone : *context.zones) {
    if (zone.id == zone_id) {
      return &zone;
    }
  }
  return nullptr;
}

bool zone_contains(const ZoneRuleView& zone, const geom::Vec2& anchor) {
  return geom::point_in_polygon(
      geom::Point{static_cast<float>(anchor.x), static_cast<float>(anchor.y)}, zone.polygon);
}

geom::Vec2 anchor_of(const Track& track) { return geom::Vec2{track.anchor_x, track.anchor_y}; }

bool class_ok(const RuleDefinition& rule, const Track& track) {
  return class_in_set(track.class_name, rule.target_classes);
}

bool confidence_ok(const RuleDefinition& rule, const Track& track) {
  return rule.params.min_confidence <= 0.0 ||
         static_cast<double>(track.confidence_ema) >= rule.params.min_confidence;
}

bool usable_confirmed(const RuleContext& context, const Track& track) {
  return track.state == TrackState::confirmed && class_ok(*context.rule, track) &&
         confidence_ok(*context.rule, track);
}

bool usable_confirmed_or_recent_lost(const RuleContext& context, const Track& track,
                                     int ignore_lost_ms) {
  if (!confidence_ok(*context.rule, track)) {
    return false;
  }
  if (track.state == TrackState::confirmed) {
    return true;
  }
  return track.state == TrackState::lost &&
         context.now_mono_ms - track.last_seen_mono_ms <= ignore_lost_ms;
}

double dwell_seconds_now(const track::ZoneDwell& dwell, std::int64_t now_mono_ms) {
  if (!dwell.inside) {
    return 0.0;
  }
  return std::max(0.0, static_cast<double>(now_mono_ms - dwell.entered_mono_ms) / 1000.0);
}

// --- R1 zone_presence ------------------------------------------------------
class ZonePresenceEvaluator final : public RuleEvaluator {
 public:
  explicit ZonePresenceEvaluator(const RuleDefinition&) {}

  std::string_view type() const noexcept override { return "zone_presence"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.tracks == nullptr || context.rule == nullptr ||
        context.primary_track >= context.tracks->size()) {
      return signal;
    }
    const Track& track = (*context.tracks)[context.primary_track];
    signal.subject_key = "track:" + std::to_string(track.id);
    if (!usable_confirmed(context, track)) {
      return signal;
    }
    const RuleDefinition& rule = *context.rule;
    if (rule.params.require_stationary &&
        !(track.speed_norm <= 0.01F && track.stationary_seconds > 0.0)) {
      return signal;
    }
    for (const std::string& zone_id : rule.zones) {
      const auto dwell_it = track.zone_dwell.find(zone_id);
      if (dwell_it == track.zone_dwell.end() || !dwell_it->second.inside) {
        continue;
      }
      const double dwell = dwell_seconds_now(dwell_it->second, context.now_mono_ms);
      if (dwell + 1e-9 < rule.params.min_dwell_seconds) {
        continue;
      }
      signal.matched = true;
      signal.zone_id = zone_id;
      signal.metrics = nlohmann::json{
          {"dwell_seconds", dwell},
          {"threshold_dwell_seconds", rule.params.min_dwell_seconds},
          {"confidence", static_cast<double>(track.confidence_ema)},
          {"anchor", nlohmann::json::array({track.anchor_x, track.anchor_y})},
          {"zone_id", zone_id}};
      signal.reason = "track " + track.class_name + " inside zone '" + zone_id + "' for " +
                      format_seconds(dwell) + "s";
      return signal;
    }
    return signal;
  }
};

// --- R2 loitering ----------------------------------------------------------
class LoiteringEvaluator final : public RuleEvaluator {
 public:
  explicit LoiteringEvaluator(const RuleDefinition&) {}

  std::string_view type() const noexcept override { return "loitering"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.tracks == nullptr || context.rule == nullptr ||
        context.primary_track >= context.tracks->size()) {
      return signal;
    }
    const Track& track = (*context.tracks)[context.primary_track];
    signal.subject_key = "track:" + std::to_string(track.id);
    if (!usable_confirmed(context, track)) {
      return signal;
    }
    const RuleDefinition& rule = *context.rule;
    const RuleParams& params = rule.params;
    if (params.min_speed_norm > 0.0 &&
        static_cast<double>(track.speed_norm) + 1e-9 < params.min_speed_norm) {
      return signal;
    }
    const geom::Vec2 anchor = anchor_of(track);
    for (const std::string& zone_id : rule.zones) {
      const auto dwell_it = track.zone_dwell.find(zone_id);
      if (dwell_it == track.zone_dwell.end() || !dwell_it->second.inside) {
        continue;
      }
      const double dwell = dwell_seconds_now(dwell_it->second, context.now_mono_ms);
      if (dwell + 1e-9 < params.min_dwell_seconds) {
        continue;
      }
      const geom::Vec2 entry{dwell_it->second.entry_anchor_x, dwell_it->second.entry_anchor_y};
      const double displacement_norm = std::hypot(anchor.x - entry.x, anchor.y - entry.y);
      const bool use_world = context.homography != nullptr && params.max_radius_world > 0.0;
      double displacement_m = 0.0;
      if (use_world) {
        const auto distance = context.homography->distance_m(entry, anchor);
        if (!distance.has_value()) {
          continue;
        }
        displacement_m = *distance;
        if (displacement_m >= params.max_radius_world) {
          continue;
        }
      } else if (displacement_norm >= static_cast<double>(params.max_radius_norm)) {
        continue;
      }
      signal.matched = true;
      signal.zone_id = zone_id;
      signal.metrics = nlohmann::json{
          {"dwell_seconds", dwell},
          {"threshold_dwell_seconds", params.min_dwell_seconds},
          {"displacement_norm", displacement_norm},
          {"mean_speed", static_cast<double>(track.speed_norm)},
          {"confidence", static_cast<double>(track.confidence_ema)},
          {"anchor", nlohmann::json::array({anchor.x, anchor.y})},
          {"zone_id", zone_id}};
      if (use_world) {
        signal.metrics["displacement_m"] = displacement_m;
      }
      signal.reason = "track " + track.class_name + " loitering in zone '" + zone_id + "' for " +
                      format_seconds(dwell) + "s";
      return signal;
    }
    return signal;
  }
};

// --- R3 stationary ---------------------------------------------------------
class StationaryEvaluator final : public RuleEvaluator {
 public:
  explicit StationaryEvaluator(const RuleDefinition& rule)
      : params_(rule.params), memory_(0.03F, 30.0) {}

  std::string_view type() const noexcept override { return "stationary"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.tracks == nullptr || context.rule == nullptr ||
        context.primary_track >= context.tracks->size()) {
      return signal;
    }
    const Track& track = (*context.tracks)[context.primary_track];
    signal.subject_key = "track:" + std::to_string(track.id);
    if (!usable_confirmed(context, track)) {
      return signal;
    }
    const RuleDefinition& rule = *context.rule;
    const geom::Vec2 anchor = anchor_of(track);
    std::string zone_id;
    for (const std::string& candidate_zone : rule.zones) {
      const ZoneRuleView* zone = find_zone(context, candidate_zone);
      if (zone != nullptr && zone_contains(*zone, anchor)) {
        zone_id = candidate_zone;
        break;
      }
    }
    const bool use_world = context.homography != nullptr;
    double speed = static_cast<double>(track.speed_norm);
    if (use_world) {
      const auto& trajectory = track.trajectory;
      if (trajectory.size() >= 2) {
        const auto& previous = trajectory[trajectory.size() - 2];
        const auto& current = trajectory.back();
        const double dt =
            static_cast<double>(current.ts_mono_ms - previous.ts_mono_ms) / 1000.0;
        if (dt > 1e-3) {
          const auto distance = context.homography->distance_m(
              geom::Vec2{previous.x, previous.y}, geom::Vec2{current.x, current.y});
          if (distance.has_value()) {
            speed = *distance / dt;
          }
        }
      }
    }
    const double max_speed =
        use_world ? params_.max_speed_world_mps : static_cast<double>(params_.max_speed_norm);
    const bool slow = !zone_id.empty() && speed <= max_speed + 1e-9;
    const double stationary_seconds =
        memory_.observe(static_cast<float>(anchor.x), static_cast<float>(anchor.y),
                        track.class_id, track.id, context.now_mono_ms, slow,
                        track.stationary_seconds, params_.allow_track_break_continuation);
    if (!slow) {
      return signal;
    }
    if (track.age_seconds + 1e-9 < params_.min_track_age_seconds) {
      return signal;
    }
    if (track.hits < static_cast<std::uint64_t>(params_.min_speed_samples)) {
      return signal;
    }
    if (stationary_seconds + 1e-9 < params_.min_dwell_seconds) {
      return signal;
    }
    signal.matched = true;
    signal.zone_id = zone_id;
    signal.metrics = nlohmann::json{
        {"stationary_seconds", stationary_seconds},
        {"current_speed", speed},
        {"mean_speed_during_stationary", speed},
        {"threshold_speed", max_speed},
        {"confidence", static_cast<double>(track.confidence_ema)},
        {"anchor", nlohmann::json::array({anchor.x, anchor.y})},
        {"zone_id", zone_id}};
    signal.reason = "track " + track.class_name + " stationary in zone '" + zone_id + "' for " +
                    format_seconds(stationary_seconds) + "s";
    return signal;
  }

 private:
  RuleParams params_;
  mutable StationaryMemory memory_;
};

// --- R4 wrong_direction ----------------------------------------------------
class WrongDirectionEvaluator final : public RuleEvaluator {
 public:
  explicit WrongDirectionEvaluator(const RuleDefinition&) {}

  std::string_view type() const noexcept override { return "wrong_direction"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.tracks == nullptr || context.rule == nullptr ||
        context.primary_track >= context.tracks->size()) {
      return signal;
    }
    const Track& track = (*context.tracks)[context.primary_track];
    signal.subject_key = "track:" + std::to_string(track.id);
    if (!usable_confirmed(context, track)) {
      return signal;
    }
    const RuleDefinition& rule = *context.rule;
    const RuleParams& params = rule.params;
    if (track.age_seconds + 1e-9 < params.min_track_age_seconds ||
        track.age_seconds + 1e-9 < params.min_travel_time_seconds) {
      return signal;
    }
    if (static_cast<double>(track.speed_norm) + 1e-9 < params.min_speed_norm ||
        track.speed_norm <= 1e-6F) {
      return signal;
    }
    const geom::Vec2 anchor = anchor_of(track);
    const geom::Vec2 velocity{static_cast<double>(track.velocity_x),
                              static_cast<double>(track.velocity_y)};
    double distance_travelled = 0.0;
    if (!track.trajectory.empty()) {
      distance_travelled =
          std::hypot(anchor.x - track.trajectory.front().x, anchor.y - track.trajectory.front().y);
    }
    if (distance_travelled + 1e-9 < params.min_distance_norm) {
      return signal;
    }
    for (const std::string& zone_id : rule.zones) {
      const ZoneRuleView* zone = find_zone(context, zone_id);
      if (zone == nullptr || !zone_contains(*zone, anchor)) {
        continue;
      }
      const geom::DirectionVector* allowed = nullptr;
      if (params.direction.has_value()) {
        allowed = &*params.direction;
      } else if (zone->direction.has_value()) {
        allowed = &*zone->direction;
      }
      if (allowed == nullptr) {
        continue;
      }
      if (geom::matches_direction(velocity, *allowed)) {
        continue;
      }
      const double allowed_heading = geom::vector_heading_deg(
          geom::Vec2{allowed->to.x - allowed->from.x, allowed->to.y - allowed->from.y});
      signal.matched = true;
      signal.zone_id = zone_id;
      signal.metrics = nlohmann::json{
          {"heading_deg", geom::vector_heading_deg(velocity)},
          {"allowed_heading_deg", allowed_heading},
          {"angle_error_deg", geom::heading_error_deg(velocity, *allowed)},
          {"speed_norm", static_cast<double>(track.speed_norm)},
          {"distance_travelled_norm", distance_travelled},
          {"confidence", static_cast<double>(track.confidence_ema)},
          {"anchor", nlohmann::json::array({anchor.x, anchor.y})},
          {"zone_id", zone_id}};
      signal.reason = "track " + track.class_name + " moving against allowed direction in zone '" +
                      zone_id + "'";
      return signal;
    }
    return signal;
  }
};

// --- R5 proximity ----------------------------------------------------------
class ProximityEvaluator final : public RuleEvaluator {
 public:
  explicit ProximityEvaluator(const RuleDefinition& rule)
      : params_(rule.params), target_classes_(rule.target_classes) {}

  std::string_view type() const noexcept override { return "proximity"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.tracks == nullptr || context.rule == nullptr ||
        context.primary_track >= context.tracks->size() ||
        context.secondary_track >= context.tracks->size() ||
        context.primary_track == context.secondary_track) {
      return signal;
    }
    const Track& first = (*context.tracks)[context.primary_track];
    const Track& second = (*context.tracks)[context.secondary_track];
    const std::uint64_t low_id = std::min(first.id, second.id);
    const std::uint64_t high_id = std::max(first.id, second.id);
    signal.subject_key = "pair:" + std::to_string(low_id) + ":" + std::to_string(high_id);
    const RuleDefinition& rule = *context.rule;
    const RuleParams& params = rule.params;

    if (!usable_confirmed_or_recent_lost(context, first, params.ignore_lost_ms) ||
        !usable_confirmed_or_recent_lost(context, second, params.ignore_lost_ms)) {
      pair_since_.erase({low_id, high_id});
      return signal;
    }
    const std::vector<std::string>& classes_a =
        params.class_a.empty() ? target_classes_ : params.class_a;
    if (!class_in_set(first.class_name, classes_a) ||
        !class_in_set(second.class_name, params.class_b)) {
      pair_since_.erase({low_id, high_id});
      return signal;
    }

    const geom::Vec2 anchor_a = anchor_of(first);
    const geom::Vec2 anchor_b = anchor_of(second);
    std::string zone_id;
    for (const std::string& candidate_zone : rule.zones) {
      const ZoneRuleView* zone = find_zone(context, candidate_zone);
      if (zone != nullptr && zone_contains(*zone, anchor_a) &&
          zone_contains(*zone, anchor_b)) {
        zone_id = candidate_zone;
        break;
      }
    }
    if (zone_id.empty()) {
      pair_since_.erase({low_id, high_id});
      return signal;
    }

    const double distance_norm =
        std::hypot(anchor_a.x - anchor_b.x, anchor_a.y - anchor_b.y);
    std::optional<double> distance_m;
    if (context.homography != nullptr && params.max_distance_world_m > 0.0) {
      const auto metric = context.homography->distance_m(anchor_a, anchor_b);
      if (!metric.has_value() || *metric > params.max_distance_world_m + 1e-9) {
        pair_since_.erase({low_id, high_id});
        return signal;
      }
      distance_m = *metric;
    } else if (distance_norm > static_cast<double>(params.max_distance_norm) + 1e-9) {
      pair_since_.erase({low_id, high_id});
      return signal;
    }

    const double vehicle_speed = static_cast<double>(second.speed_norm);
    const double relative_speed =
        std::hypot(static_cast<double>(first.velocity_x) - static_cast<double>(second.velocity_x),
                   static_cast<double>(first.velocity_y) - static_cast<double>(second.velocity_y));
    bool moving_ok = vehicle_speed + 1e-9 >= params.vehicle_min_speed_norm ||
                     (params.rel_speed_min > 0.0 &&
                      relative_speed + 1e-9 >= params.rel_speed_min);
    if (params.require_vehicle_moving &&
        vehicle_speed + 1e-9 < params.vehicle_min_speed_norm) {
      moving_ok = false;
    }
    if (!moving_ok) {
      pair_since_.erase({low_id, high_id});
      return signal;
    }

    const auto key = std::make_pair(low_id, high_id);
    auto it = pair_since_.find(key);
    if (it == pair_since_.end()) {
      it = pair_since_.emplace(key, context.now_mono_ms).first;
    }
    const double dwell =
        std::max(0.0, static_cast<double>(context.now_mono_ms - it->second) / 1000.0);
    if (dwell + 1e-9 < params.proximity_min_dwell_seconds) {
      return signal;
    }
    signal.matched = true;
    signal.zone_id = zone_id;
    signal.metrics = nlohmann::json{
        {"distance_norm", distance_norm},
        {"vehicle_speed", vehicle_speed},
        {"relative_speed", relative_speed},
        {"pair_track_ids", nlohmann::json::array({low_id, high_id})},
        {"zone_id", zone_id}};
    if (distance_m.has_value()) {
      signal.metrics["distance_m"] = *distance_m;
    }
    signal.reason = "near-miss between " + first.class_name + " and " + second.class_name +
                    " in zone '" + zone_id + "'";
    return signal;
  }

 private:
  RuleParams params_;
  std::vector<std::string> target_classes_;
  mutable std::map<std::pair<std::uint64_t, std::uint64_t>, std::int64_t> pair_since_;
};

// --- R6 crowding -----------------------------------------------------------
class CrowdingEvaluator final : public RuleEvaluator {
 public:
  explicit CrowdingEvaluator(const RuleDefinition&) {}

  std::string_view type() const noexcept override { return "crowding"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.tracks == nullptr || context.rule == nullptr || context.zone_id.empty()) {
      return signal;
    }
    const RuleDefinition& rule = *context.rule;
    const RuleParams& params = rule.params;
    signal.subject_key = "zone:" + context.zone_id;
    signal.zone_id = context.zone_id;
    const ZoneRuleView* zone = find_zone(context, context.zone_id);
    if (zone == nullptr) {
      since_.erase(context.zone_id);
      return signal;
    }
    int count = 0;
    nlohmann::json counted_ids = nlohmann::json::array();
    for (const Track& track : *context.tracks) {
      if (!class_ok(rule, track) || !confidence_ok(rule, track)) {
        continue;
      }
      const bool confirmed = track.state == TrackState::confirmed;
      const bool lost_in_grace =
          track.state == TrackState::lost && params.count_lost_grace_ms > 0 &&
          context.now_mono_ms - track.last_seen_mono_ms <= params.count_lost_grace_ms;
      if (!confirmed && !lost_in_grace) {
        continue;
      }
      if (!zone_contains(*zone, anchor_of(track))) {
        continue;
      }
      ++count;
      counted_ids.push_back(track.id);
    }
    if (count < params.max_count) {
      since_.erase(context.zone_id);
      return signal;
    }
    auto it = since_.find(context.zone_id);
    if (it == since_.end()) {
      it = since_.emplace(context.zone_id, context.now_mono_ms).first;
    }
    const double dwell =
        std::max(0.0, static_cast<double>(context.now_mono_ms - it->second) / 1000.0);
    signal.metrics = nlohmann::json{
        {"current_count", count},
        {"threshold_count", params.max_count},
        {"count_duration_seconds", dwell},
        {"track_ids", counted_ids},
        {"zone_id", context.zone_id}};
    if (dwell + 1e-9 < params.crowding_min_dwell_seconds) {
      return signal;
    }
    signal.matched = true;
    signal.reason = "occupancy " + std::to_string(count) + " >= " +
                    std::to_string(params.max_count) + " in zone '" + context.zone_id +
                    "' for " + format_seconds(dwell) + "s";
    return signal;
  }

 private:
  mutable std::map<std::string, std::int64_t> since_;
};

// --- R7 line_crossing ------------------------------------------------------
class LineCrossingEvaluator final : public RuleEvaluator {
 public:
  explicit LineCrossingEvaluator(const RuleDefinition& rule) : params_(rule.params) {}

  std::string_view type() const noexcept override { return "line_crossing"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.tracks == nullptr || context.rule == nullptr ||
        context.primary_track >= context.tracks->size()) {
      return signal;
    }
    const Track& track = (*context.tracks)[context.primary_track];
    signal.subject_key = "track:" + std::to_string(track.id);
    if (!usable_confirmed(context, track)) {
      return signal;
    }
    if (track.trajectory.size() < 2) {
      return signal;
    }
    const track::AnchorPoint& previous = track.trajectory[track.trajectory.size() - 2];
    const track::AnchorPoint& current = track.trajectory.back();
    if (current.ts_mono_ms != context.now_mono_ms) {
      return signal;  // evaluate each trajectory segment exactly once
    }
    if (params_.min_speed_norm > 0.0 &&
        static_cast<double>(track.speed_norm) + 1e-9 < params_.min_speed_norm) {
      return signal;
    }
    const geom::Vec2 previous_anchor{previous.x, previous.y};
    const geom::Vec2 current_anchor{current.x, current.y};
    const geom::LineCrossingKind kind =
        geom::detect_line_crossing(params_.line, previous_anchor, current_anchor);
    if (kind == geom::LineCrossingKind::none) {
      return signal;
    }
    const std::string direction = kind == geom::LineCrossingKind::positive_to_negative
                                      ? "a_to_b"
                                      : "b_to_a";
    if (params_.line_direction != "any" && params_.line_direction != direction) {
      return signal;
    }
    const double before = geom::side_of_line(params_.line, previous_anchor);
    const double after = geom::side_of_line(params_.line, current_anchor);
    const double fraction =
        std::abs(before - after) > 1e-12 ? before / (before - after) : 0.0;
    const double clamped = std::clamp(fraction, 0.0, 1.0);
    const geom::Vec2 crossing_point{previous_anchor.x + (current_anchor.x - previous_anchor.x) * clamped,
                                    previous_anchor.y + (current_anchor.y - previous_anchor.y) * clamped};
    signal.matched = true;
    signal.metrics = nlohmann::json{
        {"direction", direction},
        {"point", nlohmann::json::array({crossing_point.x, crossing_point.y})},
        {"speed", static_cast<double>(track.speed_norm)},
        {"count_only", params_.count_only},
        {"confidence", static_cast<double>(track.confidence_ema)},
        {"anchor", nlohmann::json::array({current_anchor.x, current_anchor.y})}};
    signal.reason = "track " + track.class_name + " crossed gate line " + direction;
    return signal;
  }

 private:
  RuleParams params_;
};

// --- R8 baseline_anomaly ---------------------------------------------------
class BaselineAnomalyEvaluator final : public RuleEvaluator {
 public:
  explicit BaselineAnomalyEvaluator(const RuleDefinition& rule) : params_(rule.params) {}

  std::string_view type() const noexcept override { return "baseline_anomaly"; }

  RuleSignal evaluate(const RuleContext& context) const override {
    RuleSignal signal;
    if (context.rule == nullptr || context.baseline == nullptr || context.zone_id.empty()) {
      return signal;
    }
    const BaselineEvaluation& baseline = *context.baseline;
    signal.subject_key = "zone:" + context.zone_id + ":" + baseline.metric;
    signal.zone_id = context.zone_id;
    if (params_.metric != "any" && params_.metric != baseline.metric) {
      return signal;
    }
    if (!baseline.warmed_up) {
      return signal;
    }
    double min_delta = params_.min_absolute_delta;
    const auto override_delta = params_.min_absolute_delta_by_metric.find(baseline.metric);
    if (override_delta != params_.min_absolute_delta_by_metric.end()) {
      min_delta = override_delta->second;
    } else if (min_delta <= 0.0) {
      min_delta = baseline.min_absolute_delta;
    }
    const double delta = baseline.observed - baseline.mean;
    const double subscore = baseline_subscore(baseline.z, params_.z_threshold);
    if (baseline.z + 1e-9 < params_.z_threshold || delta + 1e-9 < min_delta ||
        subscore + 1e-9 < context.rule->min_score) {
      return signal;
    }
    signal.matched = true;
    signal.metrics = nlohmann::json{
        {"observed", baseline.observed},
        {"mean", baseline.mean},
        {"sigma", baseline.sigma},
        {"z", baseline.z},
        {"samples", baseline.samples},
        {"metric", baseline.metric},
        {"class_name", baseline.class_name},
        {"baseline_score", subscore},
        {"baseline_z", baseline.z},
        {"zone_id", context.zone_id}};
    signal.reason = "baseline anomaly on " + baseline.metric + " in zone '" + context.zone_id +
                    "' (z=" + format_seconds(baseline.z) + ")";
    return signal;
  }

 private:
  RuleParams params_;
};

}  // namespace

std::unique_ptr<RuleEvaluator> make_evaluator(const RuleDefinition& rule) {
  switch (rule.type) {
    case RuleType::zone_presence:
      return std::make_unique<ZonePresenceEvaluator>(rule);
    case RuleType::loitering:
      return std::make_unique<LoiteringEvaluator>(rule);
    case RuleType::stationary:
      return std::make_unique<StationaryEvaluator>(rule);
    case RuleType::wrong_direction:
      return std::make_unique<WrongDirectionEvaluator>(rule);
    case RuleType::proximity:
      return std::make_unique<ProximityEvaluator>(rule);
    case RuleType::crowding:
      return std::make_unique<CrowdingEvaluator>(rule);
    case RuleType::line_crossing:
      return std::make_unique<LineCrossingEvaluator>(rule);
    case RuleType::baseline_anomaly:
      return std::make_unique<BaselineAnomalyEvaluator>(rule);
  }
  throw std::invalid_argument("unsupported rule type");
}

}  // namespace sentinel::rules
