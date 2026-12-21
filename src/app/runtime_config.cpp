#include "app/runtime_config.hpp"

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

namespace sentinel::app {
namespace {

using core::Error;
using core::ErrorCode;

std::int64_t seconds_to_ms(double seconds) {
  return static_cast<std::int64_t>(std::llround(seconds * 1000.0));
}

std::string string_field(const nlohmann::json& object, const char* key) {
  const auto it = object.find(key);
  if (it == object.end() || !it->is_string()) {
    return {};
  }
  return it->get<std::string>();
}

}  // namespace

core::Result<RuntimeConfig> parse_runtime_config(const nlohmann::json& document) {
  if (!document.is_object()) {
    return Error{ErrorCode::invalid_argument, "site config must be a JSON object",
                 "runtime_config"};
  }
  const auto runtime_it = document.find("runtime");
  const auto cameras_it = document.find("cameras");
  if (runtime_it == document.end() || !runtime_it->is_object()) {
    return Error{ErrorCode::invalid_argument, "site config is missing the runtime section",
                 "runtime_config"};
  }
  if (cameras_it == document.end() || !cameras_it->is_array()) {
    return Error{ErrorCode::invalid_argument, "site config is missing the cameras array",
                 "runtime_config"};
  }

  RuntimeConfig config;
  if (const auto fps = runtime_it->find("analysis_fps"); fps != runtime_it->end() && fps->is_number()) {
    config.analysis_fps = fps->get<double>();
  }
  if (const auto fps = runtime_it->find("evidence_fps"); fps != runtime_it->end() && fps->is_number()) {
    config.evidence_fps = fps->get<double>();
  }

  for (const auto& camera : *cameras_it) {
    if (!camera.is_object()) {
      continue;
    }
    const auto enabled = camera.find("enabled");
    if (enabled == camera.end() || !enabled->is_boolean() || !enabled->get<bool>()) {
      continue;
    }
    const auto stream = camera.find("stream");
    if (stream == camera.end() || !stream->is_object()) {
      return Error{ErrorCode::invalid_argument, "enabled camera is missing its stream object",
                   "cameras"};
    }
    CameraRuntimeConfig out;
    out.id = string_field(camera, "id");
    out.name = string_field(camera, "name");
    out.url = string_field(*stream, "url");
    out.url_env = string_field(*stream, "url_env");
    if (out.id.empty() || (out.url.empty() && out.url_env.empty())) {
      return Error{ErrorCode::invalid_argument,
                   "enabled camera is missing its id or stream url/url_env", "cameras"};
    }
    if (const auto transport = stream->find("transport");
        transport != stream->end() && transport->is_string()) {
      out.transport = transport->get<std::string>();
    }
    if (const auto width = stream->find("analysis_width");
        width != stream->end() && width->is_number_integer()) {
      out.width = width->get<int>();
    }
    if (const auto height = stream->find("analysis_height");
        height != stream->end() && height->is_number_integer()) {
      out.height = height->get<int>();
    }
    if (const auto stall = stream->find("stall_timeout_seconds");
        stall != stream->end() && stall->is_number()) {
      out.stall_timeout_ms = static_cast<int>(seconds_to_ms(stall->get<double>()));
    }
    if (const auto backoff = stream->find("reconnect_backoff_seconds");
        backoff != stream->end() && backoff->is_array()) {
      out.reconnect_backoff_ms.clear();
      for (const auto& entry : *backoff) {
        if (entry.is_number()) {
          out.reconnect_backoff_ms.push_back(static_cast<int>(seconds_to_ms(entry.get<double>())));
        }
      }
    }
    if (out.width < 16 || out.width > 4096 || out.height < 16 || out.height > 4096) {
      return Error{ErrorCode::invalid_argument,
                   "camera '" + out.id + "' analysis dimensions are out of range", "cameras"};
    }
    if (out.stall_timeout_ms <= 0) {
      return Error{ErrorCode::invalid_argument,
                   "camera '" + out.id + "' stall timeout must be positive", "cameras"};
    }
    if (out.reconnect_backoff_ms.empty()) {
      return Error{ErrorCode::invalid_argument,
                   "camera '" + out.id + "' reconnect backoff must not be empty", "cameras"};
    }
    for (const int delay : out.reconnect_backoff_ms) {
      if (delay < 0) {
        return Error{ErrorCode::invalid_argument,
                     "camera '" + out.id + "' reconnect backoff must be non-negative", "cameras"};
      }
    }
    config.cameras.push_back(std::move(out));
  }
  return config;
}

}  // namespace sentinel::app
