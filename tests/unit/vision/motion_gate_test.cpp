#include "vision/motion_gate.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include "geom/polygon.hpp"

using sentinel::geom::Polygon;
using sentinel::vision::GateDecision;
using sentinel::vision::GateReason;
using sentinel::vision::gate_reason_name;
using sentinel::vision::MotionGate;
using sentinel::vision::MotionGateOptions;

namespace {

MotionGateOptions fast_options() {
  MotionGateOptions options;
  options.scope_all = true;
  options.scale_width = 160;
  options.heartbeat_seconds = 1.0;
  options.active_hold_seconds = 2.0;
  options.lighting_cooldown_ms = 1500;
  options.zone_margin_px = 0;
  return options;
}

cv::Mat flat(int gray) { return cv::Mat(180, 320, CV_8UC3, cv::Scalar(gray, gray, gray)); }

cv::Mat with_rect(int x, int y, int w, int h, int background = 40, int foreground = 230) {
  cv::Mat frame(180, 320, CV_8UC3, cv::Scalar(background, background, background));
  cv::rectangle(frame, cv::Rect(x, y, w, h), cv::Scalar(foreground, foreground, foreground),
                cv::FILLED);
  return frame;
}

}  // namespace

TEST(MotionGateTest, WarmStartThenIdleUntilHeartbeat) {
  MotionGate gate(fast_options());
  const cv::Mat dark = flat(40);

  GateDecision decision = gate.evaluate(dark, 0);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::warm_start);
  EXPECT_TRUE(gate.initialized());
  EXPECT_DOUBLE_EQ(decision.changed_ratio, 0.0);

  decision = gate.evaluate(dark, 100);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::idle);
  EXPECT_DOUBLE_EQ(decision.changed_ratio, 0.0);
  EXPECT_DOUBLE_EQ(decision.largest_blob_ratio, 0.0);

  EXPECT_FALSE(gate.evaluate(dark, 500).run_detector);
  EXPECT_FALSE(gate.evaluate(dark, 999).run_detector);

  decision = gate.evaluate(dark, 1000);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::heartbeat);
  EXPECT_DOUBLE_EQ(decision.changed_ratio, 0.0);

  EXPECT_FALSE(gate.evaluate(dark, 1100).run_detector);
}

TEST(MotionGateTest, MotionTriggersAndKeepsTriggeringForStationaryObject) {
  MotionGate gate(fast_options());
  gate.evaluate(flat(40), 0);
  const cv::Mat moved = with_rect(40, 60, 80, 50);

  GateDecision decision = gate.evaluate(moved, 100);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::motion);
  EXPECT_GT(decision.changed_ratio, 0.05);
  EXPECT_GT(decision.largest_blob_ratio, 0.05);
  EXPECT_LE(decision.largest_blob_ratio, decision.changed_ratio + 1e-9);

  // Background adaptation pauses during the hold, so the standing object keeps
  // producing motion instead of being absorbed.
  for (std::int64_t time_ms = 200; time_ms <= 1500; time_ms += 100) {
    decision = gate.evaluate(moved, time_ms);
    EXPECT_TRUE(decision.run_detector) << time_ms;
    EXPECT_EQ(decision.reason, GateReason::motion) << time_ms;
  }
}

TEST(MotionGateTest, ActiveHoldCoversFramesAfterMotionStops) {
  MotionGate gate(fast_options());
  const cv::Mat dark = flat(40);
  const cv::Mat moved = with_rect(40, 60, 80, 50);
  gate.evaluate(dark, 0);
  ASSERT_EQ(gate.evaluate(moved, 100).reason, GateReason::motion);  // hold until 2100

  GateDecision decision = gate.evaluate(dark, 200);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::active_hold);
  EXPECT_DOUBLE_EQ(decision.changed_ratio, 0.0);

  decision = gate.evaluate(dark, 2000);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::active_hold);

  decision = gate.evaluate(dark, 2200);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::idle);

  decision = gate.evaluate(dark, 3000);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::heartbeat);
}

TEST(MotionGateTest, LightingChangeRefreshesBackgroundAndSuppressesMotion) {
  MotionGate gate(fast_options());
  const cv::Mat dark = flat(30);
  const cv::Mat bright = flat(200);
  const cv::Mat bright_moved = with_rect(40, 60, 80, 50, 200, 255);
  gate.evaluate(dark, 0);

  GateDecision decision = gate.evaluate(bright, 100);
  EXPECT_TRUE(decision.lighting_change);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::lighting_change);
  EXPECT_EQ(gate.lighting_events(), 1U);

  // Background was refreshed: the same bright frame is not a second event.
  decision = gate.evaluate(bright, 200);
  EXPECT_FALSE(decision.lighting_change);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::lighting_change);
  EXPECT_EQ(gate.lighting_events(), 1U);

  // Motion during the cooldown is measured but suppressed.
  decision = gate.evaluate(bright_moved, 300);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_FALSE(decision.lighting_change);
  EXPECT_GT(decision.changed_ratio, 0.01);

  // Heartbeat still runs inside the cooldown window.
  decision = gate.evaluate(bright_moved, 1200);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::heartbeat);

  // After the cooldown expires, motion triggers again.
  decision = gate.evaluate(bright_moved, 2000);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::motion);
}

