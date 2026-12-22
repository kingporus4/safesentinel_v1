#include "rules/rule_config.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/config.hpp"
#include "core/result.hpp"

using nlohmann::json;
using sentinel::core::ErrorCode;
using sentinel::rules::parse_camera_rules;
using sentinel::rules::RuleType;

namespace {

json load_example() {
  const auto path =
      std::filesystem::path(SENTINEL_SOURCE_DIR) / "configs" / "sentinel.example.json";
  auto loaded = sentinel::core::config::load_and_validate(path);
  if (!loaded) {
    ADD_FAILURE() << "example config invalid: " << loaded.error().describe();
    return json::object();
  }
  return loaded.value();
}

json minimal_document() {
  json document = load_example();
  json& camera = document["cameras"][0];
  camera["rules"] = json::array();
  return document;
}

json rule_json(std::string_view text) { return json::parse(text.begin(), text.end()); }

}  // namespace

TEST(RuleConfigTest, ParsesExampleCameraRulesSchedulesZones) {
  const auto parsed = parse_camera_rules(load_example(), "yard_cam_04");
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const auto& set = parsed.value();
  EXPECT_EQ(set.camera_id, "yard_cam_04");
  EXPECT_FALSE(set.homography.has_value());

  ASSERT_EQ(set.schedules.size(), 1U);
  const auto& schedule = set.schedules[0].spec();
  EXPECT_EQ(schedule.id, "night_22_0530");
  EXPECT_EQ(schedule.timezone, "Asia/Kolkata");
  ASSERT_EQ(schedule.windows.size(), 1U);
  EXPECT_EQ(schedule.windows[0].start_minute, 22 * 60);
  EXPECT_EQ(schedule.windows[0].end_minute, 5 * 60 + 30);
  EXPECT_EQ(schedule.exclude_dates.size(), 2U);
  EXPECT_TRUE(schedule.days[0] && schedule.days[6]);
  EXPECT_EQ(set.schedule_index.at("night_22_0530"), 0U);

  ASSERT_EQ(set.zones.size(), 2U);
  EXPECT_EQ(set.zones[0].id, "loading_bay_2");
  EXPECT_FALSE(set.zones[0].direction.has_value());
  EXPECT_EQ(set.zones[1].id, "gate_lane_in");
  ASSERT_TRUE(set.zones[1].direction.has_value());
  EXPECT_DOUBLE_EQ(set.zones[1].direction->from.x, 0.70);
  EXPECT_DOUBLE_EQ(set.zones[1].direction->from.y, 0.85);
  EXPECT_DOUBLE_EQ(set.zones[1].direction->to.x, 0.70);
  EXPECT_DOUBLE_EQ(set.zones[1].direction->to.y, 0.50);
  EXPECT_DOUBLE_EQ(set.zones[1].direction->tolerance_deg, 30.0);

  ASSERT_EQ(set.rules.size(), 3U);
  const auto& presence = set.rules[0];
  EXPECT_EQ(presence.id, "r_after_hours_bay2");
  EXPECT_EQ(presence.type, RuleType::zone_presence);
  EXPECT_EQ(presence.severity, sentinel::rules::Severity::high);
  EXPECT_EQ(presence.schedule, "night_22_0530");
  EXPECT_EQ(presence.zones, (std::vector<std::string>{"loading_bay_2"}));
  EXPECT_EQ(presence.target_classes, (std::vector<std::string>{"person"}));
  EXPECT_DOUBLE_EQ(presence.params.min_dwell_seconds, 3.0);
  EXPECT_DOUBLE_EQ(presence.params.min_confidence, 0.35);
  EXPECT_EQ(presence.persistence.min_hits, 3);
  EXPECT_DOUBLE_EQ(presence.persistence.window_seconds, 2.0);
  EXPECT_DOUBLE_EQ(presence.persistence.release_seconds, 1.5);
  EXPECT_DOUBLE_EQ(presence.cooldown.seconds, 60.0);
  EXPECT_EQ(presence.cooldown.scope, sentinel::rules::CooldownScope::zone);
  EXPECT_EQ(presence.rule_version.size(), 12U);

  const auto& idling = set.rules[1];
  EXPECT_EQ(idling.id, "r_truck_idling_bay2");
  EXPECT_EQ(idling.type, RuleType::stationary);
  EXPECT_EQ(idling.severity, sentinel::rules::Severity::medium);
  EXPECT_EQ(idling.schedule, "always");
  EXPECT_EQ(idling.target_classes, (std::vector<std::string>{"truck"}));
  EXPECT_DOUBLE_EQ(idling.params.max_speed_norm, 0.008);
  EXPECT_DOUBLE_EQ(idling.params.min_dwell_seconds, 600.0);
  EXPECT_DOUBLE_EQ(idling.params.min_confidence, 0.40);
  EXPECT_EQ(idling.params.min_speed_samples, 3);
  EXPECT_TRUE(idling.params.allow_track_break_continuation);
  EXPECT_EQ(idling.persistence.min_hits, 5);
  EXPECT_DOUBLE_EQ(idling.persistence.window_seconds, 6.0);
  EXPECT_DOUBLE_EQ(idling.persistence.release_seconds, 5.0);
  EXPECT_DOUBLE_EQ(idling.cooldown.seconds, 1800.0);
  EXPECT_EQ(idling.cooldown.scope, sentinel::rules::CooldownScope::subject);

  const auto& wrong_way = set.rules[2];
  EXPECT_EQ(wrong_way.id, "r_wrong_way_gate");
  EXPECT_EQ(wrong_way.type, RuleType::wrong_direction);
  EXPECT_DOUBLE_EQ(wrong_way.params.tolerance_deg, 30.0);
  EXPECT_DOUBLE_EQ(wrong_way.params.min_speed_norm, 0.015);
  EXPECT_DOUBLE_EQ(wrong_way.params.min_track_age_seconds, 1.0);
  EXPECT_DOUBLE_EQ(wrong_way.params.min_distance_norm, 0.02);
  EXPECT_EQ(wrong_way.target_classes, (std::vector<std::string>{"truck", "car", "bus"}));
  EXPECT_FALSE(wrong_way.params.direction.has_value());
  EXPECT_EQ(wrong_way.persistence.min_hits, 3);
  EXPECT_DOUBLE_EQ(wrong_way.cooldown.seconds, 120.0);
}

