#include "rules/evaluators.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "geom/homography.hpp"
#include "rules/rule_context.hpp"
#include "rules/scoring.hpp"
#include "test_support.hpp"

using sentinel::geom::DirectionVector;
using sentinel::geom::Homography;
using sentinel::geom::Vec2;
using sentinel::rules::BaselineEvaluation;
using sentinel::rules::make_evaluator;
using sentinel::rules::RuleContext;
using sentinel::rules::RuleDefinition;
using sentinel::rules::RuleSignal;
using sentinel::rules::RuleType;
using sentinel::rules::ZoneRuleView;
using sentinel::rules::test_support::make_context;
using sentinel::rules::test_support::make_rule;
using sentinel::rules::test_support::make_track;
using sentinel::rules::test_support::make_zone;
using sentinel::rules::test_support::set_zone_dwell;
using sentinel::track::Track;
using sentinel::track::TrackState;

namespace {

Homography test_homography() {
  const auto homography = Homography::compute({{0.2, 0.2}, {0.8, 0.2}, {0.8, 0.8}, {0.2, 0.8}},
                                              {{0.0, 0.0}, {10.0, 0.0}, {10.0, 5.0}, {0.0, 5.0}});
  EXPECT_TRUE(homography.has_value());
  return *homography;
}

}  // namespace

TEST(ZonePresenceEvaluatorTest, RequiresConfirmedClassDwellAndConfidence) {
  RuleDefinition rule = make_rule(RuleType::zone_presence, "r", {"bay"}, {"person"});
  rule.params.min_dwell_seconds = 3.0;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const auto evaluator = make_evaluator(rule);

  Track track = make_track(7, "person", 0.5F, 0.6F, TrackState::confirmed, 0.0F, 0.9F);
  set_zone_dwell(track, "bay", 1000, 0.5F, 0.6F);
  std::vector<Track> tracks{track};

  RuleContext context = make_context(tracks, rule, zones, 4000);
  RuleSignal signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:7");
  EXPECT_EQ(signal.zone_id, "bay");
  EXPECT_NEAR(signal.metrics.at("dwell_seconds").get<double>(), 3.0, 1e-9);
  EXPECT_NEAR(signal.metrics.at("threshold_dwell_seconds").get<double>(), 3.0, 1e-9);
  EXPECT_NEAR(signal.metrics.at("confidence").get<double>(), 0.9, 1e-6);
  EXPECT_EQ(signal.metrics.at("zone_id"), "bay");

  context.now_mono_ms = 3999;
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // 2.999 s < 3 s

  std::vector<Track> tentative{track};
  tentative[0].state = TrackState::tentative;
  context = make_context(tentative, rule, zones, 4000);
  EXPECT_FALSE(evaluator->evaluate(context).matched);

  std::vector<Track> car{track};
  car[0].class_name = "car";
  context = make_context(car, rule, zones, 4000);
  EXPECT_FALSE(evaluator->evaluate(context).matched);

  rule.params.min_confidence = 0.95;
  context = make_context(tracks, rule, zones, 4000);
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  rule.params.min_confidence = 0.0;

  rule.params.require_stationary = true;
  std::vector<Track> moving{track};
  moving[0].speed_norm = 0.05F;
  moving[0].stationary_seconds = 1.0;
  context = make_context(moving, rule, zones, 4000);
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  moving[0].speed_norm = 0.005F;
  context = make_context(moving, rule, zones, 4000);
  EXPECT_TRUE(evaluator->evaluate(context).matched);
}

