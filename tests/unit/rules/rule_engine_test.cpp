#include "rules/rule_engine.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "geom/polygon.hpp"
#include "geom/schedule.hpp"
#include "rules/rule_context.hpp"
#include "rules/rule_types.hpp"
#include "test_support.hpp"

using sentinel::geom::DirectionVector;
using sentinel::geom::Polygon;
using sentinel::geom::Schedule;
using sentinel::geom::ScheduleSpec;
using sentinel::geom::ScheduleWindow;
using sentinel::rules::CooldownScope;
using sentinel::rules::RuleDefinition;
using sentinel::rules::RuleEngine;
using sentinel::rules::RuleEngineOptions;
using sentinel::rules::RuleEvent;
using sentinel::rules::RuleEventKind;
using sentinel::rules::RuleFrameInput;
using sentinel::rules::RuleType;
using sentinel::rules::Severity;
using sentinel::rules::ZoneRuleView;
using sentinel::rules::test_support::make_rule;
using sentinel::rules::test_support::make_track;
using sentinel::rules::test_support::make_zone;
using sentinel::rules::test_support::set_zone_dwell;
using sentinel::track::Track;
using sentinel::track::TrackState;

namespace {

std::unique_ptr<RuleEngine> build_engine(std::vector<RuleDefinition> rules,
                                         std::vector<ZoneRuleView> zones = {},
                                         std::vector<Schedule> schedules = {},
                                         std::string camera_id = "cam") {
  RuleEngineOptions options;
  options.camera_id = std::move(camera_id);
  auto counter = std::make_shared<int>(0);
  options.event_id_factory = [counter]() {
    return "evt_test_" + std::to_string(++(*counter));
  };
  return std::make_unique<RuleEngine>(std::move(options), std::move(rules), std::move(zones),
                                      std::move(schedules));
}

RuleDefinition presence_rule(std::string id = "r_presence") {
  RuleDefinition rule = make_rule(RuleType::zone_presence, std::move(id), {"bay"}, {"person"});
  rule.params.min_dwell_seconds = 0.0;
  rule.persistence = {3, 2.0, 1.5};
  rule.cooldown = {60.0, CooldownScope::zone};
  return rule;
}

Track zone_track(std::uint64_t id, float anchor_x = 0.5F) {
  Track track = make_track(id, "person", anchor_x, 0.5F);
  set_zone_dwell(track, "bay", 0, anchor_x, 0.5F);
  return track;
}

std::vector<RuleEvent> feed(RuleEngine& engine, std::int64_t mono,
                            std::vector<Track> tracks = {}, std::int64_t utc = 0) {
  RuleFrameInput input;
  input.now_mono_ms = mono;
  input.now_utc_ms = utc;
  input.tracks = std::move(tracks);
  return engine.process(input);
}

std::vector<RuleEventKind> kinds_of(const std::vector<RuleEvent>& events) {
  std::vector<RuleEventKind> kinds;
  for (const RuleEvent& event : events) {
    kinds.push_back(event.kind);
  }
  return kinds;
}

}  // namespace

TEST(RuleEngineTest, ConfirmsAfterPersistenceAndRejectsSingleFrameSpikes) {
  auto engine = build_engine({presence_rule()}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)});
  const Track person = zone_track(1);

  // Single-frame spike: candidate appears at t=0, then the subject vanishes and
  // the candidate is dropped after release_seconds without any event.
  EXPECT_TRUE(feed(*engine, 0, {person}).empty());
  EXPECT_EQ(engine->instance_count(), 1U);
  EXPECT_TRUE(feed(*engine, 333, {}).empty());
  EXPECT_TRUE(feed(*engine, 1900, {}).empty());  // 1900 - 0 >= 1500 release
  EXPECT_EQ(engine->instance_count(), 0U);

  // Persistent presence: 3 hits within the 2 s window confirm at t=666.
  EXPECT_TRUE(feed(*engine, 0, {person}, 10000).empty());
  EXPECT_TRUE(feed(*engine, 333, {person}, 10333).empty());
  const auto events = feed(*engine, 666, {person}, 10666);
  ASSERT_EQ(events.size(), 1U);
  const RuleEvent& event = events[0];
  EXPECT_EQ(event.kind, RuleEventKind::confirmed);
  EXPECT_EQ(event.event_id, "evt_test_1");
  EXPECT_EQ(event.camera_id, "cam");
  EXPECT_EQ(event.rule_id, "r_presence");
  EXPECT_EQ(event.rule_name, "r_presence name");
  EXPECT_EQ(event.rule_type, "zone_presence");
  EXPECT_EQ(event.rule_version, "testversion1");
  EXPECT_EQ(event.zone_id, "bay");
  EXPECT_EQ(event.severity, Severity::medium);
  EXPECT_EQ(event.started_mono_ms, 666);
  EXPECT_EQ(event.started_utc_ms, 10666);
  EXPECT_EQ(event.updated_utc_ms, 10666);
  EXPECT_EQ(event.hits, 3U);
  EXPECT_EQ(event.track_ids, (std::vector<std::uint64_t>{1}));
  EXPECT_NE(event.reason.find("zone 'bay'"), std::string::npos);
  EXPECT_NEAR(event.metrics.at("dwell_seconds").get<double>(), 0.666, 1e-9);
  EXPECT_GT(event.score, 0.70);
  EXPECT_LT(event.score, 0.90);
  EXPECT_EQ(engine->active_instance_count(), 1U);
}

