#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "geom/homography.hpp"
#include "rules/rule_types.hpp"
#include "track/tracker.hpp"

namespace sentinel::rules {

// Optional baseline-layer output supplied by RuleEngine for R8
// (Section 6.9 / 8.6 R8; baseline layer lands in Phase 6).
struct BaselineEvaluation {
  std::string zone_id;
  std::string class_name;  // bucket class; R8 filters by rule target_classes
  std::string metric;      // count | dwell | speed
  double observed = 0.0;
  double mean = 0.0;
  double sigma = 0.0;      // effective sigma after the robust floor
  double z = 0.0;
  std::uint64_t samples = 0;
  bool warmed_up = false;
  double min_absolute_delta = 0.0;
  double s_b = 0.0;        // mapped baseline sub-score [0,1]
  // True only for the frame where a tumbling window finalized. Cached
  // evaluations replayed on subsequent frames carry false so R8 persistence
  // is evaluated per bucket boundary while deterministic rules can still use
  // the latest baseline sub-score.
  bool at_boundary = true;
};

// Evaluation input assembled by RuleEngine per analyzed frame and per
// candidate subject (Section 6.8 / 8.6). Evaluators are pure condition checks
// over these immutable inputs; per-rule memories (R3 stationary, R5 pair dwell,
// R6 crowding dwell) live inside their evaluator instances.
struct RuleContext {
  std::string camera_id;
  std::int64_t now_mono_ms = 0;
  std::int64_t now_utc_ms = 0;
  const std::vector<sentinel::track::Track>* tracks = nullptr;
  const RuleDefinition* rule = nullptr;
  const std::vector<ZoneRuleView>* zones = nullptr;
  const geom::Homography* homography = nullptr;  // null when uncalibrated
  double analysis_fps = 3.0;

  // Evaluation target:
  std::size_t primary_track = 0;    // per-track rules (R5: class-A track)
  std::size_t secondary_track = 0;  // R5 class-B track
  std::string zone_id;              // R6 crowding target zone
  const BaselineEvaluation* baseline = nullptr;  // R8 only
};

}  // namespace sentinel::rules
