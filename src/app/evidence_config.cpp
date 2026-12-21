#include "app/evidence_config.hpp"

#include <string>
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

void apply_evidence_section(const json& section, evidence::EvidenceSettings& settings) {
  settings.pre_seconds = double_or(section, "pre_seconds", settings.pre_seconds);
  settings.post_seconds = double_or(section, "post_seconds", settings.post_seconds);
  settings.max_clip_seconds =
      double_or(section, "max_clip_seconds", settings.max_clip_seconds);
  settings.jpeg_quality = int_or(section, "jpeg_quality", settings.jpeg_quality);
  settings.max_width = int_or(section, "max_width", settings.max_width);
  settings.overlay = bool_or(section, "overlay", settings.overlay);
  settings.retention_days = int_or(section, "retention_days", settings.retention_days);
  settings.max_storage_gb = double_or(section, "max_storage_gb", settings.max_storage_gb);
  settings.disk_warn_ratio = double_or(section, "disk_warn_ratio", settings.disk_warn_ratio);
  settings.disk_critical_ratio =
      double_or(section, "disk_critical_ratio", settings.disk_critical_ratio);
}

std::vector<geom::Point> parse_polygon(const json& value) {
  std::vector<geom::Point> polygon;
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

}  // namespace

core::Result<EvidenceRuntimeConfig> parse_evidence_runtime_config(const nlohmann::json& document) {
  if (!document.is_object()) {
    return Error{ErrorCode::invalid_argument, "site config must be a JSON object",
                 "evidence_config"};
  }
  const auto runtime_it = document.find("runtime");
  const auto cameras_it = document.find("cameras");
  if (runtime_it == document.end() || !runtime_it->is_object()) {
    return Error{ErrorCode::invalid_argument, "site config is missing the runtime section",
                 "evidence_config"};
  }
  if (cameras_it == document.end() || !cameras_it->is_array()) {
    return Error{ErrorCode::invalid_argument, "site config is missing the cameras array",
                 "evidence_config"};
  }

  EvidenceRuntimeConfig config;
  if (const auto site_it = document.find("site"); site_it != document.end() && site_it->is_object()) {
    config.site_name = string_or(*site_it, "name", {});
    config.site_timezone = string_or(*site_it, "timezone", "UTC");
  }
  if (config.site_timezone.empty()) {
    config.site_timezone = "UTC";
  }
  const double runtime_evidence_fps = double_or(*runtime_it, "evidence_fps", 5.0);
  if (const json* evidence_section = find_object(*runtime_it, "evidence")) {
    apply_evidence_section(*evidence_section, config.settings);
  }

  for (const auto& camera : *cameras_it) {
    if (!camera.is_object() || !bool_or(camera, "enabled", false)) {
      continue;
    }
    evidence::CameraEvidenceContext context;
    context.camera_id = string_or(camera, "id", {});
    context.camera_name = string_or(camera, "name", {});
    if (context.camera_id.empty()) {
      return Error{ErrorCode::invalid_argument, "enabled camera is missing its id",
                   "evidence_config"};
    }
    context.evidence_fps = runtime_evidence_fps;
    context.settings = config.settings;
    if (const json* overrides = find_object(camera, "runtime_overrides")) {
      if (const auto fps = overrides->find("evidence_fps");
          fps != overrides->end() && fps->is_number()) {
        context.evidence_fps = fps->get<double>();
      }
      if (const json* evidence_section = find_object(*overrides, "evidence")) {
        apply_evidence_section(*evidence_section, context.settings);
      }
    }
    if (context.evidence_fps <= 0.0) {
      return Error{ErrorCode::invalid_argument,
                   "camera '" + context.camera_id + "' evidence_fps must be positive",
                   "evidence_config"};
    }
    if (const auto masks_it = camera.find("privacy_masks");
        masks_it != camera.end() && masks_it->is_array()) {
      for (const auto& mask : *masks_it) {
        if (!mask.is_object() || !mask.contains("polygon")) {
          continue;
        }
        vision::PrivacyMaskDefinition definition;
        definition.id = string_or(mask, "id", {});
        definition.polygon = parse_polygon(mask.at("polygon"));
        definition.exclude_from_analysis = bool_or(mask, "exclude_from_analysis", false);
        definition.exclude_from_evidence = bool_or(mask, "exclude_from_evidence", false);
        context.privacy_masks.push_back(std::move(definition));
      }
    }
    config.cameras.push_back(std::move(context));
  }
  return config;
}

}  // namespace sentinel::app
