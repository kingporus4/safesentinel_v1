#include "rules/evaluators.hpp"
#include "rules/rule_engine.hpp"
#include "rules/rule_types.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "test_support.hpp"

namespace {

using sentinel::rules::CooldownScope;
using sentinel::rules::RuleDefinition;
using sentinel::rules::RuleEngine;
using sentinel::rules::RuleEngineOptions;
using sentinel::rules::RuleEvent;
using sentinel::rules::RuleEventKind;
using sentinel::rules::RuleFrameInput;
using sentinel::rules::RuleSignal;
using sentinel::rules::RuleType;
using sentinel::rules::make_evaluator;
using sentinel::rules::test_support::make_context;
using sentinel::rules::test_support::make_rule;
using sentinel::rules::test_support::make_track;
using sentinel::rules::test_support::make_zone;
using sentinel::rules::test_support::set_zone_dwell;

TEST(RuleEventRotationTest, ReclipsContinuouslyMatchedEventWithoutCooldown) {
  RuleDefinition rule = make_rule(RuleType::zone_presence, "r_watch", {"bay"}, {"person"});
  rule.params.min_dwell_seconds = 0.0;
  rule.persistence = {1, 2.0, 1.5};
  rule.cooldown = {60.0, CooldownScope::zone};
  rule.max_event_seconds = 10.0;
  RuleEngineOptions options;
  options.camera_id = "cam";
  auto counter = std::make_shared<int>(0);
  options.event_id_factory = [counter]() {
    return "evt_" + std::to_string(++(*counter));
  };
  RuleEngine engine(options, {rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)}, {});

  auto track = make_track(1, "person", 0.5F, 0.5F);
  set_zone_dwell(track, "bay", 0, 0.5F, 0.5F);

  const auto feed = [&](std::int64_t now_ms) {
    RuleFrameInput input;
    input.now_mono_ms = now_ms;
    input.now_utc_ms = 1'767'225'600'000 + now_ms;
    input.tracks = {track};
    return engine.process(input);
  };

  const auto first = feed(0);
  ASSERT_FALSE(first.empty());
  EXPECT_EQ(first[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(first[0].event_id, "evt_1");

  // Still matched before max_event_seconds: no rotation.
  for (std::int64_t t = 1000; t < 10000; t += 1000) {
    const auto events = feed(t);
    for (const auto& event : events) {
      EXPECT_NE(event.kind, RuleEventKind::closed);
      EXPECT_NE(event.kind, RuleEventKind::confirmed);
    }
  }

  // At 10 seconds: close current clip/event and immediately start a new one.
  const auto rotated = feed(10000);
  ASSERT_EQ(rotated.size(), 2U);
  EXPECT_EQ(rotated[0].kind, RuleEventKind::closed);
  EXPECT_EQ(rotated[0].event_id, "evt_1");
  EXPECT_EQ(rotated[1].kind, RuleEventKind::confirmed);
  EXPECT_EQ(rotated[1].event_id, "evt_2");
  EXPECT_EQ(engine.active_instance_count(), 1U);

  // Next rotation at 20 seconds produces evt_3.
  const auto rotated_again = feed(20000);
  ASSERT_EQ(rotated_again.size(), 2U);
  EXPECT_EQ(rotated_again[0].event_id, "evt_2");
  EXPECT_EQ(rotated_again[0].kind, RuleEventKind::closed);
  EXPECT_EQ(rotated_again[1].event_id, "evt_3");
  EXPECT_EQ(rotated_again[1].kind, RuleEventKind::confirmed);
}

TEST(RuleEventRotationTest, WildcardTargetClassMatchesEveryDetectedClass) {
  RuleDefinition rule = make_rule(RuleType::zone_presence, "r_any", {"bay"}, {"*"});
  rule.params.min_dwell_seconds = 0.0;
  const std::vector<sentinel::rules::ZoneRuleView> zones{
      make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  const auto evaluator = make_evaluator(rule);

  for (const char* class_name : {"person", "truck", "dog", "bicycle"}) {
    auto track = make_track(7, class_name, 0.5F, 0.5F);
    set_zone_dwell(track, "bay", 0, 0.5F, 0.5F);
    const std::vector<sentinel::track::Track> tracks{track};
    const RuleSignal signal = evaluator->evaluate(make_context(tracks, rule, zones, 1000));
    EXPECT_TRUE(signal.matched) << class_name;
    ASSERT_FALSE(signal.matched == false);
  }
}

}  // namespace