TEST(RuleConfigTest, AppliesDefaultsForOmittedRuleFields) {
  json document = minimal_document();
  document["cameras"][0]["rules"] = json::array({rule_json(R"({
    "id": "r1", "name": "Presence", "type": "zone_presence", "enabled": true,
    "severity": "low", "zones": ["loading_bay_2"], "target_classes": ["person"],
    "schedule": "always", "params": {}, "notify": []
  })")});
  const auto parsed = parse_camera_rules(document, "yard_cam_04");
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const auto& rule = parsed.value().rules.at(0);
  EXPECT_EQ(rule.persistence.min_hits, 3);
  EXPECT_DOUBLE_EQ(rule.persistence.window_seconds, 2.0);
  EXPECT_DOUBLE_EQ(rule.persistence.release_seconds, 1.5);
  EXPECT_DOUBLE_EQ(rule.cooldown.seconds, 60.0);
  EXPECT_EQ(rule.cooldown.scope, sentinel::rules::CooldownScope::zone);
  EXPECT_DOUBLE_EQ(rule.params.min_dwell_seconds, 3.0);
  EXPECT_DOUBLE_EQ(rule.params.min_confidence, 0.0);
  EXPECT_DOUBLE_EQ(rule.min_score, 0.6);
  EXPECT_DOUBLE_EQ(rule.escalate_after_seconds, 0.0);
  EXPECT_FALSE(rule.use_baseline);
}

TEST(RuleConfigTest, ParsesAllRuleParamFamilies) {
  json document = minimal_document();
  document["cameras"][0]["rules"] = json::array({
      rule_json(R"({
        "id": "loiter", "name": "Loiter", "type": "loitering", "enabled": true,
        "severity": "medium", "zones": ["loading_bay_2"], "target_classes": ["person"],
        "schedule": "always", "notify": [],
        "params": {"min_dwell_seconds": 45, "max_radius_world": 2.5, "min_speed_norm": 0.01}
      })"),
      rule_json(R"({
        "id": "near", "name": "Near miss", "type": "proximity", "enabled": true,
        "severity": "high", "zones": ["loading_bay_2"], "target_classes": ["person"],
        "schedule": "always", "notify": [],
        "params": {"paired_classes": ["truck"], "max_distance_world_m": 3.0,
                   "vehicle_min_speed_norm": 0.02, "min_dwell_seconds": 0.5,
                   "ignore_lost_ms": 750, "require_vehicle_moving": true}
      })"),
      rule_json(R"({
        "id": "crowd", "name": "Crowd", "type": "crowding", "enabled": true,
        "severity": "medium", "zones": ["loading_bay_2"], "target_classes": ["person"],
        "schedule": "always", "notify": [],
        "params": {"max_count": 5, "min_dwell_seconds": 8, "count_lost_grace_ms": 300}
      })"),
      rule_json(R"({
        "id": "gate", "name": "Gate", "type": "line_crossing", "enabled": true,
        "severity": "low", "target_classes": ["person"], "schedule": "always", "notify": [],
        "params": {"line": {"a": [0.5, 0.2], "b": [0.5, 0.8]}, "direction": "b_to_a",
                   "min_speed_norm": 0.02, "count_only": true}
      })"),
      rule_json(R"({
        "id": "base", "name": "Baseline", "type": "baseline_anomaly", "enabled": true,
        "severity": "medium", "zones": ["loading_bay_2"], "target_classes": ["person"],
        "schedule": "always", "notify": [],
        "params": {"metric": "count", "z_threshold": 4.0,
                   "min_absolute_delta": {"count": 3, "dwell": 20}}
      })"),
      rule_json(R"({
        "id": "reserved", "name": "Reserved", "type": "absence", "enabled": true,
        "severity": "low", "zones": ["loading_bay_2"], "target_classes": ["person"],
        "schedule": "always", "params": {}, "notify": []
      })"),
  });
  const auto parsed = parse_camera_rules(document, "yard_cam_04");
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const auto& rules = parsed.value().rules;
  ASSERT_EQ(rules.size(), 5U);  // reserved rule types are skipped

  EXPECT_EQ(rules[0].type, RuleType::loitering);
  EXPECT_DOUBLE_EQ(rules[0].params.min_dwell_seconds, 45.0);
  EXPECT_DOUBLE_EQ(rules[0].params.max_radius_world, 2.5);
  EXPECT_DOUBLE_EQ(rules[0].params.min_speed_norm, 0.01);
  EXPECT_EQ(rules[0].persistence.min_hits, 5);
  EXPECT_EQ(rules[0].cooldown.scope, sentinel::rules::CooldownScope::subject);

  EXPECT_EQ(rules[1].type, RuleType::proximity);
  EXPECT_EQ(rules[1].params.class_b, (std::vector<std::string>{"truck"}));
  EXPECT_DOUBLE_EQ(rules[1].params.max_distance_world_m, 3.0);
  EXPECT_DOUBLE_EQ(rules[1].params.vehicle_min_speed_norm, 0.02);
  EXPECT_DOUBLE_EQ(rules[1].params.proximity_min_dwell_seconds, 0.5);
  EXPECT_EQ(rules[1].params.ignore_lost_ms, 750);
  EXPECT_TRUE(rules[1].params.require_vehicle_moving);

  EXPECT_EQ(rules[2].type, RuleType::crowding);
  EXPECT_EQ(rules[2].params.max_count, 5);
  EXPECT_DOUBLE_EQ(rules[2].params.crowding_min_dwell_seconds, 8.0);
  EXPECT_EQ(rules[2].params.count_lost_grace_ms, 300);

  EXPECT_EQ(rules[3].type, RuleType::line_crossing);
  EXPECT_DOUBLE_EQ(rules[3].params.line.a.x, 0.5);
  EXPECT_DOUBLE_EQ(rules[3].params.line.b.y, 0.8);
  EXPECT_EQ(rules[3].params.line_direction, "b_to_a");
  EXPECT_DOUBLE_EQ(rules[3].params.min_speed_norm, 0.02);
  EXPECT_TRUE(rules[3].params.count_only);

  EXPECT_EQ(rules[4].type, RuleType::baseline_anomaly);
  EXPECT_TRUE(rules[4].use_baseline);
  EXPECT_EQ(rules[4].params.metric, "count");
  EXPECT_DOUBLE_EQ(rules[4].params.z_threshold, 4.0);
  EXPECT_DOUBLE_EQ(rules[4].params.min_absolute_delta_by_metric.at("count"), 3.0);
  EXPECT_DOUBLE_EQ(rules[4].params.min_absolute_delta_by_metric.at("dwell"), 20.0);
  EXPECT_EQ(rules[4].persistence.min_hits, 2);
  EXPECT_DOUBLE_EQ(rules[4].persistence.window_seconds, 60.0);
  EXPECT_DOUBLE_EQ(rules[4].cooldown.seconds, 900.0);
}

