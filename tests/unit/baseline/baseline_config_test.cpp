#include "baseline/baseline_config.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "geom/polygon.hpp"
#include "rules/rule_config.hpp"

namespace {

using nlohmann::json;
using sentinel::baseline::BaselineCameraConfig;
using sentinel::baseline::BaselineConfig;
using sentinel::baseline::build_baseline_camera_config;
using sentinel::baseline::compute_zone_hash;
using sentinel::baseline::parse_baseline_config;
using sentinel::geom::Point;
using sentinel::geom::Polygon;

json baseline_document() {
  json bay_zone{{"id", "bay"},
                {"name", "Loading Bay"},
                {"polygon",
                 json::array({json::array({0.1, 0.2}), json::array({0.8, 0.2}),
                              json::array({0.8, 0.9}), json::array({0.1, 0.9})})}};
  json lane_zone{{"id", "lane"},
                 {"name", "Gate Lane"},
                 {"baseline", json{{"enabled", false}}},
                 {"polygon",
                  json::array({json::array({0.5, 0.1}), json::array({0.9, 0.1}),
                               json::array({0.9, 0.5}), json::array({0.5, 0.5})})}};
  json bay_person{{"id", "r_bay_person"},
                  {"name", "Person in bay"},
                  {"type", "zone_presence"},
                  {"enabled", true},
                  {"severity", "medium"},
                  {"zones", json::array({"bay"})},
                  {"target_classes", json::array({"person", "truck"})},
                  {"schedule", "always"},
                  {"notify", json::array()}};
  json bay_truck_off{{"id", "r_bay_truck_off"},
                     {"name", "Disabled truck rule"},
                     {"type", "stationary"},
                     {"enabled", false},
                     {"severity", "low"},
                     {"zones", json::array({"bay"})},
                     {"target_classes", json::array({"car"})},
                     {"schedule", "always"},
                     {"notify", json::array()}};
  json camera{{"id", "cam_1"},
              {"name", "Gate"},
              {"enabled", true},
              {"runtime_overrides", json{{"baseline", json{{"warmup_days", 3}}}}},
              {"zones", json::array({bay_zone, lane_zone})},
              {"rules", json::array({bay_person, bay_truck_off})}};
  json baseline{{"enabled", true},
                {"warmup_days", 7},
                {"bucket_minutes", 1},
                {"min_samples_per_bucket", 12},
                {"z_threshold", 3.5},
                {"sigma_floor_ratio", 0.1},
                {"sigma_floor_min", 0.5},
                {"ewma_alpha", 0.05}};
  json runtime{{"analysis_fps", 3},
               {"evidence_fps", 5},
               {"baseline", baseline}};
  json site{{"name", "Yard"},
            {"timezone", "Asia/Kolkata"},
            {"locale", "en-IN"},
            {"holidays", json::array()}};
  return json{{"schema_version", "1.0"},
              {"site", site},
              {"runtime", runtime},
              {"cameras", json::array({camera})}};
}

TEST(BaselineConfigTest, ParsesDefaultsAndCameraOverrides) {
  json document = baseline_document();
  document["runtime"]["baseline"] = json{{"enabled", false}};

  const auto parsed = parse_baseline_config(document);
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  EXPECT_FALSE(parsed.value().enabled);
  EXPECT_EQ(parsed.value().warmup_days, 7);
  EXPECT_DOUBLE_EQ(parsed.value().bucket_minutes, 1.0);
  EXPECT_EQ(parsed.value().min_samples_per_bucket, 12);
  EXPECT_DOUBLE_EQ(parsed.value().z_threshold, 3.5);
  EXPECT_DOUBLE_EQ(parsed.value().sigma_floor_ratio, 0.1);
  EXPECT_DOUBLE_EQ(parsed.value().sigma_floor_min, 0.5);
  EXPECT_DOUBLE_EQ(parsed.value().ewma_alpha, 0.05);

  document["cameras"][0]["runtime_overrides"]["baseline"] =
      json{{"enabled", true}, {"warmup_days", 3}, {"bucket_minutes", 5}, {"z_threshold", 4.0}};
  const auto camera = parse_baseline_config(document, "cam_1");
  ASSERT_TRUE(camera.ok()) << camera.error().describe();
  EXPECT_TRUE(camera.value().enabled);
  EXPECT_EQ(camera.value().warmup_days, 3);
  EXPECT_DOUBLE_EQ(camera.value().bucket_minutes, 5.0);
  EXPECT_DOUBLE_EQ(camera.value().z_threshold, 4.0);
  EXPECT_DOUBLE_EQ(camera.value().sigma_floor_ratio, 0.1);
}

TEST(BaselineConfigTest, RejectsOutOfRangeAndMalformedValues) {
  const auto expect_rejected = [](const json& baseline) {
    json document = baseline_document();
    document["runtime"]["baseline"] = baseline;
    const auto parsed = parse_baseline_config(document);
    EXPECT_FALSE(parsed.ok()) << "expected rejection for " << baseline.dump();
  };
  expect_rejected(json{{"bucket_minutes", 0}});
  expect_rejected(json{{"bucket_minutes", 61}});
  expect_rejected(json{{"bucket_minutes", 1.5}});
  expect_rejected(json{{"warmup_days", -1}});
  expect_rejected(json{{"warmup_days", 366}});
  expect_rejected(json{{"min_samples_per_bucket", 0}});
  expect_rejected(json{{"z_threshold", 1.5}});
  expect_rejected(json{{"z_threshold", 21}});
  expect_rejected(json{{"sigma_floor_ratio", 1.5}});
  expect_rejected(json{{"sigma_floor_min", -0.1}});
  expect_rejected(json{{"ewma_alpha", 1.1}});
  expect_rejected(json{{"enabled", "yes"}});

  json document = baseline_document();
  document["cameras"][0]["runtime_overrides"]["baseline"] = json{{"warmup_days", 999}};
  document["runtime"]["baseline"]["warmup_days"] = 7;
  document["runtime"]["baseline"]["enabled"] = true;
  const auto overridden = parse_baseline_config(document, "cam_1");
  EXPECT_FALSE(overridden.ok());
}

TEST(BaselineConfigTest, ZoneHashIsStableAndSensitiveToInputs) {
  const Polygon polygon{Point{0.1F, 0.2F}, Point{0.8F, 0.2F}, Point{0.8F, 0.9F}};
  const std::string hash = compute_zone_hash("bay", polygon, {"person", "truck"});
  ASSERT_EQ(hash.size(), 12U);
  for (const char c : hash) {
    EXPECT_TRUE((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
  }
  EXPECT_EQ(hash, compute_zone_hash("bay", polygon, {"truck", "person"}));

  EXPECT_NE(hash, compute_zone_hash("bay", polygon, {"person"}));
  EXPECT_NE(hash, compute_zone_hash("lane", polygon, {"person", "truck"}));
  Polygon moved = polygon;
  moved[1].x = 0.81F;
  EXPECT_NE(hash, compute_zone_hash("bay", moved, {"person", "truck"}));
}

TEST(BaselineConfigTest, BuildsZonesWithClassesNamesAndEnabledOverride) {
  const json document = baseline_document();
  const auto rule_set = sentinel::rules::parse_camera_rules(document, "cam_1");
  ASSERT_TRUE(rule_set.ok()) << rule_set.error().describe();
  const auto built =
      build_baseline_camera_config(document, "cam_1", rule_set.value(), {"person", "car"});
  ASSERT_TRUE(built.ok()) << built.error().describe();
  const BaselineCameraConfig& camera = built.value();
  EXPECT_EQ(camera.camera_id, "cam_1");
  EXPECT_EQ(camera.timezone, "Asia/Kolkata");
  EXPECT_EQ(camera.config.warmup_days, 3);
  ASSERT_EQ(camera.zones.size(), 2U);

  const auto& bay = camera.zones[0];
  EXPECT_EQ(bay.zone_id, "bay");
  EXPECT_EQ(bay.zone_name, "Loading Bay");
  EXPECT_TRUE(bay.enabled);
  EXPECT_EQ(bay.classes, (std::vector<std::string>{"person", "truck"}));
  EXPECT_EQ(bay.zone_hash, compute_zone_hash("bay", bay.polygon, bay.classes));

  const auto& lane = camera.zones[1];
  EXPECT_EQ(lane.zone_id, "lane");
  EXPECT_EQ(lane.zone_name, "Gate Lane");
  EXPECT_FALSE(lane.enabled);
  // No rule targets "lane": fall back to the camera rule classes.
  EXPECT_EQ(lane.classes, (std::vector<std::string>{"person", "truck"}));
}

}  // namespace
