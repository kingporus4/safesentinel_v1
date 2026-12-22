#include "rules/rule_types.hpp"

#include <algorithm>

namespace sentinel::rules {

std::string_view to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::low:
      return "low";
    case Severity::medium:
      return "medium";
    case Severity::high:
      return "high";
    case Severity::critical:
      return "critical";
  }
  return "medium";
}

Severity next_severity(Severity severity) noexcept {
  switch (severity) {
    case Severity::low:
      return Severity::medium;
    case Severity::medium:
      return Severity::high;
    case Severity::high:
    case Severity::critical:
      return Severity::critical;
  }
  return Severity::critical;
}

std::optional<Severity> parse_severity(std::string_view text) {
  if (text == "low") {
    return Severity::low;
  }
  if (text == "medium") {
    return Severity::medium;
  }
  if (text == "high") {
    return Severity::high;
  }
  if (text == "critical") {
    return Severity::critical;
  }
  return std::nullopt;
}

std::string_view to_string(CooldownScope scope) noexcept {
  switch (scope) {
    case CooldownScope::zone:
      return "zone";
    case CooldownScope::subject:
      return "subject";
    case CooldownScope::rule:
      return "rule";
  }
  return "zone";
}

std::optional<CooldownScope> parse_cooldown_scope(std::string_view text) {
  if (text == "zone") {
    return CooldownScope::zone;
  }
  if (text == "subject") {
    return CooldownScope::subject;
  }
  if (text == "rule") {
    return CooldownScope::rule;
  }
  return std::nullopt;
}

std::string_view to_string(RuleType type) noexcept {
  switch (type) {
    case RuleType::zone_presence:
      return "zone_presence";
    case RuleType::loitering:
      return "loitering";
    case RuleType::stationary:
      return "stationary";
    case RuleType::wrong_direction:
      return "wrong_direction";
    case RuleType::proximity:
      return "proximity";
    case RuleType::crowding:
      return "crowding";
    case RuleType::line_crossing:
      return "line_crossing";
    case RuleType::baseline_anomaly:
      return "baseline_anomaly";
  }
  return "unknown";
}

std::optional<RuleType> parse_rule_type(std::string_view text) {
  if (text == "zone_presence") {
    return RuleType::zone_presence;
  }
  if (text == "loitering") {
    return RuleType::loitering;
  }
  if (text == "stationary") {
    return RuleType::stationary;
  }
  if (text == "wrong_direction") {
    return RuleType::wrong_direction;
  }
  if (text == "proximity") {
    return RuleType::proximity;
  }
  if (text == "crowding") {
    return RuleType::crowding;
  }
  if (text == "line_crossing") {
    return RuleType::line_crossing;
  }
  if (text == "baseline_anomaly") {
    return RuleType::baseline_anomaly;
  }
  return std::nullopt;
}

void apply_type_defaults(RuleDefinition& definition, double baseline_bucket_minutes) {
  const double bucket_seconds = std::max(1.0, baseline_bucket_minutes * 60.0);
  switch (definition.type) {
    case RuleType::zone_presence:
      definition.persistence = {3, 2.0, 1.5};
      definition.cooldown = {60.0, CooldownScope::zone};
      definition.params.min_dwell_seconds = 3.0;
      break;
    case RuleType::loitering:
      definition.persistence = {5, 5.0, 3.0};
      definition.cooldown = {300.0, CooldownScope::subject};
      definition.params.min_dwell_seconds = 60.0;
      definition.params.max_radius_norm = 0.08;
      break;
    case RuleType::stationary:
      definition.persistence = {5, 6.0, 5.0};
      definition.cooldown = {1800.0, CooldownScope::subject};
      definition.params.min_dwell_seconds = 300.0;
      definition.params.max_speed_norm = 0.008;
      definition.params.max_speed_world_mps = 1.0;
      definition.params.min_track_age_seconds = 1.0;
      definition.params.min_speed_samples = 3;
      definition.params.allow_track_break_continuation = true;
      break;
    case RuleType::wrong_direction:
      definition.persistence = {3, 2.0, 1.0};
      definition.cooldown = {120.0, CooldownScope::zone};
      definition.params.min_speed_norm = 0.015;
      definition.params.min_track_age_seconds = 1.0;
      definition.params.tolerance_deg = 30.0;
      definition.params.min_distance_norm = 0.02;
      break;
    case RuleType::proximity:
      definition.persistence = {2, 1.0, 1.0};
      definition.cooldown = {120.0, CooldownScope::zone};
      definition.params.max_distance_norm = 0.06;
      definition.params.vehicle_min_speed_norm = 0.015;
      definition.params.proximity_min_dwell_seconds = 0.3;
      definition.params.ignore_lost_ms = 500;
      break;
    case RuleType::crowding:
      definition.persistence = {3, 3.0, 3.0};
      definition.cooldown = {300.0, CooldownScope::zone};
      definition.params.crowding_min_dwell_seconds = 5.0;
      break;
    case RuleType::line_crossing:
      definition.persistence = {1, 1.0, 0.5};
      definition.cooldown = {5.0, CooldownScope::subject};
      definition.params.line_direction = "any";
      break;
    case RuleType::baseline_anomaly:
      definition.persistence = {2, bucket_seconds, bucket_seconds};
      definition.cooldown = {900.0, CooldownScope::zone};
      definition.params.metric = "any";
      definition.params.z_threshold = 3.5;
      definition.use_baseline = true;
      break;
  }
}

bool class_in_set(std::string_view class_name, const std::vector<std::string>& classes) {
  if (classes.empty()) {
    return false;
  }
  for (const std::string& candidate : classes) {
    if (candidate == "*" || candidate == class_name) {
      return true;
    }
  }
  return false;
}

}  // namespace sentinel::rules