TEST(RuleConfigTest, ExpandsWildcardClassesAndParsesMaxEventSeconds) {
  json document = minimal_document();
  document["cameras"][0]["rules"] = json::array({rule_json(R"({
    "id": "r_any", "name": "Anything moves", "type": "zone_presence", "enabled": true,
    "severity": "high", "zones": ["loading_bay_2"], "target_classes": ["*"],
    "schedule": "always", "params": {"min_dwell_seconds": 0}, "notify": [],
    "max_event_seconds": 10
  })")});
  const auto parsed = parse_camera_rules(document, "yard_cam_04");
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  ASSERT_EQ(parsed.value().rules.size(), 1U);
  const sentinel::rules::RuleDefinition& rule = parsed.value().rules[0];
  EXPECT_DOUBLE_EQ(rule.max_event_seconds, 10.0);
  EXPECT_EQ(rule.target_classes,
            (std::vector<std::string>{"bicycle", "bus", "car", "motorcycle", "person", "truck"}));
}

TEST(RuleConfigTest, ParsesHomographyAndRejectsDegenerateOrInvalidRules) {
  json document = minimal_document();
  document["cameras"][0]["rules"] = json::array({rule_json(R"({
    "id": "r1", "name": "Presence", "type": "zone_presence", "enabled": true,
    "severity": "low", "zones": ["loading_bay_2"], "target_classes": ["person"],
    "schedule": "always", "params": {}, "notify": []
  })")});
  document["cameras"][0]["homography"] = json{
      {"image_points", json::array({json::array({0.2, 0.2}), json::array({0.8, 0.2}),
                                    json::array({0.8, 0.8}), json::array({0.2, 0.8})})},
      {"world_points", json::array({json::array({0.0, 0.0}), json::array({10.0, 0.0}),
                                    json::array({10.0, 5.0}), json::array({0.0, 5.0})})}};
  const auto parsed = parse_camera_rules(document, "yard_cam_04");
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  ASSERT_TRUE(parsed.value().homography.has_value());
  const auto center = parsed.value().homography->project({0.5, 0.5});
  ASSERT_TRUE(center.has_value());
  EXPECT_NEAR(center->x, 5.0, 1e-6);
  EXPECT_NEAR(center->y, 2.5, 1e-6);

  // Degenerate homography (collinear points).
  json degenerate = document;
  degenerate["cameras"][0]["homography"]["image_points"] = json::array(
      {json::array({0.0, 0.0}), json::array({0.3, 0.3}), json::array({0.6, 0.6}),
       json::array({0.9, 0.9})});
  const auto bad_homography = parse_camera_rules(degenerate, "yard_cam_04");
  ASSERT_FALSE(bad_homography.ok());
  EXPECT_EQ(bad_homography.error().code, ErrorCode::invalid_argument);

  // Image points outside [0,1] are rejected.
  json out_of_range = document;
  out_of_range["cameras"][0]["homography"]["image_points"][0] = json::array({-0.1, 0.2});
  const auto bad_range = parse_camera_rules(out_of_range, "yard_cam_04");
  ASSERT_FALSE(bad_range.ok());
  EXPECT_NE(bad_range.error().message.find("normalized"), std::string::npos);

  // Inconsistent correspondences produce a reprojection error above 1 m.
  json noisy = document;
  noisy["cameras"][0]["homography"]["image_points"].push_back(json::array({0.5, 0.5}));
  noisy["cameras"][0]["homography"]["world_points"].push_back(json::array({5.0, 20.0}));
  const auto bad_reprojection = parse_camera_rules(noisy, "yard_cam_04");
  ASSERT_FALSE(bad_reprojection.ok());
  EXPECT_NE(bad_reprojection.error().message.find("reprojection"), std::string::npos);

  // Crowding without max_count.
  json crowding = minimal_document();
  crowding["cameras"][0]["rules"] = json::array({rule_json(R"({
    "id": "crowd", "name": "Crowd", "type": "crowding", "enabled": true,
    "severity": "medium", "zones": ["loading_bay_2"], "target_classes": ["person"],
    "schedule": "always", "params": {}, "notify": []
  })")});
  const auto bad_crowding = parse_camera_rules(crowding, "yard_cam_04");
  ASSERT_FALSE(bad_crowding.ok());
  EXPECT_EQ(bad_crowding.error().code, ErrorCode::invalid_argument);

  // line_crossing without line.
  json crossing = minimal_document();
  crossing["cameras"][0]["rules"] = json::array({rule_json(R"({
    "id": "gate", "name": "Gate", "type": "line_crossing", "enabled": true,
    "severity": "low", "target_classes": ["person"], "schedule": "always",
    "params": {}, "notify": []
  })")});
  const auto bad_crossing = parse_camera_rules(crossing, "yard_cam_04");
  ASSERT_FALSE(bad_crossing.ok());
  EXPECT_EQ(bad_crossing.error().code, ErrorCode::invalid_argument);

  // Unknown camera.
  const auto missing_camera = parse_camera_rules(document, "does_not_exist");
  ASSERT_FALSE(missing_camera.ok());
  EXPECT_EQ(missing_camera.error().code, ErrorCode::invalid_argument);
}
