#include "track/tracker.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "vision/detection.hpp"

using sentinel::geom::Polygon;
using sentinel::track::to_string;
using sentinel::track::Track;
using sentinel::track::Tracker;
using sentinel::track::TrackerOptions;
using sentinel::track::TrackState;
using sentinel::track::ZoneDefinition;
using sentinel::vision::Detection;

namespace {

Detection make_detection(int class_id, std::string class_name, float score, float cx, float cy,
                         float width = 0.1F, float height = 0.2F) {
  Detection detection;
  detection.class_id = class_id;
  detection.class_name = std::move(class_name);
  detection.score = score;
  detection.x1 = cx - width * 0.5F;
  detection.y1 = cy - height * 0.5F;
  detection.x2 = cx + width * 0.5F;
  detection.y2 = cy + height * 0.5F;
  detection.anchor_x = cx;
  detection.anchor_y = cy + height * 0.5F;
  return detection;
}

TrackerOptions default_options() { return TrackerOptions{}; }

const Track* find_track(const std::vector<Track>& tracks, std::uint64_t id) {
  for (const Track& track : tracks) {
    if (track.id == id) {
      return &track;
    }
  }
  return nullptr;
}

}  // namespace

TEST(TrackerTest, ConfirmsLinearTrajectoryWithKinematics) {
  Tracker tracker(default_options(), {});
  const float dt_s = 1.0F / 3.0F;
  const float vx = 0.1F;
  const float vy = 0.05F;
  float cx = 0.2F;
  float cy = 0.4F;
  constexpr int kFrames = 13;
  for (int i = 0; i < kFrames; ++i) {
    const auto now = static_cast<std::int64_t>(i) * 333;
    tracker.update({make_detection(0, "person", 0.9F, cx, cy)}, now);
    const auto tracks = tracker.tracks();
    ASSERT_EQ(tracks.size(), 1U) << "frame " << i;
    if (i == 0) {
      EXPECT_EQ(tracks[0].state, TrackState::tentative);
      EXPECT_EQ(tracks[0].id, 1U);
      EXPECT_EQ(tracks[0].hits, 1U);
    } else if (i == 1) {
      EXPECT_EQ(tracks[0].state, TrackState::tentative);
    } else if (i == 2) {
      EXPECT_EQ(tracks[0].state, TrackState::confirmed);
      EXPECT_EQ(tracks[0].hits, 3U);
      EXPECT_EQ(tracks[0].id, 1U);
    }
    cx += vx * dt_s;
    cy += vy * dt_s;
  }
  const float last_cx = 0.2F + static_cast<float>(kFrames - 1) * vx * dt_s;
  const float last_cy = 0.4F + static_cast<float>(kFrames - 1) * vy * dt_s;

  const auto tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  const Track& track = tracks[0];
  EXPECT_EQ(track.id, 1U);
  EXPECT_EQ(track.state, TrackState::confirmed);
  EXPECT_EQ(track.class_id, 0);
  EXPECT_EQ(track.class_name, "person");
  EXPECT_EQ(track.hits, static_cast<std::uint64_t>(kFrames));
  EXPECT_EQ(track.misses, 0U);
  EXPECT_NEAR(track.velocity_x, vx, 0.03F);
  EXPECT_NEAR(track.velocity_y, vy, 0.03F);
  EXPECT_NEAR(track.speed_norm, std::hypot(vx, vy), 0.04F);
  const float expected_heading = std::atan2(vy, vx) * (180.0F / 3.14159265358979323846F);
  EXPECT_NEAR(track.heading_deg, expected_heading, 8.0F);
  EXPECT_GE(track.acceleration_norm, 0.0F);
  EXPECT_LE(track.acceleration_norm, 50.0F);
  EXPECT_NEAR(track.age_seconds, 3.996, 0.01);
  EXPECT_EQ(track.trajectory.size(), static_cast<std::size_t>(kFrames));
  EXPECT_EQ(track.trajectory.back().ts_mono_ms, 12 * 333);
  EXPECT_NEAR(track.box.center_x(), last_cx, 0.03F);
  EXPECT_NEAR(track.anchor_y, last_cy + 0.1F, 0.03F);
  EXPECT_GT(track.confidence_ema, 0.85F);
  EXPECT_EQ(tracker.total_confirmed(), 1U);

  tracker.update({}, 13 * 333);
  const auto after = tracker.tracks();
  ASSERT_EQ(after.size(), 1U);
  EXPECT_EQ(after[0].state, TrackState::lost);
  EXPECT_EQ(after[0].misses, 1U);
  EXPECT_EQ(after[0].id, 1U);
}