TEST(LoiteringEvaluatorTest, ChecksDwellDisplacementSpeedAndWorldRadius) {
  RuleDefinition rule = make_rule(RuleType::loitering, "loiter", {"bay"}, {"person"});
  rule.params.min_dwell_seconds = 60.0;
  rule.params.max_radius_norm = 0.08F;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.1F, 0.1F, 0.9F, 0.9F)};
  const auto evaluator = make_evaluator(rule);

  Track track = make_track(3, "person", 0.53F, 0.52F, TrackState::confirmed, 0.02F);
  set_zone_dwell(track, "bay", 0, 0.5F, 0.5F);
  std::vector<Track> tracks{track};
  RuleContext context = make_context(tracks, rule, zones, 60000);
  RuleSignal signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:3");
  EXPECT_NEAR(signal.metrics.at("dwell_seconds").get<double>(), 60.0, 1e-9);
  EXPECT_NEAR(signal.metrics.at("displacement_norm").get<double>(), std::hypot(0.03, 0.02), 1e-5);
  EXPECT_NEAR(signal.metrics.at("mean_speed").get<double>(), 0.02, 1e-6);
  EXPECT_FALSE(signal.metrics.contains("displacement_m"));

  tracks[0].anchor_x = 0.7F;
  context = make_context(tracks, rule, zones, 60000);
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // displacement 0.2 >= 0.08

  tracks[0].anchor_x = 0.53F;
  rule.params.min_speed_norm = 0.05;
  context = make_context(tracks, rule, zones, 60000);
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // speed 0.02 < 0.05
  rule.params.min_speed_norm = 0.0;

  const Homography homography = test_homography();
  rule.params.max_radius_world = 1.0;
  tracks[0].anchor_x = 0.51F;
  tracks[0].anchor_y = 0.5F;
  tracks[0].zone_dwell.at("bay").entry_anchor_x = 0.5F;
  tracks[0].zone_dwell.at("bay").entry_anchor_y = 0.5F;
  context = make_context(tracks, rule, zones, 60000);
  context.homography = &homography;
  signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_NEAR(signal.metrics.at("displacement_m").get<double>(), 0.01 * (10.0 / 0.6), 1e-3);
  tracks[0].anchor_x = 0.6F;
  context = make_context(tracks, rule, zones, 60000);
  context.homography = &homography;
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // ~1.67 m >= 1.0 m
}

TEST(StationaryEvaluatorTest, AccumulatesDwellAndDefaultsToNormalizedSpeed) {
  RuleDefinition rule = make_rule(RuleType::stationary, "idle", {"bay"}, {"truck"});
  rule.params.min_dwell_seconds = 3.0;
  rule.params.min_track_age_seconds = 0.0;
  rule.params.min_speed_samples = 1;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const auto evaluator = make_evaluator(rule);
  Track track = make_track(5, "truck", 0.5F, 0.5F, TrackState::confirmed, 0.001F);
  track.hits = 4;
  std::vector<Track> tracks{track};

  for (const std::int64_t now : {0, 1000, 2000}) {
    RuleContext context = make_context(tracks, rule, zones, now);
    EXPECT_FALSE(evaluator->evaluate(context).matched) << now;
  }
  RuleContext context = make_context(tracks, rule, zones, 3000);
  const RuleSignal signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:5");
  EXPECT_NEAR(signal.metrics.at("stationary_seconds").get<double>(), 3.0, 1e-9);
  EXPECT_NEAR(signal.metrics.at("current_speed").get<double>(), 0.001, 1e-9);
  EXPECT_NEAR(signal.metrics.at("threshold_speed").get<double>(), 0.008, 1e-9);

  // Moving truck never relates.
  std::vector<Track> moving{track};
  moving[0].speed_norm = 0.05F;
  EXPECT_FALSE(evaluator->evaluate(make_context(moving, rule, zones, 4000)).matched);

  // Minimum speed samples / track age gates.
  rule.params.min_speed_samples = 10;
  const auto gated = make_evaluator(rule);
  for (const std::int64_t now : {0, 1000, 2000, 3000}) {
    RuleContext gated_context = make_context(tracks, rule, zones, now);
    EXPECT_FALSE(gated->evaluate(gated_context).matched);
  }
  rule.params.min_speed_samples = 1;
  rule.params.min_track_age_seconds = 5.0;
  const auto age_gated = make_evaluator(rule);
  for (const std::int64_t now : {0, 1000, 2000, 3000}) {
    RuleContext age_context = make_context(tracks, rule, zones, now);
    EXPECT_FALSE(age_gated->evaluate(age_context).matched);
  }
}

