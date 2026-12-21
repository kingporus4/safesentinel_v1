#include "app/cli.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/camera_pipeline.hpp"
#include "app/vision_config.hpp"
#include "core/config.hpp"
#include "core/id.hpp"
#include "core/redact.hpp"
#include "core/result.hpp"
#include "media/frame_sampler.hpp"
#include "media/frame_source.hpp"
#include "media/process_ffmpeg_source.hpp"
#include "media/wire_format.hpp"
#include "rules/rule_engine.hpp"
#include "track/tracker.hpp"
#include "vision/detector_model.hpp"
#include "vision/motion_gate.hpp"
#include "vision/onnx_runtime_backend.hpp"

namespace sentinel::app {
namespace {

using nlohmann::ordered_json;

constexpr int kMediaOnlyWidth = 640;
constexpr int kMediaOnlyHeight = 360;
constexpr int kSimulationTimeoutMs = 30000;
// Deterministic wall-clock origin for offline simulation timestamps so event
// rows / summaries are reproducible across runs (2026-01-01T00:00:00Z).
constexpr std::int64_t kSimulationEpochUtcMs = 1767225600000;

ordered_json track_to_json(const sentinel::track::Track& track) {
  ordered_json entry = ordered_json::object();
  entry["id"] = track.id;
  entry["state"] = std::string(sentinel::track::to_string(track.state));
  entry["class_id"] = track.class_id;
  entry["class_name"] = track.class_name;
  entry["hits"] = track.hits;
  entry["misses"] = track.misses;
  entry["confidence_ema"] = static_cast<double>(track.confidence_ema);
  entry["anchor"] = ordered_json::array(
      {static_cast<double>(track.anchor_x), static_cast<double>(track.anchor_y)});
  entry["speed_norm"] = static_cast<double>(track.speed_norm);
  entry["heading_deg"] = static_cast<double>(track.heading_deg);
  entry["stationary_seconds"] = track.stationary_seconds;
  ordered_json dwell = ordered_json::object();
  for (const auto& [zone_id, info] : track.zone_dwell) {
    dwell[zone_id] = ordered_json{{"inside", info.inside},
                                  {"dwell_seconds", info.dwell_seconds},
                                  {"max_dwell_seconds", info.max_dwell_seconds}};
  }
  entry["zone_dwell"] = std::move(dwell);
  return entry;
}

ordered_json event_to_json(const rules::RuleEvent& event) {
  ordered_json entry = ordered_json::object();
  entry["kind"] = std::string(rules::to_string(event.kind));
  entry["event_id"] = event.event_id;
  entry["rule_id"] = event.rule_id;
  entry["rule_name"] = event.rule_name;
  entry["rule_type"] = event.rule_type;
  entry["zone_id"] = event.zone_id;
  entry["severity"] = std::string(rules::to_string(event.severity));
  entry["score"] = event.score;
  entry["reason"] = event.reason;
  entry["metrics"] = event.metrics;
  entry["track_ids"] = event.track_ids;
  entry["rule_version"] = event.rule_version;
  entry["started_mono_ms"] = event.started_mono_ms;
  entry["started_utc_ms"] = event.started_utc_ms;
  entry["updated_utc_ms"] = event.updated_utc_ms;
  entry["hits"] = event.hits;
  return entry;
}

std::shared_ptr<VisionPipelineConfig> prepare_vision_config(
    const std::filesystem::path& config_path, const std::filesystem::path& data_dir,
    ordered_json& summary) {
  const core::Result<nlohmann::json> loaded = core::config::load_and_validate(config_path);
  if (!loaded) {
    summary["error"] = core::redact::text(loaded.error().describe());
    return nullptr;
  }
  core::Result<VisionPipelineConfig> parsed = parse_vision_pipeline_config(loaded.value());
  if (!parsed) {
    summary["error"] =
        "invalid configuration: " + core::redact::text(parsed.error().describe());
    return nullptr;
  }
  auto config = std::make_shared<VisionPipelineConfig>(std::move(parsed.value()));
  if (config->model.model_path.is_relative()) {
    const std::filesystem::path relative = config->model.model_path;
    std::vector<std::filesystem::path> candidates;
    candidates.push_back(relative);
    if (!data_dir.empty()) {
      candidates.push_back(data_dir / relative);
    }
    candidates.push_back(config_path.parent_path() / relative);
    for (const auto& candidate : candidates) {
      std::error_code ec;
      if (std::filesystem::exists(candidate, ec)) {
        config->model.model_path = candidate;
        break;
      }
    }
  }
  return config;
}

}  // namespace

int run_simulate_video(const std::filesystem::path& video_path, std::ostream& out,
                       double analysis_fps, double evidence_fps,
                       const std::filesystem::path& config_path,
                       const std::filesystem::path& data_dir) {
  ordered_json summary = ordered_json::object();
  summary["ok"] = false;
  summary["video"] = video_path.string();
  summary["analysis_fps"] = analysis_fps;
  summary["evidence_fps"] = evidence_fps;
  summary["frames_decoded"] = 0;
  summary["frames_analyzed"] = 0;
  summary["frames_evidence"] = 0;
  summary["vision"] = false;

  const bool vision_mode = !config_path.empty() && std::filesystem::exists(config_path);
  std::shared_ptr<VisionPipelineConfig> vision_config;
  if (vision_mode) {
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(config_path, ignored)) {
      summary["error"] = "configuration path is not a readable file: " + config_path.string();
      out << summary.dump(2) << '\n';
      return kExitConfigInvalid;
    }
    vision_config = prepare_vision_config(config_path, data_dir, summary);
    if (!vision_config) {
      out << summary.dump(2) << '\n';
      return kExitConfigInvalid;
    }
    summary["vision"] = true;
    summary["camera_id"] = vision_config->camera_id;
    summary["model_id"] = vision_config->model.model_id;
    analysis_fps = vision_config->analysis_fps;
    evidence_fps = vision_config->evidence_fps;
    summary["analysis_fps"] = analysis_fps;
    summary["evidence_fps"] = evidence_fps;
  }

