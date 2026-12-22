#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "app/vision_config.hpp"
#include "baseline/baseline_aggregator.hpp"
#include "core/metrics.hpp"
#include "rules/rule_engine.hpp"
#include "track/tracker.hpp"
#include "vision/motion_gate.hpp"
#include "vision/privacy_mask.hpp"

namespace sentinel::baseline {
class BaselineService;
}

namespace sentinel::app {

struct PipelineStats {
  std::uint64_t frames_analyzed = 0;
  std::uint64_t detector_runs = 0;
  std::uint64_t gate_skips = 0;
  std::uint64_t detections_total = 0;
};

// Shared per-camera analysis pipeline used by both `--simulate-video` and the
// long-running `run` supervisor: privacy masks (analysis stage) -> motion gate
// -> tracker -> rule engine -> rule events. Detection itself is executed by
// the caller (synchronously for simulation, through InferenceService in run).
// One instance per camera; not thread-safe.
class CameraPipeline {
 public:
  explicit CameraPipeline(std::shared_ptr<const VisionPipelineConfig> config,
                          core::MetricsRegistry* metrics = nullptr,
                          baseline::BaselineService* baseline_service = nullptr);

  struct PreparedFrame {
    vision::GateDecision decision;
    cv::Mat analysis;  // masked copy when analysis masks apply; aliases bgr otherwise
  };

  // Applies analysis-stage privacy masks and evaluates the motion gate for one
  // sampled analysis frame at monotonic `timeline_ms`.
  PreparedFrame prepare(const cv::Mat& bgr, std::int64_t timeline_ms);

  // Feeds decoded detections for an analysis frame at its timeline timestamp
  // (updates the tracker).
  void apply_detections(const std::vector<vision::Detection>& detections,
                        std::int64_t timeline_ms);

  // Evaluates the rule engine on the current track snapshot and returns
  // confirmed / updated / closed events.
  std::vector<rules::RuleEvent> evaluate_rules(std::int64_t timeline_ms,
                                               std::int64_t wall_utc_ms);

  // Closes active events at shutdown.
  std::vector<rules::RuleEvent> finish(std::int64_t timeline_ms, std::int64_t wall_utc_ms);

  [[nodiscard]] const vision::MotionGate& motion_gate() const noexcept { return *gate_; }
  [[nodiscard]] const track::Tracker& tracker() const noexcept { return *tracker_; }
  [[nodiscard]] const rules::RuleEngine& rule_engine() const noexcept { return *rule_engine_; }
  [[nodiscard]] const PipelineStats& stats() const noexcept { return stats_; }
  [[nodiscard]] const VisionPipelineConfig& config() const noexcept { return *config_; }

 private:
  std::shared_ptr<const VisionPipelineConfig> config_;
  core::MetricsRegistry* metrics_ = nullptr;
  std::unique_ptr<vision::MotionGate> gate_;
  std::unique_ptr<track::Tracker> tracker_;
  std::unique_ptr<rules::RuleEngine> rule_engine_;
  baseline::BaselineService* baseline_service_ = nullptr;
  std::unique_ptr<baseline::BaselineAggregator> baseline_aggregator_;
  std::vector<rules::BaselineEvaluation> latest_baselines_;
  PipelineStats stats_;
};

}  // namespace sentinel::app