TEST(StationaryEvaluatorTest, ContinuesAcrossTrackBreaksWhenEnabled) {
  RuleDefinition rule = make_rule(RuleType::stationary, "idle", {"bay"}, {"truck"});
  rule.params.min_dwell_seconds = 3.0;
  rule.params.min_track_age_seconds = 0.0;
  rule.params.min_speed_samples = 1;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  Track first = make_track(1, "truck", 0.5F, 0.5F, TrackState::confirmed, 0.001F);
  std::vector<Track> tracks{first};

  // Continuation enabled (default).
  const auto continuing = make_evaluator(rule);
  EXPECT_FALSE(continuing->evaluate(make_context(tracks, rule, zones, 0)).matched);
  RuleSignal signal = continuing->evaluate(make_context(tracks, rule, zones, 3000));
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:1");
  Track second = make_track(2, "truck", 0.5F, 0.5F, TrackState::confirmed, 0.001F);
  second.stationary_seconds = 0.0;
  std::vector<Track> second_tracks{second};
  signal = continuing->evaluate(make_context(second_tracks, rule, zones, 4000));
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:2");
  EXPECT_NEAR(signal.metrics.at("stationary_seconds").get<double>(), 4.0, 1e-9);

  // Continuation disabled: the new track restarts from its own stationary time.
  rule.params.allow_track_break_continuation = false;
  const auto restarting = make_evaluator(rule);
  EXPECT_FALSE(restarting->evaluate(make_context(tracks, rule, zones, 0)).matched);
  EXPECT_TRUE(restarting->evaluate(make_context(tracks, rule, zones, 3000)).matched);
  signal = restarting->evaluate(make_context(second_tracks, rule, zones, 4000));
  EXPECT_FALSE(signal.matched);
  EXPECT_TRUE(restarting->evaluate(make_context(second_tracks, rule, zones, 5000)).matched == false);
  EXPECT_TRUE(restarting->evaluate(make_context(second_tracks, rule, zones, 6000)).matched == false);
  // 4000 seeded 0; 5000 -> 1s; 6000 -> 2s; 7000 -> 3s.
  signal = restarting->evaluate(make_context(second_tracks, rule, zones, 7000));
  ASSERT_TRUE(signal.matched);
  EXPECT_NEAR(signal.metrics.at("stationary_seconds").get<double>(), 3.0, 1e-9);
}

TEST(StationaryEvaluatorTest, UsesWorldSpeedWhenHomographyIsCalibrated) {
  RuleDefinition rule = make_rule(RuleType::stationary, "idle", {"bay"}, {"truck"});
  rule.params.min_dwell_seconds = 3.0;
  rule.params.min_track_age_seconds = 0.0;
  rule.params.min_speed_samples = 1;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const Homography homography = test_homography();
  const auto evaluator = make_evaluator(rule);

  Track track = make_track(9, "truck", 0.5F, 0.5F, TrackState::confirmed, 0.0F);
  track.trajectory = {{0.5F, 0.5F, 0}, {0.55F, 0.5F, 1000}};
  track.hits = 4;
  std::vector<Track> tracks{track};
  RuleContext context = make_context(tracks, rule, zones, 1000);
  context.homography = &homography;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  context = make_context(tracks, rule, zones, 4000);
  context.homography = &homography;
  const RuleSignal slow = evaluator->evaluate(context);
  ASSERT_TRUE(slow.matched);
  const double expected_speed = 0.05 * (10.0 / 0.6);  // 0.8333 m/s <= 1.0 m/s
  EXPECT_NEAR(slow.metrics.at("current_speed").get<double>(), expected_speed, 1e-3);
  EXPECT_NEAR(slow.metrics.at("threshold_speed").get<double>(), 1.0, 1e-9);

  // Faster motion (1.67 m/s) exceeds the world threshold and resets the memory.
  std::vector<Track> fast{track};
  fast[0].trajectory = {{0.5F, 0.5F, 0}, {0.6F, 0.5F, 1000}};
  context = make_context(fast, rule, zones, 5000);
  context.homography = &homography;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
}