TEST(TrackerTest, RecoversAfterOcclusionWithinMaxLostAndDropsBeyond) {
  Tracker tracker(default_options(), {});
  const Detection det = make_detection(0, "person", 0.9F, 0.5F, 0.4F);
  tracker.update({det}, 0);
  tracker.update({det}, 333);
  tracker.update({det}, 666);
  ASSERT_EQ(tracker.tracks().size(), 1U);
  ASSERT_EQ(tracker.tracks()[0].state, TrackState::confirmed);

  tracker.update({}, 766);
  ASSERT_EQ(tracker.tracks().size(), 1U);
  EXPECT_EQ(tracker.tracks()[0].state, TrackState::lost);

  tracker.update({det}, 1666);  // 1000 ms gap <= max_lost_seconds (2 s)
  const auto recovered = tracker.tracks();
  ASSERT_EQ(recovered.size(), 1U);
  EXPECT_EQ(recovered[0].id, 1U);
  EXPECT_EQ(recovered[0].state, TrackState::confirmed);
  EXPECT_EQ(recovered[0].misses, 0U);

  Tracker expiring(default_options(), {});
  expiring.update({det}, 0);
  expiring.update({det}, 333);
  expiring.update({det}, 666);
  expiring.update({}, 766);
  expiring.update({det}, 2800);  // 2134 ms since last match > max_lost
  const auto tracks = expiring.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  EXPECT_EQ(tracks[0].id, 2U);
  EXPECT_EQ(tracks[0].state, TrackState::tentative);
  EXPECT_EQ(tracks[0].hits, 1U);
}

TEST(TrackerTest, ClassSwapPenaltyKeepsIdentityAcrossCrossing) {
  Tracker tracker(default_options(), {});
  const float dt_s = 1.0F / 3.0F;
  float person_x = 0.30F;
  float truck_x = 0.70F;
  for (int i = 0; i < 12; ++i) {
    const auto now = static_cast<std::int64_t>(i) * 333;
    tracker.update({make_detection(0, "person", 0.9F, person_x, 0.4F),
                    make_detection(7, "truck", 0.9F, truck_x, 0.4F)},
                   now);
    person_x += 0.12F * dt_s;
    truck_x -= 0.12F * dt_s;
  }
  const auto tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 2U);
  const Track* person = find_track(tracks, 1U);
  const Track* truck = find_track(tracks, 2U);
  ASSERT_NE(person, nullptr);
  ASSERT_NE(truck, nullptr);
  EXPECT_EQ(person->class_name, "person");
  EXPECT_EQ(person->class_id, 0);
  EXPECT_EQ(truck->class_name, "truck");
  EXPECT_EQ(truck->class_id, 7);
  EXPECT_EQ(person->state, TrackState::confirmed);
  EXPECT_EQ(truck->state, TrackState::confirmed);
  EXPECT_GT(person->velocity_x, 0.05F);
  EXPECT_LT(truck->velocity_x, -0.05F);
  EXPECT_GT(person->box.center_x(), 0.6F);
  EXPECT_LT(truck->box.center_x(), 0.4F);
}

TEST(TrackerTest, LowScoreDetectionsRecoverUnmatchedTracks) {
  Tracker tracker(default_options(), {});
  const Detection strong = make_detection(0, "person", 0.9F, 0.5F, 0.4F);
  tracker.update({strong}, 0);
  tracker.update({strong}, 333);
  tracker.update({strong}, 666);
  ASSERT_EQ(tracker.tracks()[0].state, TrackState::confirmed);

  const Detection weak = make_detection(0, "person", 0.25F, 0.5F, 0.4F);
  tracker.update({weak}, 1000);
  const auto tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  EXPECT_EQ(tracks[0].id, 1U);
  EXPECT_EQ(tracks[0].state, TrackState::confirmed);
  EXPECT_EQ(tracks[0].hits, 4U);
  EXPECT_EQ(tracks[0].misses, 0U);
}

