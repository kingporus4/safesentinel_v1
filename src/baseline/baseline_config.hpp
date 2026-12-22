#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/result.hpp"
#include "geom/polygon.hpp"
#include "rules/rule_config.hpp"

namespace sentinel::baseline {

// Effective statistical baseline settings from runtime.baseline, optionally
// overridden per camera through runtime_overrides.baseline (Section 6.9/7.2).
struct BaselineConfig {
  bool enabled = true;
  int warmup_days = 7;
  double bucket_minutes = 1.0;
  int min_samples_per_bucket = 12;
  double z_threshold = 3.5;
  double sigma_floor_ratio = 0.1;
  double sigma_floor_min = 0.5;
  double ewma_alpha = 0.05;
};

// One camera zone profiled for a sorted set of classes. `zone_hash` is the
// first 12 hex chars of SHA-256 over zone id + normalized polygon vertices +
// class list (Section 8.9); a geometry/class-change produces a new hash and
// resets that zone's buckets.
struct BaselineZoneConfig {
  std::string camera_id;
  std::string zone_id;
  std::string zone_name;
  geom::Polygon polygon;
  std::vector<std::string> classes;
  std::string zone_hash;
  bool enabled = true;
};

struct BaselineCameraConfig {
  std::string camera_id;
  std::string timezone = "UTC";
  std::vector<std::string> holidays;  // site-local YYYY-MM-DD excluded from updates
  BaselineConfig config;
  std::vector<BaselineZoneConfig> zones;
};

std::string compute_zone_hash(std::string_view zone_id, const geom::Polygon& polygon,
                              const std::vector<std::string>& classes);

core::Result<BaselineConfig> parse_baseline_config(const nlohmann::json& document,
                                                   std::string_view camera_id = {});

core::Result<BaselineCameraConfig> build_baseline_camera_config(
    const nlohmann::json& document, std::string_view camera_id,
    const rules::CameraRuleSet& rule_set, const std::vector<std::string>& model_classes = {});

}  // namespace sentinel::baseline
