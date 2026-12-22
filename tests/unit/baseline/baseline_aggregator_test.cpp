#include "baseline/baseline_aggregator.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "geom/polygon.hpp"
#include "track/tracker.hpp"

namespace {

using namespace sentinel::baseline;
using sentinel::geom::Point;
using sentinel::geom::Polygon;
using sentinel::track::Track;
using sentinel::track::TrackState;
using sentinel::track::ZoneDwell;

constexpr std::int64_t kMinuteMs = 60'000;
constexpr std::int64_t kEpochMs = 1'767'225'600'000;  // 2026-01-01T00:00:00Z

Polygon bay_polygon() {
  return Polygon{Point{0.4F, 0.3F}, Point{0.9F, 0.3F}, Point{0.9F, 0.9F}, Point{0.4F, 0.9F}};
}

BaselineCameraConfig make_config(bool enabled = true) {
  BaselineCameraConfig camera;
  camera.camera_id = "cam_1";
  camera.timezone = "UTC";
  camera.config.bucket_minutes = 1.0;
  camera.config.enabled = enabled;
  BaselineZoneConfig zone;
  zone.camera_id = "cam_1";
  zone.zone_id = "bay";
  zone.zone_name = "Loading Bay";
  zone.polygon = bay_polygon();
  zone.classes = {"person"};
  zone.zone_hash = compute_zone_hash(zone.zone_id, zone.polygon, zone.classes);
  zone.enabled = true;
  camera.zones.push_back(zone);
  return camera;
}

Track make_track(std::uint64_t id, const std::string& class_name, float x, float y,
                 float speed, double dwell_seconds, TrackState state = TrackState::confirmed) {
  Track track;
  track.id = id;
  track.state = state;
  track.class_name = class_name;
  track.anchor_x = x;
  track.anchor_y = y;
  track.speed_norm = speed;
  if (state == TrackState::confirmed) {
    ZoneDwell dwell;
    dwell.inside = true;
    dwell.dwell_seconds = dwell_seconds;
    dwell.max_dwell_seconds = dwell_seconds;
    track.zone_dwell["bay"] = dwell;
  }
  return track;
}

TEST(BaselineAggregatorTest, AggregatesUniqueEntriesMaxDwellAndMeanSpeed) {
  BaselineAggregator aggregator(make_config());
  const auto first = aggregator.update(
      {make_track(1, "person", 0.6F, 0.6F, 0.2F, 2.0)}, kEpochMs);
  EXPECT_TRUE(first.empty());

  const auto second = aggregator.update(
      {make_track(1, "person", 0.6F, 0.6F, 0.2F, 3.0),
       make_track(2, "person", 0.7F, 0.7F, 0.4F, 1.0)},
      kEpochMs + 10'000);
  EXPECT_TRUE(second.empty());

  const auto third = aggregator.update(
      {make_track(2, "person", 0.7F, 0.7F, 0.4F, 2.0)}, kEpochMs + 20'000);
  EXPECT_TRUE(third.empty());

  // Crossing the next minute boundary finalizes [00:00, 00:01).
  const auto finalized = aggregator.update({}, kEpochMs + kMinuteMs);
  ASSERT_EQ(finalized.size(), 1U);
  const BaselineWindowObservation& obs = finalized[0];
  EXPECT_EQ(obs.camera_id, "cam_1");
  EXPECT_EQ(obs.zone_id, "bay");
  EXPECT_EQ(obs.class_name, "person");
  EXPECT_EQ(obs.zone_hash, aggregator.config().zones[0].zone_hash);
  EXPECT_EQ(obs.window_start_utc_ms, kEpochMs);
  EXPECT_EQ(obs.window_end_utc_ms, kEpochMs + kMinuteMs);
  EXPECT_EQ(obs.object_count, 2);
  EXPECT_DOUBLE_EQ(obs.max_dwell_seconds, 3.0);
  EXPECT_NEAR(obs.mean_speed, 0.3, 1e-6);  // (0.2 + 0.2 + 0.4 + 0.4) / 4

  // The new window was opened at the boundary and has no activity yet.
  const auto next = aggregator.update({}, kEpochMs + 2 * kMinuteMs);
  ASSERT_EQ(next.size(), 1U);
  EXPECT_EQ(next[0].window_start_utc_ms, kEpochMs + kMinuteMs);
  EXPECT_EQ(next[0].object_count, 0);
  EXPECT_DOUBLE_EQ(next[0].max_dwell_seconds, 0.0);
  EXPECT_DOUBLE_EQ(next[0].mean_speed, 0.0);
}

TEST(BaselineAggregatorTest, IgnoresOutsideTentativeWrongClassAndDisabledZones) {
  BaselineCameraConfig config = make_config();
  config.zones[0].enabled = false;
  BaselineAggregator disabled(config);
  EXPECT_TRUE(disabled.update({make_track(1, "person", 0.6F, 0.6F, 0.2F, 2.0)}, kEpochMs).empty());
  EXPECT_TRUE(disabled.update({}, kEpochMs + kMinuteMs).empty());

  BaselineAggregator aggregator(make_config());
  (void)aggregator.update({make_track(1, "person", 0.1F, 0.1F, 0.2F, 2.0),  // outside polygon
                           make_track(2, "person", 0.6F, 0.6F, 0.3F, 4.0,
                                      TrackState::tentative),
                           make_track(3, "truck", 0.6F, 0.6F, 0.5F, 5.0)},  // wrong class
                          kEpochMs);
  const auto finalized = aggregator.update({}, kEpochMs + kMinuteMs);
  ASSERT_EQ(finalized.size(), 1U);
  EXPECT_EQ(finalized[0].object_count, 0);
  EXPECT_DOUBLE_EQ(finalized[0].max_dwell_seconds, 0.0);
  EXPECT_DOUBLE_EQ(finalized[0].mean_speed, 0.0);
}

TEST(BaselineAggregatorTest, DisabledBaselineProducesNoObservations) {
  BaselineAggregator aggregator(make_config(false));
  EXPECT_TRUE(aggregator.update({make_track(1, "person", 0.6F, 0.6F, 0.2F, 2.0)}, kEpochMs).empty());
  EXPECT_TRUE(aggregator.update({}, kEpochMs + kMinuteMs).empty());
}

TEST(BaselineAggregatorTest, GapStartsANewWindowWithoutFabricatingMissedOnes) {
  BaselineAggregator aggregator(make_config());
  (void)aggregator.update({make_track(1, "person", 0.6F, 0.6F, 0.2F, 2.0)}, kEpochMs);
  // A three-minute gap finalizes only the first window and starts at 00:03.
  const auto boundary = aggregator.update({}, kEpochMs + 3 * kMinuteMs);
  ASSERT_EQ(boundary.size(), 1U);
  EXPECT_EQ(boundary[0].window_start_utc_ms, kEpochMs);
  EXPECT_EQ(boundary[0].object_count, 1);

  const auto next = aggregator.update({}, kEpochMs + 4 * kMinuteMs);
  ASSERT_EQ(next.size(), 1U);
  EXPECT_EQ(next[0].window_start_utc_ms, kEpochMs + 3 * kMinuteMs);
  EXPECT_EQ(next[0].object_count, 0);
}

}  // namespace