TEST(RuleEngineTest, ThrottlesActiveUpdatesAndClosesAfterReleaseGrace) {
  RuleDefinition rule = presence_rule();
  rule.persistence = {2, 1.0, 1.5};
  auto engine = build_engine({rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)});
  const Track person = zone_track(1);

  EXPECT_TRUE(feed(*engine, 0, {person}, 1000).empty());
  auto events = feed(*engine, 333, {person}, 1333);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);

  // 1067 ms after confirmation -> throttled update emitted.
  events = feed(*engine, 1400, {person}, 2400);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::updated);
  EXPECT_EQ(events[0].event_id, "evt_test_1");
  EXPECT_EQ(events[0].hits, 3U);
  EXPECT_EQ(events[0].updated_utc_ms, 2400);

  // Only 100 ms later -> no update.
  EXPECT_TRUE(feed(*engine, 1500, {person}, 2500).empty());

  // 1000 ms after the last update -> updated again.
  events = feed(*engine, 2500, {person}, 3500);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::updated);
  EXPECT_EQ(events[0].hits, 5U);

  // Subject disappears: still inside release grace at +500 ms, closed at +1500.
  EXPECT_TRUE(feed(*engine, 3000, {}, 4000).empty());
  EXPECT_EQ(engine->active_instance_count(), 1U);
  events = feed(*engine, 4000, {}, 5000);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);
  EXPECT_EQ(events[0].event_id, "evt_test_1");
  EXPECT_EQ(events[0].updated_utc_ms, 5000);
  EXPECT_EQ(events[0].started_mono_ms, 333);
  EXPECT_EQ(engine->active_instance_count(), 0U);
  // Instance remains in cooldown.
  EXPECT_EQ(engine->instance_count(), 1U);
}

TEST(RuleEngineTest, SubjectScopeCooldownOnlyBlocksTheSameSubject) {
  RuleDefinition rule = presence_rule();
  rule.persistence = {1, 1.0, 1.0};
  rule.cooldown = {5.0, CooldownScope::subject};
  auto engine = build_engine({rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)});
  const Track first = zone_track(1);
  const Track second = zone_track(2);

  ASSERT_EQ(feed(*engine, 0, {first}).size(), 1U);
  auto events = feed(*engine, 1000, {});  // closed at release 1000 -> subject cooldown to 6000
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);
  events = feed(*engine, 2000, {first, second});
  ASSERT_EQ(events.size(), 1U);  // first suppressed by cooldown, second allowed
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].track_ids, (std::vector<std::uint64_t>{2}));
  events = feed(*engine, 3000, {});  // second closes at release 1000 ms
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);

  EXPECT_TRUE(feed(*engine, 5999, {first}).empty());  // cooldown until 6000
  events = feed(*engine, 6000, {first});             // subject 1 allowed again
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].track_ids, (std::vector<std::uint64_t>{1}));
  EXPECT_EQ(events[0].event_id, "evt_test_3");
}