  std::uint64_t frames_decoded = 0;
  std::uint64_t frames_analyzed = 0;
  std::uint64_t frames_evidence = 0;
  std::uint64_t decode_errors = 0;
  std::uint64_t reconnects = 0;
  std::uint64_t backend_decode_errors = 0;
  std::int64_t first_pts_ms = 0;
  std::int64_t last_pts_ms = 0;
  bool have_pts = false;
  std::int64_t last_analysis_timeline_ms = 0;
  std::shared_ptr<vision::DetectorModel> model;
  std::unique_ptr<vision::OnnxRuntimeBackend> backend;
  std::unique_ptr<CameraPipeline> pipeline;
  std::vector<rules::RuleEvent> all_events;
  std::string error;
  bool ok = false;

  try {
    auto simulation_clock = std::make_shared<std::atomic<std::int64_t>>(kSimulationEpochUtcMs);
    if (vision_config) {
      auto id_counter = std::make_shared<std::uint64_t>(0);
      vision_config->event_id_factory = [simulation_clock, id_counter]() {
        std::array<std::uint8_t, core::Ulid::kRandomBytes> random{};
        const std::uint64_t value = ++(*id_counter);
        for (std::size_t i = 0; i < random.size(); ++i) {
          random[i] = static_cast<std::uint8_t>((value >> ((i % 8) * 8)) & 0xffU);
        }
        return "evt_" + core::Ulid::from_parts(simulation_clock->load(), random).to_string();
      };
      auto loaded_model =
          vision::DetectorModel::load(vision_config->model, vision_config->model_options);
      if (!loaded_model) {
        error = "model load failed: " + core::redact::text(loaded_model.error().describe());
      } else {
        model = loaded_model.value();
        backend = std::make_unique<vision::OnnxRuntimeBackend>(model);
        pipeline = std::make_unique<CameraPipeline>(vision_config);
      }
    }
    const bool model_ready = !vision_config || pipeline != nullptr;
    if (model_ready) {
      // Offline simulation: decode through the isolated media child, sample
      // analysis/evidence frames, then run the shared CameraPipeline
      // (privacy -> motion gate -> detector -> tracker -> rule engine).
      media::FrameSampler sampler(analysis_fps, evidence_fps);
      media::ProcessFfmpegOptions options;
      options.input = video_path.string();
      options.rtsp = false;
      options.width = vision_config ? vision_config->stream_width : kMediaOnlyWidth;
      options.height = vision_config ? vision_config->stream_height : kMediaOnlyHeight;
      options.pace_realtime = false;
      options.loop = false;
      options.stall_timeout_ms = 5000;
      options.reconnect_backoff_ms = {60000};
      options.failed_auth_retry_ms = 60000;
      options.reconnect_on_clean_exit = false;
      options.graceful_stop_ms = 500;

      media::ProcessFfmpegSource source(options);
      if (!source.start()) {
        error = source.health().last_error;
      } else {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(kSimulationTimeoutMs);
        for (;;) {
          if (std::chrono::steady_clock::now() >= deadline) {
            error = "video simulation timed out";
            break;
          }
          media::Frame frame;
          if (source.read(frame, 100)) {
            ++frames_decoded;
            if (frame.pts_ms != media::wire::kUnknownPtsMs) {
              if (!have_pts) {
                first_pts_ms = frame.pts_ms;
                have_pts = true;
              }
              last_pts_ms = frame.pts_ms;
            }
            const media::FrameSelection selection = sampler.select(frame);
            if (selection.analysis) {
              ++frames_analyzed;
              if (pipeline != nullptr) {
                // Deterministic stream timeline for offline simulation.
                const std::int64_t timeline_ms =
                    frame.pts_ms != media::wire::kUnknownPtsMs ? frame.pts_ms
                                                               : frame.recv_mono_ms;
                last_analysis_timeline_ms = timeline_ms;
                const std::int64_t wall_ms = kSimulationEpochUtcMs + timeline_ms;
                simulation_clock->store(wall_ms);
                const CameraPipeline::PreparedFrame prepared =
                    pipeline->prepare(frame.bgr, timeline_ms);
                if (prepared.decision.run_detector) {
                  const std::vector<vision::Detection> detections =
                      backend->detect(prepared.analysis);
                  pipeline->apply_detections(detections, timeline_ms);
                }
                std::vector<rules::RuleEvent> events =
                    pipeline->evaluate_rules(timeline_ms, wall_ms);
                all_events.insert(all_events.end(), std::make_move_iterator(events.begin()),
                                  std::make_move_iterator(events.end()));
              }
            }
            if (selection.evidence) {
              ++frames_evidence;
            }
            continue;
          }
          const media::SourceHealth health = source.health();
          if (health.state == media::SourceState::stopped) {
            ok = frames_decoded > 0;
            if (!ok) {
              error = "video contains no decodable frames";
            }
            break;
          }
          if (health.state == media::SourceState::reconnecting ||
              health.state == media::SourceState::failed_auth ||
              health.state == media::SourceState::failed) {
            error = health.last_error.empty() ? "video decode failed" : health.last_error;
            break;
          }
        }
        const media::SourceHealth health = source.health();
        decode_errors = health.decode_errors;
        reconnects = health.reconnects;
        if (!ok && error.empty()) {
          error = health.last_error;
        }
        if (pipeline != nullptr) {
          const std::int64_t finish_wall_ms = kSimulationEpochUtcMs + last_analysis_timeline_ms;
          simulation_clock->store(finish_wall_ms);
          std::vector<rules::RuleEvent> events =
              pipeline->finish(last_analysis_timeline_ms, finish_wall_ms);
          all_events.insert(all_events.end(), std::make_move_iterator(events.begin()),
                            std::make_move_iterator(events.end()));
        }
        source.stop();
      }
    }
  } catch (const std::exception& ex) {
    error = ex.what();
  }

