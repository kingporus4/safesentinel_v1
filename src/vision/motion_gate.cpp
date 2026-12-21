#include "vision/motion_gate.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include <opencv2/imgproc.hpp>

namespace sentinel::vision {
namespace {

std::int64_t seconds_to_ms(double seconds) {
  return static_cast<std::int64_t>(std::llround(seconds * 1000.0));
}

void validate_options(const MotionGateOptions& options) {
  if (options.scale_width < 64 || options.scale_width > 1920) {
    throw std::invalid_argument("MotionGate scale_width must be in 64..1920");
  }
  if (options.pixel_delta_threshold < 1 || options.pixel_delta_threshold > 255) {
    throw std::invalid_argument("MotionGate pixel_delta_threshold must be in 1..255");
  }
  if (!(options.min_changed_ratio >= 0.0 && options.min_changed_ratio <= 1.0) ||
      !(options.min_blob_area_ratio >= 0.0 && options.min_blob_area_ratio <= 1.0)) {
    throw std::invalid_argument("MotionGate min ratios must be in [0, 1]");
  }
  if (options.active_hold_seconds < 0.0 || options.heartbeat_seconds < 0.1) {
    throw std::invalid_argument("MotionGate hold/heartbeat durations are out of range");
  }
  if (!(options.lighting_change_ratio >= 0.0 && options.lighting_change_ratio <= 1.0) ||
      options.lighting_cooldown_ms < 0) {
    throw std::invalid_argument("MotionGate lighting options are out of range");
  }
  if (!(options.background_alpha > 0.0 && options.background_alpha < 1.0)) {
    throw std::invalid_argument("MotionGate background_alpha must be in (0, 1)");
  }
  if (options.zone_margin_px < 0) {
    throw std::invalid_argument("MotionGate zone_margin_px must be non-negative");
  }
}

}  // namespace

std::string_view gate_reason_name(GateReason reason) noexcept {
  switch (reason) {
    case GateReason::disabled:
      return "disabled";
    case GateReason::warm_start:
      return "warm_start";
    case GateReason::motion:
      return "motion";
    case GateReason::active_hold:
      return "active_hold";
    case GateReason::heartbeat:
      return "heartbeat";
    case GateReason::lighting_change:
      return "lighting_change";
    case GateReason::idle:
      return "idle";
  }
  return "unknown";
}

MotionGate::MotionGate(MotionGateOptions options, std::vector<geom::Polygon> zones)
    : options_(options), zones_(std::move(zones)) {
  validate_options(options_);
  kernel_ = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
}

void MotionGate::reset() {
  initialized_ = false;
  gate_size_ = cv::Size();
  background_.release();
  scope_mask_.release();
  gray_.release();
  diff_.release();
  binary_.release();
  gray_u8_.release();
  hold_until_mono_ms_ = 0;
  last_detect_mono_ms_ = 0;
  last_lighting_change_mono_ms_ = 0;
  lighting_events_ = 0;
}

void MotionGate::build_scope_mask() {
  if (options_.scope_all) {
    scope_mask_ = cv::Mat(gate_size_.height, gate_size_.width, CV_8U, cv::Scalar::all(255));
    return;
  }
  scope_mask_ = geom::rasterize_union_mask(gate_size_.width, gate_size_.height, zones_,
                                           options_.zone_margin_px);
}

void MotionGate::initialize_state(const cv::Mat& gray, std::int64_t now_mono_ms) {
  gate_size_ = gray.size();
  gray.copyTo(background_);
  build_scope_mask();
  initialized_ = true;
  hold_until_mono_ms_ = 0;
  last_detect_mono_ms_ = now_mono_ms;
  last_lighting_change_mono_ms_ = 0;
}

GateDecision MotionGate::evaluate(const cv::Mat& bgr, std::int64_t now_mono_ms) {
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    throw std::invalid_argument("MotionGate requires a non-empty CV_8UC3 frame");
  }
  GateDecision decision;
  if (!options_.enabled) {
    decision.run_detector = true;
    decision.reason = GateReason::disabled;
    return decision;
  }

  // 1. Downscale grayscale to the gate resolution.
  cv::cvtColor(bgr, gray_u8_, cv::COLOR_BGR2GRAY);
  const int gate_w = options_.scale_width;
  const int gate_h = std::max(
      1, static_cast<int>(std::lround(static_cast<double>(bgr.rows) * gate_w / bgr.cols)));
  if (gray_u8_.cols != gate_w || gray_u8_.rows != gate_h) {
    cv::resize(gray_u8_, gray_u8_, cv::Size(gate_w, gate_h), 0.0, 0.0, cv::INTER_AREA);
  }
  gray_u8_.convertTo(gray_, CV_32F);