TEST(RuleEngineTest, ZoneScopeCooldownAllowsOneEventPerZoneAtATime) {
  RuleDefinition rule = presence_rule();
  rule.persistence = {1, 1.0, 1.0};
  rule.cooldown = {10.0, CooldownScope::zone};
  auto engine = build_engine({rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)});
  const Track first = zone_track(1);
  const Track second = zone_track(2);

  auto events = feed(*engine, 0, {first});
  ASSERT_EQ(events.size(), 1U);  // first confirms; second not present yet
  // While first is active, other subjects in the zone are suppressed.
  EXPECT_TRUE(feed(*engine, 100, {second}).empty());
  // first closes at +1000 ms; zone cooldown until 1000 + 10000 = 11000.
  events = feed(*engine, 1000, {second});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);
  EXPECT_EQ(events[0].track_ids, (std::vector<std::uint64_t>{1}));
  EXPECT_TRUE(feed(*engine, 2000, {second}).empty());
  EXPECT_TRUE(feed(*engine, 10999, {second}).empty());
  events = feed(*engine, 11000, {second});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].track_ids, (std::vector<std::uint64_t>{2}));
  EXPECT_EQ(events[0].event_id, "evt_test_2");
}

TEST(RuleEngineTest, RuleScopeCooldownAllowsOneEventPerRuleAtATime) {
  RuleDefinition rule = presence_rule();
  rule.zones = {"bay", "gate"};
  rule.persistence = {1, 1.0, 1.0};
  rule.cooldown = {10.0, CooldownScope::rule};
  auto engine = build_engine(
      {rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F),
               make_zone("gate", 0.1F, 0.1F, 0.4F, 0.4F)});
  Track bay_track = make_track(1, "person", 0.5F, 0.5F);
  set_zone_dwell(bay_track, "bay", 0, 0.5F, 0.5F);
  Track gate_track = make_track(2, "person", 0.25F, 0.25F);
  set_zone_dwell(gate_track, "gate", 0, 0.25F, 0.25F);

  auto events = feed(*engine, 0, {bay_track, gate_track});
  ASSERT_EQ(events.size(), 1U);  // gate_track is suppressed by the active rule event
  EXPECT_EQ(events[0].track_ids, (std::vector<std::uint64_t>{1}));
  EXPECT_EQ(events[0].zone_id, "bay");

  events = feed(*engine, 1000, {gate_track});  // bay_track gone -> closed, rule cooldown to 11000
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);
  EXPECT_TRUE(feed(*engine, 2000, {gate_track}).empty());
  EXPECT_TRUE(feed(*engine, 10999, {gate_track}).empty());
  events = feed(*engine, 11000, {gate_track});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].track_ids, (std::vector<std::uint64_t>{2}));
  EXPECT_EQ(events[0].zone_id, "gate");
}

