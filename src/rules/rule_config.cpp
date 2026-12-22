#include "rules/rule_config.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <utility>

#include "core/crypto.hpp"

namespace sentinel::rules {
namespace {

using core::Error;
using core::ErrorCode;
using nlohmann::json;

const json kEmptyObject = json::object();

double num_or(const json& object, const char* key, double fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number() ? it->get<double>() : fallback;
}

int int_or(const json& object, const char* key, int fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

bool bool_or(const json& object, const char* key, bool fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

std::string str_or(const json& object, const char* key, std::string fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::move(fallback);
}

std::vector<std::string> string_list(const json& value) {
  std::vector<std::string> out;
  if (value.is_array()) {
    for (const auto& item : value) {
      if (item.is_string()) {
        out.push_back(item.get<std::string>());
      }
    }
  }
  return out;
}

std::optional<geom::Vec2> parse_vec2(const json& value) {
  if (!value.is_array() || value.size() != 2 || !value[0].is_number() ||
      !value[1].is_number()) {
    return std::nullopt;
  }
  return geom::Vec2{value[0].get<double>(), value[1].get<double>()};
}

geom::Polygon parse_polygon(const json& value) {
  geom::Polygon polygon;
  if (!value.is_array()) {
    return polygon;
  }
  for (const auto& item : value) {
    if (item.is_array() && item.size() == 2 && item[0].is_number() && item[1].is_number()) {
      polygon.push_back(
          geom::Point{item[0].get<float>(), item[1].get<float>()});
    }
  }
  return polygon;
}

geom::DirectionVector parse_direction(const json& value, double default_tolerance) {
  geom::DirectionVector direction;
  const auto from = parse_vec2(value.value("from", json::array()));
  const auto to = parse_vec2(value.value("to", json::array()));
  if (from.has_value() && to.has_value()) {
    direction.from = *from;
    direction.to = *to;
  }
  direction.tolerance_deg = num_or(value, "tolerance_deg", default_tolerance);
  return direction;
}

std::vector<std::string> parse_class_set(const json& value) {
  if (value.is_string()) {
    return {value.get<std::string>()};
  }
  return string_list(value);
}

std::vector<std::string> model_classes_for_camera(const json& document, const json& camera) {
  std::string model_id;
  if (camera.contains("runtime_overrides") && camera.at("runtime_overrides").is_object()) {
    const json& overrides = camera.at("runtime_overrides");
    if (overrides.contains("inference") && overrides.at("inference").is_object()) {
      const json& inference = overrides.at("inference");
      if (inference.contains("model_id") && inference.at("model_id").is_string()) {
        model_id = inference.at("model_id").get<std::string>();
      }
    }
  }
  if (model_id.empty()) {
    const auto runtime = document.find("runtime");
    if (runtime != document.end() && runtime->is_object() &&
        runtime->contains("inference") && runtime->at("inference").is_object()) {
      model_id = runtime->at("inference").value("model_id", std::string{});
    }
  }
  if (model_id.empty()) {
    return {};
  }
  const auto models = document.find("models");
  if (models == document.end() || !models->is_object() || !models->contains(model_id)) {
    return {};
  }
  const json& entry = models->at(model_id);
  if (!entry.is_object() || !entry.contains("class_map") || !entry.at("class_map").is_object()) {
    return {};
  }
  std::set<std::string> unique;
  for (const auto& [key, value] : entry.at("class_map").items()) {
    (void)key;
    if (value.is_string() && !value.get<std::string>().empty()) {
      unique.insert(value.get<std::string>());
    }
  }
  return std::vector<std::string>(unique.begin(), unique.end());
}

int day_index(std::string_view name) {
  if (name == "mon") return 0;
  if (name == "tue") return 1;
  if (name == "wed") return 2;
  if (name == "thu") return 3;
  if (name == "fri") return 4;
  if (name == "sat") return 5;
  if (name == "sun") return 6;
  return -1;
}

void override_number(const json& params, const char* key, double& target) {
  const auto it = params.find(key);
  if (it != params.end() && it->is_number()) {
    target = it->get<double>();
  }
}

void override_int(const json& params, const char* key, int& target) {
  const auto it = params.find(key);
  if (it != params.end() && it->is_number_integer()) {
    target = it->get<int>();
  }
}

void override_bool(const json& params, const char* key, bool& target) {
  const auto it = params.find(key);
  if (it != params.end() && it->is_boolean()) {
    target = it->get<bool>();
  }
}

core::Result<bool> apply_params(RuleDefinition& definition, const json& params) {
  RuleParams& p = definition.params;
  switch (definition.type) {
    case RuleType::zone_presence:
      override_number(params, "min_dwell_seconds", p.min_dwell_seconds);
      override_bool(params, "require_stationary", p.require_stationary);
      break;
    case RuleType::loitering:
      override_number(params, "min_dwell_seconds", p.min_dwell_seconds);
      override_number(params, "max_radius_norm", p.max_radius_norm);
      override_number(params, "max_radius_world", p.max_radius_world);
      override_number(params, "min_speed_norm", p.min_speed_norm);
      break;
    case RuleType::stationary:
      override_number(params, "max_speed_norm", p.max_speed_norm);
      override_number(params, "max_speed_world_mps", p.max_speed_world_mps);
      override_number(params, "min_dwell_seconds", p.min_dwell_seconds);
      override_number(params, "min_track_age_seconds", p.min_track_age_seconds);
      override_int(params, "min_speed_samples", p.min_speed_samples);
      override_bool(params, "allow_track_break_continuation",
                    p.allow_track_break_continuation);
      break;
    case RuleType::wrong_direction: {
      override_number(params, "tolerance_deg", p.tolerance_deg);
      override_number(params, "min_speed_norm", p.min_speed_norm);
      override_number(params, "min_track_age_seconds", p.min_track_age_seconds);
      override_number(params, "min_travel_time_seconds", p.min_travel_time_seconds);
      override_number(params, "min_distance_norm", p.min_distance_norm);
      const auto direction = params.find("direction");
      if (direction != params.end() && direction->is_object()) {
        p.direction = parse_direction(*direction, p.tolerance_deg);
      }
      break;
    }
    case RuleType::proximity: {
      override_number(params, "max_distance_norm", p.max_distance_norm);
      override_number(params, "max_distance_world_m", p.max_distance_world_m);
      override_number(params, "vehicle_min_speed_norm", p.vehicle_min_speed_norm);
      override_number(params, "rel_speed_min", p.rel_speed_min);
      override_number(params, "min_dwell_seconds", p.proximity_min_dwell_seconds);
      override_int(params, "ignore_lost_ms", p.ignore_lost_ms);
      override_bool(params, "require_vehicle_moving", p.require_vehicle_moving);
      if (params.contains("class_a")) {
        p.class_a = parse_class_set(params.at("class_a"));
      }
      if (params.contains("class_b")) {
        p.class_b = parse_class_set(params.at("class_b"));
      } else if (params.contains("paired_classes")) {
        p.class_b = parse_class_set(params.at("paired_classes"));
      }
      break;
    }
    case RuleType::crowding: {
      const auto max_count = params.find("max_count");
      if (max_count == params.end() || !max_count->is_number_integer()) {
        return Error{ErrorCode::invalid_argument,
                     "crowding rule '" + definition.id + "' requires params.max_count",
                     definition.id};
      }
      p.max_count = max_count->get<int>();
      override_number(params, "min_dwell_seconds", p.crowding_min_dwell_seconds);
      override_int(params, "count_lost_grace_ms", p.count_lost_grace_ms);
      break;
    }
    case RuleType::line_crossing: {
      const auto line = params.find("line");
      if (line == params.end() || !line->is_object()) {
        return Error{ErrorCode::invalid_argument,
                     "line_crossing rule '" + definition.id + "' requires params.line",
                     definition.id};
      }
      const auto a = parse_vec2(line->value("a", json::array()));
      const auto b = parse_vec2(line->value("b", json::array()));
      if (!a.has_value() || !b.has_value()) {
        return Error{ErrorCode::invalid_argument,
                     "line_crossing rule '" + definition.id + "' has an invalid params.line",
                     definition.id};
      }
      p.line = geom::LineSegment{*a, *b};
      const std::string direction = str_or(params, "direction", "any");
      if (direction != "a_to_b" && direction != "b_to_a" && direction != "any") {
        return Error{ErrorCode::invalid_argument,
                     "line_crossing rule '" + definition.id +
                         "' has invalid params.direction",
                     definition.id};
      }
      p.line_direction = direction;
      override_number(params, "min_speed_norm", p.min_speed_norm);
      override_bool(params, "count_only", p.count_only);
      break;
    }
    case RuleType::baseline_anomaly: {
      const auto metric = params.find("metric");
      if (metric == params.end() || !metric->is_string()) {
        return Error{ErrorCode::invalid_argument,
                     "baseline_anomaly rule '" + definition.id +
                         "' requires params.metric",
                     definition.id};
      }
      const std::string metric_name = metric->get<std::string>();
      if (metric_name != "count" && metric_name != "dwell" && metric_name != "speed" &&
          metric_name != "any") {
        return Error{ErrorCode::invalid_argument,
                     "baseline_anomaly rule '" + definition.id +
                         "' has an invalid params.metric",
                     definition.id};
      }
      p.metric = metric_name;
      override_number(params, "z_threshold", p.z_threshold);
      const auto delta = params.find("min_absolute_delta");
      if (delta != params.end() && delta->is_number()) {
        p.min_absolute_delta = delta->get<double>();
      } else if (delta != params.end() && delta->is_object()) {
        for (const auto& [key, value] : delta->items()) {
          if (value.is_number()) {
            p.min_absolute_delta_by_metric[key] = value.get<double>();
          }
        }
      }
      break;
    }
  }
  override_number(params, "min_confidence", p.min_confidence);
  return true;
}

}  // namespace

core::Result<CameraRuleSet> parse_camera_rules(const nlohmann::json& document,
                                               std::string_view camera_id) {
  if (!document.is_object()) {
    return Error{ErrorCode::invalid_argument, "site config must be a JSON object",
                 "rule_config"};
  }
  const auto cameras = document.find("cameras");
  if (cameras == document.end() || !cameras->is_array()) {
    return Error{ErrorCode::invalid_argument, "site config is missing the cameras array",
                 "rule_config"};
  }
  const json* camera = nullptr;
  for (const auto& entry : *cameras) {
    if (entry.is_object() && str_or(entry, "id", {}) == camera_id) {
      camera = &entry;
      break;
    }
  }
  if (camera == nullptr) {
    return Error{ErrorCode::invalid_argument,
                 "camera '" + std::string(camera_id) + "' not found", "rule_config"};
  }

  CameraRuleSet result;
  result.camera_id = std::string(camera_id);

  std::set<std::string> holidays;
  if (const auto site = document.find("site");
      site != document.end() && site->is_object() && site->contains("holidays")) {
    for (const auto& holiday : site->at("holidays")) {
      if (holiday.is_string()) {
        holidays.insert(holiday.get<std::string>());
      }
    }
  }

  // Schedules.
  if (const auto schedules = document.find("schedules");
      schedules != document.end() && schedules->is_array()) {
    for (const auto& entry : *schedules) {
      geom::ScheduleSpec spec;
      spec.id = str_or(entry, "id", {});
      spec.timezone = str_or(entry, "timezone", "UTC");
      if (entry.contains("days") && entry.at("days").is_array()) {
        spec.days.fill(false);
        for (const auto& day : entry.at("days")) {
          if (day.is_string()) {
            const int index = day_index(day.get<std::string>());
            if (index >= 0) {
              spec.days[static_cast<std::size_t>(index)] = true;
            }
          }
        }
      }
      spec.full_day = bool_or(entry, "full_day", false);
      if (entry.contains("windows") && entry.at("windows").is_array()) {
        for (const auto& window : entry.at("windows")) {
          const auto start = geom::parse_time_of_day(str_or(window, "start", {}));
          const auto end = geom::parse_time_of_day(str_or(window, "end", {}));
          if (start.has_value() && end.has_value()) {
            spec.windows.push_back(geom::ScheduleWindow{*start, *end});
          }
        }
      }
      if (entry.contains("include_dates")) {
        for (const auto& date : entry.at("include_dates")) {
          if (date.is_string()) {
            spec.include_dates.insert(date.get<std::string>());
          }
        }
      }
      if (entry.contains("exclude_dates")) {
        for (const auto& date : entry.at("exclude_dates")) {
          if (date.is_string()) {
            spec.exclude_dates.insert(date.get<std::string>());
          }
        }
      }
      if (entry.contains("calendar") && entry.at("calendar").is_string()) {
        spec.uses_calendar = true;
        spec.calendar_dates = holidays;
        spec.calendar_mode = str_or(entry, "calendar_mode", "exclude") == "include_only"
                                 ? geom::CalendarMode::include_only
                                 : geom::CalendarMode::exclude;
      }
      auto compiled = geom::Schedule::compile(std::move(spec));
      if (!compiled) {
        return compiled.error();
      }
      result.schedule_index[compiled.value().spec().id] = result.schedules.size();
      result.schedules.push_back(std::move(compiled.value()));
    }
  }

  // Zones (geometry + allowed direction).
  if (const auto zones = camera->find("zones"); zones != camera->end() && zones->is_array()) {
    for (const auto& entry : *zones) {
      ZoneRuleView view;
      view.id = str_or(entry, "id", {});
      view.polygon = parse_polygon(entry.value("polygon", json::array()));
      if (entry.contains("direction") && entry.at("direction").is_object()) {
        view.direction = parse_direction(entry.at("direction"), 30.0);
      }
      if (entry.contains("baseline") && entry.at("baseline").is_object()) {
        view.baseline_enabled = bool_or(entry.at("baseline"), "enabled", true);
      }
      result.zones.push_back(std::move(view));
    }
  }

  // Optional ground-plane homography.
  if (camera->contains("homography") && camera->at("homography").is_object()) {
    const json& homography = camera->at("homography");
    std::vector<geom::Vec2> image_points;
    std::vector<geom::Vec2> world_points;
    for (const auto& point : homography.value("image_points", json::array())) {
      const auto parsed = parse_vec2(point);
      if (!parsed.has_value() || !std::isfinite(parsed->x) || !std::isfinite(parsed->y) ||
          parsed->x < -1e-6 || parsed->x > 1.0 + 1e-6 || parsed->y < -1e-6 ||
          parsed->y > 1.0 + 1e-6) {
        return Error{ErrorCode::invalid_argument,
                     "camera '" + result.camera_id +
                         "' homography image_points must be normalized coordinates in [0,1]",
                     result.camera_id};
      }
      image_points.push_back(*parsed);
    }
    for (const auto& point : homography.value("world_points", json::array())) {
      const auto parsed = parse_vec2(point);
      if (!parsed.has_value() || !std::isfinite(parsed->x) || !std::isfinite(parsed->y)) {
        return Error{ErrorCode::invalid_argument,
                     "camera '" + result.camera_id + "' homography world_points are invalid",
                     result.camera_id};
      }
      world_points.push_back(*parsed);
    }
    if (image_points.size() != world_points.size() || image_points.size() < 4) {
      return Error{ErrorCode::invalid_argument,
                   "camera '" + result.camera_id + "' homography points are invalid",
                   result.camera_id};
    }
    double reprojection_error = 0.0;
    auto fitted = geom::Homography::compute(image_points, world_points, &reprojection_error);
    if (!fitted.has_value() || !std::isfinite(reprojection_error)) {
      return Error{ErrorCode::invalid_argument,
                   "camera '" + result.camera_id + "' homography is degenerate",
                   result.camera_id};
    }
    constexpr double kMaxReprojectionErrorM = 1.0;
    if (reprojection_error > kMaxReprojectionErrorM) {
      return Error{ErrorCode::invalid_argument,
                   "camera '" + result.camera_id +
                       "' homography reprojection error exceeds 1.0 m (error=" +
                       std::to_string(reprojection_error) + " m)",
                   result.camera_id};
    }
    result.homography = *fitted;
  }

  double bucket_minutes = 1.0;
  if (const auto runtime = document.find("runtime");
      runtime != document.end() && runtime->is_object() &&
      runtime->contains("baseline") && runtime->at("baseline").is_object()) {
    bucket_minutes = num_or(runtime->at("baseline"), "bucket_minutes", 1.0);
  }

  const core::Status crypto = core::crypto::ensure_initialized();
  if (!crypto) {
    return Error{crypto.error().code, crypto.error().message, "rule_config"};
  }

  for (const auto& rule_json : camera->value("rules", json::array())) {
    const auto type = parse_rule_type(str_or(rule_json, "type", {}));
    if (!type.has_value()) {
      continue;  // reserved schema rule types are inactive in v1
    }
    RuleDefinition definition;
    definition.id = str_or(rule_json, "id", {});
    definition.name = str_or(rule_json, "name", definition.id);
    definition.type = *type;
    definition.enabled = bool_or(rule_json, "enabled", true);
    const auto severity = parse_severity(str_or(rule_json, "severity", "medium"));
    if (!severity.has_value()) {
      return Error{ErrorCode::invalid_argument,
                   "rule '" + definition.id + "' has an invalid severity", definition.id};
    }
    definition.severity = *severity;
    definition.target_classes = string_list(rule_json.value("target_classes", json::array()));
    if (std::find(definition.target_classes.begin(), definition.target_classes.end(), "*") !=
        definition.target_classes.end()) {
      std::vector<std::string> all_classes = model_classes_for_camera(document, *camera);
      if (!all_classes.empty()) {
        definition.target_classes = std::move(all_classes);
      }
    }
    if (rule_json.contains("zone") && rule_json.at("zone").is_string()) {
      definition.zones.push_back(rule_json.at("zone").get<std::string>());
    }
    if (rule_json.contains("zones") && rule_json.at("zones").is_array()) {
      for (const auto& zone : rule_json.at("zones")) {
        if (zone.is_string()) {
          definition.zones.push_back(zone.get<std::string>());
        }
      }
    }
    definition.schedule = str_or(rule_json, "schedule", "always");
    definition.notify = string_list(rule_json.value("notify", json::array()));
    definition.use_baseline = bool_or(rule_json, "use_baseline", false);
    definition.min_score = num_or(rule_json, "min_score", 0.6);
    definition.escalate_after_seconds =
        num_or(rule_json, "escalate_after_seconds", 0.0);
    definition.max_event_seconds = std::max(0.0, num_or(rule_json, "max_event_seconds", 0.0));
    apply_type_defaults(definition, bucket_minutes);

    const json& params = rule_json.contains("params") && rule_json.at("params").is_object()
                             ? rule_json.at("params")
                             : kEmptyObject;
    const core::Result<bool> applied = apply_params(definition, params);
    if (!applied) {
      return applied.error();
    }

    if (rule_json.contains("persistence") && rule_json.at("persistence").is_object()) {
      const json& persistence = rule_json.at("persistence");
      definition.persistence.min_hits =
          int_or(persistence, "min_hits", definition.persistence.min_hits);
      definition.persistence.window_seconds =
          num_or(persistence, "window_seconds", definition.persistence.window_seconds);
      definition.persistence.release_seconds =
          num_or(persistence, "release_seconds", definition.persistence.release_seconds);
    }
    if (rule_json.contains("cooldown") && rule_json.at("cooldown").is_object()) {
      const json& cooldown = rule_json.at("cooldown");
      definition.cooldown.seconds =
          num_or(cooldown, "seconds", definition.cooldown.seconds);
      const auto scope = parse_cooldown_scope(str_or(cooldown, "scope", "zone"));
      if (!scope.has_value()) {
        return Error{ErrorCode::invalid_argument,
                     "rule '" + definition.id + "' has an invalid cooldown scope",
                     definition.id};
      }
      definition.cooldown.scope = *scope;
    }
    definition.rule_version = core::crypto::sha256_hex(rule_json.dump()).substr(0, 12);
    result.rules.push_back(std::move(definition));
  }

  return result;
}

}  // namespace sentinel::rules
