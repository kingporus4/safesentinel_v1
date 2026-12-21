#include "app/stream_health.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/redact.hpp"
#include "core/result.hpp"
#include "core/time.hpp"

namespace sentinel::app {
namespace {

using core::MonoMs;
using core::UtcMs;

constexpr std::int64_t kMinFpsSampleIntervalMs = 500;

std::uint64_t counter_delta(std::uint64_t current, std::uint64_t previous) {
  return current >= previous ? current - previous : current;
}

core::LogLevel level_for_state(media::SourceState state) {
  switch (state) {
    case media::SourceState::connecting:
      return core::LogLevel::info;
    case media::SourceState::streaming:
      return core::LogLevel::info;
    case media::SourceState::reconnecting:
      return core::LogLevel::warn;
    case media::SourceState::failed_auth:
      return core::LogLevel::warn;
    case media::SourceState::stopped:
      return core::LogLevel::info;
    case media::SourceState::failed:
      return core::LogLevel::error;
  }
  return core::LogLevel::info;
}

const char* message_for_state(media::SourceState state) {
  switch (state) {
    case media::SourceState::connecting:
      return "camera connecting";
    case media::SourceState::streaming:
      return "camera streaming";
    case media::SourceState::reconnecting:
      return "camera reconnecting";
    case media::SourceState::failed_auth:
      return "camera authentication failed; check credentials";
    case media::SourceState::stopped:
      return "camera stopped";
    case media::SourceState::failed:
      return "camera failed";
  }
  return "camera state changed";
}

const char* error_code_for_state(media::SourceState state) {
  switch (state) {
    case media::SourceState::failed_auth:
      return "failed_auth";
    case media::SourceState::failed:
      return "camera_failed";
    case media::SourceState::reconnecting:
      return "reconnecting";
    default:
      return "";
  }
}

}  // namespace

struct StreamHealthReporter::Impl {
  Impl(StreamHealthReporterOptions opts, core::MetricsRegistry& registry_,
       core::Logger* logger_, store::HealthRepo* repo_)
      : options(std::move(opts)), metrics(&registry_), logger(logger_), repo(repo_) {}

  StreamHealthReporterOptions options;
  core::MetricsRegistry* metrics;
  core::Logger* logger;
  store::HealthRepo* repo;

  bool has_previous = false;
  media::SourceHealth previous;

  bool has_fps_sample = false;
  MonoMs last_fps_mono_ms = 0;
  std::uint64_t last_fps_frames = 0;
  double actual_fps = 0.0;

  MonoMs last_row_write_mono_ms = 0;
  std::optional<MonoMs> last_decode_log_mono_ms;

  core::MetricLabels labels() const { return {{"camera_id", options.camera_id}}; }

  void log(core::LogLevel level, std::string_view message, const media::SourceHealth& health,
           const char* error_code, const nlohmann::json& extra = nlohmann::json::object()) const {
    if (logger == nullptr) {
      return;
    }
    nlohmann::json fields = nlohmann::json::object();
    fields["camera_id"] = options.camera_id;
    fields["state"] = std::string(media::to_string(health.state));
    fields["frames_decoded"] = health.frames_decoded;
    fields["decode_errors"] = health.decode_errors;
    fields["reconnects"] = health.reconnects;
    if (error_code != nullptr && error_code[0] != '\0') {
      fields["error_code"] = error_code;
    }
    if (!health.last_error.empty()) {
      fields["last_error"] = core::redact::text(health.last_error);
    }
    for (auto it = extra.begin(); it != extra.end(); ++it) {
      fields[it.key()] = *it;
    }
    logger->log(level, "media", message, fields);
  }