TEST(RuleEngineTest, MonotonicStateIsUnaffectedByWallClockJumps) {
  RuleDefinition rule = presence_rule();
  rule.persistence = {2, 2.0, 1.5};
  rule.cooldown = {5.0, CooldownScope::subject};
  auto zones = std::vector<ZoneRuleView>{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  auto jumped = build_engine({rule}, zones);
  auto steady = build_engine({rule}, zones);
  const Track person = zone_track(1);

  struct Step {
    std::int64_t mono;
    bool present;
    std::int64_t jumped_utc;
    std::int64_t steady_utc;
  };
  const std::vector<Step> steps{
      {0, true, 100000, 100000},
      {333, true, 100000 - 3600000, 100333},      // wall clock jumps back 1 hour
      {666, true, 100000 + 7200000, 100666},      // jumps forward 2 hours
      {1000, false, 100000 - 86400000, 101000},
      {1666, false, 100000 + 999, 101666},        // release not yet reached (1000 ms)
      {2166, false, 100000 - 123456, 102166},     // release reached (1500 ms)
      {7000, true, 100000 + 3600000, 107000},     // inside cooldown (until 7166)
      {7166, true, 100000 - 5000, 107166},        // cooldown expired -> candidate
      {7499, true, 100000 + 100, 107499},         // second hit -> confirmed
  };
  std::vector<RuleEvent> jumped_events;
  std::vector<RuleEvent> steady_events;
  for (const Step& step : steps) {
    auto first = feed(*jumped, step.mono, step.present ? std::vector<Track>{person} : std::vector<Track>{}, step.jumped_utc);
    auto second = feed(*steady, step.mono, step.present ? std::vector<Track>{person} : std::vector<Track>{}, step.steady_utc);
    jumped_events.insert(jumped_events.end(), first.begin(), first.end());
    steady_events.insert(steady_events.end(), second.begin(), second.end());
  }
  ASSERT_EQ(jumped_events.size(), steady_events.size());
  ASSERT_EQ(jumped_events.size(), 3U);
  for (std::size_t i = 0; i < jumped_events.size(); ++i) {
    EXPECT_EQ(jumped_events[i].kind, steady_events[i].kind) << i;
    EXPECT_EQ(jumped_events[i].started_mono_ms, steady_events[i].started_mono_ms) << i;
    EXPECT_EQ(jumped_events[i].zone_id, steady_events[i].zone_id) << i;
    EXPECT_EQ(jumped_events[i].event_id, steady_events[i].event_id) << i;
  }
  EXPECT_EQ(kinds_of(jumped_events),
            (std::vector<RuleEventKind>{RuleEventKind::confirmed, RuleEventKind::closed,
                                        RuleEventKind::confirmed}));
  EXPECT_EQ(jumped_events[0].started_mono_ms, 333);
  EXPECT_EQ(jumped_events[0].started_utc_ms, 100000 - 3600000);
  EXPECT_EQ(jumped_events[1].kind, RuleEventKind::closed);
  EXPECT_EQ(jumped_events[1].updated_utc_ms, 100000 - 123456);
  EXPECT_EQ(jumped_events[2].kind, RuleEventKind::confirmed);
  EXPECT_EQ(jumped_events[2].started_mono_ms, 7499);
  EXPECT_EQ(jumped_events[2].started_utc_ms, 100000 + 100);
}

TEST(RuleEngineTest, ScheduleGatingStartsAndClosesEvents) {
  ScheduleSpec spec;
  spec.id = "noon";
  spec.timezone = "UTC";
  spec.windows = {ScheduleWindow{12 * 60, 13 * 60}};
  auto compiled = Schedule::compile(spec);
  ASSERT_TRUE(compiled.ok()) << compiled.error().describe();
  std::vector<Schedule> schedules;
  schedules.push_back(std::move(compiled.value()));

  RuleDefinition rule = presence_rule();
  rule.schedule = "noon";
  rule.persistence = {2, 2.0, 1.0};
  rule.cooldown = {60.0, CooldownScope::subject};
  auto engine = build_engine({rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)},
                             std::move(schedules));
  const Track person = zone_track(1);
  constexpr std::int64_t kNoonUtc = 1781956800000;  // 2026-06-20T12:00:00Z

  EXPECT_TRUE(feed(*engine, 0, {person}, kNoonUtc - 60000).empty());   // 11:59 inactive
  EXPECT_EQ(engine->instance_count(), 0U);
  EXPECT_TRUE(feed(*engine, 333, {person}, kNoonUtc).empty());         // 12:00 active, hit 1
  auto events = feed(*engine, 666, {person}, kNoonUtc + 1000);          // hit 2 -> confirmed
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].started_mono_ms, 666);
  EXPECT_EQ(events[0].started_utc_ms, kNoonUtc + 1000);

  EXPECT_TRUE(feed(*engine, 1000, {person}, kNoonUtc + 2000).empty());
  // 1000 ms after the last update emission -> throttled updated event.
  events = feed(*engine, 2000, {person}, kNoonUtc + 3000);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::updated);
  // Schedule becomes inactive at 13:00; still inside release grace at +100 ms.
  EXPECT_TRUE(feed(*engine, 2100, {person}, kNoonUtc + 3600000).empty());
  events = feed(*engine, 3100, {person}, kNoonUtc + 3601000);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);
  EXPECT_EQ(events[0].updated_utc_ms, kNoonUtc + 3601000);
}

TEST(RuleEngineTest, EscalatesSeverityOnceAfterConfiguredDuration) {
  RuleDefinition rule = presence_rule();
  rule.severity = Severity::low;
  rule.escalate_after_seconds = 2.0;
  rule.persistence = {1, 1.0, 1.0};
  rule.cooldown = {60.0, CooldownScope::subject};
  auto engine = build_engine({rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)});
  const Track person = zone_track(1);

  auto events = feed(*engine, 0, {person});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].severity, Severity::low);
  EXPECT_TRUE(feed(*engine, 500, {person}).empty());
  events = feed(*engine, 1000, {person});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::updated);
  EXPECT_EQ(events[0].severity, Severity::low);
  EXPECT_TRUE(feed(*engine, 1500, {person}).empty());
  // 2000 ms after active_since -> escalate low -> medium exactly once.
  events = feed(*engine, 2000, {person});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::updated);
  EXPECT_EQ(events[0].severity, Severity::medium);
  events = feed(*engine, 3000, {person});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].severity, Severity::medium);
  events = feed(*engine, 4000, {person});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].severity, Severity::medium);
}

