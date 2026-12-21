#include "app/evidence_config.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include <nlohmann/json.hpp>

#include "core/config.hpp"
#include "core/result.hpp"

using nlohmann::json;
using sentinel::app::EvidenceRuntimeConfig;
using sentinel::app::parse_evidence_runtime_config;
using sentinel::core::ErrorCode;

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
  json document;
  document["site"] = {{"name", "Test Yard"}, {"timezone", "UTC"}};
  document["runtime"] = {
      {"analysis_fps", 3.0},
      {"evidence_fps", 4.0},
      {"evidence",
       {{"pre_seconds", 2.0},
        {"post_seconds", 3.0},
        {"max_clip_seconds", 8.0},
        {"jpeg_quality", 70},
        {"max_width", 640},
        {"overlay", false}}},
  };
  document["cameras"] = json::array();
  document["cameras"].push_back(
      {{"id", "cam_a"},
       {"name", "Gate A"},
       {"enabled", true},
       {"privacy_masks",
        json::array({{{"id", "door"},
                      {"polygon", {{0.0, 0.0}, {0.2, 0.0}, {0.2, 0.2}, {0.0, 0.2}}},
                      {"exclude_from_analysis", false},
                      {"exclude_from_evidence", true}}})}});
  document["cameras"].push_back(
      {{"id", "cam_b"},
       {"name", "Gate B"},
       {"enabled", true},
       {"runtime_overrides",
        {{"evidence_fps", 2.5}, {"evidence", {{"post_seconds", 5.0}, {"overlay", true}}}}}});
  document["cameras"].push_back(
      {{"id", "cam_off"}, {"name", "Disabled"}, {"enabled", false}});
  return document;
}

}  // namespace

TEST(EvidenceConfigTest, ParsesExampleConfig) {
  const auto parsed = parse_evidence_runtime_config(load_example());
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const EvidenceRuntimeConfig& config = parsed.value();

  EXPECT_EQ(config.site_name, "North Logistics Yard");
  EXPECT_EQ(config.site_timezone, "Asia/Kolkata");
  EXPECT_DOUBLE_EQ(config.settings.pre_seconds, 5.0);
  EXPECT_DOUBLE_EQ(config.settings.post_seconds, 10.0);
  EXPECT_DOUBLE_EQ(config.settings.max_clip_seconds, 30.0);
  EXPECT_EQ(config.settings.jpeg_quality, 82);
  EXPECT_EQ(config.settings.max_width, 1280);
  EXPECT_TRUE(config.settings.overlay);
  EXPECT_EQ(config.settings.retention_days, 30);
  EXPECT_DOUBLE_EQ(config.settings.max_storage_gb, 40.0);
  EXPECT_DOUBLE_EQ(config.settings.disk_warn_ratio, 0.80);
  EXPECT_DOUBLE_EQ(config.settings.disk_critical_ratio, 0.90);

  ASSERT_EQ(config.cameras.size(), 1U);
  const auto& camera = config.cameras[0];
  EXPECT_EQ(camera.camera_id, "yard_cam_04");
  EXPECT_EQ(camera.camera_name, "Gate 2 - Loading Bay 2");
  EXPECT_DOUBLE_EQ(camera.evidence_fps, 5.0);
  ASSERT_EQ(camera.privacy_masks.size(), 1U);
  EXPECT_EQ(camera.privacy_masks[0].id, "neighbor_property");
  EXPECT_TRUE(camera.privacy_masks[0].exclude_from_evidence);
  EXPECT_TRUE(camera.privacy_masks[0].exclude_from_analysis);
}