TEST(WrongDirectionEvaluatorTest, ChecksHeadingToleranceSpeedAgeDistanceAndZone) {
  const DirectionVector allowed{Vec2{0.0, 0.5}, Vec2{1.0, 0.5}, 30.0};  // allowed +x, 0 deg
  RuleDefinition rule = make_rule(RuleType::wrong_direction, "wrong", {"lane"}, {"car"});
  rule.params.min_speed_norm = 0.015;
  rule.params.min_track_age_seconds = 1.0;
  rule.params.min_distance_norm = 0.02F;
  const std::vector<ZoneRuleView> zones{make_zone("lane", 0.2F, 0.2F, 0.8F, 0.8F, allowed)};
  const auto evaluator = make_evaluator(rule);

  Track track = make_track(4, "car", 0.5F, 0.5F, TrackState::confirmed, 0.1F);
  track.velocity_x = -0.1F;  // heading 180 deg -> opposite of allowed
  track.velocity_y = 0.0F;
  track.trajectory = {{0.7F, 0.5F, 0}, {0.5F, 0.5F, 1000}};
  std::vector<Track> tracks{track};
  RuleContext context = make_context(tracks, rule, zones, 1000);
  RuleSignal signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:4");
  EXPECT_EQ(signal.zone_id, "lane");
  EXPECT_NEAR(signal.metrics.at("heading_deg").get<double>(), 180.0, 1e-6);
  EXPECT_NEAR(signal.metrics.at("allowed_heading_deg").get<double>(), 0.0, 1e-6);
  EXPECT_NEAR(signal.metrics.at("angle_error_deg").get<double>(), 180.0, 1e-6);
  EXPECT_NEAR(signal.metrics.at("speed_norm").get<double>(), 0.1, 1e-6);
  EXPECT_NEAR(signal.metrics.at("distance_travelled_norm").get<double>(), 0.2, 1e-5);

  // Moving with the allowed direction is not a violation.
  tracks[0].velocity_x = 0.1F;
  tracks[0].trajectory = {{0.3F, 0.5F, 0}, {0.5F, 0.5F, 1000}};
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);

  // Tolerance boundary: 30.0 deg matches, 30.5 deg does not.
  const double at_limit = 30.0 * 3.14159265358979323846 / 180.0;
  const double beyond = 30.5 * 3.14159265358979323846 / 180.0;
  tracks[0].velocity_x = static_cast<float>(0.1 * std::cos(at_limit));
  tracks[0].velocity_y = static_cast<float>(0.1 * std::sin(at_limit));
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);
  tracks[0].velocity_x = static_cast<float>(0.1 * std::cos(beyond));
  tracks[0].velocity_y = static_cast<float>(0.1 * std::sin(beyond));
  EXPECT_TRUE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);

  // Speed, age, travel distance and zone gates.
  tracks[0].velocity_x = -0.01F;
  tracks[0].velocity_y = 0.0F;
  tracks[0].speed_norm = 0.01F;
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);
  tracks[0].speed_norm = 0.1F;
  tracks[0].age_seconds = 0.5;
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);
  tracks[0].age_seconds = 2.0;
  tracks[0].trajectory = {{0.5F, 0.5F, 0}, {0.5F, 0.5F, 1000}};
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);
  tracks[0].trajectory = {{0.7F, 0.5F, 0}, {0.5F, 0.5F, 1000}};
  tracks[0].anchor_x = 0.1F;  // outside the lane
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);
}

TEST(WrongDirectionEvaluatorTest, InlineDirectionOverridesZoneDirection) {
  RuleDefinition rule = make_rule(RuleType::wrong_direction, "wrong", {"lane"}, {"car"});
  rule.params.direction = DirectionVector{Vec2{0.5, 1.0}, Vec2{0.5, 0.0}, 20.0};  // allowed -y
  const std::vector<ZoneRuleView> zones{make_zone("lane", 0.2F, 0.2F, 0.8F, 0.8F)};
  const auto evaluator = make_evaluator(rule);
  Track track = make_track(8, "car", 0.5F, 0.5F, TrackState::confirmed, 0.1F);
  track.velocity_x = 0.1F;  // heading 0 -> 90 deg from allowed -y (90 deg)
  track.velocity_y = 0.0F;
  track.trajectory = {{0.3F, 0.5F, 0}, {0.5F, 0.5F, 1000}};
  std::vector<Track> tracks{track};
  ASSERT_TRUE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);
  tracks[0].velocity_x = 0.0F;
  tracks[0].velocity_y = -0.1F;  // heading -90 -> allowed
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 1000)).matched);
}

