#include "app/camera_pipeline.hpp"

#include <utility>

#include "baseline/baseline_service.hpp"

namespace sentinel::app {

CameraPipeline::CameraPipeline(std::shared_ptr<const VisionPipelineConfig> config,
                               core::MetricsRegistry* metrics,
                               baseline::BaselineService* baseline_service)
    : config_(std::move(config)),
      metrics_(metrics),
      baseline_service_(baseline_service) {
  const VisionPipelineConfig& cfg = *config_;
  gate_ =
      std::make_unique<vision::MotionGate>(cfg.motion_gate, cfg.zone_polygons);
  tracker_ = std::make_unique<track::Tracker>(cfg.tracker, cfg.zones);
  rules::RuleEngineOptions engine_options;
  engine_options.camera_id = cfg.camera_id;
  engine_options.analysis_fps = cfg.analysis_fps;
  engine_options.event_id_factory = cfg.event_id_factory;
  rule_engine_ = std::make_unique<rules::RuleEngine>(
      std::move(engine_options), cfg.rule_set.rules, cfg.rule_set.zones,
      cfg.rule_set.schedules, cfg.rule_set.homography);
  if (baseline_service_ != nullptr && cfg.baseline.config.enabled) {
    baseline_aggregator_ = std::make_unique<baseline::BaselineAggregator>(cfg.baseline);
  }
}

CameraPipeline::PreparedFrame CameraPipeline::prepare(const cv::Mat& bgr,
                                                      std::int64_t timeline_ms) {
  PreparedFrame prepared;
  bool needs_mask = false;
  for (const vision::PrivacyMaskDefinition& mask : config_->privacy_masks) {
    if (mask.exclude_from_analysis && mask.polygon.size() >= 3) {
      needs_mask = true;
      break;
    }
  }
  prepared.analysis =
      needs_mask ? vision::privacy_masked_copy(bgr, config_->privacy_masks,
                                               vision::PrivacyMaskStage::analysis)
                 : bgr;
  prepared.decision = gate_->evaluate(prepared.analysis, timeline_ms);
  ++stats_.frames_analyzed;
  if (prepared.decision.run_detector) {
    ++stats_.detector_runs;
  } else {
    ++stats_.gate_skips;
  }
  return prepared;
}

void CameraPipeline::apply_detections(const std::vector<vision::Detection>& detections,
                                      std::int64_t timeline_ms) {
  tracker_->update(detections, timeline_ms);
  stats_.detections_total += detections.size();
}

std::vector<rules::RuleEvent> CameraPipeline::evaluate_rules(std::int64_t timeline_ms,
                                                             std::int64_t wall_utc_ms) {
  rules::RuleFrameInput input;
  input.now_mono_ms = timeline_ms;
  input.now_utc_ms = wall_utc_ms;
  input.tracks = tracker_->tracks();
  bool boundary = false;
  if (baseline_aggregator_ != nullptr && baseline_service_ != nullptr) {
    const std::vector<baseline::BaselineWindowObservation> observations =
        baseline_aggregator_->update(input.tracks, wall_utc_ms);
    if (!observations.empty()) {
      latest_baselines_ =
          baseline_service_->commit_windows(observations, wall_utc_ms);
      boundary = true;
    }
  }
  for (rules::BaselineEvaluation& evaluation : latest_baselines_) {
    evaluation.at_boundary = boundary;
  }
  input.baselines = latest_baselines_;
  std::vector<rules::RuleEvent> events = rule_engine_->process(input);
  if (metrics_ != nullptr) {
    const core::MetricLabels labels{{"camera_id", config_->camera_id}};
    for (const rules::RuleEvent& event : events) {
      if (event.kind == rules::RuleEventKind::confirmed) {
        metrics_->increment("events_confirmed_total", labels, 1);
      }
    }
    metrics_->set_gauge("tracks_active", labels,
                        static_cast<double>(input.tracks.size()));
  }
  return events;
}

std::vector<rules::RuleEvent> CameraPipeline::finish(std::int64_t timeline_ms,
                                                     std::int64_t wall_utc_ms) {
  return rule_engine_->shutdown(timeline_ms, wall_utc_ms);
}

}  // namespace sentinel::app