  if (!initialized_ || gate_size_ != gray_.size()) {
    initialize_state(gray_, now_mono_ms);
    decision.run_detector = true;
    decision.reason = GateReason::warm_start;
    return decision;
  }

  const int mask_area = cv::countNonZero(scope_mask_);
  const std::int64_t hold_ms = seconds_to_ms(options_.active_hold_seconds);
  const std::int64_t heartbeat_ms = seconds_to_ms(options_.heartbeat_seconds);
  const auto heartbeat_due = [&] { return now_mono_ms - last_detect_mono_ms_ >= heartbeat_ms; };

  // 2. Global illumination shift: refresh the background and stay suppressed
  //    for lighting_cooldown_ms unless the heartbeat is due.
  cv::subtract(gray_, background_, diff_);
  double mean_delta = 0.0;
  if (mask_area > 0) {
    mean_delta = cv::mean(diff_, scope_mask_)[0] / 255.0;
  }
  if (mask_area > 0 && std::abs(mean_delta) > options_.lighting_change_ratio) {
    gray_.copyTo(background_);
    last_lighting_change_mono_ms_ = now_mono_ms;
    ++lighting_events_;
    decision.lighting_change = true;
    if (heartbeat_due()) {
      decision.run_detector = true;
      decision.reason = GateReason::heartbeat;
      last_detect_mono_ms_ = now_mono_ms;
    } else {
      decision.run_detector = false;
      decision.reason = GateReason::lighting_change;
    }
    return decision;
  }

  // 3. Motion detection restricted to the scope mask.
  cv::absdiff(gray_, background_, diff_);
  cv::threshold(diff_, diff_, static_cast<double>(options_.pixel_delta_threshold), 255.0,
                cv::THRESH_BINARY);
  diff_.convertTo(binary_, CV_8U);
  cv::morphologyEx(binary_, binary_, cv::MORPH_OPEN, kernel_);
  cv::bitwise_and(binary_, scope_mask_, binary_);

  double changed_ratio = 0.0;
  double largest_blob_ratio = 0.0;
  if (mask_area > 0) {
    changed_ratio = static_cast<double>(cv::countNonZero(binary_)) / static_cast<double>(mask_area);
    cv::Mat labels;
    cv::Mat stats;
    cv::Mat centroids;
    const int components =
        cv::connectedComponentsWithStats(binary_, labels, stats, centroids, 8, CV_32S);
    int largest_area = 0;
    for (int label = 1; label < components; ++label) {
      largest_area = std::max(largest_area, stats.at<int>(label, cv::CC_STAT_AREA));
    }
    largest_blob_ratio = static_cast<double>(largest_area) / static_cast<double>(mask_area);
  }
  decision.changed_ratio = changed_ratio;
  decision.largest_blob_ratio = largest_blob_ratio;

  const bool in_lighting_cooldown =
      last_lighting_change_mono_ms_ > 0 &&
      now_mono_ms - last_lighting_change_mono_ms_ < options_.lighting_cooldown_ms;
  const bool motion =
      !in_lighting_cooldown && mask_area > 0 &&
      (changed_ratio >= options_.min_changed_ratio ||
       largest_blob_ratio >= options_.min_blob_area_ratio);

  if (motion) {
    hold_until_mono_ms_ = std::max(hold_until_mono_ms_, now_mono_ms + hold_ms);
  } else if (now_mono_ms > hold_until_mono_ms_ && !in_lighting_cooldown) {
    // Slow background adaptation while idle; paused during active hold so a
    // stationary object is not absorbed before the detector sees it.
    cv::addWeighted(background_, 1.0 - options_.background_alpha, gray_,
                    options_.background_alpha, 0.0, background_);
  }

  const bool held = hold_until_mono_ms_ > 0 && now_mono_ms <= hold_until_mono_ms_;
  const bool heartbeat = heartbeat_due();
  if (motion) {
    decision.run_detector = true;
    decision.reason = GateReason::motion;
  } else if (held) {
    decision.run_detector = true;
    decision.reason = GateReason::active_hold;
  } else if (heartbeat) {
    decision.run_detector = true;
    decision.reason = GateReason::heartbeat;
  } else {
    decision.run_detector = false;
    decision.reason = in_lighting_cooldown ? GateReason::lighting_change : GateReason::idle;
  }
  if (decision.run_detector) {
    last_detect_mono_ms_ = now_mono_ms;
  }
  return decision;
}

}  // namespace sentinel::vision
