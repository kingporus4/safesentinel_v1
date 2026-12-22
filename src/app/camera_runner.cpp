#include "app/camera_runner.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/camera_pipeline.hpp"
#include "app/stream_health.hpp"
#include "api/preview_hub.hpp"
#include "core/env.hpp"
#include "core/result.hpp"
#include "core/time.hpp"
#include "media/frame_sampler.hpp"
#include "media/frame_source.hpp"
#include "rules/rule_engine.hpp"
#include "verify/verification_service.hpp"

namespace sentinel::app {
namespace {

std::string default_env_lookup(std::string_view name) {
  return core::read_env(name).value_or(std::string{});
}

bool is_rtsp_url(std::string_view url) {
  return url.rfind("rtsp://", 0) == 0 || url.rfind("rtsps://", 0) == 0;
}

}  // namespace

std::string format_event_subjects_json(const std::vector<track::Track>& tracks,
                                       const rules::RuleEvent& event) {
  std::set<std::uint64_t> ids(event.track_ids.begin(), event.track_ids.end());
  for (const char* key : {"track_ids", "pair_track_ids"}) {
    const auto it = event.metrics.find(key);
    if (it == event.metrics.end() || !it->is_array()) {
      continue;
    }
    for (const auto& item : *it) {
      if (item.is_number_integer()) {
        const std::int64_t value = item.get<std::int64_t>();
        if (value > 0) {
          ids.insert(static_cast<std::uint64_t>(value));
        }
      }
    }
  }
  nlohmann::json subjects = nlohmann::json::array();
  if (!ids.empty()) {
    for (const track::Track& track : tracks) {
      if (track.state == track::TrackState::removed ||
          ids.find(track.id) == ids.end()) {
        continue;
      }
      nlohmann::json subject{{"track_id", track.id},
                             {"class", track.class_name},
                             {"class_name", track.class_name},
                             {"confidence", static_cast<double>(track.confidence_ema)},
                             {"anchor",
                              nlohmann::json::array({static_cast<double>(track.anchor_x),
                                                     static_cast<double>(track.anchor_y)})},
                             {"speed_norm", static_cast<double>(track.speed_norm)}};
      if (!event.zone_id.empty()) {
        const auto dwell_it = track.zone_dwell.find(event.zone_id);
        if (dwell_it != track.zone_dwell.end()) {
          subject["dwell_seconds"] =
              dwell_it->second.inside ? dwell_it->second.dwell_seconds
                                      : dwell_it->second.max_dwell_seconds;
          subject["inside"] = dwell_it->second.inside;
        }
      }
      subjects.push_back(std::move(subject));
    }
  }
  return subjects.dump();
}

ResolvedCameraSource resolve_camera_source(
    const CameraRuntimeConfig& camera,
    const std::function<std::string(std::string_view)>& env_lookup) {
  ResolvedCameraSource resolved;
  if (!camera.url.empty()) {
    resolved.url = camera.url;
  } else if (!camera.url_env.empty()) {
    const std::string value =
        env_lookup ? env_lookup(camera.url_env) : default_env_lookup(camera.url_env);
    if (value.empty()) {
      resolved.error = "environment variable " + camera.url_env + " is not set";
      return resolved;
    }
    resolved.url = value;
  } else {
    resolved.error = "camera '" + camera.id + "' has no stream URL configured";
    return resolved;
  }
  resolved.rtsp = is_rtsp_url(resolved.url);
  return resolved;
}

media::ProcessFfmpegOptions build_media_options(const CameraRuntimeConfig& camera,
                                                const std::string& resolved_url,
                                                const std::string& child_executable,
                                                int graceful_stop_ms) {
  media::ProcessFfmpegOptions options;
  options.input = resolved_url;
  options.rtsp = is_rtsp_url(resolved_url);
  options.rtsp_transport = camera.transport == "udp" ? "udp" : "tcp";
  options.width = camera.width;
  options.height = camera.height;
  options.stall_timeout_ms = camera.stall_timeout_ms;
  options.reconnect_backoff_ms = camera.reconnect_backoff_ms;
  options.failed_auth_retry_ms = 60000;
  options.io_timeout_ms = std::max(1000, camera.stall_timeout_ms);
  options.graceful_stop_ms = std::max(graceful_stop_ms, 0);
  options.child_executable = child_executable;
  if (!options.rtsp) {
    // Recorded-file simulation: loop and pace to stream PTS like a camera.
    options.pace_realtime = true;
    options.loop = true;
    options.reconnect_on_clean_exit = true;
  }
  return options;
}

CameraRunner::CameraRunner(CameraRuntimeConfig config, CameraRunnerOptions options,
                           core::MetricsRegistry& metrics, core::Logger& logger,
                           store::HealthRepo& health_repo)
    : config_(std::move(config)),
      options_(std::move(options)),
      metrics_(&metrics),
      logger_(&logger),
      health_repo_(&health_repo) {}

CameraRunner::~CameraRunner() {
  request_stop();
  join();
}

void CameraRunner::start() {
  if (thread_.joinable()) {
    return;
  }
  stop_requested_.store(false, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(reconfigure_mutex_);
    runner_finished_ = false;
    pending_reconfigure_.reset();
    reconfigure_request_id_ = 0;
    reconfigure_ack_id_ = 0;
  }
  thread_ = std::thread([this] { run(); });
}

void CameraRunner::reconfigure(std::shared_ptr<const VisionPipelineConfig> pipeline_config,
                               vision::InferenceService* inference_service,
                               std::string site_timezone) {
  std::unique_lock<std::mutex> lock(reconfigure_mutex_);
  if (!thread_.joinable() || runner_finished_) {
    options_.pipeline_config = std::move(pipeline_config);
    options_.inference_service = inference_service;
    options_.site_timezone = std::move(site_timezone);
    return;
  }
  PendingReconfigure pending;
  pending.pipeline_config = std::move(pipeline_config);
  pending.inference_service = inference_service;
  pending.site_timezone = std::move(site_timezone);
  pending_reconfigure_ = std::move(pending);
  const std::uint64_t request_id = ++reconfigure_request_id_;
  reconfigure_ack_cv_.wait_for(lock, std::chrono::seconds(2), [this, request_id] {
    return reconfigure_ack_id_ >= request_id || runner_finished_;
  });
}

void CameraRunner::request_stop() {
  stop_requested_.store(true, std::memory_order_relaxed);
}

void CameraRunner::join() {
  if (thread_.joinable()) {
    thread_.join();
  }
}

void CameraRunner::wait_until_stopped() {
  while (!stop_requested_.load(std::memory_order_relaxed)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

void CameraRunner::run() {
  struct FinishGuard {
    CameraRunner* self;
    ~FinishGuard() {
      {
        std::lock_guard<std::mutex> lock(self->reconfigure_mutex_);
        self->runner_finished_ = true;
      }
      self->reconfigure_ack_cv_.notify_all();
    }
  } finish_guard{this};

  StreamHealthReporterOptions reporter_options;
  reporter_options.camera_id = config_.id;
  reporter_options.health_row_interval_ms = options_.health_row_interval_ms;
  reporter_options.decode_log_interval_ms = options_.decode_log_interval_ms;
  StreamHealthReporter reporter(reporter_options, *metrics_, logger_, health_repo_);

  try {
    const ResolvedCameraSource resolved = resolve_camera_source(config_, options_.env_lookup);
    if (!resolved.error.empty()) {
      media::SourceHealth failed;
      failed.state = media::SourceState::failed;
      failed.last_error = resolved.error;
      reporter.update(failed);
      reporter.flush(failed);
      wait_until_stopped();
      return;
    }

    media::ProcessFfmpegSource source(build_media_options(
        config_, resolved.url, options_.media_child_executable, options_.graceful_stop_ms));
    if (!source.start()) {
      const media::SourceHealth failed = source.health();
      reporter.update(failed);
      reporter.flush(failed);
      wait_until_stopped();
      return;
    }

    reporter.update(source.health());
    if (options_.pipeline_config != nullptr) {
      // Phase 3 analysis loop: sampled frames -> privacy masks -> motion gate
      // -> async InferenceService -> tracker -> rule engine -> events.
      std::shared_ptr<const VisionPipelineConfig> active_config = options_.pipeline_config;
      auto pipeline = std::make_unique<CameraPipeline>(active_config, metrics_,
                                                       options_.baseline_service);
      auto sampler = std::make_unique<media::FrameSampler>(active_config->analysis_fps,
                                                           active_config->evidence_fps);
      vision::InferenceService* active_inference = options_.inference_service;
      std::string active_timezone = options_.site_timezone;
      bool inference_in_flight = false;
      std::uint64_t analysis_seq = 0;
      std::int64_t last_timeline_ms = 0;
      std::int64_t last_preview_mono_ms = -1'000'000;
      const core::MetricLabels labels{{"camera_id", config_.id}};

      const auto drain_inference = [&]() {
        if (options_.inference_router == nullptr) {
          return;
        }
        for (vision::InferenceResult& result : options_.inference_router->drain(config_.id)) {
          inference_in_flight = false;
          if (result.failed) {
            metrics_->increment("inference_failures", labels, 1);
            if (logger_ != nullptr) {
              logger_->warn("vision", "inference failed",
                            {{"camera_id", config_.id}, {"detail", result.error}});
            }
            continue;
          }
          pipeline->apply_detections(result.detections, result.timestamp_mono_ms);
        }
      };
      const auto boxes_for_event = [](const std::vector<track::Track>& tracks,
                                      const std::vector<std::uint64_t>& subject_ids) {
        std::vector<evidence::OverlayBox> boxes;
        for (const track::Track& track : tracks) {
          if (track.state == track::TrackState::removed) {
            continue;
          }
          evidence::OverlayBox box;
          box.x1 = track.box.x1;
          box.y1 = track.box.y1;
          box.x2 = track.box.x2;
          box.y2 = track.box.y2;
          box.label = track.class_name + " #" + std::to_string(track.id);
          const bool is_subject =
              std::find(subject_ids.begin(), subject_ids.end(), track.id) != subject_ids.end();
          box.highlight = is_subject || track.state == track::TrackState::confirmed;
          boxes.push_back(std::move(box));
        }
        return boxes;
      };
      const auto persist_events = [&](const std::vector<rules::RuleEvent>& events,
                                      std::int64_t wall_ms, const cv::Mat& confirmation_bgr,
                                      const std::vector<track::Track>& tracks_snapshot) {
        if (events.empty()) {
          return;
        }
        const std::string utc_text = core::format_utc_ms(wall_ms);
        for (const rules::RuleEvent& event : events) {
          if (logger_ != nullptr) {
            logger_->info("rules", "rule event",
                          {{"camera_id", config_.id},
                           {"event_id", event.event_id},
                           {"rule_id", event.rule_id},
                           {"kind", std::string(rules::to_string(event.kind))},
                           {"zone_id", event.zone_id},
                           {"severity", std::string(rules::to_string(event.severity))}});
          }
          const std::string subjects_json = format_event_subjects_json(tracks_snapshot, event);
          if (options_.event_repo != nullptr) {
            core::Status status = core::Status::success();
            switch (event.kind) {
              case rules::RuleEventKind::confirmed: {
                store::EventRecord record;
                record.id = event.event_id;
                record.camera_id = event.camera_id.empty() ? config_.id : event.camera_id;
                if (!event.zone_id.empty()) {
                  record.zone_id = event.zone_id;
                }
                record.rule_id = event.rule_id;
                record.rule_name = event.rule_name;
                record.rule_type = event.rule_type;
                record.severity = std::string(rules::to_string(event.severity));
                record.event_state = "active";
                record.score = event.score;
                record.reason = event.reason;
                record.started_at_utc = core::format_utc_ms(event.started_utc_ms);
                const auto local =
                    core::format_local_ms(event.started_utc_ms, active_timezone);
                if (local) {
                  record.started_at_local = local.value();
                }
                record.subjects_json = subjects_json;
                record.metrics_json = event.metrics.dump();
                record.model_id = active_config->model.model_id;
                record.created_at_utc = utc_text;
                record.updated_at_utc = utc_text;
                status = options_.event_repo->insert(record);
                break;
              }
              case rules::RuleEventKind::updated:
                status = options_.event_repo->update_progress(
                    event.event_id, std::string(rules::to_string(event.severity)),
                    std::optional<double>(event.score), event.reason, event.metrics.dump(),
                    subjects_json, utc_text);
                break;
              case rules::RuleEventKind::closed:
                status = options_.event_repo->close(event.event_id, utc_text);
                break;
            }
            if (!status && logger_ != nullptr) {
              logger_->warn("rules", "failed to persist rule event",
                            {{"camera_id", config_.id},
                             {"event_id", event.event_id},
                             {"error_code", std::string(core::to_string(status.error().code))},
                             {"detail", status.error().describe()}});
            }
          }
          if (options_.evidence_service != nullptr) {
            if (event.kind == rules::RuleEventKind::confirmed) {
              evidence::EvidenceEventStart start;
              start.camera_id = config_.id;
              start.event_id = event.event_id;
              start.rule_name = event.rule_name;
              start.bgr = confirmation_bgr;
              start.boxes = boxes_for_event(tracks_snapshot, event.track_ids);
              start.confirmed_wall_ms = wall_ms;
              const core::Status begun =
                  options_.evidence_service->begin_event(std::move(start));
              if (!begun && logger_ != nullptr) {
                logger_->warn("evidence", "failed to start evidence session",
                              {{"camera_id", config_.id},
                               {"event_id", event.event_id},
                               {"detail", begun.error().describe()}});
              }
            } else if (event.kind == rules::RuleEventKind::closed) {
              options_.evidence_service->end_event(event.event_id, wall_ms);
            }
          }
          if (options_.alert_dispatcher != nullptr) {
            if (event.kind == rules::RuleEventKind::confirmed) {
              bool claimed_by_verification = false;
              if (options_.verification_service != nullptr) {
                const std::string severity_text(rules::to_string(event.severity));
                if (options_.verification_service->enabled_for(severity_text)) {
                  std::string snapshot_path;
                  if (options_.event_repo != nullptr) {
                    const auto stored = options_.event_repo->get(event.event_id);
                    if (stored && stored.value().has_value() &&
                        stored.value()->snapshot_path.has_value()) {
                      snapshot_path = *stored.value()->snapshot_path;
                    }
                  }
                  claimed_by_verification = options_.verification_service->submit(
                      event.event_id, config_.id, event.rule_name, severity_text,
                      snapshot_path);
                }
              }
              if (!claimed_by_verification) {
                options_.alert_dispatcher->on_event_confirmed(event.event_id);
              }
            } else if (event.kind == rules::RuleEventKind::closed) {
              options_.alert_dispatcher->on_event_closed(event.event_id);
            }
          }
        }
      };

      while (!stop_requested_.load(std::memory_order_relaxed)) {
        {
          std::optional<PendingReconfigure> pending;
          std::uint64_t ack_id = 0;
          {
            std::lock_guard<std::mutex> lock(reconfigure_mutex_);
            if (pending_reconfigure_.has_value()) {
              pending = std::move(pending_reconfigure_);
              pending_reconfigure_.reset();
              ack_id = reconfigure_request_id_;
            }
          }
          if (pending.has_value()) {
            if (pending->pipeline_config) {
              active_config = pending->pipeline_config;
              pipeline = std::make_unique<CameraPipeline>(active_config, metrics_,
                                                          options_.baseline_service);
              sampler = std::make_unique<media::FrameSampler>(active_config->analysis_fps,
                                                              active_config->evidence_fps);
              inference_in_flight = false;
              if (logger_ != nullptr) {
                logger_->info("vision", "camera pipeline reconfigured",
                              {{"camera_id", config_.id}});
              }
            }
            if (pending->inference_service != nullptr) {
              active_inference = pending->inference_service;
            }
            active_timezone = std::move(pending->site_timezone);
            {
              std::lock_guard<std::mutex> lock(reconfigure_mutex_);
              reconfigure_ack_id_ = ack_id;
            }
            reconfigure_ack_cv_.notify_all();
          }
        }
        media::Frame frame;
        const bool got_frame = source.read(frame, 100);
        drain_inference();
        if (got_frame) {
          const media::FrameSelection selection = sampler->select(frame);
          if (selection.evidence && options_.evidence_service != nullptr) {
            evidence::EvidenceFrameInput evidence_input;
            evidence_input.capture_wall_ms =
                frame.recv_wall_ms > 0 ? frame.recv_wall_ms : core::utc_now_ms();
            evidence_input.frame_seq = frame.seq;
            evidence_input.boxes =
                evidence::overlay_boxes_from_tracks(pipeline->tracker().tracks());
            options_.evidence_service->offer_frame(config_.id, frame.bgr,
                                                   std::move(evidence_input));
          }
          if (selection.analysis) {
            const std::int64_t timeline_ms = frame.recv_mono_ms;
            last_timeline_ms = timeline_ms;
            const CameraPipeline::PreparedFrame prepared =
                pipeline->prepare(frame.bgr, timeline_ms);
            if (prepared.decision.run_detector && !inference_in_flight &&
                active_inference != nullptr) {
              vision::InferenceRequest request;
              request.camera_id = config_.id;
              request.frame_seq = ++analysis_seq;
              request.frame = prepared.analysis;
              request.timestamp_mono_ms = timeline_ms;
              if (active_inference->submit(std::move(request))) {
                inference_in_flight = true;
              }
            }
            const std::int64_t wall_ms = core::utc_now_ms();
            const std::vector<rules::RuleEvent> events =
                pipeline->evaluate_rules(timeline_ms, wall_ms);
            const std::vector<track::Track> tracks_snapshot = pipeline->tracker().tracks();
            persist_events(events, wall_ms, frame.bgr, tracks_snapshot);
            if (options_.preview_hub != nullptr && options_.preview_hub->wanted(config_.id)) {
              const std::int64_t mono_now = core::mono_now_ms();
              if (mono_now - last_preview_mono_ms >= 350) {
                last_preview_mono_ms = mono_now;
                const std::int64_t preview_wall_ms =
                    frame.recv_wall_ms > 0 ? frame.recv_wall_ms : wall_ms;
                std::string preview_jpeg = api::render_preview_jpeg(
                    frame.bgr, tracks_snapshot, active_config->zones,
                    active_config->camera_name, preview_wall_ms, active_timezone, 960);
                if (!preview_jpeg.empty()) {
                  options_.preview_hub->publish(config_.id, std::move(preview_jpeg),
                                                preview_wall_ms);
                }
              }
            }
          }
        }
        if (options_.evidence_service != nullptr) {
          options_.evidence_service->tick(core::utc_now_ms());
        }
        const media::SourceHealth health = source.health();
        reporter.update(health);
        if (health.state == media::SourceState::stopped) {
          break;
        }
      }
      const std::int64_t wall_ms = core::utc_now_ms();
      persist_events(pipeline->finish(last_timeline_ms, wall_ms), wall_ms, cv::Mat{},
                     pipeline->tracker().tracks());
    } else {
      while (!stop_requested_.load(std::memory_order_relaxed)) {
        media::Frame frame;
        (void)source.read(frame, 100);
        const media::SourceHealth health = source.health();
        reporter.update(health);
        if (health.state == media::SourceState::stopped) {
          break;
        }
      }
    }
    source.stop();
    const media::SourceHealth final_health = source.health();
    reporter.update(final_health);
    reporter.flush(final_health);
  } catch (const std::exception& error) {
    media::SourceHealth failed;
    failed.state = media::SourceState::failed;
    failed.last_error = std::string("camera thread error: ") + error.what();
    reporter.update(failed);
    reporter.flush(failed);
  } catch (...) {
    media::SourceHealth failed;
    failed.state = media::SourceState::failed;
    failed.last_error = "camera thread error: unknown exception";
    reporter.update(failed);
    reporter.flush(failed);
  }
}

}  // namespace sentinel::app