TEST(EvidenceConfigTest, AppliesPerCameraOverridesAndSkipsDisabledCameras) {
  const auto parsed = parse_evidence_runtime_config(minimal_document());
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const EvidenceRuntimeConfig& config = parsed.value();
  EXPECT_EQ(config.site_name, "Test Yard");
  EXPECT_EQ(config.site_timezone, "UTC");
  EXPECT_DOUBLE_EQ(config.settings.pre_seconds, 2.0);
  EXPECT_DOUBLE_EQ(config.settings.post_seconds, 3.0);
  EXPECT_DOUBLE_EQ(config.settings.max_clip_seconds, 8.0);
  EXPECT_EQ(config.settings.jpeg_quality, 70);
  EXPECT_EQ(config.settings.max_width, 640);
  EXPECT_FALSE(config.settings.overlay);
  EXPECT_EQ(config.settings.retention_days, 30);
  EXPECT_DOUBLE_EQ(config.settings.max_storage_gb, 40.0);

  ASSERT_EQ(config.cameras.size(), 2U);
  const auto& first = config.cameras[0];
  EXPECT_EQ(first.camera_id, "cam_a");
  EXPECT_DOUBLE_EQ(first.evidence_fps, 4.0);
  EXPECT_DOUBLE_EQ(first.settings.pre_seconds, 2.0);
  EXPECT_DOUBLE_EQ(first.settings.post_seconds, 3.0);
  EXPECT_FALSE(first.settings.overlay);
  ASSERT_EQ(first.privacy_masks.size(), 1U);
  EXPECT_TRUE(first.privacy_masks[0].exclude_from_evidence);
  EXPECT_FALSE(first.privacy_masks[0].exclude_from_analysis);
  EXPECT_EQ(first.privacy_masks[0].polygon.size(), 4U);

  const auto& second = config.cameras[1];
  EXPECT_EQ(second.camera_id, "cam_b");
  EXPECT_DOUBLE_EQ(second.evidence_fps, 2.5);
  EXPECT_DOUBLE_EQ(second.settings.post_seconds, 5.0);
  EXPECT_TRUE(second.settings.overlay);
  EXPECT_DOUBLE_EQ(second.settings.pre_seconds, 2.0);  // inherited from runtime.evidence
  EXPECT_EQ(second.settings.jpeg_quality, 70);
  EXPECT_TRUE(second.privacy_masks.empty());
}

TEST(EvidenceConfigTest, FieldsDefaultWhenEvidenceSectionIsOmitted) {
  json document = minimal_document();
  document["runtime"].erase("evidence");
  document["cameras"].erase(1);  // keep only cam_a
  const auto parsed = parse_evidence_runtime_config(document);
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const auto& settings = parsed.value().settings;
  EXPECT_DOUBLE_EQ(settings.pre_seconds, 5.0);
  EXPECT_DOUBLE_EQ(settings.post_seconds, 10.0);
  EXPECT_DOUBLE_EQ(settings.max_clip_seconds, 30.0);
  EXPECT_EQ(settings.jpeg_quality, 82);
  EXPECT_EQ(settings.max_width, 1280);
  EXPECT_TRUE(settings.overlay);
  EXPECT_EQ(settings.retention_days, 30);
  EXPECT_DOUBLE_EQ(settings.disk_critical_ratio, 0.90);
  EXPECT_DOUBLE_EQ(parsed.value().cameras[0].evidence_fps, 4.0);
}

TEST(EvidenceConfigTest, RejectsMalformedDocuments) {
  EXPECT_EQ(parse_evidence_runtime_config(json::array()).error().code,
            ErrorCode::invalid_argument);

  json missing_runtime = minimal_document();
  missing_runtime.erase("runtime");
  EXPECT_EQ(parse_evidence_runtime_config(missing_runtime).error().code,
            ErrorCode::invalid_argument);

  json missing_cameras = minimal_document();
  missing_cameras.erase("cameras");
  EXPECT_EQ(parse_evidence_runtime_config(missing_cameras).error().code,
            ErrorCode::invalid_argument);

  json missing_id = minimal_document();
  missing_id["cameras"][0].erase("id");
  EXPECT_EQ(parse_evidence_runtime_config(missing_id).error().code,
            ErrorCode::invalid_argument);

  json bad_fps = minimal_document();
  bad_fps["cameras"][1]["runtime_overrides"]["evidence_fps"] = 0.0;
  EXPECT_EQ(parse_evidence_runtime_config(bad_fps).error().code, ErrorCode::invalid_argument);
}