TEST(ProximityEvaluatorTest, RequiresSharedZoneDistanceMotionAndDwell) {
  RuleDefinition rule = make_rule(RuleType::proximity, "near", {"bay"}, {"person"});
  rule.params.class_b = {"truck"};
  rule.params.max_distance_norm = 0.06F;
  rule.params.vehicle_min_speed_norm = 0.015;
  rule.params.proximity_min_dwell_seconds = 0.3;
  rule.params.ignore_lost_ms = 500;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const auto evaluator = make_evaluator(rule);

  Track person = make_track(1, "person", 0.5F, 0.5F, TrackState::confirmed, 0.01F);
  Track truck = make_track(2, "truck", 0.53F, 0.5F, TrackState::confirmed, 0.02F);
  truck.velocity_x = 0.02F;
  std::vector<Track> tracks{person, truck};
  RuleContext context = make_context(tracks, rule, zones, 1000);
  context.secondary_track = 1;
  RuleSignal signal = evaluator->evaluate(context);
  EXPECT_FALSE(signal.matched);  // dwell 0 < 0.3
  EXPECT_EQ(signal.subject_key, "pair:1:2");

  context = make_context(tracks, rule, zones, 1300);
  context.secondary_track = 1;
  signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.zone_id, "bay");
  EXPECT_NEAR(signal.metrics.at("distance_norm").get<double>(), 0.03, 1e-6);
  EXPECT_NEAR(signal.metrics.at("vehicle_speed").get<double>(), 0.02, 1e-6);
  EXPECT_EQ(signal.metrics.at("pair_track_ids"),
            (nlohmann::json::array({1, 2})));

  // Too far apart.
  auto far_tracks = tracks;
  far_tracks[1].anchor_x = 0.6F;
  context = make_context(far_tracks, rule, zones, 1300);
  context.secondary_track = 1;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  context = make_context(far_tracks, rule, zones, 1500);
  context.secondary_track = 1;
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // pair memory reset

  // Stationary vehicle does not qualify unless relative speed does.
  auto stopped = tracks;
  stopped[0].speed_norm = 0.0F;
  stopped[0].velocity_x = 0.0F;
  stopped[1].speed_norm = 0.005F;
  stopped[1].velocity_x = 0.0F;
  context = make_context(stopped, rule, zones, 2000);
  context.secondary_track = 1;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  context = make_context(stopped, rule, zones, 2300);
  context.secondary_track = 1;
  EXPECT_FALSE(evaluator->evaluate(context).matched);

  // Relative speed qualifies when rel_speed_min is configured.
  rule.params.rel_speed_min = 0.015;
  auto opposing = stopped;
  opposing[0].velocity_x = -0.02F;
  opposing[0].speed_norm = 0.02F;
  const auto relative_evaluator = make_evaluator(rule);
  context = make_context(opposing, rule, zones, 3000);
  context.secondary_track = 1;
  EXPECT_FALSE(relative_evaluator->evaluate(context).matched);
  context = make_context(opposing, rule, zones, 3300);
  context.secondary_track = 1;
  ASSERT_TRUE(relative_evaluator->evaluate(context).matched);

  // require_vehicle_moving overrides the relative-speed allowance.
  rule.params.require_vehicle_moving = true;
  const auto moving_required = make_evaluator(rule);
  context = make_context(opposing, rule, zones, 4000);
  context.secondary_track = 1;
  EXPECT_FALSE(moving_required->evaluate(context).matched);
  context = make_context(opposing, rule, zones, 4300);
  context.secondary_track = 1;
  EXPECT_FALSE(moving_required->evaluate(context).matched);
}

TEST(ProximityEvaluatorTest, LostTracksHaveAGracePeriodAndSharedZoneIsRequired) {
  RuleDefinition rule = make_rule(RuleType::proximity, "near", {"bay"}, {"person"});
  rule.params.class_b = {"truck"};
  rule.params.max_distance_norm = 0.06F;
  rule.params.vehicle_min_speed_norm = 0.015;
  rule.params.proximity_min_dwell_seconds = 0.3;
  rule.params.ignore_lost_ms = 500;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  Track person = make_track(1, "person", 0.5F, 0.5F, TrackState::confirmed, 0.01F);
  Track truck = make_track(2, "truck", 0.53F, 0.5F, TrackState::confirmed, 0.02F);
  std::vector<Track> tracks{person, truck};
  const auto evaluator = make_evaluator(rule);

  RuleContext context = make_context(tracks, rule, zones, 1000);
  context.secondary_track = 1;
  EXPECT_FALSE(evaluator->evaluate(context).matched);

  std::vector<Track> lost = tracks;
  lost[1].state = TrackState::lost;
  lost[1].last_seen_mono_ms = 900;
  context = make_context(lost, rule, zones, 1300);
  context.secondary_track = 1;
  ASSERT_TRUE(evaluator->evaluate(context).matched);  // 400 ms lost <= 500 ms

  context = make_context(lost, rule, zones, 1500);
  context.secondary_track = 1;
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // 600 ms lost > 500 ms

  std::vector<Track> outside = tracks;
  outside[1].anchor_x = 0.95F;
  context = make_context(outside, rule, zones, 2000);
  context.secondary_track = 1;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
}

