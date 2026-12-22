#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "alert/alert_dispatcher.hpp"
#include "app/inference_router.hpp"
#include "app/runtime_config.hpp"
#include "app/vision_config.hpp"
#include "core/logging.hpp"
#include "core/metrics.hpp"
#include "evidence/evidence_service.hpp"
#include "media/process_ffmpeg_source.hpp"
#include "store/event_repo.hpp"
#include "store/health_repo.hpp"
#include "vision/inference.hpp"

namespace sentinel::api {
class PreviewHub;
}

namespace sentinel::baseline {
class BaselineService;
}

namespace sentinel::verify {
class VerificationService;
}

namespace sentinel::rules {
struct RuleEvent;
}

namespace sentinel::track {
struct Track;
}

namespace sentinel::app {

// Serializes the subjects (track id, class, confidence, anchor, speed, zone
// dwell) for a confirmed/updated rule event as the events.subjects_json array.
std::string format_event_subjects_json(const std::vector<track::Track>& tracks,
                                       const rules::RuleEvent& event);

struct CameraRunnerOptions {
  // Resolves a stream.url_env name; returns an empty string when unset.
  // Empty function = process environment.
  std::function<std::string(std::string_view)> env_lookup;
  std::string media_child_executable;  // empty = default_media_child_executable()
  int health_row_interval_ms = 1000;
  int decode_log_interval_ms = 5000;
  int graceful_stop_ms = 500;
  // Phase 3 vision/tracking/rules pipeline. When null the runner only decodes
  // and reports source health (Phase 1 behaviour).
  std::shared_ptr<const VisionPipelineConfig> pipeline_config;
  InferenceResultRouter* inference_router = nullptr;
  vision::InferenceService* inference_service = nullptr;
  store::EventRepo* event_repo = nullptr;  // optional; events are logged when null
  // Phase 4 evidence service (optional): feeds sampled evidence frames and
  // opens snapshot/clip sessions on confirmed rule events.
  evidence::EvidenceService* evidence_service = nullptr;
  // Phase 4 alert dispatcher (optional): enqueues outbox rows for confirmed
  // and closed rule events.
  alert::AlertDispatcher* alert_dispatcher = nullptr;
  // Site timezone for events.started_at_local (Phase 4).
  std::string site_timezone = "UTC";
  // Phase 5: latest annotated preview JPEG cache (only rendered while a
  // viewer has requested the camera preview recently).
  api::PreviewHub* preview_hub = nullptr;
  // Phase 6: statistical baseline service receiving finalized window
  // observations and returning R8/score evaluations.
  baseline::BaselineService* baseline_service = nullptr;
  // Phase 6: optional VLM verification service (modes off/async/gated).
  verify::VerificationService* verification_service = nullptr;
};

struct ResolvedCameraSource {
  std::string url;
  bool rtsp = false;
  std::string error;  // non-empty when the URL cannot be resolved
};

// Resolves stream.url or stream.url_env for one camera. The resolved URL is
// passed to the media child only; this layer never logs it unredacted.
ResolvedCameraSource resolve_camera_source(
    const CameraRuntimeConfig& camera,
    const std::function<std::string(std::string_view)>& env_lookup);

// Maps a camera configuration + resolved URL onto the media child options:
// rtsp(s) URLs run in RTSP mode with the configured transport; other inputs
// are treated as recorded-file simulation sources and paced/looped to behave
// like a live camera.
media::ProcessFfmpegOptions build_media_options(const CameraRuntimeConfig& camera,
                                                const std::string& resolved_url,
                                                const std::string& child_executable,
                                                int graceful_stop_ms);

// One camera = one supervised media child on its own thread (Sections 6.1/6.2).
// With a pipeline_config it also runs the analysis loop: FrameSampler ->
// analysis privacy masks -> MotionGate -> asynchronous InferenceService ->
// Tracker -> RuleEngine -> EventRepo. Bridges SourceHealth to
// StreamHealthReporter (metrics, structured logs and camera_health rows) and
// never lets an exception escape the camera thread.
class CameraRunner {
 public:
  CameraRunner(CameraRuntimeConfig config, CameraRunnerOptions options,
               core::MetricsRegistry& metrics, core::Logger& logger,
               store::HealthRepo& health_repo);
  ~CameraRunner();

  CameraRunner(const CameraRunner&) = delete;
  CameraRunner& operator=(const CameraRunner&) = delete;

  void start();
  void request_stop();
  void join();

  // Hot-reload hook (Phase 5): swaps the vision pipeline configuration, the
  // inference service pointer and the site timezone for this camera without
  // restarting the media source. Blocks until the camera thread applies the
  // change (or the runner has stopped).
  void reconfigure(std::shared_ptr<const VisionPipelineConfig> pipeline_config,
                   vision::InferenceService* inference_service, std::string site_timezone);

 private:
  struct PendingReconfigure {
    std::shared_ptr<const VisionPipelineConfig> pipeline_config;
    vision::InferenceService* inference_service = nullptr;
    std::string site_timezone;
  };

  void run();
  void wait_until_stopped();

  CameraRuntimeConfig config_;
  CameraRunnerOptions options_;
  core::MetricsRegistry* metrics_;
  core::Logger* logger_;
  store::HealthRepo* health_repo_;
  std::atomic<bool> stop_requested_{false};
  std::thread thread_;

  std::mutex reconfigure_mutex_;
  std::condition_variable reconfigure_ack_cv_;
  std::optional<PendingReconfigure> pending_reconfigure_;
  std::uint64_t reconfigure_request_id_ = 0;
  std::uint64_t reconfigure_ack_id_ = 0;
  bool runner_finished_ = true;
};

}  // namespace sentinel::app
