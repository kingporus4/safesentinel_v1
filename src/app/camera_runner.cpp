#include "app/camera_runner.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <string>
#include <utility>

#include "app/stream_health.hpp"
#include "core/env.hpp"
#include "media/frame_source.hpp"

namespace sentinel::app {
namespace {

std::string default_env_lookup(std::string_view name) {
  return core::read_env(name).value_or(std::string{});
}

bool is_rtsp_url(std::string_view url) {
  return url.rfind("rtsp://", 0) == 0 || url.rfind("rtsps://", 0) == 0;
}

}  // namespace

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
  thread_ = std::thread([this] { run(); });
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
    while (!stop_requested_.load(std::memory_order_relaxed)) {
      media::Frame frame;
      (void)source.read(frame, 100);
      const media::SourceHealth health = source.health();
      reporter.update(health);
      if (health.state == media::SourceState::stopped) {
        break;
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