TEST(TrackerTest, StationaryAccumulatorContinuesAcrossIntermittentDetections) {
  Tracker tracker(default_options(), {});
  const Detection det = make_detection(0, "person", 0.9F, 0.5F, 0.4F);
  tracker.update({det}, 0);
  tracker.update({det}, 333);
  tracker.update({det}, 666);
  ASSERT_EQ(tracker.tracks()[0].state, TrackState::confirmed);
  const double stationary_before = tracker.tracks()[0].stationary_seconds;

  tracker.update({det}, 1000);
  tracker.update({}, 1333);   // missed frame (LOST) must not reset the accumulator
  tracker.update({det}, 1666);
  tracker.update({}, 2000);
  tracker.update({det}, 2333);

  const auto tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  EXPECT_EQ(tracks[0].id, 1U);
  EXPECT_EQ(tracks[0].state, TrackState::confirmed);
  EXPECT_GT(tracks[0].stationary_seconds, stationary_before);
  EXPECT_GE(tracks[0].stationary_seconds, 2.3);
  EXPECT_NEAR(tracks[0].speed_norm, 0.0F, 0.01F);
  EXPECT_EQ(tracks[0].trajectory.back().ts_mono_ms, 2333);
}

TEST(TrackerTest, ClassMajorityVoteRequiresConsistentChange) {
  TrackerOptions options = default_options();
  options.class_vote_memory = 10;
  Tracker tracker(options, {});
  std::int64_t now = 0;
  for (int i = 0; i < 3; ++i, now += 333) {
    tracker.update({make_detection(0, "person", 0.9F, 0.5F, 0.4F)}, now);
  }
  for (int i = 0; i < 2; ++i, now += 333) {
    tracker.update({make_detection(2, "car", 0.9F, 0.5F, 0.4F)}, now);
  }
  auto tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  EXPECT_EQ(tracks[0].class_id, 0);
  EXPECT_EQ(tracks[0].class_name, "person");

  for (int i = 0; i < 4; ++i, now += 333) {
    tracker.update({make_detection(2, "car", 0.9F, 0.5F, 0.4F)}, now);
  }
  tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  EXPECT_EQ(tracks[0].class_id, 2);
  EXPECT_EQ(tracks[0].class_name, "car");
}

TEST(TrackerTest, TracksZoneDwellEntryExitAndMax) {
  const std::vector<ZoneDefinition> zones{
      ZoneDefinition{"bay", Polygon{{0.21F, 0.2F}, {0.34F, 0.2F}, {0.34F, 0.9F}, {0.21F, 0.9F}}}};
  Tracker tracker(default_options(), zones);
  const std::int64_t times[12] = {0,    333,  666,  999,  1332, 1665,
                                  1998, 2331, 2664, 2997, 3330, 3663};
  float cx = 0.10F;
  for (int i = 0; i < 11; ++i) {
    tracker.update({make_detection(0, "person", 0.9F, cx, 0.4F)}, times[i]);
    const auto tracks = tracker.tracks();
    ASSERT_EQ(tracks.size(), 1U) << "frame " << i;
    ASSERT_EQ(tracks[0].id, 1U);
    const auto& dwell = tracks[0].zone_dwell.at("bay");
    if (i < 5 || i == 10) {
      EXPECT_FALSE(dwell.inside) << "frame " << i;
      EXPECT_DOUBLE_EQ(dwell.dwell_seconds, 0.0);
    } else if (i == 5) {
      EXPECT_TRUE(dwell.inside);
      EXPECT_DOUBLE_EQ(dwell.dwell_seconds, 0.0);
    } else {
      EXPECT_TRUE(dwell.inside) << "frame " << i;
      EXPECT_NEAR(dwell.dwell_seconds, (static_cast<double>(times[i] - times[5])) / 1000.0, 1e-6);
    }
    cx += 0.025F;
  }
  auto tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  EXPECT_EQ(tracks[0].id, 1U);
  EXPECT_EQ(tracks[0].state, TrackState::confirmed);
  const auto& exited = tracks[0].zone_dwell.at("bay");
  EXPECT_FALSE(exited.inside);
  EXPECT_DOUBLE_EQ(exited.dwell_seconds, 0.0);
  EXPECT_NEAR(exited.max_dwell_seconds, (static_cast<double>(times[9] - times[5])) / 1000.0, 1e-6);

  tracker.update({make_detection(0, "person", 0.9F, cx, 0.4F)}, times[11]);
  tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 1U);
  EXPECT_EQ(tracks[0].id, 1U);
  const auto& outside = tracks[0].zone_dwell.at("bay");
  EXPECT_FALSE(outside.inside);
  EXPECT_DOUBLE_EQ(outside.dwell_seconds, 0.0);
  EXPECT_NEAR(outside.max_dwell_seconds, (static_cast<double>(times[9] - times[5])) / 1000.0, 1e-6);
}

