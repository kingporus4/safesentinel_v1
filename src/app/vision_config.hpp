#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "baseline/baseline_config.hpp"
#include "core/result.hpp"
#include "geom/polygon.hpp"
#include "rules/rule_config.hpp"
#include "track/tracker.hpp"
#include "vision/detector_model.hpp"
#include "vision/motion_gate.hpp"
#include "vision/privacy_mask.hpp"

namespace sentinel::app {

// Phase 2 vision pipeline configuration for one camera, extracted from a
// schema + semantic valid site configuration.
struct VisionPipelineConfig {
  std::string camera_id;
  std::string camera_name;
  double analysis_fps = 3.0;
  double evidence_fps = 5.0;
  int stream_width = 1280;
  int stream_height = 720;
  std::vector<geom::Polygon> zone_polygons;
  std::vector<sentinel::track::ZoneDefinition> zones;
  std::vector<sentinel::vision::PrivacyMaskDefinition> privacy_masks;
  sentinel::vision::ModelSpec model;
  sentinel::vision::DetectorModelOptions model_options;
  int inference_workers = 2;
  int inference_max_queue_depth = 16;
  sentinel::vision::MotionGateOptions motion_gate;
  sentinel::track::TrackerOptions tracker;
  sentinel::rules::CameraRuleSet rule_set;  // rules, schedules, zones, homography
  sentinel::baseline::BaselineCameraConfig baseline;  // Phase 6 statistical baseline
  std::function<std::string()> event_id_factory;  // empty = core::new_event_id()
};

// Extracts the vision + rule pipeline configuration for one camera. When
// `camera_id` is empty the first enabled camera is used; otherwise the camera
// with that id (enabled or not) is selected. Per-camera runtime_overrides
// replace the matching runtime section (analysis_fps, evidence_fps, motion_gate,
// inference, tracker). Relative model paths are resolved against `model_root`
// when provided. Rules, schedules, zones and homography are parsed through
// rules::parse_camera_rules.
core::Result<VisionPipelineConfig> parse_vision_pipeline_config(
    const nlohmann::json& document, const std::filesystem::path& model_root = {},
    std::string_view camera_id = {});

}  // namespace sentinel::app
