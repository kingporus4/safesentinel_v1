#include "rules/rule_engine.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "rules/scoring.hpp"
#include "test_support.hpp"

namespace {

using sentinel::rules::BaselineEvaluation;
using sentinel::rules::CooldownScope;
using sentinel::rules::RuleDefinition;
using sentinel::rules::RuleEngine;
using sentinel::rules::RuleEngineOptions;
using sentinel::rules::RuleEvent;
using sentinel::rules::RuleEventKind;
using sentinel::rules::RuleFrameInput;
using sentinel::rules::RuleSignal;
using sentinel::rules::RuleType;
using sentinel::rules::test_support::make_rule;
using sentinel::rules::test_support::make_track;
using sentinel::rules::test_support::make_zone;
using sentinel::rules::test_support::set_zone_dwell;

BaselineEvaluation anomaly(const std::string& zone_id, const std::string& class_name,
                           const std::string& metric, double s_b, bool at_boundary = true) {
  BaselineEvaluation evaluation;
  evaluation.zone_id = zone_id;
  evaluation.class_name = class_name;
  evaluation.metric = metric;
  evaluation.observed = 50.0;
  evaluation.mean = 5.0;
  evaluation.sigma = 1.0;
  evaluation.z = 45.0;
  evaluation.samples = 120;
  evaluation.warmed_up = true;
  evaluation.min_absolute_delta = 1.0;
  evaluation.s_b = s_b;
  evaluation.at_boundary = at_boundary;
  return evaluation;
}

std::unique_ptr<RuleEngine> build_engine(std::vector<RuleDefinition> rules,
                                         std::vector<sentinel::rules::ZoneRuleView> zones) {
  RuleEngineOptions options;
  options.camera_id = "cam";
  auto counter = std::make_shared<int>(0);
  options.event_id_factory = [counter]() {
    return "evt_base_" + std::to_string(++(*counter));
  };
  return std::make_unique<RuleEngine>(std::move(options), std::move(rules), std::move(zones),
                                      std::vector<sentinel::geom::Schedule>{});
}

RuleFrameInput frame(std::int64_t mono_ms, std::int64_t utc_ms,
                     std::vector<sentinel::track::Track> tracks = {},
                     std::vector<BaselineEvaluation> baselines = {}) {
  RuleFrameInput input;
  input.now_mono_ms = mono_ms;
  input.now_utc_ms = utc_ms;
  input.tracks = std::move(tracks);
  input.baselines = std::move(baselines);
  return input;
}

TEST(RuleBaselineTest, R8RequiresTwoBoundaryEvaluationsAndIgnoresCachedFrames) {
  RuleDefinition rule = make_rule(RuleType::baseline_anomaly, "r_base", {"bay"}, {"person"});
  rule.params.metric = "count";
  rule.persistence = {2, 60.0, 60.0};
  rule.cooldown = {900.0, CooldownScope::zone};
  auto engine = build_engine({rule}, {make_zone("bay", 0.4F, 0.3F, 0.9F, 0.9F)});

  const BaselineEvaluation boundary =
      anomaly("bay", "person", "count", 1.0, /*at_boundary=*/true);
  const BaselineEvaluation cached =
      anomaly("bay", "person", "count", 1.0, /*at_boundary=*/false);

  // First boundary hit creates a candidate only.
  auto events = engine->process(frame(0, 1'767'225'600'000, {}, {boundary}));
  EXPECT_TRUE(events.empty());
  EXPECT_EQ(engine->active_instance_count(), 0U);
  EXPECT_EQ(engine->instance_count(), 1U);

  // Cached non-boundary evaluations never advance R8 persistence.
  events = engine->process(frame(1'000, 1'767'225'601'000, {}, {cached}));
  EXPECT_TRUE(events.empty());
  events = engine->process(frame(30'000, 1'767'225'630'000, {}, {cached}));
  EXPECT_TRUE(events.empty());

  // Second boundary within the persistence window confirms the event.
  events = engine->process(frame(60'000, 1'767'225'660'000, {}, {boundary}));
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].rule_type, "baseline_anomaly");
  EXPECT_EQ(events[0].zone_id, "bay");
  EXPECT_EQ(events[0].metrics.at("class_name"), "person");
  EXPECT_EQ(events[0].metrics.at("metric"), "count");
  EXPECT_EQ(events[0].metrics.at("samples"), 120);
  EXPECT_NEAR(events[0].metrics.at("baseline_score").get<double>(), 1.0, 1e-9);
  EXPECT_EQ(engine->active_instance_count(), 1U);
}

TEST(RuleBaselineTest, R8FiltersBucketClassAgainstRuleTargetClasses) {
  RuleDefinition rule = make_rule(RuleType::baseline_anomaly, "r_base", {"bay"}, {"person"});
  rule.params.metric = "count";
  rule.persistence = {1, 10.0, 10.0};
  auto engine = build_engine({rule}, {make_zone("bay", 0.4F, 0.3F, 0.9F, 0.9F)});

  // Truck anomaly in a person rule is ignored.
  auto events = engine->process(
      frame(0, 1'767'225'600'000, {}, {anomaly("bay", "truck", "count", 1.0)}));
  EXPECT_TRUE(events.empty());

  events = engine->process(
      frame(1'000, 1'767'225'601'000, {}, {anomaly("bay", "person", "count", 1.0)}));
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
}

TEST(RuleBaselineTest, UseBaselineAddsSubscoreToDeterministicRuleScore) {
  RuleDefinition rule = make_rule(RuleType::zone_presence, "r_presence", {"bay"}, {"person"});
  rule.use_baseline = true;
  rule.params.min_dwell_seconds = 0.0;
  rule.persistence = {1, 2.0, 1.5};
  rule.cooldown = {60.0, CooldownScope::zone};
  const auto zones = std::vector<sentinel::rules::ZoneRuleView>{
      make_zone("bay", 0.4F, 0.3F, 0.9F, 0.9F)};

  auto track = make_track(1, "person", 0.5F, 0.5F);
  set_zone_dwell(track, "bay", 0, 0.5F, 0.5F);

  // Baseline sub-score from a cached evaluation (replayed after the boundary).
  auto engine = build_engine({rule}, zones);
  const auto events = engine->process(
      frame(1'000, 1'767'225'601'000, {track}, {anomaly("bay", "person", "count", 1.0, false)}));
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_NEAR(events[0].metrics.at("baseline_score").get<double>(), 1.0, 1e-9);
  const double expected_with_baseline =
      sentinel::rules::compute_rule_score(0.9, 0.0, 1.0, 1.0, 1.0);
  EXPECT_NEAR(events[0].score, expected_with_baseline, 1e-6);
  EXPECT_GT(events[0].score, 0.7);

  // Without any matching baseline evaluation the sub-score is zero.
  auto engine_without = build_engine({rule}, zones);
  const auto events_without =
      engine_without->process(frame(1'000, 1'767'225'601'000, {track}, {}));
  ASSERT_EQ(events_without.size(), 1U);
  EXPECT_FLOAT_EQ(static_cast<float>(events_without[0].metrics.value(
                      "baseline_score", -1.0F)),
                  -1.0F);
  EXPECT_NEAR(events_without[0].score,
              sentinel::rules::compute_rule_score(0.9, 0.0, 1.0, 1.0, 0.0), 1e-6);
}

}  // namespace
