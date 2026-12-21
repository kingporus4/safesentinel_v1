#include "app/cli.hpp"

#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/vision_config.hpp"
#include "core/config.hpp"
#include "core/redact.hpp"
#include "core/result.hpp"
#include "media/frame_sampler.hpp"
#include "media/frame_source.hpp"
#include "media/process_ffmpeg_source.hpp"
#include "media/wire_format.hpp"
#include "track/tracker.hpp"
#include "vision/detector_model.hpp"
#include "vision/motion_gate.hpp"
#include "vision/onnx_runtime_backend.hpp"
#include "vision/privacy_mask.hpp"

namespace sentinel::app {
namespace {

using nlohmann::ordered_json;

constexpr int kMediaOnlyWidth = 640;
constexpr int kMediaOnlyHeight = 360;
constexpr int kSimulationTimeoutMs = 30000;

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

std::optional<VisionPipelineConfig> prepare_vision_config(
    const std::filesystem::path& config_path, const std::filesystem::path& data_dir,
    ordered_json& summary) {
  const core::Result<nlohmann::json> loaded = core::config::load_and_validate(config_path);
  if (!loaded) {
    summary["error"] = core::redact::text(loaded.error().describe());
    return std::nullopt;
  }
  core::Result<VisionPipelineConfig> parsed = parse_vision_pipeline_config(loaded.value());
  if (!parsed) {
    summary["error"] =
        "invalid configuration: " + core::redact::text(parsed.error().describe());
    return std::nullopt;
  }
  VisionPipelineConfig config = std::move(parsed.value());
  if (config.model.model_path.is_relative()) {
    const std::filesystem::path relative = config.model.model_path;
    std::vector<std::filesystem::path> candidates;
    candidates.push_back(relative);
    if (!data_dir.empty()) {
      candidates.push_back(data_dir / relative);
    }
    candidates.push_back(config_path.parent_path() / relative);
    for (const auto& candidate : candidates) {
      std::error_code ec;
      if (std::filesystem::exists(candidate, ec)) {
        config.model.model_path = candidate;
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
  std::optional<VisionPipelineConfig> vision_config;
  if (vision_mode) {
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(config_path, ignored)) {
      summary["error"] = "configuration path is not a readable file: " + config_path.string();
      out << summary.dump(2) << '\n';
      return kExitConfigInvalid;
    }
    vision_config = prepare_vision_config(config_path, data_dir, summary);
    if (!vision_config.has_value()) {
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
  std::int64_t first_pts_ms = 0;
  std::int64_t last_pts_ms = 0;
  bool have_pts = false;
  std::uint64_t detector_runs = 0;
  std::uint64_t gate_skips = 0;
  std::uint64_t detections_total = 0;
  std::uint64_t backend_decode_errors = 0;
  std::uint64_t lighting_events = 0;
  std::shared_ptr<vision::DetectorModel> model;
  std::unique_ptr<vision::OnnxRuntimeBackend> backend;
  std::unique_ptr<vision::MotionGate> gate;
  std::unique_ptr<sentinel::track::Tracker> tracker;
  std::vector<vision::PrivacyMaskDefinition> privacy_masks;
  std::string error;
  bool ok = false;

  try {
    if (vision_config.has_value()) {
      auto loaded_model =
          vision::DetectorModel::load(vision_config->model, vision_config->model_options);
      if (!loaded_model) {
        error = "model load failed: " + core::redact::text(loaded_model.error().describe());
      } else {
        model = loaded_model.value();
        backend = std::make_unique<vision::OnnxRuntimeBackend>(model);
        gate = std::make_unique<vision::MotionGate>(vision_config->motion_gate,
                                                    vision_config->zone_polygons);
        tracker = std::make_unique<sentinel::track::Tracker>(vision_config->tracker,
                                                             vision_config->zones);
        privacy_masks = vision_config->privacy_masks;
      }
    }
    const bool model_ready = !vision_config.has_value() || backend != nullptr;
    if (model_ready) {
      // Phase 2 offline simulation: decode through the isolated media child,
      // sample analysis/evidence frames, then run privacy masks -> motion gate
      // -> detector -> tracker. Without a config file only decoding + sampling
      // run (media-only summary).
      media::FrameSampler sampler(analysis_fps, evidence_fps);
      media::ProcessFfmpegOptions options;
      options.input = video_path.string();
      options.rtsp = false;
      options.width = vision_config.has_value() ? vision_config->stream_width : kMediaOnlyWidth;
      options.height = vision_config.has_value() ? vision_config->stream_height : kMediaOnlyHeight;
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
              if (backend != nullptr) {
                // Deterministic stream timeline for offline simulation.
                const std::int64_t timeline_ms =
                    frame.pts_ms != media::wire::kUnknownPtsMs ? frame.pts_ms
                                                               : frame.recv_mono_ms;
                bool needs_mask = false;
                for (const auto& mask : privacy_masks) {
                  if (mask.exclude_from_analysis && mask.polygon.size() >= 3) {
                    needs_mask = true;
                    break;
                  }
                }
                const cv::Mat analysis =
                    needs_mask ? vision::privacy_masked_copy(frame.bgr, privacy_masks,
                                                             vision::PrivacyMaskStage::analysis)
                               : frame.bgr;
                const vision::GateDecision decision = gate->evaluate(analysis, timeline_ms);
                if (!decision.run_detector) {
                  ++gate_skips;
                } else {
                  ++detector_runs;
                  const std::vector<vision::Detection> detections = backend->detect(analysis);
                  detections_total += detections.size();
                  tracker->update(detections, timeline_ms);
                }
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
        source.stop();
      }
    }
  } catch (const std::exception& ex) {
    error = ex.what();
  }

  if (backend != nullptr) {
    backend_decode_errors = backend->decode_errors();
  }
  if (gate != nullptr) {
    lighting_events = gate->lighting_events();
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
    summary["detector_runs"] = detector_runs;
    summary["gate_skips"] = gate_skips;
    summary["detections_total"] = detections_total;
    summary["backend_decode_errors"] = backend_decode_errors;
    summary["lighting_events"] = lighting_events;
  }
  if (tracker != nullptr) {
    ordered_json tracks_json = ordered_json::array();
    ordered_json zones_json = ordered_json::object();
    for (const sentinel::track::Track& track : tracker->tracks()) {
      tracks_json.push_back(track_to_json(track));
      for (const auto& [zone_id, info] : track.zone_dwell) {
        auto& zone_entry = zones_json[zone_id];
        if (!zone_entry.is_object()) {
          zone_entry = ordered_json{{"max_dwell_seconds", 0.0},
                                    {"track_ids", ordered_json::array()}};
        }
        if (info.max_dwell_seconds >
            zone_entry.at("max_dwell_seconds").get<double>()) {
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
  }
  if (!ok) {
    summary["error"] =
        core::redact::text(error.empty() ? "video simulation failed" : error);
  }
  out << summary.dump(2) << '\n';
  return ok ? kExitOk : kExitStartupFailed;
}

}  // namespace sentinel::app
