#include "rules/evaluators.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "geom/homography.hpp"
#include "rules/rule_context.hpp"
#include "test_support.hpp"

namespace {

using sentinel::geom::Homography;
using sentinel::rules::make_evaluator;
using sentinel::rules::RuleContext;
using sentinel::rules::RuleDefinition;
using sentinel::rules::RuleSignal;
using sentinel::rules::RuleType;
using sentinel::rules::test_support::make_context;
using sentinel::rules::test_support::make_rule;
using sentinel::rules::test_support::make_track;
using sentinel::rules::test_support::make_zone;

Homography ground_homography() {
  const auto fitted = Homography::compute(
      {{0.2, 0.2}, {0.8, 0.2}, {0.8, 0.8}, {0.2, 0.8}},
      {{0.0, 0.0}, {10.0, 0.0}, {10.0, 5.0}, {0.0, 5.0}});
  EXPECT_TRUE(fitted.has_value());
  return *fitted;
}

TEST(MetricWorldTest, ProximityUsesWorldDistanceWhenCalibrated) {
  RuleDefinition rule = make_rule(RuleType::proximity, "near", {"bay"}, {"person"});
  rule.params.class_a = {"person"};
  rule.params.class_b = {"truck"};
  rule.params.max_distance_world_m = 2.0;
  // Way below the 0.05 normalized separation: only the metric path can match.
  rule.params.max_distance_norm = 0.001;
  rule.params.proximity_min_dwell_seconds = 0.0;
  rule.params.ignore_lost_ms = 500;
  rule.params.vehicle_min_speed_norm = 0.015;
  const std::vector<sentinel::rules::ZoneRuleView> zones{
      make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const Homography homography = ground_homography();
  const auto evaluator = make_evaluator(rule);

  std::vector<sentinel::track::Track> tracks{
      make_track(1, "person", 0.5F, 0.6F, sentinel::track::TrackState::confirmed, 0.0F, 0.9F),
      make_track(2, "truck", 0.55F, 0.6F, sentinel::track::TrackState::confirmed, 0.05F, 0.9F)};
  RuleContext context = make_context(tracks, rule, zones, 1000);
  context.primary_track = 0;
  context.secondary_track = 1;
  context.homography = &homography;
  const RuleSignal matched = evaluator->evaluate(context);
  ASSERT_TRUE(matched.matched);
  const double expected_distance = 0.05 * (10.0 / 0.6);  // ~0.8333 m
  EXPECT_NEAR(matched.metrics.at("distance_m").get<double>(), expected_distance, 1e-3);
  EXPECT_NEAR(matched.metrics.at("distance_norm").get<double>(), 0.05, 1e-6);
  EXPECT_EQ(matched.zone_id, "bay");

  // 0.2 normalized separation -> ~3.33 m, beyond the 2.0 m world threshold.
  std::vector<sentinel::track::Track> far{
      make_track(1, "person", 0.5F, 0.6F, sentinel::track::TrackState::confirmed, 0.0F, 0.9F),
      make_track(2, "truck", 0.7F, 0.6F, sentinel::track::TrackState::confirmed, 0.05F, 0.9F)};
  context = make_context(far, rule, zones, 2000);
  context.primary_track = 0;
  context.secondary_track = 1;
  context.homography = &homography;
  EXPECT_FALSE(evaluator->evaluate(context).matched);

  // Without calibration the normalized threshold governs (0.05 > 0.001).
  context = make_context(tracks, rule, zones, 3000);
  context.primary_track = 0;
  context.secondary_track = 1;
  context.homography = nullptr;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
}

}  // namespace