  void write_health_row(const media::SourceHealth& health, MonoMs now_mono, UtcMs now_utc) {
    if (repo == nullptr) {
      return;
    }
    store::CameraHealthRow row;
    row.camera_id = options.camera_id;
    row.state = std::string(media::to_string(health.state));
    if (health.last_frame_mono_ms > 0) {
      const std::int64_t age = std::max<std::int64_t>(0, now_mono - health.last_frame_mono_ms);
      row.last_frame_utc = core::format_utc_ms(now_utc - age);
      row.last_frame_mono_ms = health.last_frame_mono_ms;
    }
    if (health.state == media::SourceState::streaming && actual_fps > 0.0) {
      row.actual_analysis_fps = actual_fps;
    }
    row.reconnects = static_cast<std::int64_t>(health.reconnects);
    if (!health.last_error.empty()) {
      row.last_error = core::redact::text(health.last_error);
    }
    row.updated_at_utc = core::format_utc_ms(now_utc);
    const core::Status status = repo->upsert(row);
    if (!status && logger != nullptr) {
      nlohmann::json fields = nlohmann::json::object();
      fields["camera_id"] = options.camera_id;
      fields["error_code"] = std::string(core::to_string(status.error().code));
      fields["detail"] = status.error().describe();
      logger->warn("media", "failed to persist camera health; continuing", fields);
    }
  }
};

StreamHealthReporter::StreamHealthReporter(StreamHealthReporterOptions options,
                                           core::MetricsRegistry& metrics, core::Logger* logger,
                                           store::HealthRepo* health_repo)
    : impl_(std::make_unique<Impl>(std::move(options), metrics, logger, health_repo)) {}

StreamHealthReporter::~StreamHealthReporter() = default;

void StreamHealthReporter::update(const media::SourceHealth& health, std::int64_t now_mono_ms,
                                  std::int64_t now_utc_ms) {
  Impl& s = *impl_;
  const MonoMs now_mono = now_mono_ms > 0 ? now_mono_ms : core::mono_now_ms();
  const UtcMs now_utc = now_utc_ms > 0 ? now_utc_ms : core::utc_now_ms();
  const core::MetricLabels labels = s.labels();

  std::uint64_t previous_frames = 0;
  std::uint64_t previous_decode_errors = 0;
  std::uint64_t previous_reconnects = 0;
  media::SourceState previous_state = media::SourceState::connecting;
  if (s.has_previous) {
    previous_frames = s.previous.frames_decoded;
    previous_decode_errors = s.previous.decode_errors;
    previous_reconnects = s.previous.reconnects;
    previous_state = s.previous.state;
  }
  const std::uint64_t frame_delta = counter_delta(health.frames_decoded, previous_frames);
  const std::uint64_t decode_delta = counter_delta(health.decode_errors, previous_decode_errors);
  const std::uint64_t reconnect_delta = counter_delta(health.reconnects, previous_reconnects);
  const bool state_changed = !s.has_previous || previous_state != health.state;

  if (frame_delta > 0) {
    s.metrics->increment("frames_decoded", labels, static_cast<std::int64_t>(frame_delta));
  }
  if (decode_delta > 0) {
    s.metrics->increment("decode_errors", labels, static_cast<std::int64_t>(decode_delta));
  }
  if (reconnect_delta > 0) {
    s.metrics->increment("reconnects", labels, static_cast<std::int64_t>(reconnect_delta));
  }

  // Decoded-rate gauge from frame counter deltas over monotonic time.
  if (!s.has_fps_sample) {
    s.has_fps_sample = true;
    s.last_fps_mono_ms = now_mono;
    s.last_fps_frames = health.frames_decoded;
    s.actual_fps = 0.0;
  } else {
    const MonoMs elapsed = now_mono - s.last_fps_mono_ms;
    if (elapsed >= kMinFpsSampleIntervalMs) {
      const std::uint64_t frames_delta =
          counter_delta(health.frames_decoded, s.last_fps_frames);
      s.actual_fps = static_cast<double>(frames_delta) * 1000.0 / static_cast<double>(elapsed);
      s.last_fps_mono_ms = now_mono;
      s.last_fps_frames = health.frames_decoded;
    }
  }
  if (health.state != media::SourceState::streaming) {
    s.actual_fps = 0.0;
  }
  s.metrics->set_gauge("analysis_fps_actual", labels, s.actual_fps);
  if (health.last_frame_mono_ms > 0) {
    const std::int64_t age = std::max<std::int64_t>(0, now_mono - health.last_frame_mono_ms);
    s.metrics->set_gauge("last_frame_age_ms", labels, static_cast<double>(age));
  }

  if (state_changed) {
    s.log(level_for_state(health.state), message_for_state(health.state), health,
          error_code_for_state(health.state));
  }

  if (decode_delta > 0 &&
      (!s.last_decode_log_mono_ms.has_value() ||
       now_mono - *s.last_decode_log_mono_ms >= s.options.decode_log_interval_ms)) {
    s.last_decode_log_mono_ms = now_mono;
    nlohmann::json extra = nlohmann::json::object();
    extra["decode_error_delta"] = decode_delta;
    s.log(core::LogLevel::warn, "decode errors observed", health, "decode_error", extra);
  }

  const bool row_due = !s.has_previous || state_changed || reconnect_delta > 0 ||
                       now_mono - s.last_row_write_mono_ms >= s.options.health_row_interval_ms;
  if (row_due) {
    s.write_health_row(health, now_mono, now_utc);
    s.last_row_write_mono_ms = now_mono;
  }

  s.previous = health;
  s.has_previous = true;
}

void StreamHealthReporter::flush(const media::SourceHealth& health, std::int64_t now_mono_ms,
                                 std::int64_t now_utc_ms) {
  Impl& s = *impl_;
  const MonoMs now_mono = now_mono_ms > 0 ? now_mono_ms : core::mono_now_ms();
  const UtcMs now_utc = now_utc_ms > 0 ? now_utc_ms : core::utc_now_ms();
  s.write_health_row(health, now_mono, now_utc);
  s.last_row_write_mono_ms = now_mono;
}

}  // namespace sentinel::app