  if (backend != nullptr) {
    backend_decode_errors = backend->decode_errors();
  }

  summary["ok"] = ok;
  summary["frames_decoded"] = frames_decoded;
  summary["frames_analyzed"] = frames_analyzed;
  summary["frames_evidence"] = frames_evidence;
  summary["decode_errors"] = decode_errors;
  summary["reconnects"] = reconnects;
  if (have_pts) {
    summary["first_pts_ms"] = first_pts_ms;
    summary["last_pts_ms"] = last_pts_ms;
  }
  if (vision_mode) {
    summary["detector_runs"] = pipeline != nullptr ? pipeline->stats().detector_runs : 0;
    summary["gate_skips"] = pipeline != nullptr ? pipeline->stats().gate_skips : 0;
    summary["detections_total"] = pipeline != nullptr ? pipeline->stats().detections_total : 0;
    summary["backend_decode_errors"] = backend_decode_errors;
    summary["lighting_events"] =
        pipeline != nullptr ? pipeline->motion_gate().lighting_events() : 0;
  }
  if (pipeline != nullptr) {
    ordered_json tracks_json = ordered_json::array();
    ordered_json zones_json = ordered_json::object();
    for (const sentinel::track::Track& track : pipeline->tracker().tracks()) {
      tracks_json.push_back(track_to_json(track));
      for (const auto& [zone_id, info] : track.zone_dwell) {
        auto& zone_entry = zones_json[zone_id];
        if (!zone_entry.is_object()) {
          zone_entry = ordered_json{{"max_dwell_seconds", 0.0},
                                    {"track_ids", ordered_json::array()}};
        }
        if (info.max_dwell_seconds > zone_entry.at("max_dwell_seconds").get<double>()) {
          zone_entry["max_dwell_seconds"] = info.max_dwell_seconds;
        }
        bool present = false;
        for (const auto& id : zone_entry.at("track_ids")) {
          if (id.get<std::uint64_t>() == track.id) {
            present = true;
            break;
          }
        }
        if (!present) {
          zone_entry["track_ids"].push_back(track.id);
        }
      }
    }
    summary["tracks"] = std::move(tracks_json);
    summary["zones"] = std::move(zones_json);
    ordered_json events_json = ordered_json::array();
    for (const rules::RuleEvent& event : all_events) {
      events_json.push_back(event_to_json(event));
    }
    summary["events"] = std::move(events_json);
  }
  if (!ok) {
    summary["error"] = core::redact::text(error.empty() ? "video simulation failed" : error);
  }
  out << summary.dump(2) << '\n';
  return ok ? kExitOk : kExitStartupFailed;
}

}  // namespace sentinel::app