TEST(MotionGateTest, ActiveZoneScopeRestrictsMotionToZones) {
  MotionGateOptions options = fast_options();
  options.scope_all = false;
  const std::vector<Polygon> zones{
      Polygon{{0.5F, 0.0F}, {1.0F, 0.0F}, {1.0F, 1.0F}, {0.5F, 1.0F}}};
  MotionGate gate(options, zones);
  gate.evaluate(flat(40), 0);

  GateDecision decision = gate.evaluate(with_rect(10, 40, 100, 80), 100);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_DOUBLE_EQ(decision.changed_ratio, 0.0);
  EXPECT_DOUBLE_EQ(decision.largest_blob_ratio, 0.0);
  EXPECT_EQ(decision.reason, GateReason::idle);

  decision = gate.evaluate(with_rect(230, 40, 70, 80), 200);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::motion);
  EXPECT_GT(decision.changed_ratio, 0.05);
}

TEST(MotionGateTest, EmptyZoneScopeNeverTriggersMotionButHeartbeatRuns) {
  MotionGateOptions options = fast_options();
  options.scope_all = false;
  MotionGate gate(options, {});
  const cv::Mat dark = flat(40);
  const cv::Mat moved = with_rect(40, 60, 80, 50);
  EXPECT_EQ(gate.evaluate(dark, 0).reason, GateReason::warm_start);

  GateDecision decision = gate.evaluate(moved, 100);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_DOUBLE_EQ(decision.changed_ratio, 0.0);

  decision = gate.evaluate(moved, 1000);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::heartbeat);
}

TEST(MotionGateTest, MorphologyOpenRemovesSpeckle) {
  MotionGate gate(fast_options());
  gate.evaluate(flat(40), 0);
  const cv::Mat speckle = with_rect(50, 50, 2, 2);
  const GateDecision decision = gate.evaluate(speckle, 100);
  EXPECT_FALSE(decision.run_detector);
  EXPECT_LT(decision.changed_ratio, 0.0025);
  EXPECT_LT(decision.largest_blob_ratio, 0.0015);
}

TEST(MotionGateTest, DisabledGateAlwaysRequestsDetection) {
  MotionGateOptions options = fast_options();
  options.enabled = false;
  MotionGate gate(options);
  const GateDecision decision = gate.evaluate(flat(40), 0);
  EXPECT_TRUE(decision.run_detector);
  EXPECT_EQ(decision.reason, GateReason::disabled);
  EXPECT_FALSE(gate.initialized());
  EXPECT_EQ(gate_reason_name(GateReason::disabled), "disabled");
  EXPECT_EQ(gate_reason_name(GateReason::motion), "motion");
}

TEST(MotionGateTest, ResetReinitializesState) {
  MotionGate gate(fast_options());
  gate.evaluate(flat(30), 0);
  gate.evaluate(flat(200), 100);
  EXPECT_EQ(gate.lighting_events(), 1U);
  gate.reset();
  EXPECT_FALSE(gate.initialized());
  EXPECT_EQ(gate.lighting_events(), 0U);
  const GateDecision decision = gate.evaluate(flat(30), 200);
  EXPECT_EQ(decision.reason, GateReason::warm_start);
  EXPECT_TRUE(decision.run_detector);
}

TEST(MotionGateTest, ValidatesOptionsAndFrameType) {
  MotionGateOptions bad = fast_options();
  bad.scale_width = 10;
  EXPECT_THROW(MotionGate{bad}, std::invalid_argument);

  bad = fast_options();
  bad.background_alpha = 0.0;
  EXPECT_THROW(MotionGate{bad}, std::invalid_argument);

  bad = fast_options();
  bad.heartbeat_seconds = 0.0;
  EXPECT_THROW(MotionGate{bad}, std::invalid_argument);

  bad = fast_options();
  bad.lighting_change_ratio = 2.0;
  EXPECT_THROW(MotionGate{bad}, std::invalid_argument);

  bad = fast_options();
  bad.zone_margin_px = -1;
  EXPECT_THROW(MotionGate{bad}, std::invalid_argument);

  MotionGate gate(fast_options());
  EXPECT_THROW((void)gate.evaluate(cv::Mat(10, 10, CV_8UC1), 0), std::invalid_argument);
  EXPECT_THROW((void)gate.evaluate(cv::Mat{}, 0), std::invalid_argument);
}
