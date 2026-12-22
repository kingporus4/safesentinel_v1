#include "app/vision_config.hpp"

#include <cctype>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sentinel::app {
namespace {

using core::Error;
using core::ErrorCode;
using nlohmann::json;

const json* find_object(const json& object, const char* key) {
  const auto it = object.find(key);
  if (it == object.end() || !it->is_object()) {
    return nullptr;
  }
  return &*it;
}

const json& effective_section(const json& runtime, const json* overrides, const char* key) {
  if (overrides != nullptr) {
    if (const json* section = find_object(*overrides, key)) {
      return *section;
    }
  }
  static const json empty = json::object();
  const json* base = find_object(runtime, key);
  return base != nullptr ? *base : empty;
}

float number_or(const json& object, const char* key, float fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number() ? it->get<float>() : fallback;
}

double double_or(const json& object, const char* key, double fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number() ? it->get<double>() : fallback;
}

int int_or(const json& object, const char* key, int fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

std::string string_or(const json& object, const char* key, std::string fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::move(fallback);
}

bool bool_or(const json& object, const char* key, bool fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

geom::Polygon parse_polygon(const json& value) {
  geom::Polygon polygon;
  if (!value.is_array()) {
    return polygon;
  }
  polygon.reserve(value.size());
  for (const auto& point : value) {
    if (point.is_array() && point.size() == 2 && point[0].is_number() &&
        point[1].is_number()) {
      polygon.push_back(geom::Point{point[0].get<float>(), point[1].get<float>()});
    }
  }
  return polygon;
}

std::optional<vision::ModelFamily> parse_model_family(std::string_view family) {
  if (family == "dfine") {
    return vision::ModelFamily::dfine;
  }
  if (family == "yolo_v8" || family == "yolov8" || family == "yolo" || family == "yolo11" ||
      family == "yolo26") {
    return vision::ModelFamily::yolo_v8;
  }
  if (family == "generic" || family == "generic_nms") {
    return vision::ModelFamily::generic_nms;
  }
  return std::nullopt;
}

void apply_threshold_map(const json* thresholds, bool is_min_box_width,
                         vision::AdapterSettings& settings) {
  if (thresholds == nullptr) {
    return;
  }
  for (const auto& [key, value] : thresholds->items()) {
    if (!value.is_number()) {
      continue;
    }
    const float number = value.get<float>();
    if (key == "default") {
      if (is_min_box_width) {
        settings.min_box_width_default = number;
      } else {
        settings.confidence_default = number;
      }
    } else if (is_min_box_width) {
      settings.min_box_width_by_class[key] = number;
    } else {
      settings.confidence_by_class[key] = number;
    }
  }
}

}  // namespace

core::Result<VisionPipelineConfig> parse_vision_pipeline_config(
    const nlohmann::json& document, const std::filesystem::path& model_root,
    std::string_view camera_id) {
  if (!document.is_object()) {
    return Error{ErrorCode::invalid_argument, "site config must be a JSON object", "vision_config"};
  }
  const auto cameras_it = document.find("cameras");
  const json* runtime = find_object(document, "runtime");
  if (cameras_it == document.end() || !cameras_it->is_array() || runtime == nullptr) {
    return Error{ErrorCode::invalid_argument, "site config is missing runtime or cameras",
                 "vision_config"};
  }

  const json* camera = nullptr;
  for (const auto& entry : *cameras_it) {
    if (!entry.is_object()) {
      continue;
    }
    if (!camera_id.empty()) {
      if (string_or(entry, "id", {}) == camera_id) {
        camera = &entry;
        break;
      }
      continue;
    }
    if (bool_or(entry, "enabled", false)) {
      camera = &entry;
      break;
    }
  }
  if (camera == nullptr) {
    return Error{ErrorCode::invalid_argument,
                 camera_id.empty() ? "no enabled camera in configuration"
                                   : "camera '" + std::string(camera_id) + "' not found",
                 "vision_config"};
  }

  VisionPipelineConfig config;
  config.camera_id = string_or(*camera, "id", {});
  config.camera_name = string_or(*camera, "name", {});
  const json* overrides = find_object(*camera, "runtime_overrides");

  const auto effective_analysis_fps = [&]() -> double {
    if (overrides != nullptr) {
      const auto it = overrides->find("analysis_fps");
      if (it != overrides->end() && it->is_number()) {
        return it->get<double>();
      }
    }
    return double_or(*runtime, "analysis_fps", 3.0);
  };
  const auto effective_evidence_fps = [&]() -> double {
    if (overrides != nullptr) {
      const auto it = overrides->find("evidence_fps");
      if (it != overrides->end() && it->is_number()) {
        return it->get<double>();
      }
    }
    return double_or(*runtime, "evidence_fps", 5.0);
  };
  config.analysis_fps = effective_analysis_fps();
  config.evidence_fps = effective_evidence_fps();

  if (const json* stream = find_object(*camera, "stream")) {
    config.stream_width = int_or(*stream, "analysis_width", 1280);
    config.stream_height = int_or(*stream, "analysis_height", 720);
  }

  // Motion gate.
  const json& gate = effective_section(*runtime, overrides, "motion_gate");
  config.motion_gate.enabled = bool_or(gate, "enabled", true);
  config.motion_gate.scope_all = string_or(gate, "scope", "active_zones") == "all";
  config.motion_gate.scale_width = int_or(gate, "scale_width", 320);
  config.motion_gate.pixel_delta_threshold = int_or(gate, "pixel_delta_threshold", 18);
  config.motion_gate.min_changed_ratio =
      double_or(gate, "min_changed_ratio", config.motion_gate.min_changed_ratio);
  config.motion_gate.min_blob_area_ratio =
      double_or(gate, "min_blob_area_ratio", config.motion_gate.min_blob_area_ratio);
  config.motion_gate.active_hold_seconds =
      double_or(gate, "active_hold_seconds", config.motion_gate.active_hold_seconds);
  config.motion_gate.heartbeat_seconds =
      double_or(gate, "heartbeat_seconds", config.motion_gate.heartbeat_seconds);
  config.motion_gate.lighting_change_ratio =
      double_or(gate, "lighting_change_ratio", config.motion_gate.lighting_change_ratio);
  config.motion_gate.lighting_cooldown_ms =
      int_or(gate, "lighting_cooldown_ms", config.motion_gate.lighting_cooldown_ms);
  config.motion_gate.background_alpha =
      double_or(gate, "background_alpha", config.motion_gate.background_alpha);

  // Inference settings.
  const json& inference = effective_section(*runtime, overrides, "inference");
  const std::string model_id = string_or(inference, "model_id", {});
  config.model_options.intra_op_threads = int_or(inference, "intra_op_threads", 2);
  config.model_options.inter_op_threads = int_or(inference, "inter_op_threads", 1);
  config.inference_workers = int_or(inference, "workers", 2);
  config.inference_max_queue_depth = int_or(inference, "max_queue_depth", 16);

  // Tracker settings.
  const json& tracker = effective_section(*runtime, overrides, "tracker");
  config.tracker.high_score_threshold =
      number_or(tracker, "high_score_threshold", config.tracker.high_score_threshold);
  config.tracker.low_score_threshold =
      number_or(tracker, "low_score_threshold", config.tracker.low_score_threshold);
  config.tracker.iou_match_threshold =
      number_or(tracker, "iou_match_threshold", config.tracker.iou_match_threshold);
  config.tracker.low_iou_match_threshold =
      number_or(tracker, "low_iou_match_threshold", config.tracker.low_iou_match_threshold);
  config.tracker.min_hits_to_confirm =
      int_or(tracker, "min_hits_to_confirm", config.tracker.min_hits_to_confirm);
  config.tracker.confirm_window_seconds =
      double_or(tracker, "confirm_window_seconds", config.tracker.confirm_window_seconds);
  config.tracker.max_lost_seconds =
      double_or(tracker, "max_lost_seconds", config.tracker.max_lost_seconds);
  config.tracker.velocity_ema_alpha =
      double_or(tracker, "velocity_ema_alpha", config.tracker.velocity_ema_alpha);
  config.tracker.trajectory_points =
      int_or(tracker, "trajectory_points", config.tracker.trajectory_points);

  // Zones and privacy masks.
  if (const auto zones_it = camera->find("zones"); zones_it != camera->end() && zones_it->is_array()) {
    for (const auto& zone : *zones_it) {
      if (!zone.is_object() || !zone.contains("id") || !zone.contains("polygon")) {
        continue;
      }
      geom::Polygon polygon = parse_polygon(zone.at("polygon"));
      if (polygon.size() < 3) {
        continue;
      }
      const std::string zone_id = zone.at("id").get<std::string>();
      config.zone_polygons.push_back(polygon);
      config.zones.push_back(sentinel::track::ZoneDefinition{zone_id, std::move(polygon)});
    }
  }
  if (const auto masks_it = camera->find("privacy_masks");
      masks_it != camera->end() && masks_it->is_array()) {
    for (const auto& mask : *masks_it) {
      if (!mask.is_object() || !mask.contains("polygon")) {
        continue;
      }
      vision::PrivacyMaskDefinition definition;
      definition.id = string_or(mask, "id", {});
      definition.polygon = parse_polygon(mask.at("polygon"));
      definition.exclude_from_analysis = bool_or(mask, "exclude_from_analysis", false);
      definition.exclude_from_evidence = bool_or(mask, "exclude_from_evidence", false);
      config.privacy_masks.push_back(std::move(definition));
    }
  }

  // Model registry entry.
  const json* models = find_object(document, "models");
  if (models == nullptr || model_id.empty() || !models->contains(model_id)) {
    return Error{ErrorCode::invalid_argument,
                 "inference.model_id '" + model_id + "' is not defined in models",
                 config.camera_id};
  }
  const json& entry = models->at(model_id);
  const std::string family = string_or(entry, "family", {});
  const std::optional<vision::ModelFamily> parsed_family = parse_model_family(family);
  if (!parsed_family.has_value()) {
    return Error{ErrorCode::invalid_argument,
                 "unsupported model family '" + family + "' for model '" + model_id + "'",
                 config.camera_id};
  }
  vision::ModelSpec& spec = config.model;
  spec.model_id = model_id;
  spec.family = *parsed_family;
  std::filesystem::path model_path = string_or(entry, "path", {});
  if (model_path.is_relative() && !model_root.empty()) {
    model_path = model_root / model_path;
  }
  spec.model_path = model_path;
  spec.expected_sha256 = string_or(entry, "sha256", {});
  spec.input_name = string_or(entry, "input_name", "images");
  if (const auto input_size = entry.find("input_size");
      input_size != entry.end() && input_size->is_array() && input_size->size() == 2) {
    spec.input_size = {(*input_size)[0].get<int>(), (*input_size)[1].get<int>()};
  }
  spec.color_order =
      string_or(entry, "color_order", "rgb") == "bgr" ? vision::ColorOrder::bgr
                                                      : vision::ColorOrder::rgb;
  spec.normalization = string_or(entry, "normalization", "scale_0_1") == "imagenet"
                           ? vision::Normalization::imagenet
                           : vision::Normalization::scale_0_1;
  spec.layout = string_or(entry, "layout", "nchw") == "nhwc" ? vision::TensorLayout::nhwc
                                                             : vision::TensorLayout::nchw;
  if (string_or(entry, "dtype", "float32") != "float32") {
    return Error{ErrorCode::invalid_argument,
                 "only float32 models are supported (model '" + model_id + "')",
                 config.camera_id};
  }
  if (!entry.contains("class_map") || !entry.at("class_map").is_object()) {
    return Error{ErrorCode::invalid_argument,
                 "model '" + model_id + "' is missing class_map", config.camera_id};
  }
  for (const auto& [key, value] : entry.at("class_map").items()) {
    if (!value.is_string()) {
      continue;
    }
    try {
      spec.adapter_settings.class_map.emplace(std::stoi(key), value.get<std::string>());
    } catch (const std::exception&) {
      continue;
    }
  }
  if (spec.adapter_settings.class_map.empty()) {
    return Error{ErrorCode::invalid_argument,
                 "model '" + model_id + "' class_map has no valid entries", config.camera_id};
  }
  apply_threshold_map(find_object(inference, "confidence_threshold"), false,
                      spec.adapter_settings);
  apply_threshold_map(find_object(inference, "min_box_width_norm"), true,
                      spec.adapter_settings);

  core::Result<sentinel::rules::CameraRuleSet> rule_set =
      sentinel::rules::parse_camera_rules(document, config.camera_id);
  if (!rule_set) {
    return rule_set.error();
  }
  config.rule_set = std::move(rule_set.value());

  std::vector<std::string> model_classes;
  model_classes.reserve(spec.adapter_settings.class_map.size());
  for (const auto& [class_id, class_name] : spec.adapter_settings.class_map) {
    (void)class_id;
    model_classes.push_back(class_name);
  }
  core::Result<sentinel::baseline::BaselineCameraConfig> baseline_config =
      sentinel::baseline::build_baseline_camera_config(document, config.camera_id,
                                                       config.rule_set, model_classes);
  if (!baseline_config) {
    return baseline_config.error();
  }
  config.baseline = std::move(baseline_config.value());
  return config;
}

}  // namespace sentinel::app