TEST(TrackerTest, GreedyFallbackHandlesMultipleObjects) {
  TrackerOptions options = default_options();
  options.max_hungarian_size = 1;
  Tracker tracker(options, {});
  for (int i = 0; i < 4; ++i) {
    const auto now = static_cast<std::int64_t>(i) * 333;
    tracker.update({make_detection(0, "person", 0.9F, 0.2F + 0.02F * static_cast<float>(i), 0.4F),
                    make_detection(2, "car", 0.9F, 0.8F - 0.02F * static_cast<float>(i), 0.4F)},
                   now);
  }
  const auto tracks = tracker.tracks();
  ASSERT_EQ(tracks.size(), 2U);
  EXPECT_EQ(tracks[0].state, TrackState::confirmed);
  EXPECT_EQ(tracks[1].state, TrackState::confirmed);
  EXPECT_EQ(tracks[0].class_name, "person");
  EXPECT_EQ(tracks[1].class_name, "car");
  EXPECT_EQ(tracks[0].id, 1U);
  EXPECT_EQ(tracks[1].id, 2U);
  EXPECT_LT(tracks[0].box.center_x(), 0.4F);
  EXPECT_GT(tracks[1].box.center_x(), 0.6F);
}

TEST(TrackerTest, ValidatesOptionsResetsAndStateNames) {
  auto bad = default_options();
  bad.min_hits_to_confirm = 0;
  EXPECT_THROW(Tracker{bad}, std::invalid_argument);

  bad = default_options();
  bad.iou_match_threshold = 1.5F;
  EXPECT_THROW(Tracker{bad}, std::invalid_argument);

  bad = default_options();
  bad.confirm_window_seconds = 0.0;
  EXPECT_THROW(Tracker{bad}, std::invalid_argument);

  bad = default_options();
  bad.velocity_ema_alpha = 0.0;
  EXPECT_THROW(Tracker{bad}, std::invalid_argument);

  bad = default_options();
  bad.kalman_q = 0.0F;
  EXPECT_THROW(Tracker{bad}, std::invalid_argument);

  bad = default_options();
  bad.low_score_threshold = 0.8F;
  EXPECT_THROW(Tracker{bad}, std::invalid_argument);

  EXPECT_EQ(to_string(TrackState::tentative), "tentative");
  EXPECT_EQ(to_string(TrackState::confirmed), "confirmed");
  EXPECT_EQ(to_string(TrackState::lost), "lost");
  EXPECT_EQ(to_string(TrackState::removed), "removed");

  Tracker tracker(default_options(), {});
  tracker.update({make_detection(0, "person", 0.9F, 0.5F, 0.4F)}, 0);
  EXPECT_EQ(tracker.tracks().size(), 1U);
  tracker.reset();
  EXPECT_TRUE(tracker.tracks().empty());
  EXPECT_EQ(tracker.total_confirmed(), 0U);
  tracker.update({make_detection(0, "person", 0.9F, 0.5F, 0.4F)}, 0);
  ASSERT_EQ(tracker.tracks().size(), 1U);
  EXPECT_EQ(tracker.tracks()[0].id, 1U);
}