TEST(CrowdingEvaluatorTest, CountsOnlyMatchingTracksInsideZoneForDwell) {
  RuleDefinition rule = make_rule(RuleType::crowding, "crowd", {"bay"}, {"person"});
  rule.params.max_count = 3;
  rule.params.crowding_min_dwell_seconds = 5.0;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const auto evaluator = make_evaluator(rule);
  std::vector<Track> tracks{make_track(1, "person", 0.3F, 0.4F),
                            make_track(2, "person", 0.5F, 0.5F),
                            make_track(3, "person", 0.7F, 0.6F),
                            make_track(4, "car", 0.5F, 0.5F),
                            make_track(5, "person", 0.95F, 0.95F)};
  RuleContext context = make_context(tracks, rule, zones, 0);
  context.zone_id = "bay";
  RuleSignal signal = evaluator->evaluate(context);
  EXPECT_FALSE(signal.matched);
  EXPECT_EQ(signal.subject_key, "zone:bay");
  EXPECT_EQ(signal.metrics.at("current_count"), 3);
  EXPECT_EQ(signal.metrics.at("threshold_count"), 3);

  context = make_context(tracks, rule, zones, 2000);
  context.zone_id = "bay";
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  context = make_context(tracks, rule, zones, 5000);
  context.zone_id = "bay";
  signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_NEAR(signal.metrics.at("count_duration_seconds").get<double>(), 5.0, 1e-9);
  EXPECT_EQ(signal.metrics.at("track_ids"), (nlohmann::json::array({1, 2, 3})));

  // Dropping below the count resets the continuous duration.
  std::vector<Track> fewer{tracks[0], tracks[1], tracks[3]};
  context = make_context(fewer, rule, zones, 6000);
  context.zone_id = "bay";
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // count 2
  context = make_context(tracks, rule, zones, 7000);
  context.zone_id = "bay";
  signal = evaluator->evaluate(context);
  EXPECT_FALSE(signal.matched);
  EXPECT_NEAR(signal.metrics.at("count_duration_seconds").get<double>(), 0.0, 1e-9);
}

TEST(CrowdingEvaluatorTest, CountLostGraceIncludesRecentlyLostTracks) {
  RuleDefinition rule = make_rule(RuleType::crowding, "crowd", {"bay"}, {"person"});
  rule.params.max_count = 3;
  rule.params.crowding_min_dwell_seconds = 0.0;
  rule.params.count_lost_grace_ms = 500;
  const std::vector<ZoneRuleView> zones{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const auto evaluator = make_evaluator(rule);
  std::vector<Track> tracks{make_track(1, "person", 0.3F, 0.4F),
                            make_track(2, "person", 0.5F, 0.5F),
                            make_track(3, "person", 0.7F, 0.6F, TrackState::lost)};
  tracks[2].last_seen_mono_ms = 1900;
  RuleContext context = make_context(tracks, rule, zones, 2000);
  context.zone_id = "bay";
  EXPECT_TRUE(evaluator->evaluate(context).matched);  // 100 ms <= 500 ms
  context.now_mono_ms = 2500;
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // 600 ms > 500 ms
}

TEST(LineCrossingEvaluatorTest, DetectsDirectionOncePerSegmentAndFiltersRules) {
  RuleDefinition rule = make_rule(RuleType::line_crossing, "gate", {}, {"person"});
  rule.params.line = sentinel::geom::LineSegment{Vec2{0.5, 0.2}, Vec2{0.5, 0.8}};
  rule.params.line_direction = "any";
  const std::vector<ZoneRuleView> zones;
  Track track = make_track(6, "person", 0.6F, 0.5F, TrackState::confirmed, 0.1F);
  track.trajectory = {{0.4F, 0.5F, 100}, {0.6F, 0.5F, 200}};
  std::vector<Track> tracks{track};
  RuleContext context = make_context(tracks, rule, zones, 200);
  auto evaluator = make_evaluator(rule);
  RuleSignal signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "track:6");
  EXPECT_EQ(signal.metrics.at("direction"), "a_to_b");
  EXPECT_NEAR(signal.metrics.at("point")[0].get<double>(), 0.5, 1e-6);
  EXPECT_NEAR(signal.metrics.at("point")[1].get<double>(), 0.5, 1e-6);
  EXPECT_NEAR(signal.metrics.at("speed").get<double>(), 0.1, 1e-6);
  EXPECT_EQ(signal.metrics.at("count_only"), false);

  // Each trajectory segment is evaluated once (cur.ts must equal now_mono).
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 250)).matched);

  // Direction filter.
  rule.params.line_direction = "b_to_a";
  evaluator = make_evaluator(rule);
  EXPECT_FALSE(evaluator->evaluate(make_context(tracks, rule, zones, 200)).matched);
  rule.params.line_direction = "a_to_b";
  evaluator = make_evaluator(rule);
  EXPECT_TRUE(evaluator->evaluate(make_context(tracks, rule, zones, 200)).matched);

  // Reverse crossing reports b_to_a.
  std::vector<Track> reverse{track};
  reverse[0].trajectory = {{0.6F, 0.5F, 100}, {0.4F, 0.5F, 200}};
  rule.params.line_direction = "any";
  evaluator = make_evaluator(rule);
  signal = evaluator->evaluate(make_context(reverse, rule, zones, 200));
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.metrics.at("direction"), "b_to_a");

  // Wrong class, too slow, or no crossing.
  std::vector<Track> slow{track};
  slow[0].speed_norm = 0.01F;
  rule.params.min_speed_norm = 0.05;
  evaluator = make_evaluator(rule);
  EXPECT_FALSE(evaluator->evaluate(make_context(slow, rule, zones, 200)).matched);
  rule.params.min_speed_norm = 0.0;
  evaluator = make_evaluator(rule);
  std::vector<Track> car{track};
  car[0].class_name = "car";
  EXPECT_FALSE(evaluator->evaluate(make_context(car, rule, zones, 200)).matched);
  std::vector<Track> miss{track};
  miss[0].trajectory = {{0.3F, 0.5F, 100}, {0.4F, 0.5F, 200}};
  EXPECT_FALSE(evaluator->evaluate(make_context(miss, rule, zones, 200)).matched);
}

