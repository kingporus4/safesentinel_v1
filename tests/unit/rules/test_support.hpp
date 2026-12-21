#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "geom/geometry.hpp"
#include "geom/homography.hpp"
#include "geom/polygon.hpp"
#include "rules/rule_context.hpp"
#include "rules/rule_types.hpp"
#include "track/tracker.hpp"

namespace sentinel::rules::test_support {

inline geom::Polygon square_polygon(float x1, float y1, float x2, float y2) {
  return {{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}};
}

inline ZoneRuleView make_zone(std::string id, float x1, float y1, float x2, float y2,
                              std::optional<geom::DirectionVector> direction = std::nullopt) {
  ZoneRuleView zone;
  zone.id = std::move(id);
  zone.polygon = square_polygon(x1, y1, x2, y2);
  zone.direction = std::move(direction);
  return zone;
}

inline RuleDefinition make_rule(RuleType type, std::string id, std::vector<std::string> zones,
                                std::vector<std::string> classes) {
  RuleDefinition rule;
  rule.id = std::move(id);
  rule.name = rule.id + " name";
  rule.type = type;
  rule.zones = std::move(zones);
  rule.target_classes = std::move(classes);
  rule.rule_version = "testversion1";
  apply_type_defaults(rule);
  return rule;
}

inline sentinel::track::Track make_track(std::uint64_t id, std::string class_name, float anchor_x,
                                         float anchor_y,
                                         sentinel::track::TrackState state =
                                             sentinel::track::TrackState::confirmed,
                                         float speed = 0.0F, float confidence = 0.9F) {
  sentinel::track::Track track;
  track.id = id;
  track.state = state;
  track.class_id = 0;
  track.class_name = std::move(class_name);
  track.confidence_ema = confidence;
  track.anchor_x = anchor_x;
  track.anchor_y = anchor_y;
  track.box = {anchor_x - 0.02F, anchor_y - 0.1F, anchor_x + 0.02F, anchor_y + 0.005F};
  track.speed_norm = speed;
  track.velocity_x = speed;
  track.velocity_y = 0.0F;
  track.age_seconds = 2.0;
  track.hits = 4;
  track.last_seen_mono_ms = 1000;
  return track;
}

inline void set_zone_dwell(sentinel::track::Track& track, std::string zone_id,
                           std::int64_t entered_mono_ms, float entry_x, float entry_y,
                           double max_dwell_seconds = 0.0) {
  sentinel::track::ZoneDwell dwell;
  dwell.inside = true;
  dwell.entered_mono_ms = entered_mono_ms;
  dwell.entry_anchor_x = entry_x;
  dwell.entry_anchor_y = entry_y;
  dwell.max_dwell_seconds = max_dwell_seconds;
  track.zone_dwell[std::move(zone_id)] = dwell;
}

inline RuleContext make_context(const std::vector<sentinel::track::Track>& tracks,
                                const RuleDefinition& rule,
                                const std::vector<ZoneRuleView>& zones, std::int64_t now_mono_ms,
                                std::int64_t now_utc_ms = 0) {
  RuleContext context;
  context.camera_id = "cam";
  context.now_mono_ms = now_mono_ms;
  context.now_utc_ms = now_utc_ms;
  context.tracks = &tracks;
  context.rule = &rule;
  context.zones = &zones;
  context.primary_track = 0;
  return context;
}

}  // namespace sentinel::rules::test_support
