#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/result.hpp"
#include "geom/homography.hpp"
#include "geom/schedule.hpp"
#include "rules/rule_types.hpp"

namespace sentinel::rules {

// Rules, schedules, zones and calibration compiled for one camera from a
// schema + semantic valid site configuration.
struct CameraRuleSet {
  std::string camera_id;
  std::vector<ZoneRuleView> zones;
  std::vector<RuleDefinition> rules;
  std::vector<geom::Schedule> schedules;
  std::map<std::string, std::size_t> schedule_index;  // schedule id -> index
  std::optional<geom::Homography> homography;
};

// Extracts schedules (with site holidays applied), camera zones, homography
// and rules for `camera_id`. Reserved rule types (abandoned_object, absence,
// tailgating) are skipped. Rule persistence/cooldown/param defaults follow
// Section 8.6 before JSON overrides are applied.
core::Result<CameraRuleSet> parse_camera_rules(const nlohmann::json& document,
                                               std::string_view camera_id);

}  // namespace sentinel::rules
