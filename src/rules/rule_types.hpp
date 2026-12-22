#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "geom/geometry.hpp"
#include "geom/polygon.hpp"

namespace sentinel::rules {

enum class Severity { low, medium, high, critical };
std::string_view to_string(Severity severity) noexcept;
Severity next_severity(Severity severity) noexcept;
std::optional<Severity> parse_severity(std::string_view text);

enum class CooldownScope { zone, subject, rule };
std::string_view to_string(CooldownScope scope) noexcept;
std::optional<CooldownScope> parse_cooldown_scope(std::string_view text);

enum class RuleType {
  zone_presence,
  loitering,
  stationary,
  wrong_direction,
  proximity,
  crowding,
  line_crossing,
  baseline_anomaly,
};
std::string_view to_string(RuleType type) noexcept;
std::optional<RuleType> parse_rule_type(std::string_view text);

struct PersistenceConfig {
  int min_hits = 3;
  double window_seconds = 2.0;
  double release_seconds = 1.5;
};

struct CooldownConfig {
  double seconds = 60.0;
  CooldownScope scope = CooldownScope::zone;
};

// Camera zone compiled for rule evaluation (Section 6.6 / 7.2).
struct ZoneRuleView {
  std::string id;
  geom::Polygon polygon;  // normalized vertices
  std::optional<geom::DirectionVector> direction;
  bool baseline_enabled = true;
};

// Typed rule parameters (Section 8.6 defaults per rule type are applied by
// parse_camera_rules before JSON overrides).
struct RuleParams {
  // zone_presence / loitering / stationary / crowding / proximity dwells
  double min_dwell_seconds = 0.0;
  bool require_stationary = false;
  // loitering
  double max_radius_norm = 0.08;
  double max_radius_world = 0.0;  // 0 = not configured
  double min_speed_norm = 0.0;    // loitering optional; wrong_direction required
  // stationary
  double max_speed_norm = 0.008;
  double max_speed_world_mps = 1.0;
  double min_track_age_seconds = 1.0;
  int min_speed_samples = 3;
  bool allow_track_break_continuation = true;
  // wrong_direction
  double tolerance_deg = 30.0;
  double min_travel_time_seconds = 0.0;
  double min_distance_norm = 0.02;
  std::optional<geom::DirectionVector> direction;
  // proximity
  double max_distance_norm = 0.06;
  double max_distance_world_m = 0.0;  // 0 = not configured
  std::vector<std::string> class_a;
  std::vector<std::string> class_b;
  double vehicle_min_speed_norm = 0.015;
  double rel_speed_min = 0.0;
  double proximity_min_dwell_seconds = 0.3;
  int ignore_lost_ms = 500;
  bool require_vehicle_moving = false;
  // crowding
  int max_count = 1;
  double crowding_min_dwell_seconds = 5.0;
  int count_lost_grace_ms = 0;
  // line_crossing
  geom::LineSegment line;
  std::string line_direction = "any";  // a_to_b | b_to_a | any
  bool count_only = false;
  // baseline_anomaly
  std::string metric = "any";  // count | dwell | speed | any
  double z_threshold = 3.5;
  double min_absolute_delta = 0.0;
  std::map<std::string, double> min_absolute_delta_by_metric;
  // common
  double min_confidence = 0.0;  // 0 = no additional gate
};

struct RuleDefinition {
  std::string id;
  std::string name;
  RuleType type = RuleType::zone_presence;
  bool enabled = true;
  Severity severity = Severity::medium;
  std::vector<std::string> zones;
  std::vector<std::string> target_classes;
  std::string schedule = "always";  // schedule id or "always"
  RuleParams params;
  PersistenceConfig persistence;
  CooldownConfig cooldown;
  std::vector<std::string> notify;
  bool use_baseline = false;
  double min_score = 0.6;
  double escalate_after_seconds = 0.0;  // 0 = disabled
  double max_event_seconds = 0.0;       // 0 = disabled; rotate event/clip while matched
  std::string rule_version;             // first 12 hex chars of config SHA-256
};

// Applies the Section 8.6 default persistence/cooldown/params for a rule type.
void apply_type_defaults(RuleDefinition& definition, double baseline_bucket_minutes = 1.0);

bool class_in_set(std::string_view class_name, const std::vector<std::string>& classes);

}  // namespace sentinel::rules
