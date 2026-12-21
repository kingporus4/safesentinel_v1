#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "geom/polygon.hpp"

namespace sentinel::vision {

// Motion gate configuration (Section 6.3 / 8.3; defaults mirror the config schema).
struct MotionGateOptions {
  bool enabled = true;
  bool scope_all = false;  // motion_gate.scope: "active_zones" vs "all"
  int scale_width = 320;
  int pixel_delta_threshold = 18;
  double min_changed_ratio = 0.0025;
  double min_blob_area_ratio = 0.0015;
  double active_hold_seconds = 6.0;
  double heartbeat_seconds = 5.0;
  double lighting_change_ratio = 0.45;
  int lighting_cooldown_ms = 1500;
  double background_alpha = 0.02;
  int zone_margin_px = 4;  // dilation of the zone union mask in gate pixels
};

enum class GateReason {
  disabled,
  warm_start,
  motion,
  active_hold,
  heartbeat,
  lighting_change,
  idle,
};

std::string_view gate_reason_name(GateReason reason) noexcept;

struct GateDecision {
  bool run_detector = false;
  GateReason reason = GateReason::idle;
  double changed_ratio = 0.0;
  double largest_blob_ratio = 0.0;
  bool lighting_change = false;
};

// Motion gate: decides whether the detector runs for a sampled analysis frame
// (downscale, adaptive background, absdiff + threshold + 3x3 open, zone scope
// mask, changed/blob ratios, active hold, heartbeat and lighting-change
// suppression). One instance per camera; not thread-safe.
class MotionGate {
 public:
  explicit MotionGate(MotionGateOptions options = {}, std::vector<geom::Polygon> zones = {});

  // `bgr` must be a CV_8UC3 analysis frame; `now_mono_ms` is a monotonic
  // timestamp. Frames are expected at the analysis cadence.
  GateDecision evaluate(const cv::Mat& bgr, std::int64_t now_mono_ms);

  void reset();
  [[nodiscard]] std::uint64_t lighting_events() const noexcept { return lighting_events_; }
  [[nodiscard]] bool initialized() const noexcept { return initialized_; }
  [[nodiscard]] const MotionGateOptions& options() const noexcept { return options_; }

 private:
  void initialize_state(const cv::Mat& gray, std::int64_t now_mono_ms);
  void build_scope_mask();

  MotionGateOptions options_;
  std::vector<geom::Polygon> zones_;
  bool initialized_ = false;
  cv::Size gate_size_;
  cv::Mat background_;   // CV_32F gate gray background
  cv::Mat scope_mask_;   // CV_8U, 255 inside scope
  cv::Mat gray_;         // scratch CV_32F gate gray
  cv::Mat diff_;         // scratch CV_32F
  cv::Mat binary_;       // scratch CV_8U
  cv::Mat gray_u8_;      // scratch downscaled CV_8U
  cv::Mat kernel_;       // 3x3 open kernel
  std::int64_t hold_until_mono_ms_ = 0;
  std::int64_t last_detect_mono_ms_ = 0;
  std::int64_t last_lighting_change_mono_ms_ = 0;
  std::uint64_t lighting_events_ = 0;
};

}  // namespace sentinel::vision