TEST(BaselineAnomalyEvaluatorTest, FiresOnlyOnWarmedUpSignificantDelta) {
  RuleDefinition rule = make_rule(RuleType::baseline_anomaly, "base", {"bay"}, {"person"});
  rule.params.metric = "count";
  rule.params.z_threshold = 3.5;
  const std::vector<ZoneRuleView> zones;
  auto evaluator = make_evaluator(rule);
  std::vector<Track> no_tracks;

  BaselineEvaluation baseline;
  baseline.zone_id = "bay";
  baseline.metric = "count";
  baseline.observed = 15.0;
  baseline.mean = 5.0;
  baseline.sigma = 2.0;
  baseline.z = 5.0;
  baseline.samples = 20;
  baseline.warmed_up = true;
  RuleContext context = make_context(no_tracks, rule, zones, 0);
  context.zone_id = "bay";
  context.baseline = &baseline;

  RuleSignal signal = evaluator->evaluate(context);
  ASSERT_TRUE(signal.matched);
  EXPECT_EQ(signal.subject_key, "zone:bay:count");
  EXPECT_EQ(signal.zone_id, "bay");
  EXPECT_NEAR(signal.metrics.at("observed").get<double>(), 15.0, 1e-9);
  EXPECT_NEAR(signal.metrics.at("mean").get<double>(), 5.0, 1e-9);
  EXPECT_NEAR(signal.metrics.at("z").get<double>(), 5.0, 1e-9);
  EXPECT_EQ(signal.metrics.at("samples"), 20);
  EXPECT_NEAR(signal.metrics.at("baseline_score").get<double>(), 1.0, 1e-9);

  baseline.warmed_up = false;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  baseline.warmed_up = true;

  baseline.z = 2.0;
  EXPECT_FALSE(evaluator->evaluate(context).matched);
  baseline.z = 5.0;

  baseline.metric = "dwell";
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // rule metric count

  baseline.metric = "count";
  baseline.min_absolute_delta = 20.0;
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // delta 10 < 20
  baseline.min_absolute_delta = 5.0;
  EXPECT_TRUE(evaluator->evaluate(context).matched);

  rule.params.min_absolute_delta_by_metric["count"] = 12.0;
  evaluator = make_evaluator(rule);
  EXPECT_FALSE(evaluator->evaluate(context).matched);  // rule override 12 > delta 10
}