TEST(RuleEngineTest, PrunesHitsOutsidePersistenceWindow) {
  RuleDefinition rule = presence_rule();
  rule.persistence = {3, 1.0, 30.0};
  rule.cooldown = {1.0, CooldownScope::subject};
  auto engine = build_engine({rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)});
  const Track person = zone_track(1);

  EXPECT_TRUE(feed(*engine, 0, {person}).empty());
  EXPECT_TRUE(feed(*engine, 1200, {person}).empty());  // 0 pruned; hits [1200]
  EXPECT_TRUE(feed(*engine, 1500, {person}).empty());  // hits [1200, 1500]
  auto events = feed(*engine, 1800, {person});         // hits [1200, 1500, 1800]
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].started_mono_ms, 1800);
  EXPECT_EQ(events[0].hits, 3U);
}

TEST(RuleEngineTest, ShutdownClosesActiveEventsAndResetsState) {
  RuleDefinition rule = presence_rule();
  rule.persistence = {1, 1.0, 1.0};
  auto engine = build_engine({rule}, {make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)});
  const Track person = zone_track(1);
  auto events = feed(*engine, 0, {person}, 5000);
  ASSERT_EQ(events.size(), 1U);
  const std::string event_id = events[0].event_id;

  events = engine->shutdown(1000, 6000);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);
  EXPECT_EQ(events[0].event_id, event_id);
  EXPECT_EQ(events[0].updated_utc_ms, 6000);
  EXPECT_EQ(engine->instance_count(), 0U);
  EXPECT_EQ(engine->active_instance_count(), 0U);

  events = feed(*engine, 2000, {person}, 7000);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_NE(events[0].event_id, event_id);
}

TEST(RuleEngineTest, StationaryRuleEventConsidersTrackBreakContinuation) {
  RuleDefinition rule = make_rule(RuleType::stationary, "idle", {"bay"}, {"truck"});
  rule.params.min_dwell_seconds = 3.0;
  rule.params.min_track_age_seconds = 0.0;
  rule.params.min_speed_samples = 1;
  rule.params.allow_track_break_continuation = true;
  rule.persistence = {1, 1.0, 1.0};
  rule.cooldown = {60.0, CooldownScope::subject};
  auto zones = std::vector<ZoneRuleView>{make_zone("bay", 0.2F, 0.2F, 0.8F, 0.8F)};
  Track first = make_track(1, "truck", 0.5F, 0.5F, TrackState::confirmed, 0.001F);
  Track second = make_track(2, "truck", 0.5F, 0.5F, TrackState::confirmed, 0.001F);
  second.stationary_seconds = 0.0;

  auto engine = build_engine({rule}, zones);
  EXPECT_TRUE(feed(*engine, 0, {first}).empty());
  EXPECT_TRUE(feed(*engine, 1000, {first}).empty());
  EXPECT_TRUE(feed(*engine, 2000, {first}).empty());
  auto events = feed(*engine, 3000, {first});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].track_ids, (std::vector<std::uint64_t>{1}));
  events = feed(*engine, 4000, {second});
  ASSERT_EQ(events.size(), 2U);
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);  // first closes at release 1000 ms
  EXPECT_EQ(events[1].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[1].track_ids, (std::vector<std::uint64_t>{2}));

  rule.params.allow_track_break_continuation = false;
  auto restarting = build_engine({rule}, zones);
  EXPECT_TRUE(feed(*restarting, 0, {first}).empty());
  EXPECT_TRUE(feed(*restarting, 1000, {first}).empty());
  EXPECT_TRUE(feed(*restarting, 2000, {first}).empty());
  ASSERT_EQ(feed(*restarting, 3000, {first}).size(), 1U);
  events = feed(*restarting, 4000, {second});
  ASSERT_EQ(events.size(), 1U);  // only the close of the first track
  EXPECT_EQ(events[0].kind, RuleEventKind::closed);
  EXPECT_TRUE(feed(*restarting, 5000, {second}).empty());
  EXPECT_TRUE(feed(*restarting, 6000, {second}).empty());
  events = feed(*restarting, 7000, {second});
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].kind, RuleEventKind::confirmed);
  EXPECT_EQ(events[0].started_mono_ms, 7000);
}
