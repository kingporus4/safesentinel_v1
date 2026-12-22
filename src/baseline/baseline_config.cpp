#include "baseline/baseline_config.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <utility>

#include "core/crypto.hpp"

namespace sentinel::baseline {
namespace {

using core::Error;
using core::ErrorCode;
using nlohmann::json;

const json kEmptyObject = json::object();

const json* find_object(const json& object, const char* key) {
  const auto it = object.find(key);
  if (it == object.end() || !it->is_object()) {
    return nullptr;
  }
  return &*it;
}

struct ConfigError {
  std::string message;
};

Error config_error(std::string message) {
  return Error{ErrorCode::invalid_argument, std::move(message), "baseline_config"};
}

bool apply_bool(const json& object, const char* key, const std::string& path, bool& target,
                ConfigError& error) {
  const auto it = object.find(key);
  if (it == object.end()) {
    return true;
  }
  if (!it->is_boolean()) {
    error.message = path + "." + key + " must be a boolean";
    return false;
  }
  target = it->get<bool>();
  return true;
}

bool apply_int(const json& object, const char* key, const std::string& path, int& target,
               int minimum, int maximum, ConfigError& error) {
  const auto it = object.find(key);
  if (it == object.end()) {
    return true;
  }
  if (!it->is_number_integer()) {
    error.message = path + "." + key + " must be an integer";
    return false;
  }
  const int value = it->get<int>();
  if (value < minimum || value > maximum) {
    error.message = path + "." + key + " is out of range";
    return false;
  }
  target = value;
  return true;
}

bool apply_number(const json& object, const char* key, const std::string& path, double& target,
                  double minimum, double maximum, bool exclusive_minimum, ConfigError& error) {
  const auto it = object.find(key);
  if (it == object.end()) {
    return true;
  }
  if (!it->is_number()) {
    error.message = path + "." + key + " must be a number";
    return false;
  }
  const double value = it->get<double>();
  const bool too_small = exclusive_minimum ? !(value > minimum) : value < minimum;
  if (!std::isfinite(value) || too_small || value > maximum) {
    error.message = path + "." + key + " is out of range";
    return false;
  }
  target = value;
  return true;
}

const json* find_camera(const json& document, std::string_view camera_id) {
  if (camera_id.empty()) {
    return nullptr;
  }
  const auto cameras = document.find("cameras");
  if (cameras == document.end() || !cameras->is_array()) {
    return nullptr;
  }
  for (const auto& entry : *cameras) {
    if (entry.is_object() && entry.contains("id") && entry.at("id").is_string() &&
        entry.at("id").get<std::string>() == camera_id) {
      return &entry;
    }
  }
  return nullptr;
}

}  // namespace

std::string compute_zone_hash(std::string_view zone_id, const geom::Polygon& polygon,
                              const std::vector<std::string>& classes) {
  std::set<std::string> sorted_classes(classes.begin(), classes.end());
  std::ostringstream canonical;
  canonical << zone_id << '|';
  canonical << std::fixed << std::setprecision(6);
  for (const geom::Point& point : polygon) {
    canonical << point.x << ',' << point.y << ';';
  }
  canonical << '|';
  for (const std::string& name : sorted_classes) {
    canonical << name << ',';
  }
  return core::crypto::sha256_hex(canonical.str()).substr(0, 12);
}

core::Result<BaselineConfig> parse_baseline_config(const nlohmann::json& document,
                                                   std::string_view camera_id) {
  if (!document.is_object()) {
    return config_error("site config must be a JSON object");
  }
  BaselineConfig config;
  ConfigError error;

  const json* base_section = nullptr;
  if (const json* runtime = find_object(document, "runtime")) {
    base_section = find_object(*runtime, "baseline");
    if (base_section == nullptr && runtime->contains("baseline")) {
      return config_error("runtime.baseline must be an object");
    }
  }
  const json& section = base_section != nullptr ? *base_section : kEmptyObject;
  const auto apply_all = [&](const json& source, const std::string& path) {
    if (!apply_bool(source, "enabled", path, config.enabled, error)) {
      return false;
    }
    if (!apply_int(source, "warmup_days", path, config.warmup_days, 0, 365, error)) {
      return false;
    }
    const auto bucket_it = source.find("bucket_minutes");
    if (bucket_it != source.end()) {
      if (!bucket_it->is_number_integer()) {
        error.message = path + ".bucket_minutes must be an integer";
        return false;
      }
      const int bucket_minutes = bucket_it->get<int>();
      if (bucket_minutes < 1 || bucket_minutes > 60) {
        error.message = path + ".bucket_minutes is out of range";
        return false;
      }
      config.bucket_minutes = static_cast<double>(bucket_minutes);
    }
    if (!apply_int(source, "min_samples_per_bucket", path, config.min_samples_per_bucket, 1,
                   100000, error)) {
      return false;
    }
    if (!apply_number(source, "z_threshold", path, config.z_threshold, 1.5, 20.0, true, error)) {
      return false;
    }
    if (!apply_number(source, "sigma_floor_ratio", path, config.sigma_floor_ratio, 0.0, 1.0,
                      false, error)) {
      return false;
    }
    if (!apply_number(source, "sigma_floor_min", path, config.sigma_floor_min, 0.0, 1000.0,
                      false, error)) {
      return false;
    }
    return apply_number(source, "ewma_alpha", path, config.ewma_alpha, 0.0, 1.0, false, error);
  };

  if (!apply_all(section, "runtime.baseline")) {
    return config_error(error.message);
  }

  const json* camera = find_camera(document, camera_id);
  if (camera != nullptr) {
    if (const json* overrides = find_object(*camera, "runtime_overrides")) {
      if (const json* override_section = find_object(*overrides, "baseline")) {
        if (!apply_all(*override_section, "camera.runtime_overrides.baseline")) {
          return config_error(error.message);
        }
      }
    }
  }
  return config;
}

core::Result<BaselineCameraConfig> build_baseline_camera_config(
    const nlohmann::json& document, std::string_view camera_id,
    const rules::CameraRuleSet& rule_set, const std::vector<std::string>& model_classes) {
  const auto parsed_config = parse_baseline_config(document, camera_id);
  if (!parsed_config) {
    return parsed_config.error();
  }
  BaselineCameraConfig result;
  result.camera_id = std::string(camera_id);
  result.config = parsed_config.value();
  if (const auto site = document.find("site");
      site != document.end() && site->is_object()) {
    result.timezone = site->value("timezone", std::string("UTC"));
    if (const auto holidays = site->find("holidays");
        holidays != site->end() && holidays->is_array()) {
      for (const auto& holiday : *holidays) {
        if (holiday.is_string()) {
          result.holidays.push_back(holiday.get<std::string>());
        }
      }
    }
  }

  std::map<std::string, std::string> zone_names;
  const json* camera = find_camera(document, camera_id);
  if (camera != nullptr) {
    if (const auto zones = camera->find("zones"); zones != camera->end() && zones->is_array()) {
      for (const auto& zone : *zones) {
        if (zone.is_object() && zone.contains("id") && zone.at("id").is_string()) {
          zone_names[zone.at("id").get<std::string>()] =
              zone.value("name", zone.at("id").get<std::string>());
        }
      }
    }
  }

  std::vector<std::string> all_rule_classes;
  for (const rules::RuleDefinition& rule : rule_set.rules) {
    if (!rule.enabled) {
      continue;
    }
    all_rule_classes.insert(all_rule_classes.end(), rule.target_classes.begin(),
                            rule.target_classes.end());
  }
  std::sort(all_rule_classes.begin(), all_rule_classes.end());
  all_rule_classes.erase(std::unique(all_rule_classes.begin(), all_rule_classes.end()),
                         all_rule_classes.end());
  std::vector<std::string> fallback_classes = all_rule_classes.empty()
                                                  ? model_classes
                                                  : all_rule_classes;
  std::sort(fallback_classes.begin(), fallback_classes.end());
  fallback_classes.erase(std::unique(fallback_classes.begin(), fallback_classes.end()),
                         fallback_classes.end());

  for (const rules::ZoneRuleView& zone : rule_set.zones) {
    BaselineZoneConfig entry;
    entry.camera_id = result.camera_id;
    entry.zone_id = zone.id;
    const auto name = zone_names.find(zone.id);
    entry.zone_name = name != zone_names.end() ? name->second : zone.id;
    entry.polygon = zone.polygon;
    entry.enabled = zone.baseline_enabled;

    std::vector<std::string> classes;
    for (const rules::RuleDefinition& rule : rule_set.rules) {
      if (!rule.enabled) {
        continue;
      }
      const bool targets_zone =
          std::find(rule.zones.begin(), rule.zones.end(), zone.id) != rule.zones.end();
      if (targets_zone) {
        classes.insert(classes.end(), rule.target_classes.begin(), rule.target_classes.end());
      }
    }
    if (classes.empty()) {
      classes = fallback_classes;
    }
    std::sort(classes.begin(), classes.end());
    classes.erase(std::unique(classes.begin(), classes.end()), classes.end());
    entry.classes = std::move(classes);
    entry.zone_hash = compute_zone_hash(entry.zone_id, entry.polygon, entry.classes);
    result.zones.push_back(std::move(entry));
  }
  return result;
}

}  // namespace sentinel::baseline
